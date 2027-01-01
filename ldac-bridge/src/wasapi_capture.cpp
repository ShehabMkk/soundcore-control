#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef NTDDI_VERSION
#define NTDDI_VERSION 0x0A00000E
#endif
#include "bridge.h"
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <endpointvolume.h>
#include <ksmedia.h>
#include <stdio.h>
#include <vector>

extern "C" {
volatile LONG g_bridgeVolumePct = 100;
volatile LONG g_bridgeMuted = 0;
}

/*
 * Completion handler for Windows 11 Process Loopback (ActivateAudioInterfaceAsync).
 * Captures all system audio BEFORE the laptop speaker hardware mute, allowing us
 * to mute the physical laptop speakers while streaming 100% full-volume LDAC!
 */
class ProcessLoopbackHandler : public IActivateAudioInterfaceCompletionHandler
{
public:
    LONG RefCount = 1;
    HANDLE DoneEvent = NULL;
    HRESULT ActivateResult = E_FAIL;
    IAudioClient* Client = NULL;

    ProcessLoopbackHandler() { DoneEvent = CreateEventW(NULL, TRUE, FALSE, NULL); }
    ~ProcessLoopbackHandler() { if (DoneEvent) CloseHandle(DoneEvent); }

    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&RefCount); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = (ULONG)InterlockedDecrement(&RefCount);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IActivateAudioInterfaceCompletionHandler) || riid == __uuidof(IAgileObject)) {
            *ppv = static_cast<IActivateAudioInterfaceCompletionHandler*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = NULL;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation* op) override {
        IUnknown* unk = NULL;
        HRESULT hrActivate = E_FAIL;
        if (SUCCEEDED(op->GetActivateResult(&hrActivate, &unk)) && SUCCEEDED(hrActivate) && unk) {
            ActivateResult = unk->QueryInterface(__uuidof(IAudioClient), (void**)&Client);
            unk->Release();
        } else {
            ActivateResult = hrActivate;
        }
        SetEvent(DoneEvent);
        return S_OK;
    }
};

static bool TryActivateProcessLoopbackAtRate(uint32_t rate, IAudioClient** outClient, uint32_t* outRate, uint32_t* outChannels)
{
    AUDIOCLIENT_ACTIVATION_PARAMS params = {};
    params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    params.ProcessLoopbackParams.TargetProcessId = GetCurrentProcessId();
    params.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE;

    PROPVARIANT pv;
    PropVariantInit(&pv);
    pv.vt = VT_BLOB;
    pv.blob.cbSize = sizeof(params);
    pv.blob.pBlobData = (BYTE*)&params;

    ProcessLoopbackHandler* handler = new ProcessLoopbackHandler();
    IActivateAudioInterfaceAsyncOperation* op = NULL;
    HRESULT hr = ActivateAudioInterfaceAsync(
        VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,
        __uuidof(IAudioClient),
        &pv,
        handler,
        &op
    );
    if (FAILED(hr) || !op) {
        handler->Release();
        return false;
    }

    WaitForSingleObject(handler->DoneEvent, 3000);
    op->Release();

    IAudioClient* client = handler->Client;
    HRESULT actHr = handler->ActivateResult;
    handler->Release();

    if (FAILED(actHr) || !client) {
        return false;
    }

    WAVEFORMATEX wfx = {};
    wfx.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    wfx.nChannels = 2;
    wfx.nSamplesPerSec = rate;
    wfx.wBitsPerSample = 32;
    wfx.nBlockAlign = (wfx.nChannels * wfx.wBitsPerSample) / 8;
    wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;
    wfx.cbSize = 0;

    hr = client->Initialize(
        AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_LOOPBACK,
        200000, /* 20ms */
        0,
        &wfx,
        NULL
    );
    if (FAILED(hr)) {
        fprintf(stderr, "[WASAPI] Process Loopback %u Hz rejected (hr=0x%08lX)\n", rate, (unsigned long)hr);
        client->Release();
        return false;
    }

    *outClient = client;
    *outRate = wfx.nSamplesPerSec;
    *outChannels = 2;
    return true;
}

static bool TryStartProcessLoopback(uint32_t targetSampleRate, IAudioClient** outClient, uint32_t* outRate, uint32_t* outChannels)
{
    /* Try native targetSampleRate (e.g. 96000 Hz) first; fall back to 48000 Hz if Windows rejects it. */
    if (TryActivateProcessLoopbackAtRate(targetSampleRate, outClient, outRate, outChannels)) {
        return true;
    }
    if (targetSampleRate != 48000) {
        return TryActivateProcessLoopbackAtRate(48000, outClient, outRate, outChannels);
    }
    return false;
}

extern "C" int WasapiRunLoopbackCapture(
    uint32_t targetSampleRate,
    uint32_t targetBits,
    volatile LONG* runningFlag,
    PCM_CALLBACK callback,
    void* userCtx
)
{
    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(hr)) return -1;

    IMMDeviceEnumerator* enumerator = NULL;
    IMMDevice* device = NULL;
    IAudioEndpointVolume* speakerVol = NULL;
    IAudioClient* audioClient = NULL;
    IAudioCaptureClient* captureClient = NULL;
    WAVEFORMATEX* mixFmt = NULL;
    BOOL prevMute = FALSE;
    bool mutedSpeakers = false;
    uint32_t srcRate = targetSampleRate;
    uint32_t srcChannels = 2;

    CoCreateInstance(__uuidof(MMDeviceEnumerator), NULL, CLSCTX_ALL,
        __uuidof(IMMDeviceEnumerator), (void**)&enumerator);
    if (enumerator) {
        enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
    }

    /* Try Windows 11 Process Loopback first so we can safely mute laptop speakers! */
    if (TryStartProcessLoopback(targetSampleRate, &audioClient, &srcRate, &srcChannels)) {
        if (srcRate == targetSampleRate) {
            fprintf(stderr, "[WASAPI] Process Loopback native %u Hz -> LDAC %u Hz (muting laptop speakers).\n",
                srcRate, targetSampleRate);
        } else {
            fprintf(stderr, "[WASAPI] Process Loopback %u Hz -> LDAC %u Hz (muting laptop speakers).\n",
                srcRate, targetSampleRate);
        }
        if (device && SUCCEEDED(device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, NULL, (void**)&speakerVol))) {
            if (SUCCEEDED(speakerVol->GetMute(&prevMute)) && !prevMute) {
                if (SUCCEEDED(speakerVol->SetMute(TRUE, NULL))) {
                    mutedSpeakers = true;
                }
            }
        }
    } else {
        /* Fallback to standard endpoint loopback + software resampler */
        if (!device) goto cleanup;
        hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, NULL, (void**)&audioClient);
        if (FAILED(hr)) goto cleanup;
        hr = audioClient->GetMixFormat(&mixFmt);
        if (FAILED(hr)) goto cleanup;
        srcRate = mixFmt->nSamplesPerSec;
        srcChannels = mixFmt->nChannels >= 2 ? 2 : 1;
        hr = audioClient->Initialize(
            AUDCLNT_SHAREMODE_SHARED,
            AUDCLNT_STREAMFLAGS_LOOPBACK,
            200000,
            0,
            mixFmt,
            NULL
        );
        if (FAILED(hr)) goto cleanup;
        fprintf(stderr, "[WASAPI] Standard Loopback active (%u Hz -> %u Hz).\n", srcRate, targetSampleRate);
    }

    hr = audioClient->GetService(__uuidof(IAudioCaptureClient), (void**)&captureClient);
    if (FAILED(hr)) goto cleanup;

    hr = audioClient->Start();
    if (FAILED(hr)) goto cleanup;

    {
        std::vector<uint8_t> pcmOut;
        uint32_t inStride = mixFmt ? mixFmt->nChannels : srcChannels;
        double ratio = (double)srcRate / (double)targetSampleRate;
        double pos = 0.0;
        float prevL = 0.0f, prevR = 0.0f;

        while (*runningFlag) {
            UINT32 packetLen = 0;
            hr = captureClient->GetNextPacketSize(&packetLen);
            if (FAILED(hr)) break;
            if (packetLen == 0) {
                Sleep(3);
                continue;
            }

            BYTE* data = NULL;
            UINT32 frames = 0;
            DWORD flags = 0;
            hr = captureClient->GetBuffer(&data, &frames, &flags, NULL, NULL);
            if (FAILED(hr)) break;

            if (frames > 0 && callback != NULL) {
                const float* f = (const float*)data;
                bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
                uint32_t outFrames = (srcRate == targetSampleRate)
                    ? frames
                    : (uint32_t)(((double)frames - pos) / ratio);
                if (outFrames == 0) outFrames = 1;

                size_t bytesPerSample = (targetBits == 24) ? 3 : 2;
                pcmOut.resize((size_t)outFrames * 2 * bytesPerSample);
                float volNorm = (float)InterlockedCompareExchange(&g_bridgeVolumePct, 0, 0) / 100.0f;
                float gain = InterlockedCompareExchange(&g_bridgeMuted, 0, 0)
                    ? 0.0f
                    : (0.45f * volNorm + 0.55f * volNorm * volNorm);

                if (srcRate == targetSampleRate) {
                    for (UINT32 i = 0; i < frames; ++i) {
                        float l = silent ? 0.0f : f[i * inStride + 0] * gain;
                        float r = silent ? 0.0f : f[i * inStride + (inStride > 1 ? 1 : 0)] * gain;
                        if (l > 1.0f) l = 1.0f; else if (l < -1.0f) l = -1.0f;
                        if (r > 1.0f) r = 1.0f; else if (r < -1.0f) r = -1.0f;
                        if (targetBits == 24) {
                            int32_t sl = (int32_t)(l * 8388607.0f);
                            int32_t sr = (int32_t)(r * 8388607.0f);
                            size_t idx = (size_t)i * 6;
                            pcmOut[idx + 0] = (uint8_t)(sl & 0xFF);
                            pcmOut[idx + 1] = (uint8_t)((sl >> 8) & 0xFF);
                            pcmOut[idx + 2] = (uint8_t)((sl >> 16) & 0xFF);
                            pcmOut[idx + 3] = (uint8_t)(sr & 0xFF);
                            pcmOut[idx + 4] = (uint8_t)((sr >> 8) & 0xFF);
                            pcmOut[idx + 5] = (uint8_t)((sr >> 16) & 0xFF);
                        } else {
                            int16_t* s16 = (int16_t*)pcmOut.data();
                            s16[i * 2 + 0] = (int16_t)(l * 32767.0f);
                            s16[i * 2 + 1] = (int16_t)(r * 32767.0f);
                        }
                    }
                } else {
                    uint32_t written = 0;
                    while (pos < (double)frames && written < outFrames) {
                        int idx0 = (int)pos;
                        double frac = pos - (double)idx0;
                        float l0 = silent ? 0.0f : (idx0 < 0 ? prevL : f[idx0 * inStride + 0]);
                        float r0 = silent ? 0.0f : (idx0 < 0 ? prevR : f[idx0 * inStride + (inStride > 1 ? 1 : 0)]);
                        int idx1 = (idx0 + 1 < (int)frames) ? (idx0 + 1) : ((int)frames - 1);
                        float l1 = silent ? 0.0f : f[idx1 * inStride + 0];
                        float r1 = silent ? 0.0f : f[idx1 * inStride + (inStride > 1 ? 1 : 0)];
                        float l = (float)(l0 + (l1 - l0) * frac) * gain;
                        float r = (float)(r0 + (r1 - r0) * frac) * gain;
                        if (l > 1.0f) l = 1.0f; else if (l < -1.0f) l = -1.0f;
                        if (r > 1.0f) r = 1.0f; else if (r < -1.0f) r = -1.0f;
                        if (targetBits == 24) {
                            int32_t sl = (int32_t)(l * 8388607.0f);
                            int32_t sr = (int32_t)(r * 8388607.0f);
                            size_t o = (size_t)written * 6;
                            pcmOut[o + 0] = (uint8_t)(sl & 0xFF);
                            pcmOut[o + 1] = (uint8_t)((sl >> 8) & 0xFF);
                            pcmOut[o + 2] = (uint8_t)((sl >> 16) & 0xFF);
                            pcmOut[o + 3] = (uint8_t)(sr & 0xFF);
                            pcmOut[o + 4] = (uint8_t)((sr >> 8) & 0xFF);
                            pcmOut[o + 5] = (uint8_t)((sr >> 16) & 0xFF);
                        } else {
                            int16_t* s16 = (int16_t*)pcmOut.data();
                            s16[written * 2 + 0] = (int16_t)(l * 32767.0f);
                            s16[written * 2 + 1] = (int16_t)(r * 32767.0f);
                        }
                        written++;
                        pos += ratio;
                    }
                    pos -= (double)frames;
                    if (!silent && frames > 0) {
                        prevL = f[(frames - 1) * inStride + 0];
                        prevR = f[(frames - 1) * inStride + (inStride > 1 ? 1 : 0)];
                    }
                    pcmOut.resize((size_t)written * 2 * bytesPerSample);
                }

                if (!pcmOut.empty()) {
                    callback(pcmOut.data(), (uint32_t)pcmOut.size(), userCtx);
                }
            }

            captureClient->ReleaseBuffer(frames);
        }
        audioClient->Stop();
    }

cleanup:
    if (mutedSpeakers && speakerVol) {
        speakerVol->SetMute(FALSE, NULL);
        fprintf(stderr, "[WASAPI] Restored laptop speakers mute state.\n");
    }
    if (speakerVol) speakerVol->Release();
    if (mixFmt) CoTaskMemFree(mixFmt);
    if (captureClient) captureClient->Release();
    if (audioClient) audioClient->Release();
    if (device) device->Release();
    if (enumerator) enumerator->Release();
    CoUninitialize();
    return SUCCEEDED(hr) ? 0 : -1;
}

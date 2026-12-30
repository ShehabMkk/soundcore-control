#include "bridge.h"
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <ksmedia.h>
#include <vector>

extern "C" int WasapiRunLoopbackCapture(
    uint32_t targetSampleRate,
    uint32_t targetBits,
    volatile LONG* runningFlag,
    PCM_CALLBACK callback,
    void* userCtx
)
{
    (void)targetSampleRate;
    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(hr)) return -1;

    IMMDeviceEnumerator* enumerator = NULL;
    IMMDevice* device = NULL;
    IAudioClient* audioClient = NULL;
    IAudioCaptureClient* captureClient = NULL;
    WAVEFORMATEX* mixFmt = NULL;

    hr = CoCreateInstance(
        __uuidof(MMDeviceEnumerator), NULL, CLSCTX_ALL,
        __uuidof(IMMDeviceEnumerator), (void**)&enumerator);
    if (FAILED(hr)) goto cleanup;

    hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
    if (FAILED(hr)) goto cleanup;

    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, NULL, (void**)&audioClient);
    if (FAILED(hr)) goto cleanup;

    hr = audioClient->GetMixFormat(&mixFmt);
    if (FAILED(hr)) goto cleanup;

    hr = audioClient->Initialize(
        AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_LOOPBACK,
        200000, /* 20ms buffer */
        0,
        mixFmt,
        NULL
    );
    if (FAILED(hr)) goto cleanup;

    hr = audioClient->GetService(__uuidof(IAudioCaptureClient), (void**)&captureClient);
    if (FAILED(hr)) goto cleanup;

    hr = audioClient->Start();
    if (FAILED(hr)) goto cleanup;

    {
        std::vector<uint8_t> pcmOut;
        while (*runningFlag) {
            UINT32 packetLen = 0;
            hr = captureClient->GetNextPacketSize(&packetLen);
            if (FAILED(hr)) break;
            if (packetLen == 0) {
                Sleep(5);
                continue;
            }

            BYTE* data = NULL;
            UINT32 frames = 0;
            DWORD flags = 0;
            hr = captureClient->GetBuffer(&data, &frames, &flags, NULL, NULL);
            if (FAILED(hr)) break;

            if (frames > 0 && callback != NULL) {
                const float* f = (const float*)data;
                uint32_t channels = mixFmt->nChannels >= 2 ? 2 : 1;
                if (targetBits == 24) {
                    pcmOut.resize(frames * 2 * 3);
                    for (UINT32 i = 0; i < frames; ++i) {
                        for (uint32_t ch = 0; ch < 2; ++ch) {
                            float sample = (flags & AUDCLNT_BUFFERFLAGS_SILENT)
                                ? 0.0f
                                : f[i * mixFmt->nChannels + (ch < channels ? ch : 0)];
                            if (sample > 1.0f) sample = 1.0f;
                            if (sample < -1.0f) sample = -1.0f;
                            int32_t s24 = (int32_t)(sample * 8388607.0f);
                            size_t idx = (i * 2 + ch) * 3;
                            pcmOut[idx + 0] = (uint8_t)(s24 & 0xFF);
                            pcmOut[idx + 1] = (uint8_t)((s24 >> 8) & 0xFF);
                            pcmOut[idx + 2] = (uint8_t)((s24 >> 16) & 0xFF);
                        }
                    }
                } else {
                    pcmOut.resize(frames * 2 * 2);
                    int16_t* s16 = (int16_t*)pcmOut.data();
                    for (UINT32 i = 0; i < frames; ++i) {
                        for (uint32_t ch = 0; ch < 2; ++ch) {
                            float sample = (flags & AUDCLNT_BUFFERFLAGS_SILENT)
                                ? 0.0f
                                : f[i * mixFmt->nChannels + (ch < channels ? ch : 0)];
                            if (sample > 1.0f) sample = 1.0f;
                            if (sample < -1.0f) sample = -1.0f;
                            s16[i * 2 + ch] = (int16_t)(sample * 32767.0f);
                        }
                    }
                }
                callback(pcmOut.data(), (uint32_t)pcmOut.size(), userCtx);
            }

            captureClient->ReleaseBuffer(frames);
        }
        audioClient->Stop();
    }

cleanup:
    if (mixFmt) CoTaskMemFree(mixFmt);
    if (captureClient) captureClient->Release();
    if (audioClient) audioClient->Release();
    if (device) device->Release();
    if (enumerator) enumerator->Release();
    CoUninitialize();
    return SUCCEEDED(hr) ? 0 : -1;
}

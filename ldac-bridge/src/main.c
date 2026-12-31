#include "bridge.h"
#include "ldacBT.h"
#include <stdlib.h>
#include <string.h>

typedef struct _STREAM_STATE {
    USB_HCI_CTX*   Hci;
    BRIDGE_CONFIG* Cfg;
    HANDLE_LDAC_BT Ldac;
    uint16_t       Seq;
    uint32_t       Timestamp;
    uint8_t        PcmAccum[4096];
    uint32_t       PcmAccumLen;
    uint32_t       ChunkBytes;     /* Exact 128 stereo samples in bytes (768 for 24-bit, 512 for 16-bit) */
    uint32_t       SamplesPerFrame;/* 256 for 88.2/96 kHz, 128 for 44.1/48 kHz */
} STREAM_STATE;

static volatile LONG* g_runningPtr = NULL;

static BOOL WINAPI OnConsoleCtrl(DWORD ctrlType)
{
    (void)ctrlType;
    if (g_runningPtr) {
        InterlockedExchange(g_runningPtr, 0);
    }
    return TRUE;
}

static DWORD WINAPI StdinWatcherThread(LPVOID param)
{
    volatile LONG* running = (volatile LONG*)param;
    HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
    if (hIn == INVALID_HANDLE_VALUE || hIn == NULL) return 0;
    char line[64];
    size_t pos = 0;
    char ch = 0;
    DWORD read = 0;
    while (*running) {
        if (!ReadFile(hIn, &ch, 1, &read, NULL) || read == 0) {
            /* Parent closed stdin pipe -> graceful shutdown & speaker unmute */
            InterlockedExchange(running, 0);
            break;
        }
        if (ch == '\n' || ch == '\r') {
            if (pos > 0) {
                line[pos] = '\0';
                int v = 0;
                if (sscanf_s(line, "VOL %d", &v) == 1) {
                    if (v < 0) v = 0;
                    if (v > 100) v = 100;
                    InterlockedExchange(&g_bridgeVolumePct, (LONG)v);
                } else if (sscanf_s(line, "MUTE %d", &v) == 1) {
                    InterlockedExchange(&g_bridgeMuted, v ? 1 : 0);
                }
                pos = 0;
            }
        } else if (pos + 1 < sizeof(line)) {
            line[pos++] = ch;
        }
    }
    return 0;
}

static DWORD WINAPI HciEventDrainThread(LPVOID param)
{
    STREAM_STATE* st = (STREAM_STATE*)param;
    uint8_t evt[260];
    ULONG n = 0;
    while (st->Cfg->Running) {
        if (UsbHciReadEvent(st->Hci, evt, sizeof(evt), &n, 250) && n >= 2) {
            if (evt[0] == 0x05) { /* HCI Disconnection Complete */
                fprintf(stderr, "[HCI] Earbuds disconnected (reason=0x%02X).\n", n >= 6 ? evt[5] : 0);
                InterlockedExchange(&st->Cfg->Running, 0);
                break;
            }
        }
    }
    return 0;
}

static void OnPcmCaptured(const uint8_t* pcmData, uint32_t byteLen, void* userCtx)
{
    STREAM_STATE* st = (STREAM_STATE*)userCtx;
    uint8_t outBuf[1024];
    uint32_t srcOff = 0;

    while (srcOff < byteLen && st->Cfg->Running) {
        uint32_t space = sizeof(st->PcmAccum) - st->PcmAccumLen;
        uint32_t take = (byteLen - srcOff < space) ? (byteLen - srcOff) : space;
        memcpy(st->PcmAccum + st->PcmAccumLen, pcmData + srcOff, take);
        st->PcmAccumLen += take;
        srcOff += take;

        while (st->PcmAccumLen >= st->ChunkBytes && st->Cfg->Running) {
            int pcmUsed = 0;
            int streamBytes = 0;
            int frameNum = 0;

            int res = ldacBT_encode(
                st->Ldac,
                st->PcmAccum,
                &pcmUsed,
                outBuf,
                &streamBytes,
                &frameNum
            );
            if (res != 0 || pcmUsed <= 0) {
                st->PcmAccumLen = 0;
                break;
            }

            uint32_t used = (uint32_t)pcmUsed;
            if (used >= st->PcmAccumLen) {
                st->PcmAccumLen = 0;
            } else {
                memmove(st->PcmAccum, st->PcmAccum + used, st->PcmAccumLen - used);
                st->PcmAccumLen -= used;
            }

            if (streamBytes > 0 && frameNum > 0) {
                if (AvdtpSendRtpLdac(st->Hci, st->Seq++, st->Timestamp, (uint8_t)frameNum, outBuf, (uint16_t)streamBytes)) {
                    st->Cfg->PacketsSent++;
                } else {
                    st->Cfg->PacketsDropped++;
                }
                st->Timestamp += (uint32_t)frameNum * st->SamplesPerFrame;
            }
        }
    }
}

static bool ParseMac(const char* str, uint8_t out[6])
{
    unsigned int b[6];
    if (sscanf_s(str, "%x:%x:%x:%x:%x:%x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) {
        return false;
    }
    for (int i = 0; i < 6; ++i) out[i] = (uint8_t)b[i];
    return true;
}

int main(int argc, char** argv)
{
    bool probeOnly = false;
    bool scanOnly = false;
    BRIDGE_CONFIG cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.SampleRateHz = 96000;
    cfg.BitsPerSample = 24;
    cfg.LdacEqmid = LDACBT_EQMID_HQ;
    cfg.Running = 1;
    bool hasMac = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--probe") == 0) {
            probeOnly = true;
        } else if (strcmp(argv[i], "--scan") == 0) {
            scanOnly = true;
        } else if (strcmp(argv[i], "--mac") == 0 && i + 1 < argc) {
            hasMac = ParseMac(argv[++i], cfg.TargetMac);
        } else if (strcmp(argv[i], "--rate") == 0 && i + 1 < argc) {
            cfg.SampleRateHz = (uint32_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--vol") == 0 && i + 1 < argc) {
            int v = atoi(argv[++i]);
            if (v < 0) v = 0;
            if (v > 100) v = 100;
            InterlockedExchange(&g_bridgeVolumePct, (LONG)v);
        } else if (strcmp(argv[i], "--bits") == 0 && i + 1 < argc) {
            cfg.BitsPerSample = (uint32_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--quality") == 0 && i + 1 < argc) {
            const char* q = argv[++i];
            if (strcmp(q, "hq") == 0) cfg.LdacEqmid = LDACBT_EQMID_HQ;
            else if (strcmp(q, "sq") == 0) cfg.LdacEqmid = LDACBT_EQMID_SQ;
            else if (strcmp(q, "mq") == 0) cfg.LdacEqmid = LDACBT_EQMID_MQ;
            else cfg.LdacEqmid = LDACBT_EQMID_ABR;
        }
    }

    USB_HCI_CTX hci;
    if (!UsbHciFindAndOpen(&hci)) {
        if (probeOnly) {
            printf("{\"dongle_found\":false,\"message\":\"No WinUSB Bluetooth dongle found (click Setup dongle in Settings)\"}\n");
            return 0;
        }
        fprintf(stderr, "[ERROR] No WinUSB Bluetooth dongle found.\n");
        return 1;
    }

    if (probeOnly) {
        printf("{\"dongle_found\":true,\"vid\":\"%04X\",\"pid\":\"%04X\",\"message\":\"WinUSB Bluetooth dongle ready (VID_%04X&PID_%04X)\"}\n",
            hci.Vid, hci.Pid, hci.Vid, hci.Pid);
        UsbHciClose(&hci);
        return 0;
    }

    if (scanOnly) {
        UsbHciScanDevices(&hci);
        UsbHciClose(&hci);
        return 0;
    }

    if (!hasMac) {
        fprintf(stderr, "Usage: soundcore-ldac-bridge.exe --mac XX:XX:XX:XX:XX:XX [--quality hq|sq|mq|abr] [--rate 96000|48000|44100]\n");
        UsbHciClose(&hci);
        return 2;
    }

    if (!UsbHciInitAndConnect(&hci, cfg.TargetMac)) {
        UsbHciClose(&hci);
        return 3;
    }

    if (!AvdtpConnectAndStartLdac(&hci, &cfg)) {
        UsbHciClose(&hci);
        return 4;
    }

    /* Open simultaneous RFCOMM control channel over the SAME USB Dongle for ANC/EQ/Battery! */
    RfcommTunnelStart(&hci, &cfg.Running);

    HANDLE_LDAC_BT hLdac = ldacBT_get_handle();
    int fmt = (cfg.BitsPerSample == 24) ? LDACBT_SMPL_FMT_S24 : LDACBT_SMPL_FMT_S16;
    if (!hLdac || ldacBT_init_handle_encode(hLdac, hci.MediaMtu, cfg.LdacEqmid, LDACBT_CHANNEL_MODE_STEREO, fmt, (int)cfg.SampleRateHz) != 0) {
        fprintf(stderr, "[LDAC] Failed to initialize libldac encoder\n");
        if (hLdac) ldacBT_free_handle(hLdac);
        UsbHciClose(&hci);
        return 5;
    }

    STREAM_STATE st;
    memset(&st, 0, sizeof(st));
    st.Hci = &hci;
    st.Cfg = &cfg;
    st.Ldac = hLdac;
    st.ChunkBytes = LDACBT_ENC_LSU * 2 * (cfg.BitsPerSample / 8);
    st.SamplesPerFrame = (cfg.SampleRateHz >= 88200) ? 256 : 128;

    g_runningPtr = &cfg.Running;
    SetConsoleCtrlHandler(OnConsoleCtrl, TRUE);
    HANDLE hStdinThread = CreateThread(NULL, 0, StdinWatcherThread, (LPVOID)&cfg.Running, 0, NULL);
    HANDLE hEvtThread = CreateThread(NULL, 0, HciEventDrainThread, &st, 0, NULL);

    fprintf(stderr, "[BRIDGE] Streaming live Windows audio -> Sony LDAC (%u Hz, %u-bit) -> USB Dongle!\n",
        cfg.SampleRateHz, cfg.BitsPerSample);
    WasapiRunLoopbackCapture(cfg.SampleRateHz, cfg.BitsPerSample, &cfg.Running, OnPcmCaptured, &st);

    InterlockedExchange(&cfg.Running, 0);
    RfcommTunnelStop();
    if (hEvtThread) {
        WaitForSingleObject(hEvtThread, 1000);
        CloseHandle(hEvtThread);
    }
    if (hStdinThread) {
        CloseHandle(hStdinThread);
    }
    ldacBT_free_handle(hLdac);
    UsbHciClose(&hci);
    return 0;
}

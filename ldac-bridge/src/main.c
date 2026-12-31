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
} STREAM_STATE;

static void OnPcmCaptured(const uint8_t* pcmData, uint32_t byteLen, void* userCtx)
{
    STREAM_STATE* st = (STREAM_STATE*)userCtx;
    uint8_t outBuf[1024];
    uint32_t offset = 0;

    while (offset < byteLen && st->Cfg->Running) {
        int pcmUsed = 0;
        int streamBytes = 0;
        int frameNum = 0;

        int res = ldacBT_encode(
            st->Ldac,
            (void*)(pcmData + offset),
            &pcmUsed,
            outBuf,
            &streamBytes,
            &frameNum
        );
        if (res != 0 || pcmUsed <= 0) {
            break;
        }
        offset += (uint32_t)pcmUsed;

        if (streamBytes > 0 && frameNum > 0) {
            if (AvdtpSendRtpLdac(st->Hci, st->Seq++, st->Timestamp, (uint8_t)frameNum, outBuf, (uint16_t)streamBytes)) {
                st->Cfg->PacketsSent++;
            } else {
                st->Cfg->PacketsDropped++;
            }
            st->Timestamp += (uint32_t)(frameNum * 128);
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
            printf("{\"dongle_found\":false,\"message\":\"No WinUSB Bluetooth dongle found (bind your USB Bluetooth dongle to WinUSB using Zadig)\"}\n");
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

    fprintf(stderr, "[BRIDGE] Streaming live Windows audio -> Sony LDAC -> USB Dongle!\n");
    WasapiRunLoopbackCapture(cfg.SampleRateHz, cfg.BitsPerSample, &cfg.Running, OnPcmCaptured, &st);

    ldacBT_free_handle(hLdac);
    UsbHciClose(&hci);
    return 0;
}

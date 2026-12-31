#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winusb.h>
#include <setupapi.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Sony LDAC AVDTP constants */
#define LDAC_VENDOR_ID    0x0000012Du
#define LDAC_CODEC_ID     0x00AAu
#define LDAC_FREQ_44100   0x20u
#define LDAC_FREQ_48000   0x10u
#define LDAC_FREQ_88200   0x08u
#define LDAC_FREQ_96000   0x04u
#define LDAC_CH_STEREO    0x01u

/* USB Bluetooth HCI Transport Context (WinUSB) */
typedef struct _USB_HCI_CTX {
    HANDLE                  DevHandle;
    WINUSB_INTERFACE_HANDLE WinUsb;
    UCHAR                   EvtInPipe;   /* Interrupt IN (typically 0x81) */
    UCHAR                   AclInPipe;   /* Bulk IN      (typically 0x82) */
    UCHAR                   AclOutPipe;  /* Bulk OUT     (typically 0x02) */
    USHORT                  Vid;
    USHORT                  Pid;
    char                    DevicePath[512];
    uint16_t                AclHandle;
    uint16_t                SigLocalCid;
    uint16_t                SigRemoteCid;
    uint16_t                MediaLocalCid;
    uint16_t                MediaRemoteCid;
    uint16_t                MediaMtu;
    uint8_t                 AvdtpTxLabel;
    uint8_t                 RemoteLdacSeid;
    uint8_t                 RemoteAacSeid;
    CRITICAL_SECTION        AclOutLock;
    bool                    AclOutLockInit;
} USB_HCI_CTX;

typedef struct _BRIDGE_CONFIG {
    uint8_t  TargetMac[6];    /* Big-endian order (e.g. 18 90 67 83 F6 2A) */
    uint32_t SampleRateHz;    /* 44100, 48000, 96000 */
    uint32_t BitsPerSample;   /* 16 or 24 */
    int      LdacEqmid;       /* 0=HQ(990), 1=SQ(660), 2=MQ(330), 3=ABR */
    volatile LONG Running;
    uint64_t PacketsSent;
    uint64_t PacketsDropped;
} BRIDGE_CONFIG;

/* usb_hci.c */
bool UsbHciFindAndOpen(USB_HCI_CTX* ctx);
void UsbHciClose(USB_HCI_CTX* ctx);
bool UsbHciSendCmd(USB_HCI_CTX* ctx, uint16_t opcode, const uint8_t* params, uint8_t paramLen);
bool UsbHciReadEvent(USB_HCI_CTX* ctx, uint8_t* buf, ULONG bufLen, ULONG* outLen, DWORD timeoutMs);
bool UsbHciSendAcl(USB_HCI_CTX* ctx, uint16_t handle, uint16_t cid, const uint8_t* payload, uint16_t len);
bool UsbHciReadAcl(USB_HCI_CTX* ctx, uint16_t* outCid, uint8_t* outPayload, uint16_t maxLen, uint16_t* outLen, DWORD timeoutMs);
bool UsbHciInitAndConnect(USB_HCI_CTX* ctx, const uint8_t mac[6]);
bool UsbHciLoadRealtekFirmware(USB_HCI_CTX* ctx);
void UsbHciScanDevices(USB_HCI_CTX* ctx);

/* l2cap_avdtp.c */
bool L2capOpenChannelPsm(USB_HCI_CTX* ctx, uint16_t psm, uint16_t localCid, uint16_t* outRemoteCid);
void L2capCloseChannel(USB_HCI_CTX* ctx, uint16_t localCid, uint16_t remoteCid);
bool AvdtpConnectAndStartLdac(USB_HCI_CTX* ctx, const BRIDGE_CONFIG* cfg);
bool AvdtpSendRtpLdac(USB_HCI_CTX* ctx, uint16_t seq, uint32_t ts, uint8_t frameCount, const uint8_t* ldacBytes, uint16_t ldacLen);

/* rfcomm_tunnel.c */
bool RfcommTunnelStart(USB_HCI_CTX* ctx, volatile LONG* runningFlag);
void RfcommTunnelStop(void);

/* wasapi_capture.cpp */
typedef void (*PCM_CALLBACK)(const uint8_t* pcmData, uint32_t byteLen, void* userCtx);
extern volatile LONG g_bridgeVolumePct; /* 0..100 */
extern volatile LONG g_bridgeMuted;     /* 0 or 1 */
int WasapiRunLoopbackCapture(
    uint32_t targetSampleRate,
    uint32_t targetBits,
    volatile LONG* runningFlag,
    PCM_CALLBACK callback,
    void* userCtx
);

#ifdef __cplusplus
}
#endif

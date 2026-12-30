#pragma once

#include <ntddk.h>
#include <wdf.h>
#include <bthdef.h>
#include <bthguid.h>
#include <bthsdpdef.h>
#include <bthioctl.h>
#include <bthddi.h>
#include "../../shared/include/l4nc_ioctl.h"

#ifdef __cplusplus
extern "C" {
#endif

#define L4NC_POOL_TAG 'CN4L'
#define L2CAP_PSM_AVDTP 0x0019

/* AVDTP Signal Identifiers (AVDTP 1.3 Spec Section 8.5) */
#define AVDTP_SIG_DISCOVER             0x01
#define AVDTP_SIG_GET_CAPABILITIES     0x02
#define AVDTP_SIG_SET_CONFIGURATION    0x03
#define AVDTP_SIG_GET_CONFIGURATION    0x04
#define AVDTP_SIG_RECONFIGURE          0x05
#define AVDTP_SIG_OPEN                 0x06
#define AVDTP_SIG_START                0x07
#define AVDTP_SIG_CLOSE                0x08
#define AVDTP_SIG_SUSPEND              0x09
#define AVDTP_SIG_ABORT                0x0A
#define AVDTP_SIG_GET_ALL_CAPABILITIES 0x0C

#define AVDTP_MSG_TYPE_COMMAND         0x00
#define AVDTP_MSG_TYPE_ACCEPT          0x02
#define AVDTP_MSG_TYPE_REJECT          0x03

/* AVDTP Service Categories */
#define AVDTP_SC_MEDIA_TRANSPORT       0x01
#define AVDTP_SC_MEDIA_CODEC           0x07

typedef struct _L4NC_AVDTP_STATE {
    UCHAR  TxLabel;
    UCHAR  LocalSeid;
    UCHAR  RemoteLdacSeid;
    UCHAR  RemoteAacSeid;
    UCHAR  RemoteSbcSeid;
    UCHAR  ActiveRemoteSeid;
    L4NC_SINK_CAPABILITIES SinkCaps;

    /* Inbound signaling response synchronization */
    KEVENT RxEvent;
    KSPIN_LOCK RxLock;
    UCHAR  RxBuf[512];
    ULONG  RxLen;
} L4NC_AVDTP_STATE, *PL4NC_AVDTP_STATE;

typedef struct _L4NC_LDAC_ENCODER_CTX {
    PVOID  LibLdacHandle;   /* HANDLE_LDAC_BT when libldac is linked */
    ULONG  SampleRateHz;
    ULONG  BitsPerSample;
    ULONG  Eqmid;           /* 0=HQ(990), 1=SQ(660), 2=MQ(330), 3=ABR */
    ULONG  ChannelMode;
    USHORT RtpSeqNum;
    ULONG  RtpTimestamp;
    BOOLEAN Initialized;
} L4NC_LDAC_ENCODER_CTX, *PL4NC_LDAC_ENCODER_CTX;

typedef struct _L4NC_DEVICE_CONTEXT {
    WDFDEVICE              Device;
    PDEVICE_OBJECT         WdmFdo;
    PDEVICE_OBJECT         WdmPdo;
    WDFIOTARGET            BthIoTarget;
    BTH_PROFILE_DRIVER_INTERFACE ProfileDrvInterface;
    BTH_ADDR               RemoteBtAddr;

    L2CAP_CHANNEL_HANDLE   SignalingChannel;
    L2CAP_CHANNEL_HANDLE   MediaChannel;
    USHORT                 MediaOutMtu;

    WDFWAITLOCK            StateLock;
    L4NC_DRIVER_STATUS     Status;
    L4NC_AVDTP_STATE       Avdtp;
    L4NC_LDAC_ENCODER_CTX  LdacEnc;

    /* Active WaveRT render stream ring buffer reference */
    PVOID                  AudioStreamCtx;
} L4NC_DEVICE_CONTEXT, *PL4NC_DEVICE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(L4NC_DEVICE_CONTEXT, L4ncGetDeviceContext)

/* Global active device pointer for PortCls WaveRT bridge */
extern PL4NC_DEVICE_CONTEXT g_L4ncActiveDevice;

/* driver.c */
DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD L4ncEvtDeviceAdd;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL L4ncEvtIoDeviceControl;

/* bth_l2cap.c */
NTSTATUS L4ncBthQueryInterfaces(_In_ PL4NC_DEVICE_CONTEXT Ctx);
NTSTATUS L4ncBthQueryRemoteAddress(_In_ PL4NC_DEVICE_CONTEXT Ctx);
NTSTATUS L4ncL2capOpenChannel(_In_ PL4NC_DEVICE_CONTEXT Ctx, _In_ BOOLEAN IsMedia);
NTSTATUS L4ncL2capCloseChannel(_In_ PL4NC_DEVICE_CONTEXT Ctx, _In_ BOOLEAN IsMedia);
NTSTATUS L4ncL2capSendBuffer(
    _In_ PL4NC_DEVICE_CONTEXT Ctx,
    _In_ L2CAP_CHANNEL_HANDLE Channel,
    _In_reads_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length
);
NTSTATUS L4ncAvdtpTransact(
    _In_ PL4NC_DEVICE_CONTEXT Ctx,
    _In_reads_bytes_(TxLen) PVOID TxBuf,
    _In_ ULONG TxLen,
    _Out_writes_bytes_(MaxRxLen) PUCHAR RxBuf,
    _In_ ULONG MaxRxLen,
    _Out_ PULONG OutRxLen
);

/* avdtp.c */
NTSTATUS L4ncAvdtpDiscoverEndpoints(_In_ PL4NC_DEVICE_CONTEXT Ctx);
NTSTATUS L4ncAvdtpStartStream(_In_ PL4NC_DEVICE_CONTEXT Ctx);
NTSTATUS L4ncAvdtpSuspendStream(_In_ PL4NC_DEVICE_CONTEXT Ctx);
NTSTATUS L4ncAvdtpBuildSetConfigLdac(
    _In_ PL4NC_DEVICE_CONTEXT Ctx,
    _In_ PL4NC_SET_CODEC_REQUEST Req,
    _Out_writes_bytes_(MaxLen) PUCHAR OutBuf,
    _In_ ULONG MaxLen,
    _Out_ PULONG OutLen
);
NTSTATUS L4ncAvdtpBuildSetConfigAac(
    _In_ PL4NC_DEVICE_CONTEXT Ctx,
    _In_ PL4NC_SET_CODEC_REQUEST Req,
    _Out_writes_bytes_(MaxLen) PUCHAR OutBuf,
    _In_ ULONG MaxLen,
    _Out_ PULONG OutLen
);
NTSTATUS L4ncAvdtpSwitchCodec(
    _In_ PL4NC_DEVICE_CONTEXT Ctx,
    _In_ PL4NC_SET_CODEC_REQUEST Req
);

/* codec_ldac.c */
NTSTATUS L4ncLdacInit(_In_ PL4NC_DEVICE_CONTEXT Ctx, _In_ PL4NC_SET_CODEC_REQUEST Req);
VOID     L4ncLdacCleanup(_In_ PL4NC_DEVICE_CONTEXT Ctx);
NTSTATUS L4ncLdacEncodeAndPacketize(
    _In_ PL4NC_DEVICE_CONTEXT Ctx,
    _In_reads_bytes_(PcmLen) const UCHAR* PcmIn,
    _In_ ULONG PcmLen,
    _Out_writes_bytes_(MaxOutLen) PUCHAR RtpOut,
    _In_ ULONG MaxOutLen,
    _Out_ PULONG OutLen
);

/* audio_wavert.cpp */
NTSTATUS L4ncAudioRegisterSubdevices(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PL4NC_DEVICE_CONTEXT Ctx
);
NTSTATUS L4ncAudioProcessPcmChunk(
    _In_ PL4NC_DEVICE_CONTEXT Ctx,
    _In_reads_bytes_(PcmBytes) const UCHAR* PcmData,
    _In_ ULONG PcmBytes
);

#ifdef __cplusplus
}
#endif

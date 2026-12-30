#include <initguid.h>
#include "driver.h"

PL4NC_DEVICE_CONTEXT g_L4ncActiveDevice = NULL;

#ifdef ALLOC_PRAGMA
#pragma alloc_text(INIT, DriverEntry)
#pragma alloc_text(PAGE, L4ncEvtDeviceAdd)
#endif

static VOID
L4ncEvtDeviceCleanup(
    _In_ WDFOBJECT Object
)
{
    PL4NC_DEVICE_CONTEXT ctx = L4ncGetDeviceContext(Object);
    L4ncLdacCleanup(ctx);
    L4ncL2capCloseChannel(ctx, TRUE);
    L4ncL2capCloseChannel(ctx, FALSE);
}

NTSTATUS
DriverEntry(
    _In_ PDRIVER_OBJECT  DriverObject,
    _In_ PUNICODE_STRING RegistryPath
)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, L4ncEvtDeviceAdd);

    return WdfDriverCreate(
        DriverObject,
        RegistryPath,
        WDF_NO_OBJECT_ATTRIBUTES,
        &config,
        WDF_NO_HANDLE
    );
}

NTSTATUS
L4ncEvtDeviceAdd(
    _In_    WDFDRIVER       Driver,
    _Inout_ PWDFDEVICE_INIT DeviceInit
)
{
    UNREFERENCED_PARAMETER(Driver);
    PAGED_CODE();

    NTSTATUS status;
    WDFDEVICE device;
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_IO_QUEUE_CONFIG queueConfig;
    UNICODE_STRING devName;
    UNICODE_STRING symLink;

    RtlInitUnicodeString(&devName, L4NC_DEVICE_NAME_W);
    RtlInitUnicodeString(&symLink, L4NC_DOS_DEVICE_NAME_W);

    status = WdfDeviceInitAssignName(DeviceInit, &devName);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, L4NC_DEVICE_CONTEXT);
    attrs.EvtCleanupCallback = L4ncEvtDeviceCleanup;

    status = WdfDeviceCreate(&DeviceInit, &attrs, &device);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = WdfDeviceCreateSymbolicLink(device, &symLink);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    PL4NC_DEVICE_CONTEXT ctx = L4ncGetDeviceContext(device);
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->Device = device;
    ctx->WdmFdo = WdfDeviceWdmGetDeviceObject(device);
    ctx->WdmPdo = WdfDeviceWdmGetPhysicalDevice(device);
    ctx->BthIoTarget = WdfDeviceGetIoTarget(device);
    ctx->MediaOutMtu = 679; /* Safe default A2DP L2CAP MTU for 2-DH5/3-DH5 */
    KeInitializeEvent(&ctx->Avdtp.RxEvent, NotificationEvent, FALSE);
    KeInitializeSpinLock(&ctx->Avdtp.RxLock);
    g_L4ncActiveDevice = ctx;

    status = WdfWaitLockCreate(WDF_NO_OBJECT_ATTRIBUTES, &ctx->StateLock);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    /* Initialize default driver status */
    ctx->Status.StructVersion = 1;
    ctx->Status.StreamState = L4NC_STREAM_IDLE;
    ctx->Status.ActiveCodec = L4NC_CODEC_AAC;
    ctx->Status.LdacQuality = L4NC_LDAC_HQ;
    ctx->Status.SampleRateHz = 48000;
    ctx->Status.BitsPerSample = 16;
    ctx->Status.BitrateKbps = 256;
    ctx->Status.ChannelMode = L4NC_LDAC_CH_STEREO;

    ctx->Avdtp.LocalSeid = 1;
    ctx->Avdtp.SinkCaps.StructVersion = 1;
    ctx->Avdtp.SinkCaps.SupportsSbc = 1;
    ctx->Avdtp.SinkCaps.SupportsAac = 1;
    ctx->Avdtp.SinkCaps.SupportsLdac = 1;
    ctx->Avdtp.SinkCaps.LdacSampleFreqMask =
        L4NC_LDAC_FREQ_44100 | L4NC_LDAC_FREQ_48000 |
        L4NC_LDAC_FREQ_88200 | L4NC_LDAC_FREQ_96000;
    ctx->Avdtp.SinkCaps.LdacChannelModeMask = L4NC_LDAC_CH_STEREO;

    /* Query BTHPORT profile driver interface */
    (VOID)L4ncBthQueryInterfaces(ctx);

    /* Default sequential IOCTL queue for user-mode Tauri Control Center */
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchSequential);
    queueConfig.EvtIoDeviceControl = L4ncEvtIoDeviceControl;

    status = WdfIoQueueCreate(device, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    return status;
}

VOID
L4ncEvtIoDeviceControl(
    _In_ WDFQUEUE   Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t     OutputBufferLength,
    _In_ size_t     InputBufferLength,
    _In_ ULONG      IoControlCode
)
{
    WDFDEVICE device = WdfIoQueueGetDevice(Queue);
    PL4NC_DEVICE_CONTEXT ctx = L4ncGetDeviceContext(device);
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    size_t bytesReturned = 0;

    switch (IoControlCode) {
    case IOCTL_L4NC_GET_STATUS: {
        PL4NC_DRIVER_STATUS outStatus = NULL;
        if (OutputBufferLength < sizeof(L4NC_DRIVER_STATUS)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        status = WdfRequestRetrieveOutputBuffer(
            Request, sizeof(L4NC_DRIVER_STATUS), (PVOID*)&outStatus, NULL);
        if (NT_SUCCESS(status)) {
            WdfWaitLockAcquire(ctx->StateLock, NULL);
            RtlCopyMemory(outStatus, &ctx->Status, sizeof(L4NC_DRIVER_STATUS));
            WdfWaitLockRelease(ctx->StateLock);
            bytesReturned = sizeof(L4NC_DRIVER_STATUS);
        }
        break;
    }

    case IOCTL_L4NC_GET_CAPABILITIES: {
        PL4NC_SINK_CAPABILITIES outCaps = NULL;
        if (OutputBufferLength < sizeof(L4NC_SINK_CAPABILITIES)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        status = WdfRequestRetrieveOutputBuffer(
            Request, sizeof(L4NC_SINK_CAPABILITIES), (PVOID*)&outCaps, NULL);
        if (NT_SUCCESS(status)) {
            WdfWaitLockAcquire(ctx->StateLock, NULL);
            RtlCopyMemory(outCaps, &ctx->Avdtp.SinkCaps, sizeof(L4NC_SINK_CAPABILITIES));
            WdfWaitLockRelease(ctx->StateLock);
            bytesReturned = sizeof(L4NC_SINK_CAPABILITIES);
        }
        break;
    }

    case IOCTL_L4NC_SET_CODEC: {
        PL4NC_SET_CODEC_REQUEST req = NULL;
        if (InputBufferLength < sizeof(L4NC_SET_CODEC_REQUEST)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        status = WdfRequestRetrieveInputBuffer(
            Request, sizeof(L4NC_SET_CODEC_REQUEST), (PVOID*)&req, NULL);
        if (NT_SUCCESS(status)) {
            WdfWaitLockAcquire(ctx->StateLock, NULL);
            status = L4ncAvdtpSwitchCodec(ctx, req);
            WdfWaitLockRelease(ctx->StateLock);
        }
        break;
    }

    case IOCTL_L4NC_RECONFIGURE_STREAM: {
        L4NC_SET_CODEC_REQUEST currentReq = { 0 };
        WdfWaitLockAcquire(ctx->StateLock, NULL);
        currentReq.StructVersion = 1;
        currentReq.TargetCodec = ctx->Status.ActiveCodec;
        currentReq.LdacQuality = ctx->Status.LdacQuality;
        currentReq.SampleRateHz = ctx->Status.SampleRateHz;
        currentReq.BitsPerSample = ctx->Status.BitsPerSample;
        currentReq.ChannelMode = ctx->Status.ChannelMode;
        status = L4ncAvdtpSwitchCodec(ctx, &currentReq);
        WdfWaitLockRelease(ctx->StateLock);
        break;
    }

    default:
        status = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }

    WdfRequestCompleteWithInformation(Request, status, bytesReturned);
}

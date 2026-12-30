#include <initguid.h>
#include <portcls.h>
#include "driver.h"

PL4NC_DEVICE_CONTEXT g_L4ncActiveDevice = NULL;
static PDEVICE_OBJECT   g_ControlDevice = NULL;
static PDRIVER_DISPATCH g_PortClsCreate = NULL;
static PDRIVER_DISPATCH g_PortClsClose = NULL;
static PDRIVER_DISPATCH g_PortClsDeviceControl = NULL;

static NTSTATUS
L4ncDispatchCreateClose(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp
)
{
    if (DeviceObject == g_ControlDevice) {
        Irp->IoStatus.Status = STATUS_SUCCESS;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_SUCCESS;
    }
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    PDRIVER_DISPATCH next = (sp->MajorFunction == IRP_MJ_CREATE) ? g_PortClsCreate : g_PortClsClose;
    if (next != NULL) {
        return next(DeviceObject, Irp);
    }
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

/*
 * Handle our custom \\.\L4NCLdacA2dp control IOCTLs (0x847A),
 * forwarding all other KS / PortCls IOCTLs directly to PortCls.
 */
static NTSTATUS
L4ncDispatchDeviceControl(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp
)
{
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    ULONG code = sp->Parameters.DeviceIoControl.IoControlCode;

    if (DEVICE_TYPE_FROM_CTL_CODE(code) != FILE_DEVICE_L4NC_A2DP) {
        if (g_PortClsDeviceControl != NULL) {
            return g_PortClsDeviceControl(DeviceObject, Irp);
        }
        Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_DEVICE_REQUEST;
    }

    PL4NC_DEVICE_CONTEXT ctx = g_L4ncActiveDevice;
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR bytesReturned = 0;
    PVOID buf = Irp->AssociatedIrp.SystemBuffer;
    ULONG inLen = sp->Parameters.DeviceIoControl.InputBufferLength;
    ULONG outLen = sp->Parameters.DeviceIoControl.OutputBufferLength;

    if (ctx == NULL) {
        status = STATUS_DEVICE_NOT_READY;
    } else {
        switch (code) {
        case IOCTL_L4NC_GET_STATUS:
            if (outLen < sizeof(L4NC_DRIVER_STATUS) || buf == NULL) {
                status = STATUS_BUFFER_TOO_SMALL;
            } else {
                WdfWaitLockAcquire(ctx->StateLock, NULL);
                RtlCopyMemory(buf, &ctx->Status, sizeof(L4NC_DRIVER_STATUS));
                WdfWaitLockRelease(ctx->StateLock);
                bytesReturned = sizeof(L4NC_DRIVER_STATUS);
                status = STATUS_SUCCESS;
            }
            break;

        case IOCTL_L4NC_GET_CAPABILITIES:
            if (outLen < sizeof(L4NC_SINK_CAPABILITIES) || buf == NULL) {
                status = STATUS_BUFFER_TOO_SMALL;
            } else {
                WdfWaitLockAcquire(ctx->StateLock, NULL);
                RtlCopyMemory(buf, &ctx->Avdtp.SinkCaps, sizeof(L4NC_SINK_CAPABILITIES));
                WdfWaitLockRelease(ctx->StateLock);
                bytesReturned = sizeof(L4NC_SINK_CAPABILITIES);
                status = STATUS_SUCCESS;
            }
            break;

        case IOCTL_L4NC_SET_CODEC:
            if (inLen < sizeof(L4NC_SET_CODEC_REQUEST) || buf == NULL) {
                status = STATUS_BUFFER_TOO_SMALL;
            } else {
                WdfWaitLockAcquire(ctx->StateLock, NULL);
                status = L4ncAvdtpSwitchCodec(ctx, (PL4NC_SET_CODEC_REQUEST)buf);
                WdfWaitLockRelease(ctx->StateLock);
            }
            break;

        case IOCTL_L4NC_RECONFIGURE_STREAM: {
            L4NC_SET_CODEC_REQUEST req = { 0 };
            WdfWaitLockAcquire(ctx->StateLock, NULL);
            req.StructVersion = 1;
            req.TargetCodec = ctx->Status.ActiveCodec;
            req.LdacQuality = ctx->Status.LdacQuality;
            req.SampleRateHz = ctx->Status.SampleRateHz;
            req.BitsPerSample = ctx->Status.BitsPerSample;
            req.ChannelMode = ctx->Status.ChannelMode;
            status = L4ncAvdtpSwitchCodec(ctx, &req);
            WdfWaitLockRelease(ctx->StateLock);
            break;
        }

        default:
            status = STATUS_INVALID_DEVICE_REQUEST;
            break;
        }
    }

    Irp->IoStatus.Status = status;
    Irp->IoStatus.Information = bytesReturned;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return status;
}

static NTSTATUS
L4ncStartDevice(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PRESOURCELIST ResourceList
)
{
    UNREFERENCED_PARAMETER(ResourceList);

    PL4NC_DEVICE_CONTEXT ctx = (PL4NC_DEVICE_CONTEXT)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, sizeof(L4NC_DEVICE_CONTEXT), L4NC_POOL_TAG);
    if (ctx == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    ctx->WdmFdo = DeviceObject;
    ctx->WdmPdo = IoGetAttachedDeviceReference(DeviceObject);
    if (ctx->WdmPdo != NULL) {
        ObDereferenceObject(ctx->WdmPdo);
    }
    ctx->MediaOutMtu = 679;
    KeInitializeEvent(&ctx->Avdtp.RxEvent, NotificationEvent, FALSE);
    KeInitializeSpinLock(&ctx->Avdtp.RxLock);

    NTSTATUS status = WdfWaitLockCreate(WDF_NO_OBJECT_ATTRIBUTES, &ctx->StateLock);
    if (!NT_SUCCESS(status)) {
        ExFreePoolWithTag(ctx, L4NC_POOL_TAG);
        return status;
    }

    ctx->Status.StructVersion = 1;
    ctx->Status.StreamState = L4NC_STREAM_IDLE;
    ctx->Status.ActiveCodec = L4NC_CODEC_LDAC;
    ctx->Status.LdacQuality = L4NC_LDAC_HQ;
    ctx->Status.SampleRateHz = 96000;
    ctx->Status.BitsPerSample = 24;
    ctx->Status.BitrateKbps = 990;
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

    /* Create dedicated \\Device\\L4NCLdacA2dp control device for Soundcore Control app */
    if (g_ControlDevice == NULL) {
        UNICODE_STRING devName;
        UNICODE_STRING symLink;
        RtlInitUnicodeString(&devName, L4NC_DEVICE_NAME_W);
        RtlInitUnicodeString(&symLink, L4NC_DOS_DEVICE_NAME_W);
        if (NT_SUCCESS(IoCreateDevice(
            DeviceObject->DriverObject,
            0,
            &devName,
            FILE_DEVICE_L4NC_A2DP,
            FILE_DEVICE_SECURE_OPEN,
            FALSE,
            &g_ControlDevice)))
        {
            g_ControlDevice->Flags |= DO_BUFFERED_IO;
            g_ControlDevice->Flags &= ~DO_DEVICE_INITIALIZING;
            (VOID)IoCreateSymbolicLink(&symLink, &devName);
        }
    }

    g_L4ncActiveDevice = ctx;

    /* Query BTHPORT profile interface & remote headset MAC */
    (VOID)L4ncBthQueryInterfaces(ctx);
    (VOID)L4ncBthQueryRemoteAddress(ctx);

    /* Register WaveRT & Topology audio subdevices with PortCls */
    status = L4ncAudioRegisterSubdevices(DeviceObject, Irp, ctx);
    return status;
}

static NTSTATUS
L4ncAddDevice(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PDEVICE_OBJECT PhysicalDeviceObject
)
{
    return PcAddAdapterDevice(
        DriverObject,
        PhysicalDeviceObject,
        L4ncStartDevice,
        2, /* WaveLdac + TopologyLdac */
        0
    );
}

NTSTATUS
DriverEntry(
    _In_ PDRIVER_OBJECT  DriverObject,
    _In_ PUNICODE_STRING RegistryPath
)
{
    /* Initialize WDF in Miniport Mode so PortCls owns PnP/Power/KS dispatch */
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, WDF_NO_EVENT_CALLBACK);
    config.DriverInitFlags |= WdfDriverInitNoDispatchOverride;

    NTSTATUS status = WdfDriverCreate(
        DriverObject,
        RegistryPath,
        WDF_NO_OBJECT_ATTRIBUTES,
        &config,
        WDF_NO_HANDLE
    );
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = PcInitializeAdapterDriver(DriverObject, RegistryPath, L4ncAddDevice);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    /* Hook Create/Close/DeviceControl to serve \\.\L4NCLdacA2dp alongside PortCls */
    g_PortClsCreate = DriverObject->MajorFunction[IRP_MJ_CREATE];
    g_PortClsClose = DriverObject->MajorFunction[IRP_MJ_CLOSE];
    g_PortClsDeviceControl = DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL];
    DriverObject->MajorFunction[IRP_MJ_CREATE] = L4ncDispatchCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = L4ncDispatchCreateClose;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = L4ncDispatchDeviceControl;

    return STATUS_SUCCESS;
}

#include "driver.h"

/*
 * Windows Bluetooth Profile Driver L2CAP transport over BTHPORT BRBs.
 * Opens AVDTP Signaling and Media L2CAP channels (PSM 0x0019) and receives
 * AVDTP signaling responses via L2CAP indication callback.
 */

static VOID
L4ncL2capIndicationCallback(
    _In_ PVOID Context,
    _In_ INDICATION_CODE Indication,
    _In_ PINDICATION_PARAMETERS Parameters
)
{
    PL4NC_DEVICE_CONTEXT ctx = (PL4NC_DEVICE_CONTEXT)Context;
    if (ctx == NULL) {
        return;
    }

    switch (Indication) {
    case IndicationRecvPacket:
        if (Parameters != NULL && Parameters->Parameters.RecvPacket.PacketLength > 0) {
            KIRQL oldIrql;
            KeAcquireSpinLock(&ctx->Avdtp.RxLock, &oldIrql);
            ctx->Avdtp.RxLen = Parameters->Parameters.RecvPacket.PacketLength;
            KeReleaseSpinLock(&ctx->Avdtp.RxLock, oldIrql);
            KeSetEvent(&ctx->Avdtp.RxEvent, IO_NO_INCREMENT, FALSE);
        }
        break;

    case IndicationRemoteDisconnect:
        ctx->Status.StreamState = L4NC_STREAM_DISCONNECTED;
        break;

    default:
        break;
    }
}

static NTSTATUS
L4ncSendBrbSync(
    _In_ PL4NC_DEVICE_CONTEXT Ctx,
    _In_ PBRB Brb
)
{
    WDF_MEMORY_DESCRIPTOR inDesc;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&inDesc, Brb, Brb->BrbHeader.Length);

    return WdfIoTargetSendInternalIoctlOthersSynchronously(
        Ctx->BthIoTarget,
        NULL,
        IOCTL_INTERNAL_BTH_SUBMIT_BRB,
        &inDesc,
        NULL,
        NULL,
        NULL,
        NULL
    );
}

NTSTATUS
L4ncBthQueryInterfaces(
    _In_ PL4NC_DEVICE_CONTEXT Ctx
)
{
    if (Ctx->Device != NULL) {
        NTSTATUS st = WdfFdoQueryForInterface(
            Ctx->Device,
            &GUID_BTHDDI_PROFILE_DRIVER_INTERFACE,
            (PINTERFACE)&Ctx->ProfileDrvInterface,
            sizeof(Ctx->ProfileDrvInterface),
            BTHDDI_PROFILE_DRIVER_INTERFACE_VERSION_FOR_QI,
            NULL
        );
        if (NT_SUCCESS(st)) {
            return st;
        }
    }

    if (Ctx->WdmPdo == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    KEVENT event;
    IO_STATUS_BLOCK ioStatus = { 0 };
    KeInitializeEvent(&event, NotificationEvent, FALSE);

    PIRP irp = IoBuildSynchronousFsdRequest(
        IRP_MJ_PNP, Ctx->WdmPdo, NULL, 0, NULL, &event, &ioStatus);
    if (irp == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    PIO_STACK_LOCATION sp = IoGetNextIrpStackLocation(irp);
    sp->MinorFunction = IRP_MN_QUERY_INTERFACE;
    sp->Parameters.QueryInterface.InterfaceType = &GUID_BTHDDI_PROFILE_DRIVER_INTERFACE;
    sp->Parameters.QueryInterface.Size = sizeof(Ctx->ProfileDrvInterface);
    sp->Parameters.QueryInterface.Version = BTHDDI_PROFILE_DRIVER_INTERFACE_VERSION_FOR_QI;
    sp->Parameters.QueryInterface.Interface = (PINTERFACE)&Ctx->ProfileDrvInterface;
    sp->Parameters.QueryInterface.InterfaceSpecificData = NULL;
    irp->IoStatus.Status = STATUS_NOT_SUPPORTED;

    NTSTATUS status = IoCallDriver(Ctx->WdmPdo, irp);
    if (status == STATUS_PENDING) {
        KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
        status = ioStatus.Status;
    }
    return status;
}

/*
 * Parse the 12-hex-digit Bluetooth MAC from BTHENUM PDO Device Instance / Address
 * (e.g. "BTHENUM\{0000110B-...}\...&18906783F62A_C00000000")
 */
static BOOLEAN
L4ncParseHex12(_In_reads_(12) const WCHAR* Str, _Out_ PBTH_ADDR OutAddr)
{
    ULONGLONG val = 0;
    for (int i = 0; i < 12; ++i) {
        WCHAR c = Str[i];
        ULONGLONG digit;
        if (c >= L'0' && c <= L'9') digit = (ULONGLONG)(c - L'0');
        else if (c >= L'A' && c <= L'F') digit = (ULONGLONG)(c - L'A' + 10);
        else if (c >= L'a' && c <= L'f') digit = (ULONGLONG)(c - L'a' + 10);
        else return FALSE;
        val = (val << 4) | digit;
    }
    *OutAddr = (BTH_ADDR)val;
    return TRUE;
}

NTSTATUS
L4ncBthQueryRemoteAddress(
    _In_ PL4NC_DEVICE_CONTEXT Ctx
)
{
    if (Ctx->WdmPdo == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    WCHAR idBuf[256] = { 0 };
    ULONG retLen = 0;
    NTSTATUS status = IoGetDeviceProperty(
        Ctx->WdmPdo,
        DevicePropertyPhysicalDeviceObjectName,
        sizeof(idBuf) - sizeof(WCHAR),
        idBuf,
        &retLen
    );

    /* Also try reading Instance ID via IoGetDevicePropertyData if needed */
    if (!NT_SUCCESS(status)) {
        return status;
    }

    ULONG chars = retLen / sizeof(WCHAR);
    for (ULONG i = 0; i + 12 <= chars; ++i) {
        if ((i == 0 || idBuf[i - 1] == L'&' || idBuf[i - 1] == L'_') &&
            L4ncParseHex12(&idBuf[i], &Ctx->RemoteBtAddr))
        {
            Ctx->Status.RemoteBtAddr = Ctx->RemoteBtAddr;
            return STATUS_SUCCESS;
        }
    }

    return STATUS_NOT_FOUND;
}

NTSTATUS
L4ncL2capOpenChannel(
    _In_ PL4NC_DEVICE_CONTEXT Ctx,
    _In_ BOOLEAN IsMedia
)
{
    if (Ctx->ProfileDrvInterface.BthAllocateBrb == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }

    struct _BRB_L2CA_OPEN_CHANNEL* brb =
        (struct _BRB_L2CA_OPEN_CHANNEL*)Ctx->ProfileDrvInterface.BthAllocateBrb(
            BRB_L2CA_OPEN_CHANNEL, L4NC_POOL_TAG);
    if (brb == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    brb->BtAddress = Ctx->RemoteBtAddr;
    brb->Psm = L2CAP_PSM_AVDTP;
    brb->ChannelFlags = CF_ROLE_EITHER;
    brb->ConfigOut.Flags = CFG_MTU;
    brb->ConfigOut.Mtu.Preferred = IsMedia ? 679 : 672;
    brb->ConfigOut.Mtu.Min = 48;
    brb->ConfigOut.Mtu.Max = 1021;
    brb->ConfigIn.Flags = CFG_MTU;
    brb->ConfigIn.Mtu.Preferred = 672;
    brb->ConfigIn.Mtu.Min = 48;
    brb->ConfigIn.Mtu.Max = 1021;

    /* Register indication callback on signaling channel for AVDTP responses */
    if (!IsMedia) {
        brb->CallbackFlags = CALLBACK_DISCONNECT | CALLBACK_RECV_PACKET;
        brb->Callback = L4ncL2capIndicationCallback;
        brb->CallbackContext = Ctx;
        brb->ReferenceObject = Ctx->WdmFdo;
    }

    NTSTATUS status = L4ncSendBrbSync(Ctx, (PBRB)brb);
    if (NT_SUCCESS(status)) {
        if (IsMedia) {
            Ctx->MediaChannel = brb->ChannelHandle;
            Ctx->MediaOutMtu = brb->OutResults.Params.Mtu;
        } else {
            Ctx->SignalingChannel = brb->ChannelHandle;
        }
    }

    Ctx->ProfileDrvInterface.BthFreeBrb((PBRB)brb);
    return status;
}

NTSTATUS
L4ncL2capCloseChannel(
    _In_ PL4NC_DEVICE_CONTEXT Ctx,
    _In_ BOOLEAN IsMedia
)
{
    L2CAP_CHANNEL_HANDLE ch = IsMedia ? Ctx->MediaChannel : Ctx->SignalingChannel;
    if (ch == NULL || Ctx->ProfileDrvInterface.BthAllocateBrb == NULL) {
        return STATUS_SUCCESS;
    }

    struct _BRB_L2CA_CLOSE_CHANNEL* brb =
        (struct _BRB_L2CA_CLOSE_CHANNEL*)Ctx->ProfileDrvInterface.BthAllocateBrb(
            BRB_L2CA_CLOSE_CHANNEL, L4NC_POOL_TAG);
    if (brb == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    brb->BtAddress = Ctx->RemoteBtAddr;
    brb->ChannelHandle = ch;

    NTSTATUS status = L4ncSendBrbSync(Ctx, (PBRB)brb);
    Ctx->ProfileDrvInterface.BthFreeBrb((PBRB)brb);

    if (IsMedia) {
        Ctx->MediaChannel = NULL;
    } else {
        Ctx->SignalingChannel = NULL;
    }
    return status;
}

NTSTATUS
L4ncL2capSendBuffer(
    _In_ PL4NC_DEVICE_CONTEXT Ctx,
    _In_ L2CAP_CHANNEL_HANDLE Channel,
    _In_reads_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length
)
{
    if (Channel == NULL || Ctx->ProfileDrvInterface.BthAllocateBrb == NULL) {
        return STATUS_DEVICE_NOT_CONNECTED;
    }

    struct _BRB_L2CA_ACL_TRANSFER* brb =
        (struct _BRB_L2CA_ACL_TRANSFER*)Ctx->ProfileDrvInterface.BthAllocateBrb(
            BRB_L2CA_ACL_TRANSFER, L4NC_POOL_TAG);
    if (brb == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    brb->BtAddress = Ctx->RemoteBtAddr;
    brb->ChannelHandle = Channel;
    brb->TransferFlags = ACL_TRANSFER_DIRECTION_OUT;
    brb->Buffer = Buffer;
    brb->BufferSize = Length;

    NTSTATUS status = L4ncSendBrbSync(Ctx, (PBRB)brb);
    Ctx->ProfileDrvInterface.BthFreeBrb((PBRB)brb);

    if (NT_SUCCESS(status)) {
        Ctx->Status.PacketsSent++;
    } else {
        Ctx->Status.PacketsDropped++;
    }
    return status;
}

NTSTATUS
L4ncAvdtpTransact(
    _In_ PL4NC_DEVICE_CONTEXT Ctx,
    _In_reads_bytes_(TxLen) PVOID TxBuf,
    _In_ ULONG TxLen,
    _Out_writes_bytes_(MaxRxLen) PUCHAR RxBuf,
    _In_ ULONG MaxRxLen,
    _Out_ PULONG OutRxLen
)
{
    *OutRxLen = 0;
    if (Ctx->SignalingChannel == NULL) {
        return STATUS_DEVICE_NOT_CONNECTED;
    }

    KeClearEvent(&Ctx->Avdtp.RxEvent);

    NTSTATUS status = L4ncL2capSendBuffer(Ctx, Ctx->SignalingChannel, TxBuf, TxLen);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    LARGE_INTEGER timeout;
    timeout.QuadPart = -20000000LL; /* 2 seconds relative */
    status = KeWaitForSingleObject(&Ctx->Avdtp.RxEvent, Executive, KernelMode, FALSE, &timeout);
    if (status != STATUS_SUCCESS) {
        return STATUS_IO_TIMEOUT;
    }

    KIRQL oldIrql;
    KeAcquireSpinLock(&Ctx->Avdtp.RxLock, &oldIrql);
    ULONG readLen = Ctx->Avdtp.RxLen;
    KeReleaseSpinLock(&Ctx->Avdtp.RxLock, oldIrql);

    if (readLen == 0) {
        return STATUS_NO_DATA_DETECTED;
    }
    if (readLen > MaxRxLen) {
        readLen = MaxRxLen;
    }

    struct _BRB_L2CA_ACL_TRANSFER* rxBrb =
        (struct _BRB_L2CA_ACL_TRANSFER*)Ctx->ProfileDrvInterface.BthAllocateBrb(
            BRB_L2CA_ACL_TRANSFER, L4NC_POOL_TAG);
    if (rxBrb == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    rxBrb->BtAddress = Ctx->RemoteBtAddr;
    rxBrb->ChannelHandle = Ctx->SignalingChannel;
    rxBrb->TransferFlags = ACL_TRANSFER_DIRECTION_IN | ACL_SHORT_TRANSFER_OK;
    rxBrb->Buffer = RxBuf;
    rxBrb->BufferSize = readLen;

    status = L4ncSendBrbSync(Ctx, (PBRB)rxBrb);
    if (NT_SUCCESS(status)) {
        *OutRxLen = rxBrb->BufferSize;
    }
    Ctx->ProfileDrvInterface.BthFreeBrb((PBRB)rxBrb);
    return status;
}

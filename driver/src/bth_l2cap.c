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
    return WdfFdoQueryForInterface(
        Ctx->Device,
        &GUID_BTHDDI_PROFILE_DRIVER_INTERFACE,
        (PINTERFACE)&Ctx->ProfileDrvInterface,
        sizeof(Ctx->ProfileDrvInterface),
        BTHDDI_PROFILE_DRIVER_INTERFACE_VERSION_FOR_QI,
        NULL
    );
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

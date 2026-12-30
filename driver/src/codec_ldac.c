#include "driver.h"

/*
 * Kernel-mode Sony LDAC Encoder & RTP/AVDTP Media Packetizer.
 *
 * When AOSP `libldac` sources are placed in `driver/third_party/libldac/`
 * and `L4NC_WITH_LIBLDAC` is defined in the WDK project, this module invokes
 * `ldacBT_get_handle`, `ldacBT_init_handle_encode`, and `ldacBT_encode`
 * safely inside `KeSaveExtendedProcessorState` / `KeRestoreExtendedProcessorState`.
 */

#ifdef L4NC_WITH_LIBLDAC
#include "../third_party/libldac/inc/ldacBT.h"
#endif

#define RTP_HEADER_SIZE          12
#define LDAC_MEDIA_HEADER_SIZE   1

NTSTATUS
L4ncLdacInit(
    _In_ PL4NC_DEVICE_CONTEXT Ctx,
    _In_ PL4NC_SET_CODEC_REQUEST Req
)
{
    L4ncLdacCleanup(Ctx);

    Ctx->LdacEnc.SampleRateHz = Req->SampleRateHz ? Req->SampleRateHz : 96000;
    Ctx->LdacEnc.BitsPerSample = (Req->BitsPerSample == 16) ? 16 : 24;
    Ctx->LdacEnc.Eqmid = Req->LdacQuality;
    Ctx->LdacEnc.ChannelMode = Req->ChannelMode ? Req->ChannelMode : L4NC_LDAC_CH_STEREO;
    Ctx->LdacEnc.RtpSeqNum = 0;
    Ctx->LdacEnc.RtpTimestamp = 0;

#ifdef L4NC_WITH_LIBLDAC
    XSTATE_SAVE saveState;
    NTSTATUS fpStatus = KeSaveExtendedProcessorState(XSTATE_MASK_LEGACY, &saveState);
    if (!NT_SUCCESS(fpStatus)) {
        return fpStatus;
    }

    HANDLE_LDAC_BT hLdac = ldacBT_get_handle();
    if (hLdac == NULL) {
        KeRestoreExtendedProcessorState(&saveState);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    int fmt = (Ctx->LdacEnc.BitsPerSample == 24)
        ? LDACBT_SMPL_FMT_S24
        : LDACBT_SMPL_FMT_S16;

    int res = ldacBT_init_handle_encode(
        hLdac,
        (int)Ctx->MediaOutMtu,
        (int)Ctx->LdacEnc.Eqmid,
        (int)Ctx->LdacEnc.ChannelMode,
        fmt,
        (int)Ctx->LdacEnc.SampleRateHz
    );

    KeRestoreExtendedProcessorState(&saveState);

    if (res != 0) {
        ldacBT_free_handle(hLdac);
        return STATUS_UNSUCCESSFUL;
    }

    Ctx->LdacEnc.LibLdacHandle = hLdac;
#endif

    Ctx->LdacEnc.Initialized = TRUE;
    return STATUS_SUCCESS;
}

VOID
L4ncLdacCleanup(
    _In_ PL4NC_DEVICE_CONTEXT Ctx
)
{
#ifdef L4NC_WITH_LIBLDAC
    if (Ctx->LdacEnc.LibLdacHandle != NULL) {
        ldacBT_free_handle((HANDLE_LDAC_BT)Ctx->LdacEnc.LibLdacHandle);
        Ctx->LdacEnc.LibLdacHandle = NULL;
    }
#endif
    Ctx->LdacEnc.Initialized = FALSE;
}

NTSTATUS
L4ncLdacEncodeAndPacketize(
    _In_ PL4NC_DEVICE_CONTEXT Ctx,
    _In_reads_bytes_(PcmLen) const UCHAR* PcmIn,
    _In_ ULONG PcmLen,
    _Out_writes_bytes_(MaxOutLen) PUCHAR RtpOut,
    _In_ ULONG MaxOutLen,
    _Out_ PULONG OutLen
)
{
    if (!Ctx->LdacEnc.Initialized) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (MaxOutLen < (RTP_HEADER_SIZE + LDAC_MEDIA_HEADER_SIZE + 64)) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    /* 1. Build 12-byte RTP Header (V=2, PT=96 Dynamic A2DP) */
    USHORT seq = Ctx->LdacEnc.RtpSeqNum++;
    ULONG ts = Ctx->LdacEnc.RtpTimestamp;
    Ctx->LdacEnc.RtpTimestamp += 128;

    RtpOut[0] = 0x80; /* V=2, P=0, X=0, CC=0 */
    RtpOut[1] = 0x60; /* M=0, PT=96 */
    RtpOut[2] = (UCHAR)((seq >> 8) & 0xFF);
    RtpOut[3] = (UCHAR)(seq & 0xFF);
    RtpOut[4] = (UCHAR)((ts >> 24) & 0xFF);
    RtpOut[5] = (UCHAR)((ts >> 16) & 0xFF);
    RtpOut[6] = (UCHAR)((ts >> 8) & 0xFF);
    RtpOut[7] = (UCHAR)(ts & 0xFF);
    RtpOut[8] = 0x00; /* SSRC */
    RtpOut[9] = 0x00;
    RtpOut[10] = 0x01;
    RtpOut[11] = 0x2D;

    PUCHAR payload = RtpOut + RTP_HEADER_SIZE + LDAC_MEDIA_HEADER_SIZE;
    int encodedBytes = 0;
    int frameCount = 0;

#ifdef L4NC_WITH_LIBLDAC
    XSTATE_SAVE saveState;
    NTSTATUS fpStatus = KeSaveExtendedProcessorState(XSTATE_MASK_LEGACY, &saveState);
    if (!NT_SUCCESS(fpStatus)) {
        return fpStatus;
    }

    int pcmUsed = 0;
    int res = ldacBT_encode(
        (HANDLE_LDAC_BT)Ctx->LdacEnc.LibLdacHandle,
        (void*)PcmIn,
        &pcmUsed,
        payload,
        &encodedBytes,
        &frameCount
    );

    KeRestoreExtendedProcessorState(&saveState);
    if (res != 0) {
        return STATUS_UNSUCCESSFUL;
    }
#else
    UNREFERENCED_PARAMETER(PcmIn);
    UNREFERENCED_PARAMETER(PcmLen);
    UNREFERENCED_PARAMETER(payload);
    frameCount = 1;
    encodedBytes = 0;
#endif

    /* 2. LDAC 1-byte media payload header: low 4 bits = number of LDAC frames */
    RtpOut[RTP_HEADER_SIZE] = (UCHAR)(frameCount & 0x0F);

    *OutLen = RTP_HEADER_SIZE + LDAC_MEDIA_HEADER_SIZE + (ULONG)encodedBytes;
    return STATUS_SUCCESS;
}

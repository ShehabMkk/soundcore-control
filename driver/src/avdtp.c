#include "driver.h"

/*
 * AVDTP 1.3 Signaling & Codec Negotiation Engine
 * - Discovers remote Audio Sink SEIDs (LDAC 0x0000012D/0x00AA, AAC 0x02, SBC 0x00)
 * - Configures, Opens, Starts, and Suspends the A2DP stream
 */

static UCHAR
L4ncNextTxLabel(_In_ PL4NC_DEVICE_CONTEXT Ctx)
{
    Ctx->Avdtp.TxLabel = (Ctx->Avdtp.TxLabel + 1) & 0x0F;
    return Ctx->Avdtp.TxLabel;
}

static UCHAR
L4ncSampleRateToLdacMask(_In_ ULONG SampleRateHz)
{
    switch (SampleRateHz) {
    case 44100: return L4NC_LDAC_FREQ_44100;
    case 48000: return L4NC_LDAC_FREQ_48000;
    case 88200: return L4NC_LDAC_FREQ_88200;
    case 96000: return L4NC_LDAC_FREQ_96000;
    default:    return L4NC_LDAC_FREQ_96000;
    }
}

static ULONG
L4ncLdacBitrateForMode(_In_ ULONG Quality, _In_ ULONG SampleRateHz)
{
    BOOLEAN base48 = (SampleRateHz == 48000 || SampleRateHz == 96000);
    switch (Quality) {
    case L4NC_LDAC_HQ:  return base48 ? 990 : 909;
    case L4NC_LDAC_SQ:  return base48 ? 660 : 606;
    case L4NC_LDAC_MQ:  return base48 ? 330 : 303;
    case L4NC_LDAC_ABR: return base48 ? 660 : 606;
    default:            return 990;
    }
}

/* Parse AVDTP GET_ALL_CAPABILITIES / GET_CAPABILITIES response for a remote SEID */
static VOID
L4ncParseSeidCapabilities(
    _In_ PL4NC_DEVICE_CONTEXT Ctx,
    _In_ UCHAR Seid,
    _In_reads_bytes_(Len) const UCHAR* Buf,
    _In_ ULONG Len
)
{
    /* Skip 2-byte AVDTP signaling header */
    ULONG pos = 2;
    while (pos + 2 <= Len) {
        UCHAR sc = Buf[pos++];
        UCHAR losc = Buf[pos++];
        if (pos + losc > Len) {
            break;
        }
        if (sc == AVDTP_SC_MEDIA_CODEC && losc >= 2) {
            UCHAR mediaType = (Buf[pos] >> 4) & 0x0F;
            UCHAR codecType = Buf[pos + 1];
            if (mediaType == 0x00) { /* Audio */
                if (codecType == L4NC_A2DP_CODEC_SBC) {
                    Ctx->Avdtp.RemoteSbcSeid = Seid;
                    Ctx->Avdtp.SinkCaps.SupportsSbc = 1;
                } else if (codecType == L4NC_A2DP_CODEC_MPEG24_AAC) {
                    Ctx->Avdtp.RemoteAacSeid = Seid;
                    Ctx->Avdtp.SinkCaps.SupportsAac = 1;
                } else if (codecType == L4NC_A2DP_CODEC_NON_A2DP && losc >= 10) {
                    ULONG vendorId =
                        (ULONG)Buf[pos + 2] |
                        ((ULONG)Buf[pos + 3] << 8) |
                        ((ULONG)Buf[pos + 4] << 16) |
                        ((ULONG)Buf[pos + 5] << 24);
                    USHORT codecId =
                        (USHORT)Buf[pos + 6] | ((USHORT)Buf[pos + 7] << 8);
                    if (vendorId == L4NC_LDAC_VENDOR_ID && codecId == L4NC_LDAC_CODEC_ID) {
                        Ctx->Avdtp.RemoteLdacSeid = Seid;
                        Ctx->Avdtp.SinkCaps.SupportsLdac = 1;
                        Ctx->Avdtp.SinkCaps.LdacSampleFreqMask = Buf[pos + 8];
                        Ctx->Avdtp.SinkCaps.LdacChannelModeMask = Buf[pos + 9];
                    }
                }
            }
        }
        pos += losc;
    }
}

NTSTATUS
L4ncAvdtpDiscoverEndpoints(
    _In_ PL4NC_DEVICE_CONTEXT Ctx
)
{
    if (Ctx->SignalingChannel == NULL) {
        NTSTATUS st = L4ncL2capOpenChannel(Ctx, FALSE);
        if (!NT_SUCCESS(st)) {
            return st;
        }
    }

    UCHAR tx[4] = { 0 };
    UCHAR rx[256] = { 0 };
    ULONG rxLen = 0;

    /* 1. AVDTP DISCOVER */
    tx[0] = (UCHAR)((L4ncNextTxLabel(Ctx) << 4) | AVDTP_MSG_TYPE_COMMAND);
    tx[1] = AVDTP_SIG_DISCOVER;
    NTSTATUS status = L4ncAvdtpTransact(Ctx, tx, 2, rx, sizeof(rx), &rxLen);
    if (!NT_SUCCESS(status) || rxLen < 4 || (rx[0] & 0x03) != AVDTP_MSG_TYPE_ACCEPT) {
        return STATUS_UNSUCCESSFUL;
    }

    /* 2. Inspect every discovered Audio Sink SEID */
    for (ULONG i = 2; i + 2 <= rxLen; i += 2) {
        UCHAR seid = (rx[i] >> 2) & 0x3F;
        UCHAR mediaType = (rx[i + 1] >> 4) & 0x0F;
        UCHAR isSink = (rx[i + 1] >> 3) & 0x01;
        if (mediaType != 0 || !isSink || seid == 0) {
            continue;
        }

        UCHAR capTx[3];
        UCHAR capRx[256] = { 0 };
        ULONG capRxLen = 0;
        capTx[0] = (UCHAR)((L4ncNextTxLabel(Ctx) << 4) | AVDTP_MSG_TYPE_COMMAND);
        capTx[1] = AVDTP_SIG_GET_ALL_CAPABILITIES;
        capTx[2] = (UCHAR)(seid << 2);

        if (NT_SUCCESS(L4ncAvdtpTransact(Ctx, capTx, 3, capRx, sizeof(capRx), &capRxLen)) &&
            capRxLen >= 4 && (capRx[0] & 0x03) == AVDTP_MSG_TYPE_ACCEPT)
        {
            L4ncParseSeidCapabilities(Ctx, seid, capRx, capRxLen);
        }
    }

    return STATUS_SUCCESS;
}

NTSTATUS
L4ncAvdtpBuildSetConfigLdac(
    _In_ PL4NC_DEVICE_CONTEXT Ctx,
    _In_ PL4NC_SET_CODEC_REQUEST Req,
    _Out_writes_bytes_(MaxLen) PUCHAR OutBuf,
    _In_ ULONG MaxLen,
    _Out_ PULONG OutLen
)
{
    if (MaxLen < 18) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    UCHAR tx = L4ncNextTxLabel(Ctx);
    UCHAR remoteSeid = Ctx->Avdtp.RemoteLdacSeid ? Ctx->Avdtp.RemoteLdacSeid : 1;
    Ctx->Avdtp.ActiveRemoteSeid = remoteSeid;

    ULONG i = 0;
    OutBuf[i++] = (UCHAR)((tx << 4) | AVDTP_MSG_TYPE_COMMAND);
    OutBuf[i++] = AVDTP_SIG_SET_CONFIGURATION;
    OutBuf[i++] = (UCHAR)(remoteSeid << 2);
    OutBuf[i++] = (UCHAR)(Ctx->Avdtp.LocalSeid << 2);

    /* Media Transport capability */
    OutBuf[i++] = AVDTP_SC_MEDIA_TRANSPORT;
    OutBuf[i++] = 0x00;

    /* Media Codec capability: Non-A2DP Sony LDAC */
    OutBuf[i++] = AVDTP_SC_MEDIA_CODEC;
    OutBuf[i++] = 0x0A; /* LOSC = 10 bytes */
    OutBuf[i++] = 0x00; /* Media Type = Audio */
    OutBuf[i++] = L4NC_A2DP_CODEC_NON_A2DP;

    /* Sony Vendor ID = 0x0000012D (Little Endian) */
    OutBuf[i++] = (UCHAR)(L4NC_LDAC_VENDOR_ID & 0xFF);
    OutBuf[i++] = (UCHAR)((L4NC_LDAC_VENDOR_ID >> 8) & 0xFF);
    OutBuf[i++] = (UCHAR)((L4NC_LDAC_VENDOR_ID >> 16) & 0xFF);
    OutBuf[i++] = (UCHAR)((L4NC_LDAC_VENDOR_ID >> 24) & 0xFF);

    /* LDAC Codec ID = 0x00AA (Little Endian) */
    OutBuf[i++] = (UCHAR)(L4NC_LDAC_CODEC_ID & 0xFF);
    OutBuf[i++] = (UCHAR)((L4NC_LDAC_CODEC_ID >> 8) & 0xFF);

    /* Sampling Frequency & Channel Mode */
    OutBuf[i++] = L4ncSampleRateToLdacMask(Req->SampleRateHz);
    OutBuf[i++] = (UCHAR)(Req->ChannelMode ? Req->ChannelMode : L4NC_LDAC_CH_STEREO);

    *OutLen = i;
    return STATUS_SUCCESS;
}

NTSTATUS
L4ncAvdtpBuildSetConfigAac(
    _In_ PL4NC_DEVICE_CONTEXT Ctx,
    _In_ PL4NC_SET_CODEC_REQUEST Req,
    _Out_writes_bytes_(MaxLen) PUCHAR OutBuf,
    _In_ ULONG MaxLen,
    _Out_ PULONG OutLen
)
{
    if (MaxLen < 16) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    UCHAR tx = L4ncNextTxLabel(Ctx);
    UCHAR remoteSeid = Ctx->Avdtp.RemoteAacSeid ? Ctx->Avdtp.RemoteAacSeid : 2;
    Ctx->Avdtp.ActiveRemoteSeid = remoteSeid;
    BOOLEAN is48k = (Req->SampleRateHz == 48000);

    ULONG i = 0;
    OutBuf[i++] = (UCHAR)((tx << 4) | AVDTP_MSG_TYPE_COMMAND);
    OutBuf[i++] = AVDTP_SIG_SET_CONFIGURATION;
    OutBuf[i++] = (UCHAR)(remoteSeid << 2);
    OutBuf[i++] = (UCHAR)(Ctx->Avdtp.LocalSeid << 2);

    OutBuf[i++] = AVDTP_SC_MEDIA_TRANSPORT;
    OutBuf[i++] = 0x00;

    OutBuf[i++] = AVDTP_SC_MEDIA_CODEC;
    OutBuf[i++] = 0x08;
    OutBuf[i++] = 0x00; /* Audio */
    OutBuf[i++] = L4NC_A2DP_CODEC_MPEG24_AAC;
    OutBuf[i++] = 0x80; /* MPEG-2 AAC LC */
    OutBuf[i++] = is48k ? 0x00 : 0x01;
    OutBuf[i++] = (UCHAR)((is48k ? 0x80 : 0x00) | 0x04);
    OutBuf[i++] = 0x83;
    OutBuf[i++] = 0xE8;
    OutBuf[i++] = 0x00;

    *OutLen = i;
    return STATUS_SUCCESS;
}

NTSTATUS
L4ncAvdtpStartStream(
    _In_ PL4NC_DEVICE_CONTEXT Ctx
)
{
    if (Ctx->SignalingChannel == NULL) {
        return STATUS_DEVICE_NOT_CONNECTED;
    }
    if (Ctx->MediaChannel == NULL) {
        /* Open AVDTP stream & L2CAP media channel first */
        UCHAR openTx[3] = {
            (UCHAR)((L4ncNextTxLabel(Ctx) << 4) | AVDTP_MSG_TYPE_COMMAND),
            AVDTP_SIG_OPEN,
            (UCHAR)((Ctx->Avdtp.ActiveRemoteSeid ? Ctx->Avdtp.ActiveRemoteSeid : 1) << 2)
        };
        UCHAR rx[16] = { 0 };
        ULONG rxLen = 0;
        NTSTATUS st = L4ncAvdtpTransact(Ctx, openTx, sizeof(openTx), rx, sizeof(rx), &rxLen);
        if (!NT_SUCCESS(st)) {
            return st;
        }
        st = L4ncL2capOpenChannel(Ctx, TRUE);
        if (!NT_SUCCESS(st)) {
            return st;
        }
        Ctx->Status.StreamState = L4NC_STREAM_OPEN;
    }

    UCHAR startTx[3] = {
        (UCHAR)((L4ncNextTxLabel(Ctx) << 4) | AVDTP_MSG_TYPE_COMMAND),
        AVDTP_SIG_START,
        (UCHAR)((Ctx->Avdtp.ActiveRemoteSeid ? Ctx->Avdtp.ActiveRemoteSeid : 1) << 2)
    };
    UCHAR rx[16] = { 0 };
    ULONG rxLen = 0;
    NTSTATUS status = L4ncAvdtpTransact(Ctx, startTx, sizeof(startTx), rx, sizeof(rx), &rxLen);
    if (NT_SUCCESS(status)) {
        Ctx->Status.StreamState = L4NC_STREAM_STREAMING;
    }
    return status;
}

NTSTATUS
L4ncAvdtpSuspendStream(
    _In_ PL4NC_DEVICE_CONTEXT Ctx
)
{
    if (Ctx->SignalingChannel == NULL || Ctx->Status.StreamState != L4NC_STREAM_STREAMING) {
        return STATUS_SUCCESS;
    }
    UCHAR suspTx[3] = {
        (UCHAR)((L4ncNextTxLabel(Ctx) << 4) | AVDTP_MSG_TYPE_COMMAND),
        AVDTP_SIG_SUSPEND,
        (UCHAR)((Ctx->Avdtp.ActiveRemoteSeid ? Ctx->Avdtp.ActiveRemoteSeid : 1) << 2)
    };
    UCHAR rx[16] = { 0 };
    ULONG rxLen = 0;
    NTSTATUS status = L4ncAvdtpTransact(Ctx, suspTx, sizeof(suspTx), rx, sizeof(rx), &rxLen);
    if (NT_SUCCESS(status)) {
        Ctx->Status.StreamState = L4NC_STREAM_SUSPENDED;
    }
    return status;
}

NTSTATUS
L4ncAvdtpSwitchCodec(
    _In_ PL4NC_DEVICE_CONTEXT Ctx,
    _In_ PL4NC_SET_CODEC_REQUEST Req
)
{
    NTSTATUS status = STATUS_SUCCESS;
    UCHAR sigBuf[32] = { 0 };
    ULONG sigLen = 0;

    if (Ctx->Status.StreamState == L4NC_STREAM_STREAMING) {
        (VOID)L4ncAvdtpSuspendStream(Ctx);
    }

    if (Req->TargetCodec == L4NC_CODEC_LDAC) {
        status = L4ncAvdtpBuildSetConfigLdac(Ctx, Req, sigBuf, sizeof(sigBuf), &sigLen);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        status = L4ncLdacInit(Ctx, Req);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        Ctx->Status.ActiveCodec = L4NC_CODEC_LDAC;
        Ctx->Status.LdacQuality = Req->LdacQuality;
        Ctx->Status.SampleRateHz = Req->SampleRateHz ? Req->SampleRateHz : 96000;
        Ctx->Status.BitsPerSample = (Req->BitsPerSample == 16) ? 16 : 24;
        Ctx->Status.BitrateKbps = L4ncLdacBitrateForMode(Req->LdacQuality, Ctx->Status.SampleRateHz);
    } else if (Req->TargetCodec == L4NC_CODEC_AAC) {
        L4ncLdacCleanup(Ctx);
        status = L4ncAvdtpBuildSetConfigAac(Ctx, Req, sigBuf, sizeof(sigBuf), &sigLen);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        Ctx->Status.ActiveCodec = L4NC_CODEC_AAC;
        Ctx->Status.SampleRateHz = (Req->SampleRateHz == 44100) ? 44100 : 48000;
        Ctx->Status.BitsPerSample = 16;
        Ctx->Status.BitrateKbps = 256;
    } else {
        L4ncLdacCleanup(Ctx);
        Ctx->Status.ActiveCodec = L4NC_CODEC_SBC;
        Ctx->Status.SampleRateHz = 44100;
        Ctx->Status.BitsPerSample = 16;
        Ctx->Status.BitrateKbps = 328;
    }

    Ctx->Status.ChannelMode = Req->ChannelMode ? Req->ChannelMode : L4NC_LDAC_CH_STEREO;

    if (Ctx->SignalingChannel != NULL && sigLen > 0) {
        UCHAR rx[16] = { 0 };
        ULONG rxLen = 0;
        status = L4ncAvdtpTransact(Ctx, sigBuf, sigLen, rx, sizeof(rx), &rxLen);
        if (NT_SUCCESS(status)) {
            Ctx->Status.StreamState = L4NC_STREAM_CONFIGURED;
            Ctx->Status.LastAvdtpError = 0;
        } else {
            Ctx->Status.LastAvdtpError = (ULONG)status;
        }
    } else {
        Ctx->Status.StreamState = L4NC_STREAM_CONFIGURED;
    }

    return STATUS_SUCCESS;
}

#include "driver.h"

/*
 * AVDTP 1.3 Signaling & Codec Configuration Builder
 * Supports Sony LDAC (Vendor 0x0000012D / Codec 0x00AA) + AAC (0x02) + SBC (0x00).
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

/*
 * Build AVDTP SET_CONFIGURATION packet for Sony LDAC:
 *   Header:  [TxLabel<<4 | Single | Command] [0x03 SET_CONFIGURATION]
 *   SEIDs:   [RemoteSeid<<2] [LocalSeid<<2]
 *   Media Transport: [0x01] [0x00]
 *   Media Codec:     [0x07] [0x0A]
 *                    [0x00 Audio] [0xFF Non-A2DP Vendor]
 *                    [0x2D 0x01 0x00 0x00]  (Sony Vendor ID 0x0000012D LE)
 *                    [0xAA 0x00]            (LDAC Codec ID 0x00AA LE)
 *                    [FreqMask]             (0x04=96k, 0x08=88.2k, 0x10=48k, 0x20=44.1k)
 *                    [ChannelModeMask]      (0x01=Stereo, 0x02=Dual, 0x04=Mono)
 */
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

/*
 * Build AVDTP SET_CONFIGURATION packet for MPEG-2/4 AAC (0x02) fallback
 */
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
    OutBuf[i++] = is48k ? 0x00 : 0x01; /* 44.1 kHz bit */
    OutBuf[i++] = (UCHAR)((is48k ? 0x80 : 0x00) | 0x04); /* 48 kHz + 2 Channels */
    /* VBR enabled + max bitrate 256000 bps (0x03E800) */
    OutBuf[i++] = 0x83;
    OutBuf[i++] = 0xE8;
    OutBuf[i++] = 0x00;

    *OutLen = i;
    return STATUS_SUCCESS;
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

    /* If signaling L2CAP channel is live, transmit AVDTP SET_CONFIGURATION */
    if (Ctx->SignalingChannel != NULL && sigLen > 0) {
        status = L4ncL2capSendBuffer(Ctx, Ctx->SignalingChannel, sigBuf, sigLen);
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

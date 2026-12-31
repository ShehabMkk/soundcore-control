#include "bridge.h"
#include <string.h>

#define L2CAP_CID_SIGNALING 0x0001
#define L2CAP_PSM_AVDTP     0x0019

static uint8_t g_l2capId = 1;

bool L2capOpenChannelPsm(USB_HCI_CTX* ctx, uint16_t psm, uint16_t localCid, uint16_t* outRemoteCid)
{
    uint8_t req[8];
    uint8_t id = g_l2capId++;
    /* L2CAP Connection Request (0x02): PSM (2B) + SCID (2B) */
    req[0] = 0x02;
    req[1] = id;
    req[2] = 0x04; req[3] = 0x00;
    req[4] = (uint8_t)(psm & 0xFF);
    req[5] = (uint8_t)((psm >> 8) & 0xFF);
    req[6] = (uint8_t)(localCid & 0xFF);
    req[7] = (uint8_t)((localCid >> 8) & 0xFF);

    if (!UsbHciSendAcl(ctx, ctx->AclHandle, L2CAP_CID_SIGNALING, req, sizeof(req))) {
        return false;
    }

    uint16_t cid = 0, len = 0;
    uint8_t rx[256];
    uint16_t remoteCid = 0;
    for (int i = 0; i < 12; ++i) {
        if (!UsbHciReadAcl(ctx, &cid, rx, sizeof(rx), &len, 500)) continue;
        if (cid == L2CAP_CID_SIGNALING && len >= 12 && rx[0] == 0x03) {
            remoteCid = (uint16_t)rx[4] | ((uint16_t)rx[5] << 8);
            uint16_t result = (uint16_t)rx[8] | ((uint16_t)rx[9] << 8);
            if (result == 0x0000) break; /* Connected */
            if (result != 0x0001) return false; /* Error (not Pending) */
        }
    }
    if (remoteCid == 0) return false;

    /* Send L2CAP Configuration Request (0x04) with MTU=679 */
    uint8_t cfg[12];
    cfg[0] = 0x04;
    cfg[1] = g_l2capId++;
    cfg[2] = 0x08; cfg[3] = 0x00;
    cfg[4] = (uint8_t)(remoteCid & 0xFF);
    cfg[5] = (uint8_t)((remoteCid >> 8) & 0xFF);
    cfg[6] = 0x00; cfg[7] = 0x00;
    cfg[8] = 0x01; cfg[9] = 0x02; /* Option MTU (len 2) */
    cfg[10] = (uint8_t)(ctx->MediaMtu & 0xFF);
    cfg[11] = (uint8_t)((ctx->MediaMtu >> 8) & 0xFF);
    UsbHciSendAcl(ctx, ctx->AclHandle, L2CAP_CID_SIGNALING, cfg, sizeof(cfg));

    /* Acknowledge peer's Configure Request if it arrives */
    for (int i = 0; i < 6; ++i) {
        if (!UsbHciReadAcl(ctx, &cid, rx, sizeof(rx), &len, 300)) break;
        if (cid == L2CAP_CID_SIGNALING && len >= 8 && rx[0] == 0x04) {
            uint8_t rsp[10];
            rsp[0] = 0x05;
            rsp[1] = rx[1];
            rsp[2] = 0x06; rsp[3] = 0x00;
            rsp[4] = (uint8_t)(remoteCid & 0xFF);
            rsp[5] = (uint8_t)((remoteCid >> 8) & 0xFF);
            rsp[6] = 0x00; rsp[7] = 0x00;
            rsp[8] = 0x00; rsp[9] = 0x00;
            UsbHciSendAcl(ctx, ctx->AclHandle, L2CAP_CID_SIGNALING, rsp, sizeof(rsp));
        }
    }

    *outRemoteCid = remoteCid;
    return true;
}

void L2capCloseChannel(USB_HCI_CTX* ctx, uint16_t localCid, uint16_t remoteCid)
{
    uint8_t disc[8];
    disc[0] = 0x06; /* Disconnection Request */
    disc[1] = g_l2capId++;
    disc[2] = 0x04; disc[3] = 0x00;
    disc[4] = (uint8_t)(remoteCid & 0xFF);
    disc[5] = (uint8_t)((remoteCid >> 8) & 0xFF);
    disc[6] = (uint8_t)(localCid & 0xFF);
    disc[7] = (uint8_t)((localCid >> 8) & 0xFF);
    UsbHciSendAcl(ctx, ctx->AclHandle, L2CAP_CID_SIGNALING, disc, sizeof(disc));
}

static bool L2capOpenChannel(USB_HCI_CTX* ctx, uint16_t localCid, uint16_t* outRemoteCid)
{
    return L2capOpenChannelPsm(ctx, L2CAP_PSM_AVDTP, localCid, outRemoteCid);
}

static bool AvdtpCmd(USB_HCI_CTX* ctx, const uint8_t* tx, uint16_t txLen, uint8_t* rx, uint16_t maxRx, uint16_t* outLen)
{
    if (!UsbHciSendAcl(ctx, ctx->AclHandle, ctx->SigRemoteCid, tx, txLen)) {
        return false;
    }
    uint16_t cid = 0;
    for (int i = 0; i < 8; ++i) {
        if (!UsbHciReadAcl(ctx, &cid, rx, maxRx, outLen, 400)) continue;
        if (cid == ctx->SigLocalCid && *outLen >= 2 && (rx[0] & 0x03) == 0x02) {
            return true;
        }
    }
    return false;
}

bool AvdtpConnectAndStartLdac(USB_HCI_CTX* ctx, const BRIDGE_CONFIG* cfg)
{
    ctx->SigLocalCid = 0x0040;
    if (!L2capOpenChannel(ctx, ctx->SigLocalCid, &ctx->SigRemoteCid)) {
        fprintf(stderr, "[AVDTP] Failed to open L2CAP signaling channel\n");
        return false;
    }

    /* 1. AVDTP DISCOVER (0x01) */
    uint8_t rx[256];
    uint16_t rxLen = 0;
    uint8_t disc[2] = { (uint8_t)((++ctx->AvdtpTxLabel << 4) | 0x00), 0x01 };
    if (!AvdtpCmd(ctx, disc, 2, rx, sizeof(rx), &rxLen)) {
        fprintf(stderr, "[AVDTP] DISCOVER failed\n");
        return false;
    }

    /* 2. Query capabilities for each Audio Sink SEID to find Sony LDAC (0x0000012D / 0x00AA) */
    for (uint16_t i = 2; i + 2 <= rxLen; i += 2) {
        uint8_t seid = (rx[i] >> 2) & 0x3F;
        uint8_t isSink = (rx[i + 1] >> 3) & 0x01;
        if (!seid || !isSink) continue;

        uint8_t capReq[3] = { (uint8_t)((++ctx->AvdtpTxLabel << 4) | 0x00), 0x0C, (uint8_t)(seid << 2) };
        uint8_t capRx[256];
        uint16_t capLen = 0;
        if (!AvdtpCmd(ctx, capReq, 3, capRx, sizeof(capRx), &capLen)) continue;

        uint16_t p = 2;
        while (p + 2 <= capLen) {
            uint8_t sc = capRx[p++], losc = capRx[p++];
            if (p + losc > capLen) break;
            if (sc == 0x07 && losc >= 10 && capRx[p + 1] == 0xFF) {
                uint32_t vid = (uint32_t)capRx[p + 2] | ((uint32_t)capRx[p + 3] << 8) |
                               ((uint32_t)capRx[p + 4] << 16) | ((uint32_t)capRx[p + 5] << 24);
                uint16_t cid = (uint16_t)capRx[p + 6] | ((uint16_t)capRx[p + 7] << 8);
                if (vid == LDAC_VENDOR_ID && cid == LDAC_CODEC_ID) {
                    ctx->RemoteLdacSeid = seid;
                    fprintf(stderr, "[AVDTP] Found Sony LDAC Sink SEID=%u!\n", seid);
                }
            }
            p += losc;
        }
    }

    if (ctx->RemoteLdacSeid == 0) {
        fprintf(stderr, "[AVDTP] Headset did not advertise LDAC (enable LDAC in Soundcore Control first)\n");
        return false;
    }

    /* 3. AVDTP SET_CONFIGURATION (0x03) for Sony LDAC */
    uint8_t freqMask = LDAC_FREQ_96000;
    if (cfg->SampleRateHz == 48000) freqMask = LDAC_FREQ_48000;
    else if (cfg->SampleRateHz == 44100) freqMask = LDAC_FREQ_44100;
    else if (cfg->SampleRateHz == 88200) freqMask = LDAC_FREQ_88200;

    uint8_t setCfg[18] = {
        (uint8_t)((++ctx->AvdtpTxLabel << 4) | 0x00), 0x03,
        (uint8_t)(ctx->RemoteLdacSeid << 2), (uint8_t)(1 << 2),
        0x01, 0x00, /* Media Transport */
        0x07, 0x0A, 0x00, 0xFF,
        0x2D, 0x01, 0x00, 0x00, /* Sony Vendor ID */
        0xAA, 0x00,             /* LDAC Codec ID */
        freqMask, LDAC_CH_STEREO
    };
    if (!AvdtpCmd(ctx, setCfg, sizeof(setCfg), rx, sizeof(rx), &rxLen)) return false;

    /* 4. AVDTP OPEN (0x06) + L2CAP Media Channel */
    uint8_t openReq[3] = { (uint8_t)((++ctx->AvdtpTxLabel << 4) | 0x00), 0x06, (uint8_t)(ctx->RemoteLdacSeid << 2) };
    if (!AvdtpCmd(ctx, openReq, 3, rx, sizeof(rx), &rxLen)) return false;

    ctx->MediaLocalCid = 0x0041;
    if (!L2capOpenChannel(ctx, ctx->MediaLocalCid, &ctx->MediaRemoteCid)) return false;

    /* 5. AVDTP START (0x07) */
    uint8_t startReq[3] = { (uint8_t)((++ctx->AvdtpTxLabel << 4) | 0x00), 0x07, (uint8_t)(ctx->RemoteLdacSeid << 2) };
    if (!AvdtpCmd(ctx, startReq, 3, rx, sizeof(rx), &rxLen)) return false;

    fprintf(stderr, "[AVDTP] LDAC streaming started (%u Hz)!\n", cfg->SampleRateHz);
    return true;
}

bool AvdtpSendRtpLdac(USB_HCI_CTX* ctx, uint16_t seq, uint32_t ts, uint8_t frameCount, const uint8_t* ldacBytes, uint16_t ldacLen)
{
    if (ldacLen + 13 > 1020) return false;
    uint8_t pkt[1020];
    pkt[0] = 0x80;
    pkt[1] = 0x60;
    pkt[2] = (uint8_t)((seq >> 8) & 0xFF);
    pkt[3] = (uint8_t)(seq & 0xFF);
    pkt[4] = (uint8_t)((ts >> 24) & 0xFF);
    pkt[5] = (uint8_t)((ts >> 16) & 0xFF);
    pkt[6] = (uint8_t)((ts >> 8) & 0xFF);
    pkt[7] = (uint8_t)(ts & 0xFF);
    pkt[8] = 0x00; pkt[9] = 0x00; pkt[10] = 0x01; pkt[11] = 0x2D;
    pkt[12] = frameCount & 0x0F;
    memcpy(pkt + 13, ldacBytes, ldacLen);
    return UsbHciSendAcl(ctx, ctx->AclHandle, ctx->MediaRemoteCid, pkt, (uint16_t)(ldacLen + 13));
}

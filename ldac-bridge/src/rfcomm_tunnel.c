#include "bridge.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <string.h>

#define L2CAP_PSM_SDP    0x0001
#define L2CAP_PSM_RFCOMM 0x0003
#define RFCOMM_LOCAL_CID 0x0042
#define SDP_LOCAL_CID    0x0043
#define TUNNEL_TCP_PORT  47394

/* Standard GSM 07.10 / Bluetooth RFCOMM CRC-8 table (reversed poly 0xE0) */
static const uint8_t kFcsTable[256] = {
    0x00,0x91,0xE3,0x72,0x07,0x96,0xE4,0x75,0x0E,0x9F,0xED,0x7C,0x09,0x98,0xEA,0x7B,
    0x1C,0x8D,0xFF,0x6E,0x1B,0x8A,0xF8,0x69,0x12,0x83,0xF1,0x60,0x15,0x84,0xF6,0x67,
    0x38,0xA9,0xDB,0x4A,0x3F,0xAE,0xDC,0x4D,0x36,0xA7,0xD5,0x44,0x31,0xA0,0xD2,0x43,
    0x24,0xB5,0xC7,0x56,0x23,0xB2,0xC0,0x51,0x2A,0xBB,0xC9,0x58,0x2D,0xBC,0xCE,0x5F,
    0x70,0xE1,0x93,0x02,0x77,0xE6,0x94,0x05,0x7E,0xEF,0x9D,0x0C,0x79,0xE8,0x9A,0x0B,
    0x6C,0xFD,0x8F,0x1E,0x6B,0xFA,0x88,0x19,0x62,0xF3,0x81,0x10,0x65,0xF4,0x86,0x17,
    0x48,0xD9,0xAB,0x3A,0x4F,0xDE,0xAC,0x3D,0x46,0xD7,0xA5,0x34,0x41,0xD0,0xA2,0x33,
    0x54,0xC5,0xB7,0x26,0x53,0xC2,0xB0,0x21,0x5A,0xCB,0xB9,0x28,0x5D,0xCC,0xBE,0x2F,
    0xE0,0x71,0x03,0x92,0xE7,0x76,0x04,0x95,0xEE,0x7F,0x0D,0x9C,0xE9,0x78,0x0A,0x9B,
    0xFC,0x6D,0x1F,0x8E,0xFB,0x6A,0x18,0x89,0xF2,0x63,0x11,0x80,0xF5,0x64,0x16,0x87,
    0xD8,0x49,0x3B,0xAA,0xDF,0x4E,0x3C,0xAD,0xD6,0x47,0x35,0xA4,0xD1,0x40,0x32,0xA3,
    0xC4,0x55,0x27,0xB6,0xC3,0x52,0x20,0xB1,0xCA,0x5B,0x29,0xB8,0xCD,0x5C,0x2E,0xBF,
    0x90,0x01,0x73,0xE2,0x97,0x06,0x74,0xE5,0x9E,0x0F,0x7D,0xEC,0x99,0x08,0x7A,0xEB,
    0x8C,0x1D,0x6F,0xFE,0x8B,0x1A,0x68,0xF9,0x82,0x13,0x61,0xF0,0x85,0x14,0x66,0xF7,
    0xA8,0x39,0x4B,0xDA,0xAF,0x3E,0x4C,0xDD,0xA6,0x37,0x45,0xD4,0xA1,0x30,0x42,0xD3,
    0xB4,0x25,0x57,0xC6,0xB3,0x22,0x50,0xC1,0xBA,0x2B,0x59,0xC8,0xBD,0x2C,0x5E,0xCF
};

static uint8_t RfcommFcs(const uint8_t* data, size_t len)
{
    uint8_t fcs = 0xFF;
    for (size_t i = 0; i < len; ++i) {
        fcs = kFcsTable[fcs ^ data[i]];
    }
    return (uint8_t)(0xFF - fcs);
}

typedef struct _RFCOMM_TUNNEL {
    USB_HCI_CTX*    Hci;
    volatile LONG*  Running;
    uint16_t        RemoteCid;
    uint8_t         Dlci;
    SOCKET          ListenSock;
    SOCKET          ClientSock;
    CRITICAL_SECTION SockLock;
    HANDLE          AclRxThread;
    HANDLE          TcpThread;
    bool            Active;
} RFCOMM_TUNNEL;

static RFCOMM_TUNNEL g_tunnel;

/* Query SDP (PSM 0x0001) for Soundcore RFCOMM channel number */
static uint8_t SdpFindSoundcoreChannel(USB_HCI_CTX* ctx)
{
    static const uint8_t kUuids[][16] = {
        /* Liberty 4 NC (A3947): 0CF12D31-FAC3-4553-BD80-D6832E7B3947 */
        { 0x0C,0xF1,0x2D,0x31,0xFA,0xC3,0x45,0x53,0xBD,0x80,0xD6,0x83,0x2E,0x7B,0x39,0x47 },
        /* Generic Soundcore:    011CF5DA-0000-1000-8000-00805F9B34FB */
        { 0x01,0x1C,0xF5,0xDA,0x00,0x00,0x10,0x00,0x80,0x00,0x00,0x80,0x5F,0x9B,0x34,0xFB },
        /* Standard SPP:         00001101-0000-1000-8000-00805F9B34FB */
        { 0x00,0x00,0x11,0x01,0x00,0x00,0x10,0x00,0x80,0x00,0x00,0x80,0x5F,0x9B,0x34,0xFB }
    };

    uint16_t sdpRemoteCid = 0;
    if (!L2capOpenChannelPsm(ctx, L2CAP_PSM_SDP, SDP_LOCAL_CID, &sdpRemoteCid)) {
        return 0;
    }

    uint8_t foundChannel = 0;
    for (int u = 0; u < 3 && foundChannel == 0; ++u) {
        /* SDP ServiceSearchAttributeRequest (PDU 0x06) for 128-bit UUID, attr 0x0004 (ProtocolDescriptorList) */
        uint8_t req[33];
        req[0] = 0x06; /* PDU ID */
        req[1] = 0x00; req[2] = (uint8_t)(u + 1); /* Transaction ID */
        req[3] = 0x00; req[4] = 28; /* Parameter length */
        req[5] = 0x35; req[6] = 17; /* Data Element Sequence (17 bytes) */
        req[7] = 0x1C; /* UUID-128 */
        memcpy(req + 8, kUuids[u], 16);
        req[24] = 0x01; req[25] = 0x00; /* MaxAttributeByteCount = 256 */
        req[26] = 0x35; req[27] = 0x05; /* AttributeIDList sequence (5 bytes) */
        req[28] = 0x0A; req[29] = 0x00; req[30] = 0x04; req[31] = 0x00; req[32] = 0x04; /* Range 0x0004..0x0004 */
        /* ContinuationState = 0x00 -> append 1 byte */
        uint8_t fullReq[34];
        memcpy(fullReq, req, 33);
        fullReq[33] = 0x00;
        fullReq[4] = 29; /* Parameter length = 29 */

        UsbHciSendAcl(ctx, ctx->AclHandle, sdpRemoteCid, fullReq, sizeof(fullReq));

        uint16_t cid = 0, len = 0;
        uint8_t rx[512];
        for (int tries = 0; tries < 6; ++tries) {
            if (!UsbHciReadAcl(ctx, &cid, rx, sizeof(rx), &len, 400)) continue;
            if (cid == SDP_LOCAL_CID && len >= 7 && rx[0] == 0x07) {
                /* Scan for UUID16 RFCOMM (19 00 03) followed by UINT8 (08 <ch>) */
                for (uint16_t i = 5; i + 5 <= len; ++i) {
                    if (rx[i] == 0x19 && rx[i + 1] == 0x00 && rx[i + 2] == 0x03 && rx[i + 3] == 0x08) {
                        foundChannel = rx[i + 4];
                        break;
                    }
                }
                break;
            }
        }
    }

    L2capCloseChannel(ctx, SDP_LOCAL_CID, sdpRemoteCid);
    /* Drain disconnect response briefly */
    uint16_t cid = 0, len = 0;
    uint8_t rx[64];
    UsbHciReadAcl(ctx, &cid, rx, sizeof(rx), &len, 150);
    return foundChannel;
}

static bool RfcommSendSabm(USB_HCI_CTX* ctx, uint16_t remoteCid, uint8_t dlci)
{
    uint8_t f[4];
    f[0] = (uint8_t)((dlci << 2) | 0x03); /* CR=1, EA=1 */
    f[1] = 0x3F; /* SABM + P=1 */
    f[2] = 0x01; /* Len=0, EA=1 */
    f[3] = RfcommFcs(f, 3);
    return UsbHciSendAcl(ctx, ctx->AclHandle, remoteCid, f, 4);
}

static bool RfcommWaitUa(USB_HCI_CTX* ctx, uint8_t dlci)
{
    uint16_t cid = 0, len = 0;
    uint8_t rx[256];
    for (int i = 0; i < 10; ++i) {
        if (!UsbHciReadAcl(ctx, &cid, rx, sizeof(rx), &len, 350)) continue;
        if (cid == RFCOMM_LOCAL_CID && len >= 4) {
            uint8_t rxDlci = (uint8_t)(rx[0] >> 2);
            uint8_t ctrl = rx[1] & 0xEF;
            if (rxDlci == dlci && ctrl == 0x63) return true; /* UA */
            if (rxDlci == dlci && ctrl == 0x0F) return false; /* DM */
        }
    }
    return false;
}

static bool RfcommSendUih(USB_HCI_CTX* ctx, uint16_t remoteCid, uint8_t dlci, const uint8_t* payload, uint16_t len, bool withCredits, uint8_t credits)
{
    if (len > 512) return false;
    uint8_t f[530];
    uint16_t pos = 0;
    f[pos++] = (uint8_t)((dlci << 2) | 0x03); /* CR=1, EA=1 */
    f[pos++] = withCredits ? 0xFF : 0xEF;     /* UIH (+PF if credits) */
    if (len <= 127) {
        f[pos++] = (uint8_t)((len << 1) | 0x01);
    } else {
        f[pos++] = (uint8_t)((len & 0x7F) << 1);
        f[pos++] = (uint8_t)(len >> 7);
    }
    if (withCredits) {
        f[pos++] = credits;
    }
    if (len > 0 && payload != NULL) {
        memcpy(f + pos, payload, len);
        pos += len;
    }
    f[pos++] = RfcommFcs(f, 2); /* UIH FCS covers only addr + ctrl */
    return UsbHciSendAcl(ctx, ctx->AclHandle, remoteCid, f, pos);
}

static DWORD WINAPI AclRxThreadProc(LPVOID param)
{
    RFCOMM_TUNNEL* t = (RFCOMM_TUNNEL*)param;
    uint16_t cid = 0, len = 0;
    uint8_t rx[1024];

    while (*t->Running) {
        if (!UsbHciReadAcl(t->Hci, &cid, rx, sizeof(rx), &len, 250)) {
            continue;
        }
        if (cid != RFCOMM_LOCAL_CID || len < 4) {
            continue;
        }

        uint8_t dlci = (uint8_t)(rx[0] >> 2);
        uint8_t ctrl = rx[1];
        uint8_t ctrlNoPf = ctrl & 0xEF;
        if (ctrlNoPf != 0xEF) continue; /* Only UIH frames */

        uint16_t hdrLen = 3;
        uint16_t payLen = 0;
        if (rx[2] & 0x01) {
            payLen = (uint16_t)(rx[2] >> 1);
        } else {
            if (len < 5) continue;
            payLen = (uint16_t)((rx[2] >> 1) | ((uint16_t)rx[3] << 7));
            hdrLen = 4;
        }
        /* If P/F bit is set on UIH on non-zero DLCI, 1 credit byte precedes payload */
        if (dlci != 0 && (ctrl & 0x10)) {
            hdrLen += 1;
        }
        if (hdrLen + payLen >= len) {
            if (len > hdrLen + 1) payLen = (uint16_t)(len - hdrLen - 1);
            else continue;
        }

        const uint8_t* pay = rx + hdrLen;
        if (dlci == 0 && payLen >= 2) {
            /* Reply to peer MSC command (0xE3) with MSC response (0xE1) */
            if (pay[0] == 0xE3 && payLen <= 8) {
                uint8_t rsp[8];
                memcpy(rsp, pay, payLen);
                rsp[0] = 0xE1;
                RfcommSendUih(t->Hci, t->RemoteCid, 0, rsp, payLen, false, 0);
            }
        } else if (dlci == t->Dlci && payLen > 0) {
            /* Replenish 1 credit to peer so earbuds never stall sending notifications */
            RfcommSendUih(t->Hci, t->RemoteCid, t->Dlci, NULL, 0, true, 1);

            EnterCriticalSection(&t->SockLock);
            if (t->ClientSock != INVALID_SOCKET) {
                send(t->ClientSock, (const char*)pay, (int)payLen, 0);
            }
            LeaveCriticalSection(&t->SockLock);
        }
    }
    return 0;
}

static DWORD WINAPI TcpServerThreadProc(LPVOID param)
{
    RFCOMM_TUNNEL* t = (RFCOMM_TUNNEL*)param;
    while (*t->Running) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(t->ListenSock, &fds);
        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 250000;
        if (select(0, &fds, NULL, NULL, &tv) <= 0) continue;

        SOCKET c = accept(t->ListenSock, NULL, NULL);
        if (c == INVALID_SOCKET) continue;

        EnterCriticalSection(&t->SockLock);
        if (t->ClientSock != INVALID_SOCKET) closesocket(t->ClientSock);
        t->ClientSock = c;
        LeaveCriticalSection(&t->SockLock);

        uint8_t buf[512];
        while (*t->Running) {
            int n = recv(c, (char*)buf, sizeof(buf), 0);
            if (n <= 0) break;
            RfcommSendUih(t->Hci, t->RemoteCid, t->Dlci, buf, (uint16_t)n, false, 0);
        }

        EnterCriticalSection(&t->SockLock);
        if (t->ClientSock == c) {
            closesocket(c);
            t->ClientSock = INVALID_SOCKET;
        }
        LeaveCriticalSection(&t->SockLock);
    }
    return 0;
}

bool RfcommTunnelStart(USB_HCI_CTX* ctx, volatile LONG* runningFlag)
{
    memset(&g_tunnel, 0, sizeof(g_tunnel));
    g_tunnel.Hci = ctx;
    g_tunnel.Running = runningFlag;
    g_tunnel.ListenSock = INVALID_SOCKET;
    g_tunnel.ClientSock = INVALID_SOCKET;

    uint8_t ch = SdpFindSoundcoreChannel(ctx);
    if (ch == 0) {
        ch = 9; /* Common Liberty 4 NC fallback */
        fprintf(stderr, "[RFCOMM] SDP lookup did not find channel, trying fallback ch=%u...\n", ch);
    } else {
        fprintf(stderr, "[RFCOMM] Discovered Soundcore control RFCOMM channel=%u via SDP!\n", ch);
    }

    if (!L2capOpenChannelPsm(ctx, L2CAP_PSM_RFCOMM, RFCOMM_LOCAL_CID, &g_tunnel.RemoteCid)) {
        fprintf(stderr, "[RFCOMM] Failed to open L2CAP RFCOMM channel.\n");
        return false;
    }

    /* 1. Open RFCOMM multiplexer (DLCI 0) */
    if (!RfcommSendSabm(ctx, g_tunnel.RemoteCid, 0) || !RfcommWaitUa(ctx, 0)) {
        fprintf(stderr, "[RFCOMM] Multiplexer SABM(0) failed.\n");
        return false;
    }

    /* 2. Parameter Negotiation (PN) with credit-based flow control for DLCI = ch << 1 */
    uint8_t dlci = (uint8_t)(ch << 1);
    uint8_t pn[10] = {
        0x83, 0x11,         /* PN command (0x83), len=8 (0x11) */
        dlci,               /* DLCI */
        0xF0,               /* Credit-based flow control request */
        0x07,               /* Priority */
        0x00,               /* T1 */
        0x00, 0x02,         /* Max frame size = 512 (LE) */
        0x00,               /* N2 */
        0x1E                /* Initial credits = 30 */
    };
    RfcommSendUih(ctx, g_tunnel.RemoteCid, 0, pn, sizeof(pn), false, 0);
    /* Briefly read PN response */
    uint16_t cid = 0, len = 0;
    uint8_t rx[128];
    UsbHciReadAcl(ctx, &cid, rx, sizeof(rx), &len, 350);

    /* 3. Open Soundcore DLCI */
    if (!RfcommSendSabm(ctx, g_tunnel.RemoteCid, dlci) || !RfcommWaitUa(ctx, dlci)) {
        fprintf(stderr, "[RFCOMM] Failed to open Soundcore DLCI %u.\n", dlci);
        return false;
    }

    /* 4. Send MSC (Modem Status Command) so earbuds enable TX/RX */
    uint8_t msc[4] = { 0xE3, 0x05, (uint8_t)((dlci << 2) | 0x03), 0x8D };
    RfcommSendUih(ctx, g_tunnel.RemoteCid, 0, msc, sizeof(msc), false, 0);

    g_tunnel.Dlci = dlci;

    /* 5. Bind local TCP server on 127.0.0.1:47394 for Soundcore Control app */
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;

    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return false;
    int opt = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(TUNNEL_TCP_PORT);
    if (bind(s, (struct sockaddr*)&addr, sizeof(addr)) != 0 || listen(s, 2) != 0) {
        closesocket(s);
        return false;
    }

    InitializeCriticalSection(&g_tunnel.SockLock);
    g_tunnel.ListenSock = s;
    g_tunnel.Active = true;
    g_tunnel.AclRxThread = CreateThread(NULL, 0, AclRxThreadProc, &g_tunnel, 0, NULL);
    g_tunnel.TcpThread = CreateThread(NULL, 0, TcpServerThreadProc, &g_tunnel, 0, NULL);
    fprintf(stderr, "[RFCOMM] Control tunnel ready on 127.0.0.1:%d (ch=%u)!\n", TUNNEL_TCP_PORT, ch);
    return true;
}

void RfcommTunnelStop(void)
{
    if (!g_tunnel.Active) return;
    g_tunnel.Active = false;
    if (g_tunnel.ListenSock != INVALID_SOCKET) {
        closesocket(g_tunnel.ListenSock);
        g_tunnel.ListenSock = INVALID_SOCKET;
    }
    EnterCriticalSection(&g_tunnel.SockLock);
    if (g_tunnel.ClientSock != INVALID_SOCKET) {
        closesocket(g_tunnel.ClientSock);
        g_tunnel.ClientSock = INVALID_SOCKET;
    }
    LeaveCriticalSection(&g_tunnel.SockLock);
    if (g_tunnel.AclRxThread) {
        WaitForSingleObject(g_tunnel.AclRxThread, 800);
        CloseHandle(g_tunnel.AclRxThread);
    }
    if (g_tunnel.TcpThread) {
        WaitForSingleObject(g_tunnel.TcpThread, 800);
        CloseHandle(g_tunnel.TcpThread);
    }
    DeleteCriticalSection(&g_tunnel.SockLock);
    WSACleanup();
}

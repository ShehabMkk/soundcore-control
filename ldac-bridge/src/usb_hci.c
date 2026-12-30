#include "bridge.h"
#include <initguid.h>
#include <usbiodef.h>
#include <stdlib.h>
#include <string.h>

/* Standard WinUSB Device Interface GUID (used by Zadig when binding WinUSB) */
DEFINE_GUID(GUID_DEVINTERFACE_USB_DEVICE_LOCAL,
    0xA5DCBF10, 0x6530, 0x11D2, 0x90, 0x1F, 0x00, 0xC0, 0x4F, 0xB9, 0x51, 0xED);

static bool ParseVidPid(const char* path, USHORT* vid, USHORT* pid)
{
    const char* v = strstr(path, "vid_");
    if (!v) v = strstr(path, "VID_");
    const char* p = strstr(path, "pid_");
    if (!p) p = strstr(path, "PID_");
    if (!v || !p) return false;
    *vid = (USHORT)strtoul(v + 4, NULL, 16);
    *pid = (USHORT)strtoul(p + 4, NULL, 16);
    return true;
}

static bool TryOpenWinUsbBluetooth(const char* devPath, USB_HCI_CTX* ctx)
{
    HANDLE h = CreateFileA(
        devPath,
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        NULL,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED,
        NULL
    );
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }

    WINUSB_INTERFACE_HANDLE winusb = NULL;
    if (!WinUsb_Initialize(h, &winusb)) {
        CloseHandle(h);
        return false;
    }

    USB_INTERFACE_DESCRIPTOR ifDesc;
    if (!WinUsb_QueryInterfaceSettings(winusb, 0, &ifDesc)) {
        WinUsb_Free(winusb);
        CloseHandle(h);
        return false;
    }

    /* USB Bluetooth HCI Primary Controller Class: 0xE0 / SubClass 0x01 / Protocol 0x01 */
    if (ifDesc.bInterfaceClass != 0xE0 || ifDesc.bInterfaceSubClass != 0x01) {
        WinUsb_Free(winusb);
        CloseHandle(h);
        return false;
    }

    UCHAR evtIn = 0, aclIn = 0, aclOut = 0;
    for (UCHAR i = 0; i < ifDesc.bNumEndpoints; ++i) {
        WINUSB_PIPE_INFORMATION pipe;
        if (!WinUsb_QueryPipe(winusb, 0, i, &pipe)) continue;
        if (pipe.PipeType == UsbdPipeTypeInterrupt && USB_ENDPOINT_DIRECTION_IN(pipe.PipeId)) {
            evtIn = pipe.PipeId;
        } else if (pipe.PipeType == UsbdPipeTypeBulk && USB_ENDPOINT_DIRECTION_IN(pipe.PipeId)) {
            aclIn = pipe.PipeId;
        } else if (pipe.PipeType == UsbdPipeTypeBulk && USB_ENDPOINT_DIRECTION_OUT(pipe.PipeId)) {
            aclOut = pipe.PipeId;
        }
    }

    if (!evtIn || !aclIn || !aclOut) {
        WinUsb_Free(winusb);
        CloseHandle(h);
        return false;
    }

    /* Configure reasonable pipe timeouts */
    ULONG timeout = 2000;
    WinUsb_SetPipePolicy(winusb, evtIn, PIPE_TRANSFER_TIMEOUT, sizeof(timeout), &timeout);
    WinUsb_SetPipePolicy(winusb, aclIn, PIPE_TRANSFER_TIMEOUT, sizeof(timeout), &timeout);
    WinUsb_SetPipePolicy(winusb, aclOut, PIPE_TRANSFER_TIMEOUT, sizeof(timeout), &timeout);

    ctx->DevHandle = h;
    ctx->WinUsb = winusb;
    ctx->EvtInPipe = evtIn;
    ctx->AclInPipe = aclIn;
    ctx->AclOutPipe = aclOut;
    strncpy_s(ctx->DevicePath, sizeof(ctx->DevicePath), devPath, _TRUNCATE);
    ParseVidPid(devPath, &ctx->Vid, &ctx->Pid);
    return true;
}

bool UsbHciFindAndOpen(USB_HCI_CTX* ctx)
{
    memset(ctx, 0, sizeof(*ctx));
    ctx->DevHandle = INVALID_HANDLE_VALUE;
    ctx->MediaMtu = 679;

    HDEVINFO devs = SetupDiGetClassDevsA(
        &GUID_DEVINTERFACE_USB_DEVICE_LOCAL,
        NULL,
        NULL,
        DIGCF_PRESENT | DIGCF_DEVICEINTERFACE
    );
    if (devs == INVALID_HANDLE_VALUE) {
        return false;
    }

    SP_DEVICE_INTERFACE_DATA ifData;
    ifData.cbSize = sizeof(ifData);
    bool found = false;

    for (DWORD idx = 0; SetupDiEnumDeviceInterfaces(devs, NULL, &GUID_DEVINTERFACE_USB_DEVICE_LOCAL, idx, &ifData); ++idx) {
        DWORD reqSize = 0;
        SetupDiGetDeviceInterfaceDetailA(devs, &ifData, NULL, 0, &reqSize, NULL);
        if (reqSize == 0) continue;

        PSP_DEVICE_INTERFACE_DETAIL_DATA_A detail =
            (PSP_DEVICE_INTERFACE_DETAIL_DATA_A)malloc(reqSize);
        if (!detail) continue;
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);

        if (SetupDiGetDeviceInterfaceDetailA(devs, &ifData, detail, reqSize, NULL, NULL)) {
            if (TryOpenWinUsbBluetooth(detail->DevicePath, ctx)) {
                found = true;
                free(detail);
                break;
            }
        }
        free(detail);
    }

    SetupDiDestroyDeviceInfoList(devs);
    return found;
}

void UsbHciClose(USB_HCI_CTX* ctx)
{
    if (ctx->WinUsb) {
        WinUsb_Free(ctx->WinUsb);
        ctx->WinUsb = NULL;
    }
    if (ctx->DevHandle != INVALID_HANDLE_VALUE && ctx->DevHandle != NULL) {
        CloseHandle(ctx->DevHandle);
        ctx->DevHandle = INVALID_HANDLE_VALUE;
    }
}

bool UsbHciSendCmd(USB_HCI_CTX* ctx, uint16_t opcode, const uint8_t* params, uint8_t paramLen)
{
    uint8_t buf[260];
    buf[0] = (uint8_t)(opcode & 0xFF);
    buf[1] = (uint8_t)((opcode >> 8) & 0xFF);
    buf[2] = paramLen;
    if (paramLen > 0 && params != NULL) {
        memcpy(buf + 3, params, paramLen);
    }

    WINUSB_SETUP_PACKET setup;
    memset(&setup, 0, sizeof(setup));
    setup.RequestType = 0x20; /* Host-to-Device | Class | Device */
    setup.Request = 0x00;
    setup.Value = 0x0000;
    setup.Index = 0x0000;
    setup.Length = (USHORT)(3 + paramLen);

    ULONG transferred = 0;
    return WinUsb_ControlTransfer(ctx->WinUsb, setup, buf, setup.Length, &transferred, NULL) != FALSE;
}

bool UsbHciReadEvent(USB_HCI_CTX* ctx, uint8_t* buf, ULONG bufLen, ULONG* outLen, DWORD timeoutMs)
{
    WinUsb_SetPipePolicy(ctx->WinUsb, ctx->EvtInPipe, PIPE_TRANSFER_TIMEOUT, sizeof(timeoutMs), &timeoutMs);
    *outLen = 0;
    return WinUsb_ReadPipe(ctx->WinUsb, ctx->EvtInPipe, buf, bufLen, outLen, NULL) != FALSE;
}

bool UsbHciSendAcl(USB_HCI_CTX* ctx, uint16_t handle, uint16_t cid, const uint8_t* payload, uint16_t len)
{
    if (len + 8 > 1032) return false;
    uint8_t pkt[1032];
    uint16_t aclLen = (uint16_t)(len + 4);
    /* HCI ACL Header: Handle (12-bit) | PB=0b10 (First Auto-Flushable) | BC=0b00 */
    uint16_t hdr = (uint16_t)((handle & 0x0FFF) | 0x2000);
    pkt[0] = (uint8_t)(hdr & 0xFF);
    pkt[1] = (uint8_t)((hdr >> 8) & 0xFF);
    pkt[2] = (uint8_t)(aclLen & 0xFF);
    pkt[3] = (uint8_t)((aclLen >> 8) & 0xFF);
    /* L2CAP Basic Header */
    pkt[4] = (uint8_t)(len & 0xFF);
    pkt[5] = (uint8_t)((len >> 8) & 0xFF);
    pkt[6] = (uint8_t)(cid & 0xFF);
    pkt[7] = (uint8_t)((cid >> 8) & 0xFF);
    memcpy(pkt + 8, payload, len);

    ULONG transferred = 0;
    return WinUsb_WritePipe(ctx->WinUsb, ctx->AclOutPipe, pkt, (ULONG)(len + 8), &transferred, NULL) != FALSE;
}

bool UsbHciReadAcl(USB_HCI_CTX* ctx, uint16_t* outCid, uint8_t* outPayload, uint16_t maxLen, uint16_t* outLen, DWORD timeoutMs)
{
    WinUsb_SetPipePolicy(ctx->WinUsb, ctx->AclInPipe, PIPE_TRANSFER_TIMEOUT, sizeof(timeoutMs), &timeoutMs);
    uint8_t pkt[1032];
    ULONG n = 0;
    if (!WinUsb_ReadPipe(ctx->WinUsb, ctx->AclInPipe, pkt, sizeof(pkt), &n, NULL)) {
        return false;
    }
    if (n < 8) return false;
    uint16_t l2Len = (uint16_t)pkt[4] | ((uint16_t)pkt[5] << 8);
    *outCid = (uint16_t)pkt[6] | ((uint16_t)pkt[7] << 8);
    uint16_t avail = (uint16_t)(n - 8);
    uint16_t copyLen = l2Len < avail ? l2Len : avail;
    if (copyLen > maxLen) copyLen = maxLen;
    memcpy(outPayload, pkt + 8, copyLen);
    *outLen = copyLen;
    return true;
}

bool UsbHciInitAndConnect(USB_HCI_CTX* ctx, const uint8_t mac[6])
{
    uint8_t evt[260];
    ULONG n = 0;

    /* 1. HCI Reset (0x0C03) */
    if (!UsbHciSendCmd(ctx, 0x0C03, NULL, 0)) return false;
    UsbHciReadEvent(ctx, evt, sizeof(evt), &n, 2000);

    /* 2. Enable Secure Simple Pairing (0x0C56) */
    uint8_t ssp = 1;
    UsbHciSendCmd(ctx, 0x0C56, &ssp, 1);
    UsbHciReadEvent(ctx, evt, sizeof(evt), &n, 1000);

    /* 3. HCI Create Connection (0x0405) — MAC is sent LSB first in HCI */
    uint8_t conn[13];
    conn[0] = mac[5]; conn[1] = mac[4]; conn[2] = mac[3];
    conn[3] = mac[2]; conn[4] = mac[1]; conn[5] = mac[0];
    /* Packet Type: DM1|DH1|DM3|DH3|DM5|DH5 (0xCC18) */
    conn[6] = 0x18; conn[7] = 0xCC;
    conn[8] = 0x02; /* Page Scan Repetition Mode R2 */
    conn[9] = 0x00;
    conn[10] = 0x00; conn[11] = 0x00; /* Clock Offset */
    conn[12] = 0x01; /* Allow Role Switch */

    if (!UsbHciSendCmd(ctx, 0x0405, conn, sizeof(conn))) return false;

    /* Wait up to 8s for Connection Complete event (0x03) */
    for (int i = 0; i < 16; ++i) {
        if (!UsbHciReadEvent(ctx, evt, sizeof(evt), &n, 500)) continue;
        if (n >= 13 && evt[0] == 0x03) {
            if (evt[2] != 0x00) {
                fprintf(stderr, "[HCI] Connection failed with status 0x%02X\n", evt[2]);
                return false;
            }
            ctx->AclHandle = (uint16_t)evt[3] | ((uint16_t)evt[4] << 8);
            fprintf(stderr, "[HCI] Connected! ACL handle=0x%04X\n", ctx->AclHandle);
            return true;
        }
    }
    return false;
}

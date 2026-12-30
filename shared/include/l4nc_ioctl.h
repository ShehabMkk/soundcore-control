#pragma once

/*
 * Shared IOCTL contract between l4nc_a2dp.sys (KMDF Kernel Driver)
 * and the Rust/Tauri Liberty 4 NC Control Center (user-mode).
 */

#ifdef _KERNEL_MODE
#include <ntddk.h>
typedef unsigned char      uint8_t;
typedef unsigned short     uint16_t;
typedef unsigned int       uint32_t;
typedef unsigned long long uint64_t;
#else
#include <stdint.h>
#include <windows.h>
#include <winioctl.h>
#endif

#define L4NC_DEVICE_NAME_W      L"\\Device\\L4NCLdacA2dp"
#define L4NC_DOS_DEVICE_NAME_W  L"\\DosDevices\\L4NCLdacA2dp"
#define L4NC_USER_PATH_W        L"\\\\.\\L4NCLdacA2dp"

/* Custom device type (0x8000 - 0xFFFF reserved for vendors) */
#define FILE_DEVICE_L4NC_A2DP   0x847A

/* IOCTL Function Codes */
#define IOCTL_L4NC_GET_STATUS \
    CTL_CODE(FILE_DEVICE_L4NC_A2DP, 0x800, METHOD_BUFFERED, FILE_READ_ACCESS)

#define IOCTL_L4NC_SET_CODEC \
    CTL_CODE(FILE_DEVICE_L4NC_A2DP, 0x801, METHOD_BUFFERED, FILE_WRITE_ACCESS)

#define IOCTL_L4NC_RECONFIGURE_STREAM \
    CTL_CODE(FILE_DEVICE_L4NC_A2DP, 0x802, METHOD_BUFFERED, FILE_WRITE_ACCESS)

#define IOCTL_L4NC_GET_CAPABILITIES \
    CTL_CODE(FILE_DEVICE_L4NC_A2DP, 0x803, METHOD_BUFFERED, FILE_READ_ACCESS)

/* A2DP Codec Identifiers */
typedef enum _L4NC_CODEC_TYPE {
    L4NC_CODEC_NONE = 0,
    L4NC_CODEC_SBC  = 1,
    L4NC_CODEC_AAC  = 2,
    L4NC_CODEC_LDAC = 3
} L4NC_CODEC_TYPE;

/* Sony LDAC Quality / EQMID Modes (matches libldacbt_enc.h) */
typedef enum _L4NC_LDAC_QUALITY {
    L4NC_LDAC_HQ  = 0,  /* 990 kbps (96/48 kHz) or 909 kbps (88.2/44.1 kHz) */
    L4NC_LDAC_SQ  = 1,  /* 660 kbps / 606 kbps */
    L4NC_LDAC_MQ  = 2,  /* 330 kbps / 303 kbps */
    L4NC_LDAC_ABR = 3   /* Adaptive Bit Rate (auto-scales on RF conditions) */
} L4NC_LDAC_QUALITY;

/* LDAC Channel Modes */
typedef enum _L4NC_LDAC_CHANNEL_MODE {
    L4NC_LDAC_CH_STEREO = 0x01,
    L4NC_LDAC_CH_DUAL   = 0x02,
    L4NC_LDAC_CH_MONO   = 0x04
} L4NC_LDAC_CHANNEL_MODE;

/* AVDTP Stream State */
typedef enum _L4NC_STREAM_STATE {
    L4NC_STREAM_DISCONNECTED = 0,
    L4NC_STREAM_IDLE         = 1,
    L4NC_STREAM_CONFIGURED   = 2,
    L4NC_STREAM_OPEN         = 3,
    L4NC_STREAM_STREAMING    = 4,
    L4NC_STREAM_SUSPENDED    = 5
} L4NC_STREAM_STATE;

#pragma pack(push, 1)

/* Output for IOCTL_L4NC_GET_STATUS */
typedef struct _L4NC_DRIVER_STATUS {
    uint32_t StructVersion;       /* Currently 1 */
    uint32_t StreamState;         /* L4NC_STREAM_STATE */
    uint32_t ActiveCodec;         /* L4NC_CODEC_TYPE */
    uint32_t LdacQuality;         /* L4NC_LDAC_QUALITY */
    uint32_t SampleRateHz;        /* 44100, 48000, 88200, 96000 */
    uint32_t BitsPerSample;       /* 16, 24, 32 */
    uint32_t BitrateKbps;         /* Current effective bitrate */
    uint32_t ChannelMode;         /* L4NC_LDAC_CHANNEL_MODE */
    uint64_t RemoteBtAddr;        /* Connected sink Bluetooth MAC */
    uint64_t PacketsSent;
    uint64_t PacketsDropped;
    uint32_t LastAvdtpError;      /* 0 = OK */
} L4NC_DRIVER_STATUS, *PL4NC_DRIVER_STATUS;

/* Input for IOCTL_L4NC_SET_CODEC */
typedef struct _L4NC_SET_CODEC_REQUEST {
    uint32_t StructVersion;       /* Currently 1 */
    uint32_t TargetCodec;         /* L4NC_CODEC_TYPE */
    uint32_t LdacQuality;         /* L4NC_LDAC_QUALITY (used if LDAC) */
    uint32_t SampleRateHz;        /* 44100, 48000, 88200, 96000 */
    uint32_t BitsPerSample;       /* 16 or 24 */
    uint32_t ChannelMode;         /* L4NC_LDAC_CHANNEL_MODE */
} L4NC_SET_CODEC_REQUEST, *PL4NC_SET_CODEC_REQUEST;

/* Output for IOCTL_L4NC_GET_CAPABILITIES */
typedef struct _L4NC_SINK_CAPABILITIES {
    uint32_t StructVersion;       /* Currently 1 */
    uint8_t  SupportsSbc;
    uint8_t  SupportsAac;
    uint8_t  SupportsLdac;
    uint8_t  Reserved;
    uint8_t  LdacSampleFreqMask;  /* Bitmask: 0x20=44.1, 0x10=48, 0x08=88.2, 0x04=96 */
    uint8_t  LdacChannelModeMask; /* Bitmask: 0x04=Mono, 0x02=Dual, 0x01=Stereo */
    uint16_t Reserved2;
} L4NC_SINK_CAPABILITIES, *PL4NC_SINK_CAPABILITIES;

#pragma pack(pop)

/* Sony LDAC AVDTP Vendor-Specific Codec Constants */
#define L4NC_A2DP_CODEC_SBC         0x00
#define L4NC_A2DP_CODEC_MPEG24_AAC  0x02
#define L4NC_A2DP_CODEC_NON_A2DP    0xFF

#define L4NC_LDAC_VENDOR_ID         0x0000012D  /* Sony Corporation */
#define L4NC_LDAC_CODEC_ID          0x00AA      /* LDAC */

/* LDAC Sampling Frequency Capability Bitmasks */
#define L4NC_LDAC_FREQ_44100        0x20
#define L4NC_LDAC_FREQ_48000        0x10
#define L4NC_LDAC_FREQ_88200        0x08
#define L4NC_LDAC_FREQ_96000        0x04

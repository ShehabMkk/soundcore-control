# Soundcore Liberty 4 NC — Windows LDAC Driver & Control Center

> Open-source Windows **Control Center** (Tauri v2 + Rust + React) and **KMDF A2DP LDAC Kernel Driver** (`l4nc_a2dp.sys`) for **Anker Soundcore Liberty 4 NC (`A3947`)** — designed to be extensible for additional Soundcore models and custom UIs.

![Windows 10/11](https://img.shields.io/badge/Windows-10%20%7C%2011%20x64-0078D6?logo=windows)
![Tauri v2](https://img.shields.io/badge/Tauri-v2-FFC131?logo=tauri)
![Rust](https://img.shields.io/badge/Rust-WinRT%20RFCOMM-DEA584?logo=rust)
![WDK KMDF](https://img.shields.io/badge/WDK-KMDF%201.33-5C2D91)
![License: MIT](https://img.shields.io/badge/License-MIT-green.svg)

---

## Features

### Desktop & System Tray Control Center (`app/`)
- **Native Windows 11 WinRT RFCOMM** connection directly to the earbuds (no mobile app needed)
- **Auto-Disconnect Detection & One-Click Reconnect**
- **Live Telemetry**: Left / Right / Charging Case battery levels, firmware versions, and serial number
- **Noise Control (ANC)**: Noise Cancellation (Adaptive / Manual 1–5 / Transportation), Transparency (Fully Transparent / Vocal Mode), Normal, and Wind Noise Reduction
- **Sound Effects & EQ**: 3D Surround Sound, 12 Soundcore EQ Presets, and Custom 8-Band Equalizer (`100 Hz – 12.8 kHz`, `-6 dB` to `+6 dB`)
- **Touch Controls**: Remap Left & Right earbud Single / Double / Triple / Long Press gestures + Reset to Default + Touch Lock
- **Game Mode & LDAC Toggle**: Low-latency Game Mode + earbud firmware LDAC switching
- **Windows Integration**: Open with Windows (`HKCU\...\Run`), Start Minimized, Minimize to System Tray on Close, and Auto-Connect on Launch

### Windows A2DP LDAC Kernel Driver (`driver/`)
- **KMDF 1.33** kernel driver (`l4nc_a2dp.sys`) targeting `BTHENUM\{0000110b-0000-1000-8000-00805f9b34fb}`
- Native `bthport.sys` BRB L2CAP transport + AVDTP 1.3 signaling
- **Sony LDAC** vendor codec (`0x0000012D / 0x00AA`) via AOSP `libldac` (990 / 660 / 330 kbps & ABR, 44.1 / 48 / 88.2 / 96 kHz) with **AAC** and **SBC** fallback
- Shared C/Rust IOCTL contract (`\\.\L4NCLdacA2dp` in `shared/include/l4nc_ioctl.h`)

---

## Architecture

```text
├── shared/include/l4nc_ioctl.h     # Shared C/Rust IOCTL contract (App <-> Kernel Driver)
├── app/                            # Tauri v2 (Rust backend + React/Vite/TypeScript UI)
│   ├── src/                        # UI components & styling (easy to theme/extend!)
│   └── src-tauri/src/
│       ├── protocol.rs             # Soundcore A3947 binary framing, opcodes & parsers
│       ├── bluetooth.rs            # Windows WinRT RfcommDeviceService + StreamSocket
│       ├── driver_ipc.rs           # Win32 DeviceIoControl bridge to l4nc_a2dp.sys
│       └── settings.rs             # Persistent settings & Windows Startup registry
├── driver/                         # Windows Kernel-Mode A2DP LDAC Driver (C / WDK)
│   ├── src/                        # driver.c, bth_l2cap.c, avdtp.c, codec_ldac.c
│   └── l4nc_a2dp.inf               # PnP INF targeting Bluetooth A2DP Sink
└── scripts/                        # Build, test-signing cert, libldac fetch & pnputil deploy
```

---

## Quick Start (Build from Source)

### Prerequisites
- **Node.js** 18+ and **npm**
- **Rust** (`rustup` with `x86_64-pc-windows-msvc`)
- **Visual Studio 2022/2026** with *Desktop development with C++*
- **Windows 11 SDK + WDK** (only required if compiling `l4nc_a2dp.sys`)

### 1. Run or Build the Control Center
```powershell
cd app
npm install
npm run tauri dev     # Live dev mode with hot reload
npm run tauri build   # Produces standalone NSIS Setup .exe (~2 MB)
```

### 2. Build & Test-Sign the Kernel Driver (Optional)
```powershell
.\scripts\fetch_libldac.ps1
.\scripts\build_driver.ps1

# From an Administrator PowerShell (after enabling: bcdedit /set testsigning on + reboot):
.\scripts\setup_dev_cert.ps1
.\scripts\deploy_driver.ps1 -Action Install
```

---

## Contributing

Contributions are very welcome! Whether you want to **add a new Soundcore / Bluetooth earbud model**, **improve the UI/themes**, or **enhance the Windows LDAC A2DP driver**, check out [CONTRIBUTING.md](CONTRIBUTING.md) to get started.

## License

MIT License — see [LICENSE](LICENSE).

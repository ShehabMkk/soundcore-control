# Contributing to Soundcore Liberty 4 NC Driver & Control Center

Thank you for contributing! This project is structured so anyone can easily **add support for new earbud models**, **customize or redesign the UI**, or **improve the Windows LDAC kernel driver**.

---

## 1. Adding a New Earbud Model (e.g., Liberty 4 Pro, Space Q45, Space One, P40i)

All earbud-specific protocol logic lives cleanly in two Rust files:
- `app/src-tauri/src/protocol.rs` — Packet framing, command opcodes, and state parsing
- `app/src-tauri/src/bluetooth.rs` — Device discovery name filter and RFCOMM service UUID

### Steps to Add a Model
1. **Find the RFCOMM Service UUID**:
   - Pair your earbuds on Windows and run in PowerShell:
     ```powershell
     Get-PnpDevice | Where-Object { $_.InstanceId -match "BTHENUM" } | Format-Table FriendlyName, InstanceId -AutoSize
     ```
   - Soundcore devices typically use `0CF12D31-FAC3-4553-BD80-D6832E7Bxxxx` (where `xxxx` matches the model ID, e.g. `3947` for Liberty 4 NC `A3947`).
2. **Verify Packet Opcodes & State Layout**:
   - Reference captures from [OpenSCQ30](https://github.com/Oppzippy/OpenSCQ30) or log incoming bytes via `[L4NC RFCOMM RX]` in `bluetooth.rs`.
   - Add a model enum / profile in `protocol.rs` with its `StateUpdate` offsets and command opcodes.
3. **Add a Unit Test**:
   - Add a byte-vector test in `protocol.rs` (`cargo test`) verifying battery, ANC, Game Mode, EQ, and button parsing for your model.

---

## 2. Customizing or Redesigning the UI

The entire UI is a standard **React + TypeScript + Vite** app in `app/src/`:
- `app/src/App.tsx` — Tabs, state management, and `invoke(...)` calls to Rust
- `app/src/styles.css` — CSS variables (`--bg`, `--surface`, `--accent`, etc.) and layout

Run `cd app && npm run tauri dev` for instant Hot Module Replacement (HMR) on UI changes.

---

## 3. Working on the Windows LDAC Kernel Driver (`driver/`)

- Shared IOCTL definitions live in `shared/include/l4nc_ioctl.h` (keep `app/src-tauri/src/driver_ipc.rs` in sync).
- Fetch AOSP `libldac` via `.\scripts\fetch_libldac.ps1`.
- Compile with `.\scripts\build_driver.ps1` (uses MSVC + WDK 10.0.26100.0 + KMDF 1.33 directly).

---

## Pull Request Checklist
- `cargo test` passes in `app/src-tauri/`
- `npm run build` (`tsc && vite build`) passes with zero errors in `app/`
- If modifying `driver/`, `.\scripts\build_driver.ps1` compiles cleanly

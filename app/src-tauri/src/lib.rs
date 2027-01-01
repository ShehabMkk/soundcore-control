pub mod a3028;
pub mod audio_ctrl;
pub mod bluetooth;
pub mod d1202c;
pub mod driver_ipc;
mod follow;
#[cfg(target_os = "macos")]
mod macos_rfcomm;
pub mod panel;
pub mod protocol;
pub mod settings;
pub mod updater;

use bluetooth::{EarbudClient, PairedDevice, RfcommConnection};
use driver_ipc::{CodecType, DriverStatus, LdacQuality};
use parking_lot::Mutex;
use protocol::{EarbudState, SoundModes};
use settings::AppSettings;
use tauri::{
    menu::{Menu, MenuItem},
    tray::{MouseButton, MouseButtonState, TrayIconBuilder, TrayIconEvent},
    AppHandle, Manager, State, WindowEvent,
};

const TRAY_ID: &str = "main";

/// The tray menu entry that only some models have.
struct GameModeItem(MenuItem<tauri::Wry>);

struct DongleSession {
    child: std::process::Child,
    sample_rate_hz: u32,
    bitrate_kbps: u32,
    quality: LdacQuality,
}

struct AppState {
    earbuds: std::sync::Arc<Mutex<EarbudClient>>,
    app_settings: Mutex<AppSettings>,
    /// Pause auto-connect briefly while earbuds reboot Bluetooth (e.g. after LDAC toggle).
    auto_connect_paused_until: Mutex<Option<std::time::Instant>>,
    /// Optional user-mode USB Bluetooth dongle LDAC streamer child process.
    dongle_bridge: Mutex<Option<DongleSession>>,
    /// Last status/error line reported by soundcore-ldac-bridge.exe.
    dongle_last_log: std::sync::Arc<Mutex<Option<String>>>,
    /// Live LDAC dongle output volume (0..=100) and mute state.
    dongle_volume: Mutex<(u8, bool)>,
}

/// Without an address, this takes a connected device, and among several the one used last.
#[tauri::command]
async fn connect_earbuds(
    state: State<'_, AppState>,
    address: Option<String>,
) -> Result<EarbudState, String> {
    let earbuds = state.earbuds.clone();
    let last_used = state.app_settings.lock().last_device.clone();
    let connected = tauri::async_runtime::spawn_blocking(move || {
        earbuds
            .lock()
            .connect(address.as_deref(), &last_used)
            .map_err(|e| e.to_string())
    })
    .await
    .map_err(|e| e.to_string())??;

    remember_device(&state, &connected);
    Ok(connected)
}

fn remember_device(state: &AppState, connected: &EarbudState) {
    if !connected.bt_address.contains(':') {
        return;
    }
    let mut settings = state.app_settings.lock();
    if settings.last_device != connected.bt_address {
        settings.last_device = connected.bt_address.clone();
        // Only a convenience for next time, so a failure here is no reason to report an error.
        let _ = settings::save_settings(&settings, false);
    }
}

/// Runs on its own thread for as long as the app does. The windows find out when they poll.
fn follow_devices(app: AppHandle) {
    let mut follower = follow::Follower::default();
    loop {
        std::thread::sleep(follow::INTERVAL);
        let state = app.state::<AppState>();
        let (enabled, last_used) = {
            let settings = state.app_settings.lock();
            (settings.auto_connect, settings.last_device.clone())
        };
        if !enabled {
            continue;
        }
        if state
            .auto_connect_paused_until
            .lock()
            .is_some_and(|until| std::time::Instant::now() < until)
        {
            continue;
        }
        let Ok(devices) = RfcommConnection::paired() else {
            continue;
        };
        let mut client = state.earbuds.lock();
        let now = client.check_connection();
        let current = now.connected.then_some(now.bt_address.as_str());
        let Some(address) = follower.next(devices, current, &last_used) else {
            continue;
        };
        // A failure is tried again, and the window has a Connect button.
        let result = client.connect(Some(&address), &last_used);
        drop(client);
        if let Ok(connected) = result {
            remember_device(&state, &connected);
            show_connection(&app, &connected);
        }
    }
}

/// The paired devices this app can control.
#[tauri::command]
async fn list_devices() -> Result<Vec<PairedDevice>, String> {
    tauri::async_runtime::spawn_blocking(|| RfcommConnection::paired().map_err(|e| e.to_string()))
        .await
        .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn disconnect_earbuds(state: State<'_, AppState>) -> Result<EarbudState, String> {
    let earbuds = state.earbuds.clone();
    tauri::async_runtime::spawn_blocking(move || {
        let mut client = earbuds.lock();
        client.disconnect();
        Ok(client.state.clone())
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn refresh_earbud_state(state: State<'_, AppState>) -> Result<EarbudState, String> {
    let earbuds = state.earbuds.clone();
    tauri::async_runtime::spawn_blocking(move || {
        earbuds.lock().refresh_state().map_err(|e| e.to_string())
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn set_sound_modes(state: State<'_, AppState>, modes: SoundModes) -> Result<EarbudState, String> {
    let earbuds = state.earbuds.clone();
    tauri::async_runtime::spawn_blocking(move || {
        earbuds.lock().set_sound_modes(modes).map_err(|e| e.to_string())
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn set_gaming_mode(state: State<'_, AppState>, enabled: bool) -> Result<EarbudState, String> {
    let earbuds = state.earbuds.clone();
    tauri::async_runtime::spawn_blocking(move || {
        earbuds.lock().set_gaming_mode(enabled).map_err(|e| e.to_string())
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn set_ldac_mode(
    state: State<'_, AppState>,
    enabled: bool,
    quality: LdacQuality,
    sample_rate_hz: u32,
) -> Result<(EarbudState, DriverStatus), String> {
    let earbuds = state.earbuds.clone();
    // Pause auto-connect for 8s so the earbuds can finish rebooting Bluetooth cleanly.
    *state.auto_connect_paused_until.lock() =
        Some(std::time::Instant::now() + std::time::Duration::from_secs(8));
    tauri::async_runtime::spawn_blocking(move || {
        let earbud_state = earbuds
            .lock()
            .set_ldac_firmware(enabled)
            .map_err(|e| e.to_string())?;

        let target_codec = if enabled {
            CodecType::Ldac
        } else {
            CodecType::Aac
        };
        let bits = if enabled { 24 } else { 16 };
        let _ = driver_ipc::set_driver_codec(target_codec, quality, sample_rate_hz, bits);

        Ok((earbud_state, driver_ipc::get_driver_status()))
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn set_driver_codec(
    codec: CodecType,
    quality: LdacQuality,
    sample_rate_hz: u32,
    bits_per_sample: u32,
) -> Result<DriverStatus, String> {
    tauri::async_runtime::spawn_blocking(move || {
        driver_ipc::set_driver_codec(codec, quality, sample_rate_hz, bits_per_sample)
            .map_err(|e| e.to_string())?;
        Ok(driver_ipc::get_driver_status())
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
fn get_driver_status(state: State<'_, AppState>) -> DriverStatus {
    let drv = driver_ipc::get_driver_status();
    if drv.driver_installed {
        return drv;
    }
    let mut guard = state.dongle_bridge.lock();
    if let Some(session) = guard.as_mut() {
        if session.child.try_wait().ok().flatten().is_none() {
            return DriverStatus {
                supported: true,
                driver_installed: true,
                stream_state: "USB Dongle (WinUSB)".to_string(),
                active_codec: CodecType::Ldac,
                ldac_quality: session.quality,
                sample_rate_hz: session.sample_rate_hz,
                bits_per_sample: if session.sample_rate_hz == 44100 { 16 } else { 24 },
                bitrate_kbps: session.bitrate_kbps,
                packets_sent: 0,
                packets_dropped: 0,
            };
        } else {
            *guard = None;
        }
    }
    drv
}

#[tauri::command]
async fn set_surround_sound(state: State<'_, AppState>, enabled: bool) -> Result<EarbudState, String> {
    let earbuds = state.earbuds.clone();
    tauri::async_runtime::spawn_blocking(move || {
        earbuds.lock().set_surround_sound(enabled).map_err(|e| e.to_string())
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn check_connection(
    app: AppHandle,
    state: State<'_, AppState>,
) -> Result<EarbudState, String> {
    let earbuds = state.earbuds.clone();
    let current = tauri::async_runtime::spawn_blocking(move || earbuds.lock().check_connection())
        .await
        .map_err(|e| e.to_string())?;
    show_connection(&app, &current);
    Ok(current)
}

#[tauri::command]
async fn set_equalizer(
    state: State<'_, AppState>,
    preset_id: u16,
    bands: [i16; 8],
) -> Result<EarbudState, String> {
    let earbuds = state.earbuds.clone();
    tauri::async_runtime::spawn_blocking(move || {
        earbuds
            .lock()
            .set_equalizer(preset_id, bands)
            .map_err(|e| e.to_string())
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn set_button_action(
    state: State<'_, AppState>,
    side: u8,
    button_id: u8,
    action_id: u8,
) -> Result<EarbudState, String> {
    let earbuds = state.earbuds.clone();
    tauri::async_runtime::spawn_blocking(move || {
        earbuds
            .lock()
            .set_button_action(side, button_id, action_id)
            .map_err(|e| e.to_string())
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn reset_buttons(state: State<'_, AppState>) -> Result<EarbudState, String> {
    let earbuds = state.earbuds.clone();
    tauri::async_runtime::spawn_blocking(move || {
        earbuds.lock().reset_buttons().map_err(|e| e.to_string())
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn set_touch_lock(state: State<'_, AppState>, enabled: bool) -> Result<EarbudState, String> {
    let earbuds = state.earbuds.clone();
    tauri::async_runtime::spawn_blocking(move || {
        earbuds.lock().set_touch_lock(enabled).map_err(|e| e.to_string())
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
fn get_app_settings(state: State<'_, AppState>) -> AppSettings {
    state.app_settings.lock().clone()
}

#[tauri::command]
async fn save_app_settings(
    state: State<'_, AppState>,
    mut new_settings: AppSettings,
) -> Result<AppSettings, String> {
    let update_autostart = {
        let prev = state.app_settings.lock();
        new_settings.last_device = prev.last_device.clone();
        prev.open_with_windows != new_settings.open_with_windows
            || (new_settings.open_with_windows && prev.start_minimized != new_settings.start_minimized)
    };

    let to_save = new_settings.clone();
    tauri::async_runtime::spawn_blocking(move || settings::save_settings(&to_save, update_autostart))
        .await
        .map_err(|e| e.to_string())??;

    *state.app_settings.lock() = new_settings.clone();
    Ok(new_settings)
}

#[tauri::command]
async fn check_for_updates() -> Result<updater::UpdateInfo, String> {
    tauri::async_runtime::spawn_blocking(updater::check_for_updates)
        .await
        .map_err(|e| e.to_string())?
}

#[tauri::command]
fn open_release_url(url: String) -> Result<(), String> {
    updater::open_release_url(&url)
}

#[tauri::command]
fn run_driver_installer(app: AppHandle, action: String) -> Result<(), String> {
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        use std::process::Command;
        const CREATE_NO_WINDOW: u32 = 0x0800_0000;

        let action_arg = if action == "Uninstall" { "Uninstall" } else { "Install" };
        let res_dir = app
            .path()
            .resource_dir()
            .map_err(|e| format!("Could not locate app resources: {e}"))?;
        let script = res_dir.join("driver").join("install_ldac_driver.ps1");
        if !script.exists() {
            return Err(format!(
                "Driver installer script not found at {}",
                script.display()
            ));
        }

        // Strip Windows extended-length \\?\ prefix which PowerShell -File rejects
        let clean_path = script
            .to_string_lossy()
            .trim_start_matches(r"\\?\")
            .to_string();

        // Launch PowerShell with UAC RunAs elevation using a single properly-quoted ArgumentList string
        let ps_cmd = format!(
            "$p = '{}'; Start-Process powershell.exe -Verb RunAs -ArgumentList (\"-NoProfile -ExecutionPolicy Bypass -File `\"$p`\" -Action {}\")",
            clean_path.replace('\'', "''"),
            action_arg
        );
        Command::new("powershell.exe")
            .args(["-NoProfile", "-ExecutionPolicy", "Bypass", "-Command", &ps_cmd])
            .creation_flags(CREATE_NO_WINDOW)
            .spawn()
            .map_err(|e| format!("Failed to launch UAC driver installer: {e}"))?;
        Ok(())
    }
    #[cfg(not(windows))]
    {
        let _ = (app, action);
        Err("LDAC kernel driver is Windows-only".to_string())
    }
}

#[derive(serde::Serialize)]
struct DongleStatus {
    dongle_found: bool,
    streaming: bool,
    message: String,
}

#[cfg(windows)]
fn resolve_bridge_exe(app: &AppHandle) -> Result<String, String> {
    let res_dir = app
        .path()
        .resource_dir()
        .map_err(|e| format!("Could not locate app resources: {e}"))?;
    let exe = res_dir.join("bridge").join("soundcore-ldac-bridge.exe");
    if !exe.exists() {
        return Err(format!("LDAC dongle bridge not found at {}", exe.display()));
    }
    Ok(exe.to_string_lossy().trim_start_matches(r"\\?\").to_string())
}

#[tauri::command]
async fn probe_ldac_dongle(app: AppHandle, state: State<'_, AppState>) -> Result<DongleStatus, String> {
    let streaming = state
        .dongle_bridge
        .lock()
        .as_mut()
        .is_some_and(|s| s.child.try_wait().ok().flatten().is_none());
    let last_log = state.dongle_last_log.lock().clone();
    if streaming {
        return Ok(DongleStatus {
            dongle_found: true,
            streaming: true,
            message: last_log.unwrap_or_else(|| "Streaming LDAC via USB Bluetooth dongle".to_string()),
        });
    }
    #[cfg(windows)]
    {
        let exe = resolve_bridge_exe(&app)?;
        tauri::async_runtime::spawn_blocking(move || {
            use std::os::windows::process::CommandExt;
            use std::process::Command;
            const CREATE_NO_WINDOW: u32 = 0x0800_0000;
            let out = Command::new(&exe)
                .arg("--probe")
                .creation_flags(CREATE_NO_WINDOW)
                .output()
                .map_err(|e| e.to_string())?;
            let json: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap_or_default();
            let base_msg = json["message"]
                .as_str()
                .unwrap_or("No WinUSB Bluetooth dongle detected")
                .to_string();
            let message = match last_log {
                Some(log) if !log.is_empty() => format!("{base_msg} · {log}"),
                _ => base_msg,
            };
            Ok(DongleStatus {
                dongle_found: json["dongle_found"].as_bool().unwrap_or(false),
                streaming,
                message,
            })
        })
        .await
        .map_err(|e| e.to_string())?
    }
    #[cfg(not(windows))]
    {
        let _ = app;
        Ok(DongleStatus {
            dongle_found: false,
            streaming,
            message: "USB Dongle LDAC Bridge is Windows-only".to_string(),
        })
    }
}

#[tauri::command]
fn start_ldac_dongle(
    app: AppHandle,
    state: State<'_, AppState>,
    mac: String,
    quality: String,
    sample_rate_hz: u32,
) -> Result<DongleStatus, String> {
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        use std::process::Command;
        const CREATE_NO_WINDOW: u32 = 0x0800_0000;

        let target_mac = if mac.is_empty() || mac == "--" || !mac.contains(':') {
            state.app_settings.lock().last_device.clone()
        } else {
            mac
        };
        if target_mac.is_empty() || target_mac == "--" || !target_mac.contains(':') {
            return Err("Connect your earbuds once first so Soundcore Control remembers their Bluetooth address.".to_string());
        }

        let exe = resolve_bridge_exe(&app)?;
        let mut guard = state.dongle_bridge.lock();
        if let Some(mut old) = guard.take() {
            drop(old.child.stdin.take());
            for _ in 0..10 {
                if old.child.try_wait().ok().flatten().is_some() {
                    break;
                }
                std::thread::sleep(std::time::Duration::from_millis(50));
            }
            let _ = old.child.kill();
            let _ = old.child.wait();
        }
        let (init_vol, init_muted) = *state.dongle_volume.lock();
        let mut child = Command::new(&exe)
            .args([
                "--mac",
                &target_mac,
                "--quality",
                &quality,
                "--rate",
                &sample_rate_hz.to_string(),
                "--vol",
                &init_vol.to_string(),
            ])
            .stdin(std::process::Stdio::piped())
            .stderr(std::process::Stdio::piped())
            .creation_flags(CREATE_NO_WINDOW)
            .spawn()
            .map_err(|e| format!("Failed to start LDAC dongle bridge: {e}"))?;
        if init_muted {
            if let Some(ref mut stdin) = child.stdin {
                use std::io::Write;
                let _ = writeln!(stdin, "MUTE 1");
            }
        }

        let log_slot = state.dongle_last_log.clone();
        *log_slot.lock() = Some("Connecting via USB dongle...".to_string());
        if let Some(stderr) = child.stderr.take() {
            std::thread::spawn(move || {
                use std::io::{BufRead, BufReader};
                for line in BufReader::new(stderr).lines().map_while(Result::ok) {
                    let trimmed = line.trim().to_string();
                    if !trimmed.is_empty() {
                        *log_slot.lock() = Some(trimmed);
                    }
                }
            });
        }
        let (ldac_q, kbps) = match quality.as_str() {
            "sq" => (LdacQuality::Sq660, 660),
            "mq" => (LdacQuality::Mq330, 330),
            "abr" => (LdacQuality::Abr, 660),
            _ => (LdacQuality::Hq990, 990),
        };
        *guard = Some(DongleSession {
            child,
            sample_rate_hz,
            bitrate_kbps: kbps,
            quality: ldac_q,
        });
        Ok(DongleStatus {
            dongle_found: true,
            streaming: true,
            message: format!("Streaming LDAC ({sample_rate_hz} Hz · {kbps} kbps) via USB Bluetooth dongle"),
        })
    }
    #[cfg(not(windows))]
    {
        let _ = (app, state, mac, quality, sample_rate_hz);
        Err("USB Dongle LDAC Bridge is Windows-only".to_string())
    }
}

#[tauri::command]
fn run_dongle_winusb_setup(app: AppHandle, action: String) -> Result<(), String> {
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        use std::process::Command;
        const CREATE_NO_WINDOW: u32 = 0x0800_0000;

        let action_arg = if action == "Uninstall" { "Uninstall" } else { "Install" };
        let res_dir = app
            .path()
            .resource_dir()
            .map_err(|e| format!("Could not locate app resources: {e}"))?;
        let script = res_dir.join("winusb").join("setup_usb_dongle.ps1");
        if !script.exists() {
            return Err(format!(
                "USB dongle WinUSB setup script not found at {}",
                script.display()
            ));
        }

        let clean_path = script
            .to_string_lossy()
            .trim_start_matches(r"\\?\")
            .to_string();

        let ps_cmd = format!(
            "$p = '{}'; Start-Process powershell.exe -Verb RunAs -ArgumentList (\"-NoProfile -ExecutionPolicy Bypass -File `\"$p`\" -Action {}\")",
            clean_path.replace('\'', "''"),
            action_arg
        );
        Command::new("powershell.exe")
            .args(["-NoProfile", "-ExecutionPolicy", "Bypass", "-Command", &ps_cmd])
            .creation_flags(CREATE_NO_WINDOW)
            .spawn()
            .map_err(|e| format!("Failed to launch UAC dongle setup: {e}"))?;
        Ok(())
    }
    #[cfg(not(windows))]
    {
        let _ = (app, action);
        Err("USB dongle WinUSB setup is Windows-only".to_string())
    }
}

#[tauri::command]
fn stop_ldac_dongle(state: State<'_, AppState>) -> DongleStatus {
    if let Some(mut session) = state.dongle_bridge.lock().take() {
        /* Close stdin so soundcore-ldac-bridge exits gracefully and unmutes laptop speakers */
        drop(session.child.stdin.take());
        for _ in 0..12 {
            if session.child.try_wait().ok().flatten().is_some() {
                break;
            }
            std::thread::sleep(std::time::Duration::from_millis(50));
        }
        let _ = session.child.kill();
        let _ = session.child.wait();
    }
    DongleStatus {
        dongle_found: true,
        streaming: false,
        message: "USB Dongle LDAC stream stopped".to_string(),
    }
}

#[tauri::command]
fn get_audio_levels(state: State<'_, AppState>) -> audio_ctrl::AudioLevels {
    let via_dongle = state
        .dongle_bridge
        .lock()
        .as_mut()
        .is_some_and(|s| s.child.try_wait().ok().flatten().is_none());

    let (output_volume, output_muted) = if via_dongle {
        *state.dongle_volume.lock()
    } else {
        audio_ctrl::get_windows_output_level().unwrap_or((100, false))
    };

    let (mic_volume, mic_muted, mic_available) = match audio_ctrl::get_windows_mic_level() {
        Some((v, m)) => (v, m, true),
        None => (100, false, false),
    };

    audio_ctrl::AudioLevels {
        output_volume,
        output_muted,
        mic_volume,
        mic_muted,
        mic_available,
        via_dongle,
    }
}

#[tauri::command]
fn set_output_volume(
    state: State<'_, AppState>,
    volume: u8,
    muted: bool,
) -> audio_ctrl::AudioLevels {
    let pct = volume.min(100);
    let mut guard = state.dongle_bridge.lock();
    let via_dongle = guard
        .as_mut()
        .is_some_and(|s| s.child.try_wait().ok().flatten().is_none());

    if via_dongle {
        *state.dongle_volume.lock() = (pct, muted);
        if let Some(session) = guard.as_mut() {
            if let Some(ref mut stdin) = session.child.stdin {
                use std::io::Write;
                let _ = writeln!(stdin, "VOL {pct}");
                let _ = writeln!(stdin, "MUTE {}", u8::from(muted));
                let _ = stdin.flush();
            }
        }
    } else {
        let _ = audio_ctrl::set_windows_output_level(pct, muted);
    }
    drop(guard);

    let (mic_volume, mic_muted, mic_available) = match audio_ctrl::get_windows_mic_level() {
        Some((v, m)) => (v, m, true),
        None => (100, false, false),
    };
    audio_ctrl::AudioLevels {
        output_volume: pct,
        output_muted: muted,
        mic_volume,
        mic_muted,
        mic_available,
        via_dongle,
    }
}

#[tauri::command]
fn set_mic_volume(
    state: State<'_, AppState>,
    volume: u8,
    muted: bool,
) -> audio_ctrl::AudioLevels {
    let pct = volume.min(100);
    let mic = audio_ctrl::set_windows_mic_level(pct, muted);
    let via_dongle = state
        .dongle_bridge
        .lock()
        .as_mut()
        .is_some_and(|s| s.child.try_wait().ok().flatten().is_none());
    let (output_volume, output_muted) = if via_dongle {
        *state.dongle_volume.lock()
    } else {
        audio_ctrl::get_windows_output_level().unwrap_or((100, false))
    };
    let (mic_volume, mic_muted, mic_available) = match mic {
        Some((v, m)) => (v, m, true),
        None => (pct, muted, false),
    };
    audio_ctrl::AudioLevels {
        output_volume,
        output_muted,
        mic_volume,
        mic_muted,
        mic_available,
        via_dongle,
    }
}

#[tauri::command]
fn open_main_window(app: AppHandle) {
    panel::hide(&app);
    show_main_window(&app);
}

#[tauri::command]
fn hide_panel(app: AppHandle) {
    panel::hide(&app);
}

/// The panel reports the height of its content so the window always fits it.
#[tauri::command]
fn resize_panel(app: AppHandle, height: f64) -> Result<(), String> {
    panel::resize(&app, height).map_err(|e| e.to_string())
}

fn show_main_window(app: &AppHandle) {
    if let Some(win) = app.get_webview_window("main") {
        let _ = win.show();
        let _ = win.unminimize();
        let _ = win.set_focus();
    }
}

/// Menu events arrive on the main thread, which must stay free: talking to the earbuds takes a
/// moment, and on macOS the answers arrive on that same thread.
fn with_earbuds(app: &AppHandle, action: impl FnOnce(&mut EarbudClient) + Send + 'static) {
    let earbuds = app.state::<AppState>().earbuds.clone();
    tauri::async_runtime::spawn_blocking(move || action(&mut earbuds.lock()));
}

fn set_ambient_sound(app: &AppHandle, mode: protocol::AmbientSoundMode) {
    with_earbuds(app, move |client| {
        let mut modes = client.state.sound_modes;
        modes.ambient_sound_mode = mode;
        let _ = client.set_sound_modes(modes);
    });
}

/// Everything outside the web pages that names the earbuds or depends on them.
fn show_connection(app: &AppHandle, state: &EarbudState) {
    if let Some(tray) = app.tray_by_id(TRAY_ID) {
        let _ = tray.set_tooltip(Some(tray_tooltip(state)));
    }
    if let Some(item) = app.try_state::<GameModeItem>() {
        let _ = item.0.set_enabled(state.model.has_game_mode());
    }
    if let Some(win) = app.get_webview_window("main") {
        let title = window_title(state);
        if win.title().is_ok_and(|shown| shown != title) {
            let _ = win.set_title(&title);
        }
    }
}

fn window_title(_state: &EarbudState) -> String {
    "Soundcore Control".to_string()
}

fn tray_tooltip(state: &EarbudState) -> String {
    if !state.connected {
        return "Not connected".to_string();
    }
    let steps = state.battery_steps.max(1);
    let pct = |level: u8| u32::from(level.min(steps)) * 100 / u32::from(steps);
    if state.model.is_headphones() {
        return format!("{}: {}%", state.model.label(), pct(state.battery_left));
    }
    format!(
        "{}: left {}%, right {}%, case {}%",
        state.model.label(),
        pct(state.battery_left),
        pct(state.battery_right),
        pct(state.battery_case)
    )
}

#[cfg_attr(mobile, tauri::mobile_entry_point)]
pub fn run() {
    let initial_settings = settings::load_settings();
    let launch_minimized =
        std::env::args().any(|a| a == "--minimized") || initial_settings.start_minimized;

    tauri::Builder::default()
        .manage(AppState {
            earbuds: std::sync::Arc::new(Mutex::new(EarbudClient::default())),
            app_settings: Mutex::new(initial_settings),
            auto_connect_paused_until: Mutex::new(None),
            dongle_bridge: Mutex::new(None),
            dongle_last_log: std::sync::Arc::new(Mutex::new(None)),
            dongle_volume: Mutex::new((100, false)),
        })
        .manage(panel::PanelState::default())
        .on_window_event(|window, event| {
            let is_panel = window.label() == panel::LABEL;
            match event {
                WindowEvent::CloseRequested { api, .. } if is_panel => {
                    api.prevent_close();
                    panel::hide(window.app_handle());
                }
                WindowEvent::CloseRequested { api, .. } => {
                    let st = window.state::<AppState>();
                    let keep_running = st.app_settings.lock().minimize_to_tray;
                    if keep_running {
                        api.prevent_close();
                        let _ = window.hide();
                    } else {
                        // The hidden panel is still a window, so closing this one is not enough.
                        window.app_handle().exit(0);
                    }
                }
                WindowEvent::Focused(false) if is_panel => panel::hide(window.app_handle()),
                _ => {}
            }
        })
        .setup(move |app| {
            if launch_minimized {
                if let Some(win) = app.get_webview_window("main") {
                    let _ = win.hide();
                }
            }
            panel::create(app.handle())?;

            let show_i = MenuItem::with_id(app, "show", "Open Control Center", true, None::<&str>)?;
            let anc_i = MenuItem::with_id(app, "anc", "Mode: Noise Cancellation", true, None::<&str>)?;
            let trans_i = MenuItem::with_id(app, "trans", "Mode: Transparency", true, None::<&str>)?;
            let norm_i = MenuItem::with_id(app, "normal", "Mode: Normal", true, None::<&str>)?;
            let game_i = MenuItem::with_id(app, "game", "Toggle Game Mode", true, None::<&str>)?;
            app.manage(GameModeItem(game_i.clone()));
            let quit_i = MenuItem::with_id(app, "quit", "Quit", true, None::<&str>)?;

            let menu = Menu::with_items(
                app,
                &[&show_i, &anc_i, &trans_i, &norm_i, &game_i, &quit_i],
            )?;

            let tray = TrayIconBuilder::with_id(TRAY_ID);
            // The macOS menu bar draws icons in its own colour, so it gets the plain mark.
            #[cfg(target_os = "macos")]
            let tray = tray.icon_templated(tauri::include_image!("icons/menubar.png"));
            #[cfg(not(target_os = "macos"))]
            let tray = tray.icon(tauri::include_image!("icons/tray.png"));
            let _tray = tray
                .tooltip("Soundcore Control")
                .menu(&menu)
                .show_menu_on_left_click(false)
                .on_tray_icon_event(|tray, event| {
                    if let TrayIconEvent::Click {
                        button: MouseButton::Left,
                        button_state: MouseButtonState::Up,
                        rect,
                        ..
                    } = event
                    {
                        let pos = rect.position.to_physical::<f64>(1.0);
                        let size = rect.size.to_physical::<f64>(1.0);
                        let centre = (pos.x + size.width / 2.0, pos.y + size.height / 2.0);
                        panel::toggle(tray.app_handle(), centre);
                    }
                })
                .on_menu_event(|app, event| match event.id.as_ref() {
                    "show" => show_main_window(app),
                    "anc" => set_ambient_sound(app, protocol::AmbientSoundMode::NoiseCanceling),
                    "trans" => set_ambient_sound(app, protocol::AmbientSoundMode::Transparency),
                    "normal" => set_ambient_sound(app, protocol::AmbientSoundMode::Normal),
                    "game" => with_earbuds(app, |client| {
                        let next = !client.state.gaming_mode;
                        let _ = client.set_gaming_mode(next);
                    }),
                    "quit" => {
                        app.exit(0);
                    }
                    _ => {}
                })
                .build(app)?;

            let handle = app.handle().clone();
            std::thread::spawn(move || follow_devices(handle));
            Ok(())
        })
        .invoke_handler(tauri::generate_handler![
            connect_earbuds,
            list_devices,
            disconnect_earbuds,
            refresh_earbud_state,
            set_sound_modes,
            set_gaming_mode,
            set_ldac_mode,
            set_driver_codec,
            get_driver_status,
            set_surround_sound,
            set_touch_lock,
            check_connection,
            set_equalizer,
            set_button_action,
            reset_buttons,
            get_app_settings,
            save_app_settings,
            open_main_window,
            hide_panel,
            resize_panel,
            check_for_updates,
            open_release_url,
            run_driver_installer,
            probe_ldac_dongle,
            start_ldac_dongle,
            stop_ldac_dongle,
            run_dongle_winusb_setup,
            get_audio_levels,
            set_output_volume,
            set_mic_volume,
        ])
        .build(tauri::generate_context!())
        .expect("error while running Soundcore Control")
        .run(|_app, _event| {
            // Clicking the Dock icon brings back a window that was closed to the menu bar.
            #[cfg(target_os = "macos")]
            if let tauri::RunEvent::Reopen { .. } = _event {
                show_main_window(_app);
            }
        });
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn title_is_always_soundcore_control() {
        let mut state = EarbudState {
            model: protocol::Model::R60iNc,
            ..EarbudState::default()
        };
        assert_eq!(window_title(&state), "Soundcore Control");
        state.connected = true;
        assert_eq!(window_title(&state), "Soundcore Control");
        state.model = protocol::Model::Liberty4Nc;
        assert_eq!(window_title(&state), "Soundcore Control");
    }

    #[test]
    fn tooltip_shows_battery_only_when_connected() {
        let mut state = EarbudState::default();
        state.battery_left = 4;
        state.battery_right = 5;
        state.battery_case = 1;

        state.connected = false;
        assert_eq!(tray_tooltip(&state), "Not connected");

        state.connected = true;
        assert_eq!(
            tray_tooltip(&state),
            "Liberty 4 NC: left 80%, right 100%, case 20%"
        );

        state.model = protocol::Model::R60iNc;
        state.battery_steps = state.model.battery_steps();
        assert_eq!(
            tray_tooltip(&state),
            "R60i NC: left 40%, right 50%, case 10%"
        );
    }
}

use serde::{Deserialize, Serialize};
use std::fs;
use std::path::PathBuf;

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct AppSettings {
    pub open_with_windows: bool,
    pub start_minimized: bool,
    pub minimize_to_tray: bool,
    pub auto_connect: bool,
}

impl Default for AppSettings {
    fn default() -> Self {
        Self {
            open_with_windows: false,
            start_minimized: false,
            minimize_to_tray: true,
            auto_connect: true,
        }
    }
}

fn settings_file_path() -> PathBuf {
    let base = std::env::var("APPDATA")
        .map(PathBuf::from)
        .unwrap_or_else(|_| PathBuf::from("."));
    base.join("Liberty4NCControl").join("settings.json")
}

pub fn load_settings() -> AppSettings {
    let path = settings_file_path();
    let mut settings = fs::read_to_string(&path)
        .ok()
        .and_then(|s| serde_json::from_str::<AppSettings>(&s).ok())
        .unwrap_or_default();

    // Sync open_with_windows with actual Windows Registry Run key
    settings.open_with_windows = is_windows_autostart_enabled();
    settings
}

pub fn save_settings(settings: &AppSettings) -> Result<(), String> {
    set_windows_autostart(settings.open_with_windows, settings.start_minimized)?;

    let path = settings_file_path();
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent).map_err(|e| e.to_string())?;
    }
    let json = serde_json::to_string_pretty(settings).map_err(|e| e.to_string())?;
    fs::write(&path, json).map_err(|e| e.to_string())?;
    Ok(())
}

#[cfg(windows)]
fn is_windows_autostart_enabled() -> bool {
    use std::process::Command;
    Command::new("reg")
        .args([
            "query",
            r"HKCU\Software\Microsoft\Windows\CurrentVersion\Run",
            "/v",
            "Liberty4NCControl",
        ])
        .output()
        .map(|o| o.status.success())
        .unwrap_or(false)
}

#[cfg(not(windows))]
fn is_windows_autostart_enabled() -> bool {
    false
}

#[cfg(windows)]
fn set_windows_autostart(enabled: bool, start_minimized: bool) -> Result<(), String> {
    use std::process::Command;
    const RUN_KEY: &str = r"HKCU\Software\Microsoft\Windows\CurrentVersion\Run";
    const VALUE_NAME: &str = "Liberty4NCControl";

    if enabled {
        let exe = std::env::current_exe().map_err(|e| e.to_string())?;
        let cmd_val = if start_minimized {
            format!("\"{}\" --minimized", exe.display())
        } else {
            format!("\"{}\"", exe.display())
        };
        let out = Command::new("reg")
            .args(["add", RUN_KEY, "/v", VALUE_NAME, "/t", "REG_SZ", "/d", &cmd_val, "/f"])
            .output()
            .map_err(|e| e.to_string())?;
        if !out.status.success() {
            return Err(String::from_utf8_lossy(&out.stderr).to_string());
        }
    } else {
        let _ = Command::new("reg")
            .args(["delete", RUN_KEY, "/v", VALUE_NAME, "/f"])
            .output();
    }
    Ok(())
}

#[cfg(not(windows))]
fn set_windows_autostart(_enabled: bool, _start_minimized: bool) -> Result<(), String> {
    Ok(())
}

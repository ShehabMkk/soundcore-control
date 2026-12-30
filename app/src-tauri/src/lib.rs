pub mod bluetooth;
pub mod driver_ipc;
pub mod protocol;
pub mod settings;

use bluetooth::EarbudClient;
use driver_ipc::{CodecType, DriverStatus, LdacQuality};
use parking_lot::Mutex;
use protocol::{EarbudState, SoundModes};
use settings::AppSettings;
use tauri::{
    menu::{Menu, MenuItem},
    tray::TrayIconBuilder,
    Manager, State, WindowEvent,
};

struct AppState {
    earbuds: std::sync::Arc<Mutex<EarbudClient>>,
    app_settings: Mutex<AppSettings>,
}

#[tauri::command]
async fn connect_earbuds(state: State<'_, AppState>) -> Result<EarbudState, String> {
    let earbuds = state.earbuds.clone();
    tauri::async_runtime::spawn_blocking(move || earbuds.lock().connect().map_err(|e| e.to_string()))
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
fn get_driver_status() -> DriverStatus {
    driver_ipc::get_driver_status()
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
async fn check_connection(state: State<'_, AppState>) -> Result<EarbudState, String> {
    let earbuds = state.earbuds.clone();
    tauri::async_runtime::spawn_blocking(move || Ok(earbuds.lock().check_connection()))
        .await
        .map_err(|e| e.to_string())?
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
fn save_app_settings(
    state: State<'_, AppState>,
    new_settings: AppSettings,
) -> Result<AppSettings, String> {
    settings::save_settings(&new_settings)?;
    *state.app_settings.lock() = new_settings.clone();
    Ok(new_settings)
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
        })
        .on_window_event(|window, event| {
            if let WindowEvent::CloseRequested { api, .. } = event {
                let st = window.state::<AppState>();
                if st.app_settings.lock().minimize_to_tray {
                    api.prevent_close();
                    let _ = window.hide();
                }
            }
        })
        .setup(move |app| {
            if launch_minimized {
                if let Some(win) = app.get_webview_window("main") {
                    let _ = win.hide();
                }
            }
            let show_i = MenuItem::with_id(app, "show", "Open Control Center", true, None::<&str>)?;
            let anc_i = MenuItem::with_id(app, "anc", "Mode: Noise Cancellation", true, None::<&str>)?;
            let trans_i = MenuItem::with_id(app, "trans", "Mode: Transparency", true, None::<&str>)?;
            let norm_i = MenuItem::with_id(app, "normal", "Mode: Normal", true, None::<&str>)?;
            let game_i = MenuItem::with_id(app, "game", "Toggle Game Mode", true, None::<&str>)?;
            let quit_i = MenuItem::with_id(app, "quit", "Quit", true, None::<&str>)?;

            let menu = Menu::with_items(
                app,
                &[&show_i, &anc_i, &trans_i, &norm_i, &game_i, &quit_i],
            )?;

            let _tray = TrayIconBuilder::new()
                .menu(&menu)
                .on_menu_event(|app, event| match event.id.as_ref() {
                    "show" => {
                        if let Some(win) = app.get_webview_window("main") {
                            let _ = win.show();
                            let _ = win.set_focus();
                        }
                    }
                    "anc" | "trans" | "normal" => {
                        let st = app.state::<AppState>();
                        let mut client = st.earbuds.lock();
                        let mut modes = client.state.sound_modes;
                        modes.ambient_sound_mode = match event.id.as_ref() {
                            "anc" => protocol::AmbientSoundMode::NoiseCanceling,
                            "trans" => protocol::AmbientSoundMode::Transparency,
                            _ => protocol::AmbientSoundMode::Normal,
                        };
                        let _ = client.set_sound_modes(modes);
                    }
                    "game" => {
                        let st = app.state::<AppState>();
                        let mut client = st.earbuds.lock();
                        let next = !client.state.gaming_mode;
                        let _ = client.set_gaming_mode(next);
                    }
                    "quit" => {
                        app.exit(0);
                    }
                    _ => {}
                })
                .build(app)?;

            Ok(())
        })
        .invoke_handler(tauri::generate_handler![
            connect_earbuds,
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
        ])
        .run(tauri::generate_context!())
        .expect("error while running Liberty 4 NC Control Center");
}

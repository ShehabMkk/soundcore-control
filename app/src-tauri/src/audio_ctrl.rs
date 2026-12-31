use serde::{Deserialize, Serialize};

#[derive(Debug, Clone, Copy, Serialize, Deserialize)]
pub struct AudioLevels {
    pub output_volume: u8,
    pub output_muted: bool,
    pub mic_volume: u8,
    pub mic_muted: bool,
    pub mic_available: bool,
    pub via_dongle: bool,
}

impl Default for AudioLevels {
    fn default() -> Self {
        Self {
            output_volume: 100,
            output_muted: false,
            mic_volume: 100,
            mic_muted: false,
            mic_available: false,
            via_dongle: false,
        }
    }
}

#[cfg(windows)]
mod win_audio {
    use windows::Win32::Media::Audio::Endpoints::IAudioEndpointVolume;
    use windows::Win32::Media::Audio::{
        eCapture, eConsole, eRender, EDataFlow, IMMDeviceEnumerator, MMDeviceEnumerator,
    };
    use windows::Win32::System::Com::{
        CoCreateInstance, CoInitializeEx, CoUninitialize, CLSCTX_ALL, COINIT_MULTITHREADED,
    };

    fn with_endpoint<T, F>(flow: EDataFlow, f: F) -> Option<T>
    where
        F: FnOnce(&IAudioEndpointVolume) -> Option<T>,
    {
        unsafe {
            let hr = CoInitializeEx(None, COINIT_MULTITHREADED);
            let should_uninit = hr.is_ok();
            let result = (|| {
                let enumerator: IMMDeviceEnumerator =
                    CoCreateInstance(&MMDeviceEnumerator, None, CLSCTX_ALL).ok()?;
                let device = enumerator.GetDefaultAudioEndpoint(flow, eConsole).ok()?;
                let vol: IAudioEndpointVolume = device.Activate(CLSCTX_ALL, None).ok()?;
                f(&vol)
            })();
            if should_uninit {
                CoUninitialize();
            }
            result
        }
    }

    pub fn get_endpoint_level(is_mic: bool) -> Option<(u8, bool)> {
        let flow = if is_mic { eCapture } else { eRender };
        with_endpoint(flow, |vol| unsafe {
            let scalar = vol.GetMasterVolumeLevelScalar().ok()?;
            let muted = vol.GetMute().ok()?.as_bool();
            let pct = (scalar * 100.0).round().clamp(0.0, 100.0) as u8;
            Some((pct, muted))
        })
    }

    pub fn set_endpoint_level(is_mic: bool, volume: u8, muted: bool) -> Option<(u8, bool)> {
        let flow = if is_mic { eCapture } else { eRender };
        let pct = volume.min(100);
        with_endpoint(flow, |vol| unsafe {
            let _ = vol.SetMasterVolumeLevelScalar(pct as f32 / 100.0, std::ptr::null());
            let _ = vol.SetMute(muted, std::ptr::null());
            Some((pct, muted))
        })
    }
}

pub fn get_windows_output_level() -> Option<(u8, bool)> {
    #[cfg(windows)]
    {
        win_audio::get_endpoint_level(false)
    }
    #[cfg(not(windows))]
    {
        None
    }
}

pub fn set_windows_output_level(volume: u8, muted: bool) -> Option<(u8, bool)> {
    #[cfg(windows)]
    {
        win_audio::set_endpoint_level(false, volume, muted)
    }
    #[cfg(not(windows))]
    {
        let _ = (volume, muted);
        None
    }
}

pub fn get_windows_mic_level() -> Option<(u8, bool)> {
    #[cfg(windows)]
    {
        win_audio::get_endpoint_level(true)
    }
    #[cfg(not(windows))]
    {
        None
    }
}

pub fn set_windows_mic_level(volume: u8, muted: bool) -> Option<(u8, bool)> {
    #[cfg(windows)]
    {
        win_audio::set_endpoint_level(true, volume, muted)
    }
    #[cfg(not(windows))]
    {
        let _ = (volume, muted);
        None
    }
}

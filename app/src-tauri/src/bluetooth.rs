use crate::protocol::{
    self, EarbudState, InboundPacket, SoundModes, CMD_REQUEST_LDAC, CMD_REQUEST_STATE,
};
use thiserror::Error;

#[derive(Debug, Error)]
pub enum BluetoothError {
    #[error("soundcore Liberty 4 NC not found among paired Bluetooth devices")]
    DeviceNotFound,
    #[error("Liberty 4 NC RFCOMM control service not found (make sure earbuds are out of the case and connected)")]
    ServiceNotFound,
    #[error("failed to connect to Liberty 4 NC RFCOMM service: {0}")]
    ConnectFailed(String),
    #[error("RFCOMM I/O error: {0}")]
    IoError(String),
    #[error("not connected to earbuds")]
    NotConnected,
    #[error("protocol error: {0}")]
    Protocol(#[from] protocol::ProtocolError),
}

#[cfg(windows)]
mod winrt_rfcomm {
    use super::*;
    use std::mem::{size_of, zeroed};
    use windows::core::GUID;
    use windows::Devices::Bluetooth::Rfcomm::RfcommServiceId;
    use windows::Devices::Bluetooth::{
        BluetoothCacheMode, BluetoothConnectionStatus, BluetoothDevice,
    };
    use windows::Networking::Sockets::{SocketProtectionLevel, StreamSocket};
    use windows::Storage::Streams::{DataReader, DataWriter, InputStreamOptions};
    use windows_sys::Win32::Devices::Bluetooth::{
        BluetoothFindDeviceClose, BluetoothFindFirstDevice, BluetoothFindNextDevice,
        BLUETOOTH_DEVICE_INFO, BLUETOOTH_DEVICE_SEARCH_PARAMS,
    };

    /// {0CF12D31-FAC3-4553-BD80-D6832E7B3947} (Soundcore Liberty 4 NC / A3947)
    const A3947_GUID: GUID = GUID::from_values(
        0x0CF12D31,
        0xFAC3,
        0x4553,
        [0xBD, 0x80, 0xD6, 0x83, 0x2E, 0x7B, 0x39, 0x47],
    );

    pub struct RfcommConnection {
        device: BluetoothDevice,
        socket: StreamSocket,
        reader: DataReader,
        writer: DataWriter,
        pub bt_addr: u64,
        pub device_name: String,
    }

    // StreamSocket/DataReader/DataWriter are agile WinRT objects safe to move across threads
    unsafe impl Send for RfcommConnection {}

    impl Drop for RfcommConnection {
        fn drop(&mut self) {
            let _ = self.socket.Close();
        }
    }

    pub fn format_bt_addr(addr: u64) -> String {
        format!(
            "{:02X}:{:02X}:{:02X}:{:02X}:{:02X}:{:02X}",
            (addr >> 40) & 0xFF,
            (addr >> 32) & 0xFF,
            (addr >> 24) & 0xFF,
            (addr >> 16) & 0xFF,
            (addr >> 8) & 0xFF,
            addr & 0xFF
        )
    }

    /// Find paired Soundcore Liberty 4 NC using Windows Bluetooth APIs
    pub fn find_liberty_4_nc() -> Result<(u64, String), BluetoothError> {
        unsafe {
            let mut search_params: BLUETOOTH_DEVICE_SEARCH_PARAMS = zeroed();
            search_params.dwSize = size_of::<BLUETOOTH_DEVICE_SEARCH_PARAMS>() as u32;
            search_params.fReturnAuthenticated = 1;
            search_params.fReturnRemembered = 1;
            search_params.fReturnConnected = 1;
            search_params.fReturnUnknown = 0;
            search_params.fIssueInquiry = 0;
            search_params.cTimeoutMultiplier = 1;

            let mut dev_info: BLUETOOTH_DEVICE_INFO = zeroed();
            dev_info.dwSize = size_of::<BLUETOOTH_DEVICE_INFO>() as u32;

            let handle = BluetoothFindFirstDevice(&search_params, &mut dev_info);
            if handle.is_null() {
                return Err(BluetoothError::DeviceNotFound);
            }

            let mut found = None;
            loop {
                let name_len = dev_info
                    .szName
                    .iter()
                    .position(|&c| c == 0)
                    .unwrap_or(dev_info.szName.len());
                let name = String::from_utf16_lossy(&dev_info.szName[..name_len]);
                let lower = name.to_lowercase();
                if lower.contains("liberty 4 nc") || lower.contains("a3947") {
                    found = Some((dev_info.Address.Anonymous.ullLong, name));
                    break;
                }
                if BluetoothFindNextDevice(handle, &mut dev_info) == 0 {
                    break;
                }
            }
            BluetoothFindDeviceClose(handle);
            found.ok_or(BluetoothError::DeviceNotFound)
        }
    }

    impl RfcommConnection {
        pub fn connect_liberty_4_nc() -> Result<Self, BluetoothError> {
            let (bt_addr, device_name) = find_liberty_4_nc()?;

            let device = BluetoothDevice::FromBluetoothAddressAsync(bt_addr)
                .map_err(|e| BluetoothError::ConnectFailed(e.to_string()))?
                .join()
                .map_err(|e| BluetoothError::ConnectFailed(e.to_string()))?;

            let service_id = RfcommServiceId::FromUuid(A3947_GUID)
                .map_err(|e| BluetoothError::ConnectFailed(e.to_string()))?;

            // Try Cached first (instant), fall back to Uncached if not found
            let mut services = device
                .GetRfcommServicesForIdWithCacheModeAsync(&service_id, BluetoothCacheMode::Cached)
                .map_err(|e| BluetoothError::ConnectFailed(e.to_string()))?
                .join()
                .map_err(|e| BluetoothError::ConnectFailed(e.to_string()))?
                .Services()
                .map_err(|e| BluetoothError::ConnectFailed(e.to_string()))?;

            if services.Size().unwrap_or(0) == 0 {
                services = device
                    .GetRfcommServicesForIdWithCacheModeAsync(
                        &service_id,
                        BluetoothCacheMode::Uncached,
                    )
                    .map_err(|e| BluetoothError::ConnectFailed(e.to_string()))?
                    .join()
                    .map_err(|e| BluetoothError::ConnectFailed(e.to_string()))?
                    .Services()
                    .map_err(|e| BluetoothError::ConnectFailed(e.to_string()))?;
            }

            if services.Size().unwrap_or(0) == 0 {
                return Err(BluetoothError::ServiceNotFound);
            }

            let service = services
                .GetAt(0)
                .map_err(|e| BluetoothError::ConnectFailed(e.to_string()))?;

            let host_name = service
                .ConnectionHostName()
                .map_err(|e| BluetoothError::ConnectFailed(e.to_string()))?;
            let service_name = service
                .ConnectionServiceName()
                .map_err(|e| BluetoothError::ConnectFailed(e.to_string()))?;

            let socket = StreamSocket::new()
                .map_err(|e| BluetoothError::ConnectFailed(e.to_string()))?;

            socket
                .ConnectWithProtectionLevelAsync(
                    &host_name,
                    &service_name,
                    SocketProtectionLevel::BluetoothEncryptionAllowNullAuthentication,
                )
                .map_err(|e| BluetoothError::ConnectFailed(e.to_string()))?
                .join()
                .map_err(|e| BluetoothError::ConnectFailed(e.to_string()))?;

            let input = socket
                .InputStream()
                .map_err(|e| BluetoothError::ConnectFailed(e.to_string()))?;
            let output = socket
                .OutputStream()
                .map_err(|e| BluetoothError::ConnectFailed(e.to_string()))?;

            let reader = DataReader::CreateDataReader(&input)
                .map_err(|e| BluetoothError::ConnectFailed(e.to_string()))?;
            reader
                .SetInputStreamOptions(InputStreamOptions::Partial)
                .map_err(|e| BluetoothError::ConnectFailed(e.to_string()))?;

            let writer = DataWriter::CreateDataWriter(&output)
                .map_err(|e| BluetoothError::ConnectFailed(e.to_string()))?;

            Ok(Self {
                device,
                socket,
                reader,
                writer,
                bt_addr,
                device_name,
            })
        }

        pub fn is_connected(&self) -> bool {
            self.device
                .ConnectionStatus()
                .map(|s| s == BluetoothConnectionStatus::Connected)
                .unwrap_or(false)
        }

        pub fn send_raw(&self, data: &[u8]) -> Result<(), BluetoothError> {
            self.writer
                .WriteBytes(data)
                .map_err(|e| BluetoothError::IoError(e.to_string()))?;
            self.writer
                .StoreAsync()
                .map_err(|e| BluetoothError::IoError(e.to_string()))?
                .join()
                .map_err(|e| BluetoothError::IoError(e.to_string()))?;
            Ok(())
        }

        pub fn recv_packet(&self) -> Result<InboundPacket, BluetoothError> {
            use std::sync::{
                atomic::{AtomicBool, Ordering},
                Arc,
            };
            use std::time::Duration;

            let mut acc: Vec<u8> = Vec::with_capacity(256);

            // Accumulate RFCOMM chunks with a 3-second timeout per read
            for _ in 0..8 {
                let op = self
                    .reader
                    .LoadAsync(512)
                    .map_err(|e| BluetoothError::IoError(e.to_string()))?;

                let done = Arc::new(AtomicBool::new(false));
                let done_clone = done.clone();
                let op_cancel = op.clone();
                std::thread::spawn(move || {
                    for _ in 0..30 {
                        if done_clone.load(Ordering::Relaxed) {
                            return;
                        }
                        std::thread::sleep(Duration::from_millis(100));
                    }
                    if !done_clone.load(Ordering::Relaxed) {
                        let _ = op_cancel.Cancel();
                    }
                });

                let res = op.join();
                done.store(true, Ordering::Relaxed);

                let loaded = res.map_err(|e| {
                    BluetoothError::IoError(format!("read timed out or aborted: {e}"))
                })?;

                if loaded == 0 {
                    return Err(BluetoothError::IoError(
                        "connection closed by earbuds".to_string(),
                    ));
                }

                let mut chunk = vec![0u8; loaded as usize];
                self.reader
                    .ReadBytes(&mut chunk)
                    .map_err(|e| BluetoothError::IoError(e.to_string()))?;
                eprintln!("[L4NC RFCOMM RX] {} bytes: {:02X?}", chunk.len(), &chunk[..chunk.len().min(32)]);
                acc.extend_from_slice(&chunk);

                // Sync to 09 FF 00 00 00 inbound header if there's leading noise
                if let Some(pos) = acc
                    .windows(5)
                    .position(|w| w == protocol::HEADER_INBOUND)
                {
                    if pos > 0 {
                        acc.drain(..pos);
                    }
                    if acc.len() >= 9 {
                        let total_len = u16::from_le_bytes([acc[7], acc[8]]) as usize;
                        if total_len >= 10 && acc.len() >= total_len {
                            return Ok(protocol::parse_inbound_packet(&acc[..total_len])?);
                        }
                    }
                }
            }

            Err(BluetoothError::IoError(format!(
                "incomplete RFCOMM packet ({} bytes received)",
                acc.len()
            )))
        }

        pub fn send_and_expect(
            &self,
            packet: &[u8],
            expected_cmd: [u8; 2],
        ) -> Result<InboundPacket, BluetoothError> {
            self.send_raw(packet)?;
            for _ in 0..5 {
                let resp = self.recv_packet()?;
                if resp.command == expected_cmd {
                    return Ok(resp);
                }
            }
            Err(BluetoothError::IoError(format!(
                "timed out waiting for response [{:02X}, {:02X}]",
                expected_cmd[0], expected_cmd[1]
            )))
        }
    }
}

#[cfg(windows)]
pub use winrt_rfcomm::{format_bt_addr, RfcommConnection};

pub struct EarbudClient {
    #[cfg(windows)]
    conn: Option<RfcommConnection>,
    pub state: EarbudState,
}

impl Default for EarbudClient {
    fn default() -> Self {
        Self {
            #[cfg(windows)]
            conn: None,
            state: EarbudState::default(),
        }
    }
}

impl EarbudClient {
    pub fn connect(&mut self) -> Result<EarbudState, BluetoothError> {
        #[cfg(windows)]
        {
            let conn = RfcommConnection::connect_liberty_4_nc()?;
            self.state.connected = true;
            self.state.device_name = conn.device_name.clone();
            self.state.bt_address = format_bt_addr(conn.bt_addr);
            self.conn = Some(conn);
            if let Err(e) = self.refresh_state() {
                self.conn = None;
                self.state.connected = false;
                return Err(e);
            }
            Ok(self.state.clone())
        }
        #[cfg(not(windows))]
        {
            Err(BluetoothError::DeviceNotFound)
        }
    }

    pub fn disconnect(&mut self) {
        #[cfg(windows)]
        {
            self.conn = None;
        }
        self.state.connected = false;
    }

    pub fn check_connection(&mut self) -> EarbudState {
        #[cfg(windows)]
        {
            if let Some(conn) = &self.conn {
                if !conn.is_connected() {
                    self.conn = None;
                    self.state.connected = false;
                }
            }
        }
        self.state.clone()
    }

    #[cfg(windows)]
    fn send_checked(&mut self, packet: &[u8]) -> Result<(), BluetoothError> {
        let res = {
            let conn = self.conn.as_ref().ok_or(BluetoothError::NotConnected)?;
            conn.send_raw(packet)
        };
        if res.is_err() {
            // Gracefully transition to Disconnected instead of leaving a dead socket
            self.conn = None;
            self.state.connected = false;
        }
        res
    }

    pub fn refresh_state(&mut self) -> Result<EarbudState, BluetoothError> {
        #[cfg(windows)]
        {
            let res = (|| -> Result<(), BluetoothError> {
                let conn = self.conn.as_ref().ok_or(BluetoothError::NotConnected)?;
                let state_pkt =
                    conn.send_and_expect(&protocol::cmd_request_state(), CMD_REQUEST_STATE)?;
                protocol::parse_a3947_state_body(&state_pkt.body, &mut self.state)?;

                if let Ok(ldac_pkt) =
                    conn.send_and_expect(&protocol::cmd_request_ldac_state(), CMD_REQUEST_LDAC)
                {
                    if let Some(&b) = ldac_pkt.body.first() {
                        self.state.ldac_enabled = b != 0;
                    }
                }
                Ok(())
            })();

            if let Err(e) = res {
                self.conn = None;
                self.state.connected = false;
                return Err(e);
            }
            Ok(self.state.clone())
        }
        #[cfg(not(windows))]
        {
            Err(BluetoothError::NotConnected)
        }
    }

    pub fn set_sound_modes(&mut self, modes: SoundModes) -> Result<EarbudState, BluetoothError> {
        #[cfg(windows)]
        {
            self.send_checked(&protocol::cmd_set_sound_modes(&modes))?;
            self.state.sound_modes = modes;
            Ok(self.state.clone())
        }
        #[cfg(not(windows))]
        {
            let _ = modes;
            Err(BluetoothError::NotConnected)
        }
    }

    pub fn set_gaming_mode(&mut self, enabled: bool) -> Result<EarbudState, BluetoothError> {
        #[cfg(windows)]
        {
            self.send_checked(&protocol::cmd_set_gaming_mode(enabled))?;
            self.state.gaming_mode = enabled;
            Ok(self.state.clone())
        }
        #[cfg(not(windows))]
        {
            let _ = enabled;
            Err(BluetoothError::NotConnected)
        }
    }

    pub fn set_ldac_firmware(&mut self, enabled: bool) -> Result<EarbudState, BluetoothError> {
        #[cfg(windows)]
        {
            self.send_checked(&protocol::cmd_set_ldac(enabled))?;
            self.state.ldac_enabled = enabled;
            if enabled {
                self.state.dual_connections = false;
            }
            // Earbuds reboot Bluetooth briefly when toggling LDAC
            self.conn = None;
            self.state.connected = false;
            Ok(self.state.clone())
        }
        #[cfg(not(windows))]
        {
            let _ = enabled;
            Err(BluetoothError::NotConnected)
        }
    }

    pub fn set_surround_sound(&mut self, enabled: bool) -> Result<EarbudState, BluetoothError> {
        #[cfg(windows)]
        {
            self.send_checked(&protocol::cmd_set_surround_sound(enabled))?;
            self.state.surround_sound = enabled;
            Ok(self.state.clone())
        }
        #[cfg(not(windows))]
        {
            let _ = enabled;
            Err(BluetoothError::NotConnected)
        }
    }

    pub fn set_touch_lock(&mut self, enabled: bool) -> Result<EarbudState, BluetoothError> {
        #[cfg(windows)]
        {
            self.send_checked(&protocol::cmd_set_touch_lock(enabled))?;
            self.state.touch_lock = enabled;
            Ok(self.state.clone())
        }
        #[cfg(not(windows))]
        {
            let _ = enabled;
            Err(BluetoothError::NotConnected)
        }
    }

    pub fn set_equalizer(
        &mut self,
        preset_id: u16,
        bands: [i16; 8],
    ) -> Result<EarbudState, BluetoothError> {
        #[cfg(windows)]
        {
            self.send_checked(&protocol::cmd_set_equalizer(preset_id, &bands))?;
            self.state.eq_preset_id = preset_id;
            self.state.eq_bands = bands;
            Ok(self.state.clone())
        }
        #[cfg(not(windows))]
        {
            let _ = (preset_id, bands);
            Err(BluetoothError::NotConnected)
        }
    }

    pub fn set_button_action(
        &mut self,
        side: u8,
        button_id: u8,
        action_id: u8,
    ) -> Result<EarbudState, BluetoothError> {
        #[cfg(windows)]
        {
            if action_id == 0xFF {
                self.send_checked(&protocol::cmd_set_button_enabled(side, button_id, false))?;
            } else {
                self.send_checked(&protocol::cmd_set_button_enabled(side, button_id, true))?;
                self.send_checked(&protocol::cmd_set_button_action(side, button_id, action_id))?;
            }
            match (side, button_id) {
                (0, 2) => self.state.buttons.left_single = action_id,
                (1, 2) => self.state.buttons.right_single = action_id,
                (0, 0) => self.state.buttons.left_double = action_id,
                (1, 0) => self.state.buttons.right_double = action_id,
                (0, 5) => self.state.buttons.left_triple = action_id,
                (1, 5) => self.state.buttons.right_triple = action_id,
                (0, 1) => self.state.buttons.left_long = action_id,
                (1, 1) => self.state.buttons.right_long = action_id,
                _ => {}
            }
            Ok(self.state.clone())
        }
        #[cfg(not(windows))]
        {
            let _ = (side, button_id, action_id);
            Err(BluetoothError::NotConnected)
        }
    }

    pub fn reset_buttons(&mut self) -> Result<EarbudState, BluetoothError> {
        #[cfg(windows)]
        {
            self.send_checked(&protocol::cmd_reset_buttons())?;
            let _ = self.refresh_state();
            Ok(self.state.clone())
        }
        #[cfg(not(windows))]
        {
            Err(BluetoothError::NotConnected)
        }
    }
}

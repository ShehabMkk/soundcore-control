import { useEffect, useState } from "react";
import { invoke } from "@tauri-apps/api/core";
import {
  Bluetooth,
  Gamepad2,
  Hand,
  Headphones,
  Radio,
  RefreshCw,
  RotateCcw,
  Settings,
  Shield,
  Sliders,
  Sparkles,
  Volume2,
  Wind,
} from "lucide-react";

type TabId = "overview" | "sound" | "controls" | "settings";

interface AppSettings {
  open_with_windows: boolean;
  start_minimized: boolean;
  minimize_to_tray: boolean;
  auto_connect: boolean;
}
type AmbientSoundMode = "NoiseCanceling" | "Transparency" | "Normal";
type NoiseCancelingMode = "Manual" | "Adaptive" | "Transportation";
type TransparencyMode = "FullyTransparent" | "VocalMode";
type TransportationMode = "Plane" | "Train" | "Bus" | "Car";
type CodecType = "None" | "Sbc" | "Aac" | "Ldac";
type LdacQuality = "Hq990" | "Sq660" | "Mq330" | "Abr";

interface SoundModes {
  ambient_sound_mode: AmbientSoundMode;
  noise_canceling_mode: NoiseCancelingMode;
  manual_nc_level: number;
  adaptive_nc_level: number;
  transparency_mode: TransparencyMode;
  wind_noise_reduction: boolean;
  environment_detection: boolean;
  transportation_mode: TransportationMode;
}

interface ButtonMappings {
  left_single: number;
  right_single: number;
  left_double: number;
  right_double: number;
  left_triple: number;
  right_triple: number;
  left_long: number;
  right_long: number;
}

interface EarbudState {
  connected: boolean;
  device_name: string;
  bt_address: string;
  firmware_left: string;
  firmware_right: string;
  serial_number: string;
  battery_left: number;
  battery_right: number;
  battery_case: number;
  charging_left: boolean;
  charging_right: boolean;
  sound_modes: SoundModes;
  gaming_mode: boolean;
  ldac_enabled: boolean;
  surround_sound: boolean;
  sound_leak_compensation: boolean;
  auto_play_pause: boolean;
  touch_lock: boolean;
  dual_connections: boolean;
  eq_preset_id: number;
  eq_bands: number[];
  buttons: ButtonMappings;
}

interface DriverStatus {
  driver_installed: boolean;
  stream_state: string;
  active_codec: CodecType;
  ldac_quality: LdacQuality;
  sample_rate_hz: number;
  bits_per_sample: number;
  bitrate_kbps: number;
  packets_sent: number;
  packets_dropped: number;
}

const EQ_BAND_LABELS = ["100", "200", "400", "800", "1.6K", "3.2K", "6.4K", "12.8K"];

const EQ_PRESETS: { id: number; name: string; bands: number[] }[] = [
  { id: 0x0000, name: "Anker Signature", bands: [0, 0, 0, 0, 0, 0, 0, 0] },
  { id: 0x0002, name: "Bass Booster", bands: [40, 30, 10, 0, 0, 0, 0, 0] },
  { id: 0x0003, name: "Bass Reducer", bands: [-40, -30, -10, 0, 0, 0, 0, 0] },
  { id: 0x0001, name: "Acoustic", bands: [30, 10, 20, 20, 40, 40, 30, 20] },
  { id: 0x0008, name: "Electronic", bands: [30, 20, -20, 20, 10, 20, 30, 30] },
  { id: 0x000a, name: "Hip-Hop", bands: [20, 30, -10, -10, 20, -10, 20, 30] },
  { id: 0x000f, name: "Pop", bands: [-10, 10, 20, 20, 10, -10, -20, -30] },
  { id: 0x0011, name: "Rock", bands: [30, 20, -10, -10, 10, 30, 30, 30] },
  { id: 0x0005, name: "Podcast", bands: [-30, 20, 40, 40, 30, 20, 0, -20] },
  { id: 0x0004, name: "Classical", bands: [30, 30, -20, -20, 0, 20, 30, 40] },
  { id: 0x0009, name: "Flat", bands: [-20, -20, -10, 0, 0, 0, -20, -20] },
  { id: 0x0014, name: "Treble Booster", bands: [-20, -20, -20, -10, 10, 20, 20, 40] },
];

const BUTTON_ACTIONS: { id: number; label: string }[] = [
  { id: 0, label: "Volume +" },
  { id: 1, label: "Volume -" },
  { id: 2, label: "Previous" },
  { id: 3, label: "Next" },
  { id: 4, label: "Ambient Sound" },
  { id: 5, label: "Voice Assistant" },
  { id: 6, label: "Play / Pause" },
  { id: 9, label: "Game Mode" },
  { id: 0xff, label: "Disabled" },
];

const DEFAULT_EARBUD_STATE: EarbudState = {
  connected: false,
  device_name: "soundcore Liberty 4 NC",
  bt_address: "--",
  firmware_left: "--",
  firmware_right: "--",
  serial_number: "--",
  battery_left: 0,
  battery_right: 0,
  battery_case: 0,
  charging_left: false,
  charging_right: false,
  sound_modes: {
    ambient_sound_mode: "NoiseCanceling",
    noise_canceling_mode: "Adaptive",
    manual_nc_level: 5,
    adaptive_nc_level: 5,
    transparency_mode: "FullyTransparent",
    wind_noise_reduction: false,
    environment_detection: true,
    transportation_mode: "Plane",
  },
  gaming_mode: false,
  ldac_enabled: false,
  surround_sound: false,
  sound_leak_compensation: false,
  auto_play_pause: false,
  touch_lock: false,
  dual_connections: false,
  eq_preset_id: 0,
  eq_bands: [0, 0, 0, 0, 0, 0, 0, 0],
  buttons: {
    left_single: 0,
    right_single: 1,
    left_double: 6,
    right_double: 3,
    left_triple: 2,
    right_triple: 5,
    left_long: 4,
    right_long: 4,
  },
};

const DEFAULT_DRIVER_STATUS: DriverStatus = {
  driver_installed: false,
  stream_state: "Checking...",
  active_codec: "Aac",
  ldac_quality: "Hq990",
  sample_rate_hz: 48000,
  bits_per_sample: 16,
  bitrate_kbps: 256,
  packets_sent: 0,
  packets_dropped: 0,
};

export default function App() {
  const [tab, setTab] = useState<TabId>("overview");
  const [earbuds, setEarbuds] = useState<EarbudState>(DEFAULT_EARBUD_STATE);
  const [driver, setDriver] = useState<DriverStatus>(DEFAULT_DRIVER_STATUS);
  const [appSettings, setAppSettings] = useState<AppSettings>({
    open_with_windows: false,
    start_minimized: false,
    minimize_to_tray: true,
    auto_connect: true,
  });
  const [ldacQuality, setLdacQuality] = useState<LdacQuality>("Hq990");
  const [sampleRate, setSampleRate] = useState<number>(96000);
  const [controlSide, setControlSide] = useState<0 | 1>(0);
  const [busy, setBusy] = useState(false);
  const [notice, setNotice] = useState<string | null>(null);
  const [error, setError] = useState<string | null>(null);

  const handleBackendError = (e: unknown) => {
    const msg = String(e);
    if (
      msg.includes("0x800703E3") ||
      msg.includes("0x80072745") ||
      msg.includes("aborted") ||
      msg.includes("closed") ||
      msg.includes("not connected")
    ) {
      setEarbuds((prev) => ({ ...prev, connected: false }));
      setError(null);
      setNotice("Bluetooth disconnected — click Reconnect when your Liberty 4 NC is connected.");
    } else {
      setError(msg);
    }
  };

  const pollStatus = async () => {
    try {
      const status = await invoke<DriverStatus>("get_driver_status");
      setDriver(status);
      const st = await invoke<EarbudState>("check_connection");
      setEarbuds((prev) => {
        if (prev.connected && !st.connected) {
          setNotice("Bluetooth disconnected — click Reconnect to resume control.");
          setError(null);
        }
        return st;
      });
    } catch {
      // ignore in non-tauri preview
    }
  };

  useEffect(() => {
    const init = async () => {
      try {
        const s = await invoke<AppSettings>("get_app_settings");
        setAppSettings(s);
        if (s.auto_connect) {
          const st = await invoke<EarbudState>("connect_earbuds");
          setEarbuds(st);
        }
      } catch {
        // Earbuds may not be connected on launch; ignore cleanly
      }
    };
    init();
    pollStatus();
    const timer = setInterval(pollStatus, 2500);
    return () => clearInterval(timer);
  }, []);

  const updateAppSetting = async (patch: Partial<AppSettings>) => {
    const next = { ...appSettings, ...patch };
    setAppSettings(next);
    try {
      const saved = await invoke<AppSettings>("save_app_settings", {
        newSettings: next,
      });
      setAppSettings(saved);
    } catch (e) {
      setError(String(e));
    }
  };

  const handleConnect = async () => {
    setBusy(true);
    setError(null);
    setNotice(null);
    try {
      const st = await invoke<EarbudState>("connect_earbuds");
      setEarbuds(st);
    } catch (e) {
      handleBackendError(e);
    } finally {
      setBusy(false);
    }
  };

  const handleRefresh = async () => {
    setBusy(true);
    setError(null);
    setNotice(null);
    try {
      const st = await invoke<EarbudState>("refresh_earbud_state");
      setEarbuds(st);
    } catch (e) {
      handleBackendError(e);
    } finally {
      setBusy(false);
    }
  };

  const updateSoundModes = async (patch: Partial<SoundModes>) => {
    const next: SoundModes = { ...earbuds.sound_modes, ...patch };
    setEarbuds((prev) => ({ ...prev, sound_modes: next }));
    try {
      const st = await invoke<EarbudState>("set_sound_modes", { modes: next });
      setEarbuds(st);
    } catch (e) {
      handleBackendError(e);
    }
  };

  const toggleGamingMode = async () => {
    const next = !earbuds.gaming_mode;
    setEarbuds((prev) => ({ ...prev, gaming_mode: next }));
    try {
      const st = await invoke<EarbudState>("set_gaming_mode", { enabled: next });
      setEarbuds(st);
    } catch (e) {
      handleBackendError(e);
    }
  };

  const switchCodec = async (codec: CodecType) => {
    setError(null);
    const wantLdac = codec === "Ldac";
    try {
      if (earbuds.connected && wantLdac !== earbuds.ldac_enabled) {
        const [eb, drv] = await invoke<[EarbudState, DriverStatus]>("set_ldac_mode", {
          enabled: wantLdac,
          quality: ldacQuality,
          sampleRateHz: wantLdac ? sampleRate : 48000,
        });
        setEarbuds(eb);
        setDriver(drv);
        setNotice(
          `Earbuds are restarting Bluetooth to switch to ${
            wantLdac ? "LDAC" : "AAC"
          }. Click Reconnect in a couple seconds.`
        );
      } else {
        const drv = await invoke<DriverStatus>("set_driver_codec", {
          codec,
          quality: ldacQuality,
          sampleRateHz: wantLdac ? sampleRate : 48000,
          bitsPerSample: wantLdac ? 24 : 16,
        });
        setDriver(drv);
      }
    } catch (e) {
      handleBackendError(e);
    }
  };

  const toggleSurround = async () => {
    const next = !earbuds.surround_sound;
    setEarbuds((prev) => ({ ...prev, surround_sound: next }));
    try {
      const st = await invoke<EarbudState>("set_surround_sound", { enabled: next });
      setEarbuds(st);
    } catch (e) {
      handleBackendError(e);
    }
  };

  const toggleTouchLock = async () => {
    const next = !earbuds.touch_lock;
    setEarbuds((prev) => ({ ...prev, touch_lock: next }));
    try {
      const st = await invoke<EarbudState>("set_touch_lock", { enabled: next });
      setEarbuds(st);
    } catch (e) {
      handleBackendError(e);
    }
  };

  const applyEqualizer = async (presetId: number, bands: number[]) => {
    setEarbuds((prev) => ({ ...prev, eq_preset_id: presetId, eq_bands: bands }));
    try {
      const st = await invoke<EarbudState>("set_equalizer", {
        presetId,
        bands,
      });
      setEarbuds(st);
    } catch (e) {
      handleBackendError(e);
    }
  };

  const updateButton = async (buttonId: number, actionId: number) => {
    try {
      const st = await invoke<EarbudState>("set_button_action", {
        side: controlSide,
        buttonId,
        actionId,
      });
      setEarbuds(st);
    } catch (e) {
      handleBackendError(e);
    }
  };

  const handleResetButtons = async () => {
    try {
      const st = await invoke<EarbudState>("reset_buttons");
      setEarbuds(st);
      setNotice("Touch controls reset to factory defaults.");
    } catch (e) {
      handleBackendError(e);
    }
  };

  const pct = (lvl: number) => Math.min(100, lvl * 20);

  return (
    <div className="app">
      <header className="header">
        <div className="brand">
          <div className="brand-icon">
            <Headphones size={22} color="#fff" />
          </div>
          <div>
            <h1>{earbuds.device_name}</h1>
            <p>
              MAC: {earbuds.bt_address || "--"} · FW L:{earbuds.firmware_left} / R:
              {earbuds.firmware_right}
            </p>
          </div>
        </div>
        <div className="header-actions">
          {earbuds.ldac_enabled && (
            <span className="pill ldac">
              <Sparkles size={13} /> HI-RES LDAC
            </span>
          )}
          <span className={`pill ${earbuds.connected ? "online" : ""}`}>
            <Bluetooth size={13} />
            {earbuds.connected ? "Connected" : "Disconnected"}
          </span>
          {earbuds.connected ? (
            <button className="btn" onClick={handleRefresh} disabled={busy}>
              <RefreshCw size={14} /> Refresh
            </button>
          ) : (
            <button className="btn primary" onClick={handleConnect} disabled={busy}>
              <Bluetooth size={14} /> {busy ? "Connecting..." : "Reconnect"}
            </button>
          )}
        </div>
      </header>

      {notice && <div className="info-banner">{notice}</div>}
      {error && <div className="error-banner">{error}</div>}

      {/* Navigation Tabs */}
      <nav className="tabs">
        <button
          className={`tab-btn ${tab === "overview" ? "active" : ""}`}
          onClick={() => setTab("overview")}
        >
          <Shield size={15} /> ANC & Codec
        </button>
        <button
          className={`tab-btn ${tab === "sound" ? "active" : ""}`}
          onClick={() => setTab("sound")}
        >
          <Sliders size={15} /> Sound Effects & EQ
        </button>
        <button
          className={`tab-btn ${tab === "controls" ? "active" : ""}`}
          onClick={() => setTab("controls")}
        >
          <Hand size={15} /> Touch Controls
        </button>
        <button
          className={`tab-btn ${tab === "settings" ? "active" : ""}`}
          onClick={() => setTab("settings")}
        >
          <Settings size={15} /> Settings
        </button>
      </nav>

      {tab === "overview" && (
        <>
          <section className="card">
            <div className="card-title">
              <span>Battery Status</span>
              <span className="sub">Serial: {earbuds.serial_number}</span>
            </div>
            <div className="battery-row">
              <div className="battery-box">
                <span className="label">
                  Left Earbud {earbuds.charging_left ? "⚡" : ""}
                </span>
                <span className="val">{pct(earbuds.battery_left)}%</span>
                <div className="bar">
                  <div
                    className="bar-fill"
                    style={{ width: `${pct(earbuds.battery_left)}%` }}
                  />
                </div>
              </div>
              <div className="battery-box">
                <span className="label">
                  Right Earbud {earbuds.charging_right ? "⚡" : ""}
                </span>
                <span className="val">{pct(earbuds.battery_right)}%</span>
                <div className="bar">
                  <div
                    className="bar-fill"
                    style={{ width: `${pct(earbuds.battery_right)}%` }}
                  />
                </div>
              </div>
              <div className="battery-box">
                <span className="label">Charging Case</span>
                <span className="val">{pct(earbuds.battery_case)}%</span>
                <div className="bar">
                  <div
                    className="bar-fill"
                    style={{ width: `${pct(earbuds.battery_case)}%` }}
                  />
                </div>
              </div>
            </div>
          </section>

          <div className="grid-2">
            <section className="card">
              <div className="card-title">
                <span style={{ display: "flex", alignItems: "center", gap: 8 }}>
                  <Shield size={16} color="#38bdf8" /> Noise Control (ANC)
                </span>
                <span className="sub">{earbuds.sound_modes.ambient_sound_mode}</span>
              </div>

              <div className="segmented">
                {(
                  [
                    ["NoiseCanceling", "ANC"],
                    ["Transparency", "Transparency"],
                    ["Normal", "Normal"],
                  ] as [AmbientSoundMode, string][]
                ).map(([mode, label]) => (
                  <button
                    key={mode}
                    className={`seg-btn ${
                      earbuds.sound_modes.ambient_sound_mode === mode ? "active" : ""
                    }`}
                    onClick={() => updateSoundModes({ ambient_sound_mode: mode })}
                  >
                    {label}
                  </button>
                ))}
              </div>

              {earbuds.sound_modes.ambient_sound_mode === "NoiseCanceling" && (
                <>
                  <div className="segmented">
                    {(["Adaptive", "Manual", "Transportation"] as NoiseCancelingMode[]).map(
                      (m) => (
                        <button
                          key={m}
                          className={`seg-btn ${
                            earbuds.sound_modes.noise_canceling_mode === m ? "active" : ""
                          }`}
                          onClick={() => updateSoundModes({ noise_canceling_mode: m })}
                        >
                          {m}
                        </button>
                      )
                    )}
                  </div>

                  {earbuds.sound_modes.noise_canceling_mode === "Manual" && (
                    <div className="slider-row">
                      <label>
                        <span>Manual ANC Strength</span>
                        <span>Level {earbuds.sound_modes.manual_nc_level} / 5</span>
                      </label>
                      <input
                        type="range"
                        min={1}
                        max={5}
                        value={earbuds.sound_modes.manual_nc_level}
                        onChange={(e) =>
                          updateSoundModes({ manual_nc_level: Number(e.target.value) })
                        }
                      />
                    </div>
                  )}
                </>
              )}

              {earbuds.sound_modes.ambient_sound_mode === "Transparency" && (
                <div className="segmented" style={{ gridTemplateColumns: "1fr 1fr" }}>
                  <button
                    className={`seg-btn ${
                      earbuds.sound_modes.transparency_mode === "FullyTransparent"
                        ? "active"
                        : ""
                    }`}
                    onClick={() =>
                      updateSoundModes({ transparency_mode: "FullyTransparent" })
                    }
                  >
                    Fully Transparent
                  </button>
                  <button
                    className={`seg-btn ${
                      earbuds.sound_modes.transparency_mode === "VocalMode"
                        ? "active"
                        : ""
                    }`}
                    onClick={() => updateSoundModes({ transparency_mode: "VocalMode" })}
                  >
                    Vocal Mode
                  </button>
                </div>
              )}

              <div className="toggle-row">
                <div className="toggle-info">
                  <h4 style={{ display: "flex", alignItems: "center", gap: 6 }}>
                    <Wind size={14} /> Wind Noise Reduction
                  </h4>
                  <p>Reduces wind buffeting during ANC & Transparency</p>
                </div>
                <button
                  className={`switch ${
                    earbuds.sound_modes.wind_noise_reduction ? "on" : ""
                  }`}
                  onClick={() =>
                    updateSoundModes({
                      wind_noise_reduction: !earbuds.sound_modes.wind_noise_reduction,
                    })
                  }
                />
              </div>
            </section>

            <section className="card">
              <div className="card-title">
                <span style={{ display: "flex", alignItems: "center", gap: 8 }}>
                  <Radio size={16} color="#f59e0b" /> A2DP Audio Codec Driver
                </span>
                <span className="sub">
                  {driver.driver_installed
                    ? `l4nc_a2dp.sys · ${driver.stream_state}`
                    : "Kernel Driver Offline"}
                </span>
              </div>

              <div className="segmented">
                <button
                  className={`seg-btn gold ${
                    driver.active_codec === "Ldac" || earbuds.ldac_enabled ? "active" : ""
                  }`}
                  onClick={() => switchCodec("Ldac")}
                >
                  LDAC (Hi-Res)
                </button>
                <button
                  className={`seg-btn ${
                    driver.active_codec === "Aac" && !earbuds.ldac_enabled ? "active" : ""
                  }`}
                  onClick={() => switchCodec("Aac")}
                >
                  AAC
                </button>
                <button
                  className={`seg-btn ${driver.active_codec === "Sbc" ? "active" : ""}`}
                  onClick={() => switchCodec("Sbc")}
                >
                  SBC
                </button>
              </div>

              <div className="select-row">
                <div className="field">
                  <label>LDAC Quality / Bitrate</label>
                  <select
                    value={ldacQuality}
                    onChange={(e) => setLdacQuality(e.target.value as LdacQuality)}
                  >
                    <option value="Hq990">HQ — 990 kbps (Best Quality)</option>
                    <option value="Sq660">SQ — 660 kbps (Balanced)</option>
                    <option value="Mq330">MQ — 330 kbps (Connection)</option>
                    <option value="Abr">ABR — Adaptive Bitrate</option>
                  </select>
                </div>
                <div className="field">
                  <label>Sample Rate</label>
                  <select
                    value={sampleRate}
                    onChange={(e) => setSampleRate(Number(e.target.value))}
                  >
                    <option value={96000}>96 kHz / 24-bit</option>
                    <option value={48000}>48 kHz / 24-bit</option>
                    <option value={44100}>44.1 kHz / 16-bit</option>
                  </select>
                </div>
              </div>

              <div className="stats-bar">
                <span>
                  Active: {driver.active_codec} · {driver.sample_rate_hz / 1000} kHz /{" "}
                  {driver.bits_per_sample}-bit ({driver.bitrate_kbps} kbps)
                </span>
                <span>
                  TX: {driver.packets_sent} · Drop: {driver.packets_dropped}
                </span>
              </div>
            </section>
          </div>

          <section className="card">
            <div className="card-title">
              <span>Quick Controls & Modes</span>
              <span className="sub">Direct Liberty 4 NC Firmware Control</span>
            </div>
            <div className="grid-2">
              <div className="toggle-row">
                <div className="toggle-info">
                  <h4 style={{ display: "flex", alignItems: "center", gap: 6 }}>
                    <Gamepad2 size={15} color="#a855f7" /> Game Mode (Low Latency)
                  </h4>
                  <p>Minimizes Bluetooth audio delay for gaming & video</p>
                </div>
                <button
                  className={`switch purple ${earbuds.gaming_mode ? "on" : ""}`}
                  onClick={toggleGamingMode}
                />
              </div>

              <div className="toggle-row">
                <div className="toggle-info">
                  <h4>Earbud LDAC Firmware Flag</h4>
                  <p>
                    {earbuds.ldac_enabled
                      ? "Enabled (Multipoint disabled)"
                      : "Disabled (AAC / Multipoint ready)"}
                  </p>
                </div>
                <button
                  className={`switch gold ${earbuds.ldac_enabled ? "on" : ""}`}
                  onClick={() => switchCodec(earbuds.ldac_enabled ? "Aac" : "Ldac")}
                />
              </div>
            </div>
          </section>
        </>
      )}

      {tab === "sound" && (
        <>
          <section className="card">
            <div className="card-title">
              <span style={{ display: "flex", alignItems: "center", gap: 8 }}>
                <Volume2 size={16} color="#38bdf8" /> Sound Effects
              </span>
              <span className="sub">Spatial DSP & EQ</span>
            </div>
            <div className="toggle-row">
              <div className="toggle-info">
                <h4>3D Surround Sound</h4>
                <p>Immersive spatial soundstage processed on Liberty 4 NC</p>
              </div>
              <button
                className={`switch ${earbuds.surround_sound ? "on" : ""}`}
                onClick={toggleSurround}
              />
            </div>
          </section>

          <section className="card">
            <div className="card-title">
              <span>Soundcore EQ Presets</span>
              <span className="sub">
                {earbuds.eq_preset_id === 0xfefe ? "Custom EQ Active" : "Preset Active"}
              </span>
            </div>
            <div className="preset-grid">
              {EQ_PRESETS.map((p) => (
                <button
                  key={p.id}
                  className={`preset-btn ${earbuds.eq_preset_id === p.id ? "active" : ""}`}
                  onClick={() => applyEqualizer(p.id, p.bands)}
                >
                  {p.name}
                </button>
              ))}
            </div>
          </section>

          <section className="card">
            <div className="card-title">
              <span>Custom 8-Band Equalizer</span>
              <button
                className="btn"
                onClick={() => applyEqualizer(0x0000, [0, 0, 0, 0, 0, 0, 0, 0])}
              >
                <RotateCcw size={13} /> Reset Flat
              </button>
            </div>
            <div className="eq-grid">
              {EQ_BAND_LABELS.map((freq, idx) => {
                const val = earbuds.eq_bands[idx] ?? 0;
                return (
                  <div key={freq} className="eq-band">
                    <span className="db">
                      {val > 0 ? `+${(val / 10).toFixed(1)}` : (val / 10).toFixed(1)}
                    </span>
                    <input
                      type="range"
                      min={-60}
                      max={60}
                      step={5}
                      value={val}
                      onChange={(e) => {
                        const next = [...earbuds.eq_bands];
                        next[idx] = Number(e.target.value);
                        applyEqualizer(0xfefe, next);
                      }}
                    />
                    <span className="freq">{freq} Hz</span>
                  </div>
                );
              })}
            </div>
          </section>
        </>
      )}

      {tab === "controls" && (
        <section className="card">
          <div className="card-title">
            <span style={{ display: "flex", alignItems: "center", gap: 8 }}>
              <Hand size={16} color="#38bdf8" /> Touch Controls
            </span>
            <div style={{ display: "flex", gap: 10, alignItems: "center" }}>
              <button className="btn" onClick={handleResetButtons}>
                <RotateCcw size={13} /> Reset Default
              </button>
            </div>
          </div>

          <div className="segmented" style={{ gridTemplateColumns: "1fr 1fr" }}>
            <button
              className={`seg-btn ${controlSide === 0 ? "active" : ""}`}
              onClick={() => setControlSide(0)}
            >
              Left Earbud
            </button>
            <button
              className={`seg-btn ${controlSide === 1 ? "active" : ""}`}
              onClick={() => setControlSide(1)}
            >
              Right Earbud
            </button>
          </div>

          <div className="control-list">
            {(
              [
                [
                  "•",
                  "Single Press",
                  2,
                  controlSide === 0
                    ? earbuds.buttons.left_single
                    : earbuds.buttons.right_single,
                ],
                [
                  "••",
                  "Double Press",
                  0,
                  controlSide === 0
                    ? earbuds.buttons.left_double
                    : earbuds.buttons.right_double,
                ],
                [
                  "•••",
                  "Triple Press",
                  5,
                  controlSide === 0
                    ? earbuds.buttons.left_triple
                    : earbuds.buttons.right_triple,
                ],
                [
                  "—",
                  "Long Press (2s)",
                  1,
                  controlSide === 0
                    ? earbuds.buttons.left_long
                    : earbuds.buttons.right_long,
                ],
              ] as [string, string, number, number][]
            ).map(([dots, label, btnId, currentAction]) => (
              <div key={btnId} className="control-row">
                <div className="gesture">
                  <span className="dots">{dots}</span>
                  <span>{label}</span>
                </div>
                <select
                  value={currentAction}
                  onChange={(e) => updateButton(btnId, Number(e.target.value))}
                >
                  {BUTTON_ACTIONS.map((a) => (
                    <option key={a.id} value={a.id}>
                      {a.label}
                    </option>
                  ))}
                </select>
              </div>
            ))}
          </div>

          <div className="toggle-row">
            <div className="toggle-info">
              <h4>Touch Controls Lock</h4>
              <p>Disable all touch gestures on both earbud stems</p>
            </div>
            <button
              className={`switch ${earbuds.touch_lock ? "on" : ""}`}
              onClick={toggleTouchLock}
            />
          </div>
        </section>
      )}

      {tab === "settings" && (
        <section className="card">
          <div className="card-title">
            <span style={{ display: "flex", alignItems: "center", gap: 8 }}>
              <Settings size={16} color="#38bdf8" /> App & Windows Settings
            </span>
            <span className="sub">Saved automatically</span>
          </div>

          <div className="control-list">
            <div className="toggle-row">
              <div className="toggle-info">
                <h4>Open with Windows</h4>
                <p>Automatically launch Liberty 4 NC Control Center when you sign in</p>
              </div>
              <button
                className={`switch ${appSettings.open_with_windows ? "on" : ""}`}
                onClick={() =>
                  updateAppSetting({
                    open_with_windows: !appSettings.open_with_windows,
                  })
                }
              />
            </div>

            <div className="toggle-row">
              <div className="toggle-info">
                <h4>Start Minimized in System Tray</h4>
                <p>Launch quietly in the background tray without popping up the window</p>
              </div>
              <button
                className={`switch ${appSettings.start_minimized ? "on" : ""}`}
                onClick={() =>
                  updateAppSetting({
                    start_minimized: !appSettings.start_minimized,
                  })
                }
              />
            </div>

            <div className="toggle-row">
              <div className="toggle-info">
                <h4>Minimize to System Tray on Close</h4>
                <p>Keep quick ANC & Game Mode tray controls running when clicking X</p>
              </div>
              <button
                className={`switch ${appSettings.minimize_to_tray ? "on" : ""}`}
                onClick={() =>
                  updateAppSetting({
                    minimize_to_tray: !appSettings.minimize_to_tray,
                  })
                }
              />
            </div>

            <div className="toggle-row">
              <div className="toggle-info">
                <h4>Auto-Connect on Launch</h4>
                <p>Automatically connect to paired soundcore Liberty 4 NC on startup</p>
              </div>
              <button
                className={`switch ${appSettings.auto_connect ? "on" : ""}`}
                onClick={() =>
                  updateAppSetting({
                    auto_connect: !appSettings.auto_connect,
                  })
                }
              />
            </div>
          </div>
        </section>
      )}
    </div>
  );
}

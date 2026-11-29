// System tab: Wi-Fi, RS485, timezone and the inverter list.
// Saving reboots the gateway because bus and network settings apply at boot.
import { useEffect, useState } from 'preact/hooks';
import { config, profiles, status, saveConfig, scanWifi, toast } from '../store.js';

export function System() {
  const [cfg, setCfg] = useState(null);
  const [networks, setNetworks] = useState([]);
  const [scanning, setScanning] = useState(false);
  const [manualWifi, setManualWifi] = useState(false);

  useEffect(() => {
    if (config.value && !cfg) setCfg(structuredClone(config.value));
  }, [config.value]);

  async function scan() {
    if (scanning) return;
    setScanning(true);
    try {
      let result = await scanWifi(true);
      for (let attempt = 0; result.running && attempt < 24; attempt++) {
        await new Promise((resolve) => setTimeout(resolve, 500));
        result = await scanWifi();
      }
      if (result.running) throw new Error('Wi-Fi scan timed out');
      setNetworks(result.networks || []);
      if (!result.networks?.length) toast('No visible Wi-Fi networks found', false);
    } catch (e) {
      toast(e.message, false);
    } finally {
      setScanning(false);
    }
  }

  useEffect(() => { scan(); }, []);

  if (!cfg) return <div class="card">Loading…</div>;

  const set = (patch) => setCfg({ ...cfg, ...patch });
  const setRs485 = (patch) => set({ rs485: { ...cfg.rs485, ...patch } });
  const setInv = (i, patch) =>
    set({ inverters: cfg.inverters.map((x, j) => (j === i ? { ...x, ...patch } : x)) });
  const currentSsid = cfg.wifi?.ssid || '';
  const ssidListed = networks.some((network) => network.ssid === currentSsid);

  async function save() {
    try {
      await saveConfig(cfg);
      toast('Saved. The gateway is rebooting…');
    } catch (e) {
      toast(e.message, false);
    }
  }

  return (
    <div>
      <div class="card">
        <h3>Wi-Fi</h3>
        <div class="wifi-select">
          <select
            value={manualWifi ? '__manual' : currentSsid}
            onChange={(e) => {
              if (e.target.value === '__manual') {
                setManualWifi(true);
                set({ wifi: { ...cfg.wifi, ssid: '' } });
              } else {
                setManualWifi(false);
                set({ wifi: { ...cfg.wifi, ssid: e.target.value } });
              }
            }}
          >
            <option value="">Select a network…</option>
            {currentSsid && !ssidListed && !manualWifi && (
              <option value={currentSsid}>{currentSsid} (current)</option>
            )}
            {networks.map((network) => (
              <option key={network.ssid} value={network.ssid}>
                {network.ssid} ({network.rssi} dBm{network.secure ? '' : ', open'})
              </option>
            ))}
            <option value="__manual">Enter SSID manually…</option>
          </select>
          <button onClick={scan} disabled={scanning}>
            {scanning ? 'Scanning…' : 'Rescan'}
          </button>
        </div>
        <div class="form-grid">
          {manualWifi && (
            <input placeholder="SSID" value={currentSsid} autoFocus
              onInput={(e) => set({ wifi: { ...cfg.wifi, ssid: e.target.value } })} />
          )}
          <input placeholder="Password" type="password" value={cfg.wifi?.pass || ''}
            onInput={(e) => set({ wifi: { ...cfg.wifi, pass: e.target.value } })} />
          <input placeholder="Timezone (POSIX TZ, e.g. MSK-3)" value={cfg.tz || ''}
            onInput={(e) => set({ tz: e.target.value })} />
        </div>
      </div>

      <div class="card">
        <h3>RS485</h3>
        <div class="form-grid">
          <label>TX <input type="number" value={cfg.rs485?.tx ?? 17}
            onInput={(e) => setRs485({ tx: +e.target.value })} /></label>
          <label>RX <input type="number" value={cfg.rs485?.rx ?? 18}
            onInput={(e) => setRs485({ rx: +e.target.value })} /></label>
          <label>DE/RE <input type="number" value={cfg.rs485?.de ?? 8}
            onInput={(e) => setRs485({ de: +e.target.value })} /></label>
          <label>Baud <input type="number" value={cfg.rs485?.baud ?? 9600}
            onInput={(e) => setRs485({ baud: +e.target.value })} /></label>
        </div>
      </div>

      <div class="card">
        <h3>Inverters</h3>
        {cfg.inverters.map((inv, i) => (
          <div key={i}>
            <div class="form-grid">
              <input placeholder="Name" value={inv.name}
                onInput={(e) => setInv(i, { name: e.target.value })} />
              <input type="number" min="1" max="247" title="Modbus address" value={inv.addr}
                onInput={(e) => setInv(i, { addr: +e.target.value })} />
              <select value={inv.profile}
                onChange={(e) => setInv(i, { profile: e.target.value })}>
                <option value="auto">Auto (recommended)</option>
                {profiles.value.map((p) => (
                  <option key={p} value={p}>{p}</option>
                ))}
              </select>
              <button class="danger" disabled={cfg.inverters.length <= 1}
                onClick={() => set({ inverters: cfg.inverters.filter((_, j) => j !== i) })}>
                ✕
              </button>
            </div>
            {inv.profile === 'auto' && status.value?.inverters?.[i]?.profile && (
              <div class="hint detected-profile">
                Detected: {status.value.inverters[i].profile}
              </div>
            )}
          </div>
        ))}
        <button
          onClick={() =>
            set({
              inverters: [
                ...cfg.inverters,
                { name: `Inverter ${cfg.inverters.length + 1}`, addr: cfg.inverters.length + 1, profile: 'auto' },
              ],
            })
          }
        >
          + Inverter
        </button>
      </div>

      <div class="banner">
        Saving reboots the gateway (Wi-Fi, bus and the inverter list
        are applied at boot).
      </div>
      <button class="primary" onClick={save}>Save and reboot</button>

      {status.value && (
        <div class="hint" style={{ marginTop: 12 }}>
          uptime {Math.round(status.value.uptime_s / 60)} min · heap{' '}
          {Math.round((status.value.heap || 0) / 1024)} KB
        </div>
      )}
    </div>
  );
}

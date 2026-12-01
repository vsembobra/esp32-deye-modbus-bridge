// System tab: Wi-Fi, RS485, timezone and the inverter (one per gateway).
// Saving reboots the gateway because bus and network settings apply at boot.
import { useEffect, useRef, useState } from 'preact/hooks';
import {
  config, profiles, status, rules, session, saveConfig, scanWifi, recommendProfile, checkProfileRules,
  logout, toast, uploadFirmware, waitForGateway, selectPreviousFirmware,
} from '../store.js';
import { PasswordForm } from '../Login.jsx';

// Before switching the inverter type, show which automation rules would stop
// running with the new profile (missing parameter, value out of range...).
function RuleCompatibility({ saved, draft }) {
  const [result, setResult] = useState(null);
  const changed = draft?.profile && draft.variant >= 0 &&
    (draft.profile !== saved?.profile || draft.variant !== saved?.variant);
  const count = rules.value.length;
  useEffect(() => {
    if (!changed || !count) { setResult(null); return undefined; }
    let active = true;
    setResult({ loading: true });
    checkProfileRules(draft.profile, draft.variant)
      .then((data) => { if (active) setResult(data); })
      .catch((e) => { if (active) setResult({ error: e.message }); });
    return () => { active = false; };
  }, [changed, draft?.profile, draft?.variant, count]);
  if (!changed || !count || !result) return null;
  if (result.loading) return <div class="hint rule-compat">Checking automation rules for the new type…</div>;
  if (result.error) return <div class="rule-error rule-compat">Rule check failed: {result.error}</div>;
  const failing = (result.rules || []).filter((rule) => !rule.ok);
  if (!failing.length) {
    return <div class="hint rule-compat ok">All {result.rules.length} automation rules work with this type.</div>;
  }
  return (
    <div class="banner rule-compat">
      <strong>{failing.length} of {result.rules.length} automation rules will stop running with
        this type.</strong> They are kept and shown as invalid; edit them after the change.
      {failing.map((rule) => <div class="rule-compat-row">{rule.name}: {rule.error}</div>)}
    </div>
  );
}

function profileLabel(profile, variant) {
  if (profile === 'deye_p3') return variant === 1 ? 'Deye — 3-phase HV' : 'Deye — 3-phase LV';
  if (profile === 'deye_hybrid') return 'Deye — single-phase';
  return profile;
}

// Firmware update over the network: the image goes to the inactive slot and
// is checked before the gateway reboots into it; a failing image rolls back.
function FirmwareCard() {
  const fw = status.value?.firmware;
  const [file, setFile] = useState(null);
  const [progress, setProgress] = useState(null);
  const [phase, setPhase] = useState('');

  async function finish(message) {
    setPhase('Rebooting… the page reloads when the gateway is back.');
    const back = await waitForGateway();
    if (back) location.reload();
    else setPhase('The gateway did not come back within 2 minutes. Check it locally.');
    if (back) toast(message);
  }

  async function upload() {
    if (!file) return;
    if (!/\.bin$/i.test(file.name)) return toast('Choose the firmware .bin file', false);
    setProgress(0);
    setPhase('Uploading… keep this page open and the gateway powered.');
    try {
      await uploadFirmware(file, setProgress);
      setProgress(1);
      await finish('Firmware updated');
    } catch (e) {
      setProgress(null);
      setPhase('');
      toast(e.message, false);
    }
  }

  async function previous() {
    if (!confirm('Reboot into the previous firmware?')) return;
    try {
      await selectPreviousFirmware();
      await finish('Previous firmware started');
    } catch (e) { toast(e.message, false); }
  }

  if (!fw) return null;
  const busy = progress !== null;
  return (
    <div class="card firmware">
      <h3>Firmware</h3>
      <div class="hint">
        Version <strong>{fw.version}</strong> · built {fw.built} · slot {fw.slot}
        {fw.pending_verification ? ' · new, confirmed after 60 s of normal work' : ''}
      </div>
      {fw.rolled_back && (
        <div class="banner">The last installed firmware failed to start and the gateway
          returned to this version automatically.</div>
      )}
      <div class="firmware-upload">
        <input type="file" accept=".bin,application/octet-stream" disabled={busy}
          onChange={(e) => setFile(e.target.files?.[0] || null)} />
        <button class="primary" disabled={!file || busy} onClick={upload}>Update firmware</button>
      </div>
      {busy && <progress class="firmware-progress" max="1" value={progress} />}
      {phase && <div class="hint">{phase}</div>}
      <div class="hint">
        Use <code>firmware.bin</code> of the ESP32-S3 Full build (<code>python flash.py --chip esp32s3
        --firmware full --build-only</code>) or update from a computer with
        <code>python flash.py --firmware full --ota {status.value?.ip || 'IP'}</code>.
        Settings and rules are kept. If the new firmware crashes during its first minute,
        the gateway goes back to the current version by itself.
      </div>
      {fw.previous_available && !busy && (
        <button class="firmware-previous" onClick={previous}>Start the previous firmware</button>
      )}
    </div>
  );
}

export function System() {
  const [cfg, setCfg] = useState(null);
  const [networks, setNetworks] = useState([]);
  const [scanning, setScanning] = useState(false);
  const [manualWifi, setManualWifi] = useState(false);
  const [recommendations, setRecommendations] = useState({});
  const mounted = useRef(true);
  const checking = useRef(new Set());

  useEffect(() => {
    mounted.current = true;
    return () => { mounted.current = false; };
  }, []);

  async function checkProfile(addr) {
    if (checking.current.has(addr)) return;
    const publish = (result) => {
      if (mounted.current) setRecommendations((current) => ({ ...current, [addr]: result }));
    };
    if (!Number.isInteger(addr) || addr < 1 || addr > 247) {
      publish({ error: 'Modbus address must be 1..247' });
      return;
    }
    checking.current.add(addr);
    publish({ loading: true });
    try {
      publish(await recommendProfile(addr));
    } catch (e) {
      publish({ error: e.message });
    } finally {
      checking.current.delete(addr);
    }
  }

  useEffect(() => {
    if (!config.value) return;
    const saved = structuredClone(config.value);
    setCfg(saved);
    let active = true;
    (async () => {
      for (const inv of saved.inverters) {
        if (!active) break;
        await checkProfile(inv.addr);
      }
    })();
    return () => { active = false; };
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
  const choices = profiles.value.flatMap((profile) =>
    (profile === 'deye_p3' ? [0, 1] : [0]).map((variant) => ({
      key: `${profile}:${variant}`, profile, variant, label: profileLabel(profile, variant),
    })));

  async function save() {
    try {
      await saveConfig({ ...cfg, inverters: cfg.inverters.slice(0, 1) });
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
        <h3>Inverter</h3>
        <div class="hint">One gateway serves one inverter. Choose its profile once and save it.
          Recommendations never change your selection. Type checks use the currently saved
          RS485 settings.</div>
        {cfg.inverters.slice(0, 1).map((inv, i) => {
          const recommendation = recommendations[inv.addr];
          const available = recommendation?.profile && choices.some((choice) =>
            choice.profile === recommendation.profile && choice.variant === recommendation.variant);
          return (
          <div key={i}>
            <div class="form-grid">
              <input placeholder="Name" value={inv.name}
                onInput={(e) => setInv(i, { name: e.target.value })} />
              <input type="number" min="1" max="247" title="Modbus address" value={inv.addr}
                onInput={(e) => setInv(i, { addr: +e.target.value })} />
              <select class="inverter-profile" aria-label="Inverter profile"
                value={inv.profile && inv.variant >= 0 ? `${inv.profile}:${inv.variant}` : ''}
                onChange={(e) => {
                  const choice = choices.find((option) => option.key === e.target.value);
                  setInv(i, choice ? { profile: choice.profile, variant: choice.variant }
                    : { profile: '', variant: -1 });
                }}>
                <option value="">Select profile…</option>
                {choices.map((choice) => (
                  <option key={choice.key} value={choice.key}>{choice.label}</option>
                ))}
              </select>
            </div>
            <RuleCompatibility saved={config.value?.inverters?.[0]} draft={inv} />
            <div class="hint profile-recommendation">
              {recommendation?.loading ? 'Checking inverter type…' : recommendation?.error
                ? `${recommendation.error}. You can select a profile manually.`
                : recommendation?.profile
                  ? `Recommended: ${profileLabel(recommendation.profile, recommendation.variant)}
                     (type 0x${Number(recommendation.device_type).toString(16).padStart(4, '0')})`
                  : 'Select a profile manually or check the connected inverter.'}
              <div class="profile-probe-actions">
                <button class="check-profile" disabled={recommendation?.loading}
                  onClick={() => checkProfile(inv.addr)}>Check again</button>
                {available && <button class="use-profile-recommendation"
                  onClick={() => setInv(i, { profile: recommendation.profile, variant: recommendation.variant })}>
                  Use recommendation
                </button>}
              </div>
            </div>
          </div>
          );
        })}
      </div>

      <div class="banner">
        Saving reboots the gateway (Wi-Fi, bus and the inverter profile
        are applied at boot).
      </div>
      <button class="primary" onClick={save}>Save and reboot</button>

      <FirmwareCard />

      <div class="card account">
        <h3>Account</h3>
        <div class="hint">Logged in as <strong>{session.value?.user}</strong>. Changing the
          password logs out every other browser. Hold BOOT for 10 s to restore admin/admin.</div>
        <PasswordForm />
        <button class="logout" onClick={logout}>Log out</button>
      </div>

      {status.value && (
        <div class="hint" style={{ marginTop: 12 }}>
          uptime {Math.round(status.value.uptime_s / 60)} min · heap{' '}
          {Math.round((status.value.heap || 0) / 1024)} KB
        </div>
      )}
    </div>
  );
}

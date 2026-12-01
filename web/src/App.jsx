import { useEffect, useState } from 'preact/hooks';
import {
  status, currentInv, wsConnected, toasts, toast, session, loadSession,
  loadState, loadProfiles, loadConfig, loadItems, loadDevices, loadInputs, loadRules, connectWs,
} from './store.js';
import { Login, PasswordForm } from './Login.jsx';
import { Dashboard } from './tabs/Dashboard.jsx';
import { Inverter } from './tabs/Inverter.jsx';
import { InverterSettings } from './tabs/InverterSettings.jsx';
import { Automation } from './tabs/Automation.jsx';
import { System } from './tabs/System.jsx';

const TABS = [
  { id: 'dash', label: 'Dashboard', C: Dashboard },
  { id: 'inv', label: 'Inverter', C: Inverter },
  { id: 'set', label: 'Settings', C: InverterSettings },
  { id: 'auto', label: 'Automation', C: Automation },
  { id: 'sys', label: 'System', C: System },
];

export function App() {
  const [tab, setTab] = useState(location.hash.slice(1) || 'dash');

  const ready = Boolean(session.value?.logged_in && !session.value?.must_change);

  useEffect(() => {
    loadSession().catch((e) => {
      session.value = { logged_in: false };
      toast(`Gateway unreachable: ${e.message}`, false);
    });
  }, []);

  useEffect(() => {
    if (!ready) return;
    connectWs();
    loadProfiles();
    loadConfig();
    refresh(status.value ? currentInv.value : 0);
  }, [ready]);

  useEffect(() => {
    const onHash = () => setTab(location.hash.slice(1) || 'dash');
    addEventListener('hashchange', onHash);
    return () => removeEventListener('hashchange', onHash);
  }, []);

  async function refresh(inv) {
    try {
      await loadState();
      currentInv.value = inv;
      await Promise.all([loadItems(inv), loadDevices(), loadInputs(), loadRules()]);
    } catch (e) {
      toast(`Loading failed: ${e.message}`, false);
    }
  }

  function go(id) {
    location.hash = id;
  }

  const Active = (TABS.find((t) => t.id === tab) || TABS[0]).C;
  const invs = status.value?.inverters || [];
  const toastList = (
    <div class="toasts">
      {toasts.value.map((t) => (
        <div key={t.id} class={`toast ${t.ok ? 'ok' : 'err'}`}>{t.text}</div>
      ))}
    </div>
  );

  if (!ready) {
    return (
      <div class="app">
        <header><h1>Deye Gateway</h1></header>
        <main>
          {!session.value ? <div class="card">Loading…</div>
            : !session.value.logged_in ? <Login />
              : <PasswordForm forced />}
        </main>
        {toastList}
      </div>
    );
  }

  return (
    <div class="app">
      <header>
        <h1>Deye Gateway</h1>
        <span class={`dot ${wsConnected.value ? 'on' : ''}`} title="WebSocket" />
        {invs.length > 1 && (
          <select
            class="inv-picker"
            value={currentInv.value}
            onChange={(e) => refresh(+e.target.value)}
          >
            {invs.map((inv, i) => (
              <option key={i} value={i}>
                {inv.name} ({inv.profile}){inv.online ? '' : ' — offline'}
              </option>
            ))}
          </select>
        )}
      </header>
      <nav>
        {TABS.map((t) => (
          <button key={t.id} class={tab === t.id ? 'active' : ''} onClick={() => go(t.id)}>
            {t.label}
          </button>
        ))}
      </nav>
      <main>
        <Active />
      </main>
      {toastList}
    </div>
  );
}

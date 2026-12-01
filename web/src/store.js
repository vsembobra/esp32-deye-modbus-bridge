// Central state: REST calls + WebSocket live values, exposed as signals.
import { signal } from '@preact/signals';

export const status = signal(null);      // /api/state
export const profiles = signal([]);      // /api/profiles
export const config = signal(null);      // /api/config
export const currentInv = signal(0);
export const items = signal(null);       // {flow, items[]} for currentInv
export const values = signal({});        // key -> number | string | null
export const devices = signal([]);
export const inputs = signal([]);
export const rules = signal([]);
export const toasts = signal([]);        // [{id, ok, text}]

async function req(path, opts) {
  const r = await fetch(path, opts);
  const text = await r.text();
  let data;
  try {
    data = JSON.parse(text);
  } catch {
    reportError(
      `bad json ${path}: http ${r.status}, ${text.length} chars, ` +
      `head=${text.slice(0, 80)} tail=${text.slice(-80)}`,
    );
    throw new Error(`corrupted response ${path} (${text.length} characters)`);
  }
  if (!r.ok || data.ok === false) throw new Error(data.error || `HTTP ${r.status}`);
  return data;
}

export function toast(text, ok = true) {
  const id = Date.now() + Math.random();
  toasts.value = [...toasts.value, { id, ok, text }];
  setTimeout(() => {
    toasts.value = toasts.value.filter((t) => t.id !== id);
  }, 4000);
}

// fire-and-forget diagnostic report to the gateway's serial log
export function reportError(msg) {
  try {
    fetch('/api/log', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ msg: String(msg).slice(0, 400) }),
    }).catch(() => {});
  } catch { /* never let reporting break the UI */ }
}

export async function loadState() {
  status.value = await req('/api/state');
}

export async function loadProfiles() {
  profiles.value = await req('/api/profiles');
}

export async function scanWifi(start = false) {
  return req(`/api/wifiscan${start ? '?start=1' : ''}`);
}

export async function recommendProfile(addr) {
  return req('/api/profile-recommendation', {
    method: 'POST', headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ addr }),
  });
}

export async function loadConfig() {
  config.value = (await req('/api/config')).config;
}

export async function loadItems(inv = currentInv.value) {
  let data;
  try {
    data = await req(`/api/items?inv=${inv}`);
  } catch (e) {
    reportError(`loadItems: ${e.message}`);
    throw e;
  }
  items.value = data;
  const seed = {};
  for (const it of data.items) {
    if (it.value !== undefined) seed[it.key] = it.value;
    else if (it.text !== undefined) seed[it.key] = it.text;
  }
  values.value = seed;
}

export async function loadDevices() {
  devices.value = (await req('/api/devices')).devices;
}

export async function loadInputs() {
  inputs.value = (await req('/api/inputs')).inputs;
}

export async function loadRules() {
  rules.value = (await req('/api/automation')).rules;
}

export async function writeItem(inv, key, value) {
  await req('/api/write', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ inv, key, value }),
  });
}

export async function unlock(password) {
  await req('/api/unlock', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ password }),
  });
}

export async function saveDevices(list) {
  await req('/api/devices', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ devices: list }),
  });
  devices.value = list;
}

export async function saveInputs(list) {
  await req('/api/inputs', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ inputs: list }),
  });
  inputs.value = list;
}

export async function previewExpression(inv, expression) {
  return req('/api/expression', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ inv, expression }),
  });
}

export async function toggleDevice(id, on) {
  await req('/api/device', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ id, on }),
  });
}

export async function saveRules(list) {
  await req('/api/automation', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ rules: list }),
  });
  // Eligibility and pending recovery are derived by the firmware. Read the
  // normalized state after saving, even if its first WS update arrived early.
  await loadRules();
}

export async function saveConfig(cfg) {
  await req('/api/config', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(cfg),
  });
}

// --- WebSocket, group subscriptions and manual reads -------------------------

export const wsConnected = signal(false);
let socket = null;
let subscription = { inv: 0, groups: [] };
const readWaiters = new Map();

function sendSubscription() {
  if (socket?.readyState !== WebSocket.OPEN) return;
  socket.send(JSON.stringify({ t: 'sub', ...subscription }));
}

export function setSubscriptions(inv, groups) {
  subscription = { inv, groups: [...groups] };
  sendSubscription();
}

function finishRead(msg) {
  const waiter = readWaiters.get(msg.req);
  if (!waiter) return;
  readWaiters.delete(msg.req);
  clearTimeout(waiter.timer);
  if (msg.ok) waiter.resolve();
  else waiter.reject(new Error(msg.error || 'Read failed'));
}

export async function requestRead(inv, keys) {
  const id = `${Date.now().toString(36)}-${Math.random().toString(36).slice(2)}`;
  let resolveRead;
  let rejectRead;
  const result = new Promise((resolve, reject) => {
    resolveRead = resolve;
    rejectRead = reject;
  });
  const timer = setTimeout(() => {
    finishRead({ req: id, ok: false, error: 'Read timed out' });
  }, 45000);
  readWaiters.set(id, { resolve: resolveRead, reject: rejectRead, timer });

  try {
    const ack = await req('/api/read', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ inv, req: id, keys }),
    });
    // The local mock server has no WebSocket and completes reads immediately.
    if (ack.done) finishRead({ req: id, ok: ack.ok, error: ack.error });
  } catch (e) {
    const waiter = readWaiters.get(id);
    if (waiter) clearTimeout(waiter.timer);
    readWaiters.delete(id);
    throw e;
  }
  return result;
}

export function connectWs() {
  const proto = location.protocol === 'https:' ? 'wss' : 'ws';
  const ws = new WebSocket(`${proto}://${location.host}/ws`);
  socket = ws;
  ws.onopen = () => {
    wsConnected.value = true;
    sendSubscription();
  };
  ws.onclose = () => {
    if (socket !== ws) return;
    socket = null;
    wsConnected.value = false;
    setTimeout(connectWs, 2000);
  };
  ws.onmessage = (ev) => {
    let msg;
    try {
      msg = JSON.parse(ev.data);
    } catch {
      return;
    }
    if (msg.t === 'vals' && msg.inv === currentInv.value) {
      const next = { ...values.value };
      for (const [k, v] of Object.entries(msg.d || {})) next[k] = v;
      for (const [k, v] of Object.entries(msg.s || {})) next[k] = v;
      values.value = next;
    } else if (msg.t === 'read') {
      finishRead(msg);
    } else if (msg.t === 'ack') {
      toast(msg.ok ? `${msg.key}: written` : `${msg.key}: ${msg.msg}`, msg.ok);
    } else if (msg.t === 'dev') {
      devices.value = devices.value.map((d) =>
        d.id === msg.id ? { ...d, on: msg.on, known: true } : d,
      );
    } else if (msg.t === 'input') {
      inputs.value = inputs.value.map((input) =>
        input.id === msg.id ? { ...input, state: msg.state, known: msg.known } : input,
      );
    } else if (msg.t === 'rule') {
      rules.value = rules.value.map((rule, index) =>
        index === msg.index
          ? {
              ...rule,
              state: msg.state,
              phase: msg.phase,
              remaining_s: msg.remaining_s,
              confirmed_state: msg.confirmed_state,
              last_run_s: msg.last_run_s,
              last_error: msg.last_error || undefined,
              gpio_level: Boolean(msg.gpio_level),
              restore_pending: Boolean(msg.restore_pending),
            }
          : rule,
      );
    }
  };
}

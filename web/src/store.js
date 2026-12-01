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
export const session = signal(null);     // /api/session: {logged_in, must_change, user}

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
  // The gateway answers 401/403 for every API call until the user logs in
  // or replaces the default password; the App then shows the right form.
  if (r.status === 401 && data.error === 'login_required') {
    session.value = { logged_in: false };
    throw new Error('Please log in');
  }
  if (r.status === 403 && data.error === 'password_change_required') {
    session.value = { ...(session.value || {}), logged_in: true, must_change: true };
    throw new Error('Set a new password first');
  }
  if (!r.ok || data.ok === false) throw new Error(data.error || `HTTP ${r.status}`);
  return data;
}

const postJson = (path, body) => req(path, {
  method: 'POST',
  headers: { 'Content-Type': 'application/json' },
  body: JSON.stringify(body),
});

export async function loadSession() {
  session.value = await req('/api/session');
}

export async function login(user, password) {
  session.value = await postJson('/api/login', { user, password });
}

export async function logout() {
  try { await postJson('/api/logout', {}); } finally { location.reload(); }
}

// Uploads a firmware .bin; onProgress(0..1). Resolves when the gateway has
// verified the image and is about to reboot into it.
export function uploadFirmware(file, onProgress) {
  return new Promise((resolve, reject) => {
    const xhr = new XMLHttpRequest();
    xhr.open('POST', '/api/firmware');
    xhr.upload.onprogress = (e) => { if (e.lengthComputable) onProgress?.(e.loaded / e.total); };
    xhr.onerror = () => reject(new Error('Upload failed: connection lost'));
    xhr.onload = () => {
      let data = {};
      try { data = JSON.parse(xhr.responseText); } catch { /* keep empty */ }
      if (xhr.status === 401) session.value = { logged_in: false };
      if (xhr.status === 200 && data.ok) resolve(data);
      else reject(new Error(data.error || `HTTP ${xhr.status}`));
    };
    const form = new FormData();
    form.append('firmware', file, file.name);
    xhr.send(form);
  });
}

// Waits until the gateway answers again after a reboot.
export async function waitForGateway(timeoutMs = 120000) {
  const end = Date.now() + timeoutMs;
  await new Promise((resolve) => setTimeout(resolve, 4000));
  while (Date.now() < end) {
    try {
      const r = await fetch('/api/session', { cache: 'no-store' });
      if (r.ok) return true;
    } catch { /* still rebooting */ }
    await new Promise((resolve) => setTimeout(resolve, 2000));
  }
  return false;
}

export async function selectPreviousFirmware() {
  await postJson('/api/firmware-previous', {});
}

// Replaces the user name and password; other browsers are logged out.
export async function changePassword(current, user, password) {
  session.value = await postJson('/api/password', { current, user, password });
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
  return runJob('/api/profile-recommendation', { addr });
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
  await runJob('/api/write', { inv, key, value });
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

// Dry run of one rule: validation plus what its actions would write.
export async function validateRule(rule) {
  return req('/api/automation/validate', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ rule }),
  });
}

// Which saved rules would stop working with another inverter profile.
export async function checkProfileRules(profile, variant) {
  return runJob('/api/automation/check-profile', { profile, variant });
}

export async function toggleDevice(id, on) {
  await runJob('/api/device', { id, on });
}

// Returns non-fatal warnings, e.g. two rules driving the same parameter.
export async function saveRules(list) {
  const result = await req('/api/automation', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ rules: list }),
  });
  // Modes and runtime state are derived by the firmware. Read the normalized
  // rules after saving, even if their first WS update arrived early.
  await loadRules();
  return result.warnings || [];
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
const jobWaiters = new Map();
const finishedJobs = new Map();  // results that arrived before their waiter

function newId() {
  return `${Date.now().toString(36)}-${Math.random().toString(36).slice(2)}`;
}

function settleJob(id, msg) {
  const waiter = jobWaiters.get(id);
  if (!waiter) {
    finishedJobs.set(id, msg);
    if (finishedJobs.size > 32) finishedJobs.delete(finishedJobs.keys().next().value);
    return;
  }
  jobWaiters.delete(id);
  clearTimeout(waiter.timer);
  clearInterval(waiter.poll);
  if (msg.success) waiter.resolve(msg.data);
  else waiter.reject(new Error(msg.error || 'Operation failed'));
}

// Slow operations (inverter writes, relay commands, RS485 probes) run on the
// gateway's background worker. POST returns at once with a job id; the
// result arrives over WebSocket, with HTTP polling as a fallback.
export async function runJob(path, body, timeoutMs = 45000) {
  const id = newId();
  const result = new Promise((resolve, reject) => {
    const timer = setTimeout(() => settleJob(id, { success: false, error: 'Timed out' }),
      timeoutMs);
    // Polling also covers a WebSocket message lost during a reconnect.
    const poll = setInterval(async () => {
      try {
        const state = await req(`/api/job?id=${encodeURIComponent(id)}`);
        if (state.done) settleJob(id, state);
      } catch { /* not queued yet or a transient network error */ }
    }, 1500);
    jobWaiters.set(id, { resolve, reject, timer, poll });
  });
  try {
    const ack = await req(path, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ ...body, req: id }),
    });
    // The local mock server completes jobs synchronously.
    if (ack.done) settleJob(id, ack);
    else if (finishedJobs.has(id)) {
      const early = finishedJobs.get(id);
      finishedJobs.delete(id);
      settleJob(id, early);
    }
  } catch (e) {
    const waiter = jobWaiters.get(id);
    if (waiter) { clearTimeout(waiter.timer); clearInterval(waiter.poll); }
    jobWaiters.delete(id);
    throw e;
  }
  return result;
}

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
  const id = newId();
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
    // Reconnect only while logged in; a lost session shows the login form.
    setTimeout(() => {
      if (session.value?.logged_in && !session.value?.must_change) connectWs();
    }, 2000);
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
    } else if (msg.t === 'job') {
      settleJob(msg.job, msg);
    } else if (msg.t === 'ack') {
      toast(msg.ok ? `${msg.key}: written` : `${msg.key}: ${msg.msg}`, msg.ok);
    } else if (msg.t === 'dev') {
      devices.value = devices.value.map((d) =>
        d.id === msg.id ? { ...d, on: msg.on, known: msg.known !== false } : d,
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
              failures: msg.failures || 0,
            }
          : rule,
      );
    }
  };
}

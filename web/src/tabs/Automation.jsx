// Automation: relays, debounced GPIO inputs and safe expression rules.
import { useEffect, useRef, useState } from 'preact/hooks';
import {
  devices, inputs, rules, items, values, currentInv, status,
  saveDevices, saveInputs, saveRules, toggleDevice, previewExpression, requestRead, toast,
  setSubscriptions, validateRule,
} from '../store.js';

function DeviceRow({ d, onToggle, onDelete }) {
  return (
    <div class="setting-row">
      <div class="setting-name">
        {d.name}
        <div class="hint">
          {d.type}{d.host ? ` · ${d.host}` : ''}{d.pin >= 0 ? ` · GPIO${d.pin}` : ''}
          {d.type === 'gpio' ? ` · at boot: ${d.boot === 'last' ? 'last state' : 'off'}` : ''}
        </div>
      </div>
      <span class="ctrl">
        <button class={`switch ${d.on ? 'on' : ''}`} onClick={onToggle}
          title={d.known ? '' : 'state unknown'}>
          {d.on ? 'ON' : 'OFF'}{d.known ? '' : ' ?'}
        </button>
        <button class="danger" onClick={onDelete}>✕</button>
      </span>
    </div>
  );
}

function DeviceEditor() {
  const blank = { id: '', name: '', type: 'tasmota', host: '', pin: '', boot: 'off' };
  const [form, setForm] = useState(blank);

  async function add() {
    if (!form.id.trim()) return toast('Device id is required', false);
    const device = {
      id: form.id.trim(), name: form.name.trim() || form.id.trim(), type: form.type,
      ...(form.type === 'gpio'
        ? { pin: parseInt(form.pin, 10), boot: form.boot }
        : { host: form.host.trim() }),
    };
    try {
      await saveDevices([...devices.value, device]);
      setForm(blank);
      toast(`Device ${device.id} added`);
    } catch (e) { toast(e.message, false); }
  }

  return (
    <div class="card">
      <h3>Relays and sockets</h3>
      {devices.value.map((d) => (
        <DeviceRow key={d.id} d={d}
          onToggle={async () => {
            try { await toggleDevice(d.id, !d.on); }
            catch (e) { toast(e.message, false); }
          }}
          onDelete={async () => {
            try { await saveDevices(devices.value.filter((x) => x.id !== d.id)); }
            catch (e) { toast(e.message, false); }
          }} />
      ))}
      <div class="form-grid">
        <input placeholder="id (pump)" value={form.id}
          onInput={(e) => setForm({ ...form, id: e.target.value })} />
        <input placeholder="Name" value={form.name}
          onInput={(e) => setForm({ ...form, name: e.target.value })} />
        <select value={form.type} onChange={(e) => setForm({ ...form, type: e.target.value })}>
          <option value="tasmota">Tasmota (Sonoff…)</option>
          <option value="shelly">Shelly</option>
          <option value="gpio">On-board GPIO output</option>
        </select>
        {form.type === 'gpio' ? (
          <>
            <input placeholder="GPIO pin" type="number" value={form.pin}
              onInput={(e) => setForm({ ...form, pin: e.target.value })} />
            <select value={form.boot} title="Output level after a reboot or power loss"
              onChange={(e) => setForm({ ...form, boot: e.target.value })}>
              <option value="off">At boot: off (safe)</option>
              <option value="last">At boot: restore last state</option>
            </select>
          </>
        ) : (
          <input placeholder="IP address" value={form.host}
            onInput={(e) => setForm({ ...form, host: e.target.value })} />
        )}
        <button onClick={add}>Add device</button>
      </div>
    </div>
  );
}

function InputEditor() {
  const blank = { id: '', name: '', pin: '', activeLow: false, pull: 'none' };
  const [form, setForm] = useState(blank);

  async function update(list) {
    try { await saveInputs(list); }
    catch (e) { toast(e.message, false); }
  }

  async function add() {
    if (!form.id.trim() || form.pin === '') return toast('GPIO id and pin are required', false);
    const input = { ...form, id: form.id.trim(), name: form.name.trim() || form.id.trim(),
      pin: parseInt(form.pin, 10) };
    await update([...inputs.value, input]);
    setForm(blank);
  }

  return (
    <div class="card">
      <h3>GPIO inputs</h3>
      <div class="banner">3.3 V only. Never connect mains voltage or 5 V directly to an ESP32 pin.</div>
      {inputs.value.map((input) => (
        <div class="input-row" key={input.id}>
          <div class="input-title">
            <strong>{input.name}</strong>
            <span class={`state-badge ${input.known ? (input.state ? 'true' : 'false') : 'unknown'}`}>
              {input.known ? (input.state ? 'ACTIVE' : 'INACTIVE') : 'UNKNOWN'}
            </span>
            <div class="hint">{input.id} · GPIO{input.pin} · 80 ms debounce</div>
          </div>
          <div class="form-grid">
            <select value={input.activeLow ? 'low' : 'high'}
              onChange={(e) => update(inputs.value.map((x) => x.id === input.id
                ? { ...x, activeLow: e.target.value === 'low' } : x))}>
              <option value="high">Active high</option>
              <option value="low">Active low</option>
            </select>
            <select value={input.pull || 'none'}
              onChange={(e) => update(inputs.value.map((x) => x.id === input.id
                ? { ...x, pull: e.target.value } : x))}>
              <option value="none">No internal pull</option>
              <option value="up">Pull up</option>
              <option value="down">Pull down</option>
            </select>
            <button class="danger" onClick={() => update(inputs.value.filter((x) => x.id !== input.id))}>
              Delete
            </button>
          </div>
        </div>
      ))}
      <div class="form-grid">
        <input placeholder="id (gpio_4)" value={form.id}
          onInput={(e) => setForm({ ...form, id: e.target.value })} />
        <input placeholder="Name" value={form.name}
          onInput={(e) => setForm({ ...form, name: e.target.value })} />
        <input placeholder="GPIO pin" type="number" value={form.pin}
          onInput={(e) => setForm({ ...form, pin: e.target.value })} />
        <select value={form.activeLow ? 'low' : 'high'}
          onChange={(e) => setForm({ ...form, activeLow: e.target.value === 'low' })}>
          <option value="high">Active high</option>
          <option value="low">Active low</option>
        </select>
        <select value={form.pull} onChange={(e) => setForm({ ...form, pull: e.target.value })}>
          <option value="none">No internal pull</option>
          <option value="up">Pull up</option>
          <option value="down">Pull down</option>
        </select>
        <button onClick={add}>Add input</button>
      </div>
    </div>
  );
}

function actionText(action, itemsByKey) {
  if (action.type !== 'write') return `${action.id} → ${action.on ? 'ON' : 'OFF'}`;
  const item = itemsByKey[action.key];
  const value = typeof action.value === 'boolean' ? (action.value ? 'enabled' : 'disabled')
    : `${action.value}${item?.uom ? ` ${item.uom}` : ''}`;
  return `${item?.name || action.key} = ${value}`;
}

const PHASES = {
  BASELINE: 'Waiting for the first reading',
  WAITING_FOR_DATA: 'No data — keeping the last state',
  IDLE: 'FALSE state applied',
  ACTIVE: 'TRUE state applied',
  PENDING_TRUE: 'Becoming TRUE',
  PENDING_FALSE: 'Becoming FALSE',
  COOLDOWN: 'Cooldown before the next run',
  RETRY: 'Action failed — retrying',
  WAITING_FOR_INVERTER: 'Waiting for the inverter link',
  DISABLED: 'Disabled',
  INVALID: 'Invalid',
};

function phaseText(rule) {
  let text = PHASES[rule.phase] || rule.phase.replace(/_/g, ' ');
  if (rule.mode !== 'state') {
    if (rule.phase === 'IDLE') text = 'FALSE';
    if (rule.phase === 'ACTIVE') text = 'TRUE';
  }
  if (rule.remaining_s > 0) text += ` · ${rule.remaining_s} s left`;
  if (rule.failures > 1) text += ` · ${rule.failures} failed attempts`;
  return text;
}

async function saveRulesWithFeedback(next, okText) {
  try {
    const warnings = await saveRules(next);
    for (const warning of warnings) toast(`Warning: ${warning}`, false);
    if (okText) toast(okText);
    return true;
  } catch (e) {
    toast(e.message, false);
    return false;
  }
}

// Fields the firmware adds at runtime; never sent back as part of an edit.
const RUNTIME_FIELDS = ['state', 'phase', 'remaining_s', 'confirmed_state', 'last_run_s',
  'last_error', 'failures', 'error', 'gpio_level', 'restore_pending'];

function RuleRow({ rule, index, itemsByKey, editing, onEdit, onDuplicate }) {
  let description;
  if (rule.error) {
    description = rule.expression || rule.name;
  } else if (rule.expression) {
    description = rule.expression;
  } else {
    const conditions = rule.when?.all || rule.when?.any || [];
    const mode = rule.when?.all ? 'ALL' : 'ANY';
    description = `${mode}: ${conditions.map((c) =>
      `${itemsByKey[c.key]?.name || c.key} ${c.op} ${JSON.stringify(c.value)}`).join('; ')}`;
  }
  const actions = rule.error ? [] : rule.expression
    ? [...(rule.on_true || []).map((a) => `TRUE: ${actionText(a, itemsByKey)}`),
       ...(rule.on_false || []).map((a) => `FALSE: ${actionText(a, itemsByKey)}`)]
    : [actionText(rule.then, itemsByKey)];

  return (
    <div class={`rule-row ${editing ? 'editing' : ''}`}>
      <div class="rule-head">
        <strong>{rule.name}</strong>
        {!rule.error && (
          <span class="mode-badge" title={rule.mode === 'state'
            ? 'Keeps the state: re-applied after boot, reconnection, errors and every 5 min'
            : 'Runs once per confirmed change'}>
            {rule.mode === 'state' ? 'keep state' : 'on change'}
          </span>
        )}
        <span class={`state-badge ${(rule.state || 'UNKNOWN').toLowerCase()}`}>
          {rule.state || 'UNKNOWN'}
        </span>
        <label class="chk">
          <input type="checkbox" checked={rule.enabled !== false}
            onChange={(e) => saveRulesWithFeedback(rules.value.map((x, i) =>
              i === index ? { ...x, enabled: e.target.checked } : x))} />
          enabled
        </label>
        {rule.expression !== undefined && (
          <>
            <button class="rule-edit" onClick={onEdit}>Edit</button>
            <button class="rule-copy" title="Duplicate" onClick={onDuplicate}>Copy</button>
          </>
        )}
        <button class="danger" onClick={() => saveRulesWithFeedback(
          rules.value.filter((_, i) => i !== index))}>✕</button>
      </div>
      <code class="rule-expression">{description}</code>
      {rule.phase && !rule.error && (
        <div class={`rule-phase phase-${rule.phase.toLowerCase()}`}>{phaseText(rule)}</div>
      )}
      <div class="hint">
        {rule.hold_s ? `TRUE hold ${rule.hold_s} s · ` : ''}
        {rule.release_s ? `FALSE hold ${rule.release_s} s · ` : ''}
        {rule.cooldown_s ? `Cooldown ${rule.cooldown_s} s · ` : ''}
        {rule.window ? `${rule.window.from}–${rule.window.to} · ` : ''}
        {actions.join(' · ')}
      </div>
      {rule.last_error && <div class="rule-error">{rule.last_error}</div>}
      {rule.error && (
        <div class="rule-error">
          Not running: {rule.error}. The rule is kept and is checked again every 10 s
          (for example after adding a missing relay). Edit it to fix it or delete it.
        </div>
      )}
    </div>
  );
}

function limitsText(item) {
  if (!item || item.platform !== 'number') return '';
  const parts = [];
  if (item.min !== undefined && item.max !== undefined)
    parts.push(`${item.min}…${item.max}${item.uom ? ` ${item.uom}` : ''}`);
  if (item.step) parts.push(`step ${item.step}`);
  return parts.join(', ');
}

function ActionValue({ action, item, onChange }) {
  if (action.type === 'device') {
    return (
      <select value={action.on ? 'on' : 'off'}
        onChange={(e) => onChange({ on: e.target.value === 'on' })}>
        <option value="on">Turn on</option><option value="off">Turn off</option>
      </select>
    );
  }
  if (item?.platform === 'select') {
    return (
      <select value={String(action.value ?? '')} onChange={(e) => onChange({ value: e.target.value })}>
        <option value="">— value —</option>
        {(item.options || []).map((option) => <option value={option}>{option}</option>)}
      </select>
    );
  }
  if (item?.platform === 'switch') {
    return (
      <select value={action.value === true ? 'true' : action.value === false ? 'false' : ''}
        onChange={(e) => onChange({ value: e.target.value === 'true' })}>
        <option value="">— value —</option>
        <option value="true">Enabled</option><option value="false">Disabled</option>
      </select>
    );
  }
  return (
    <input type={item?.platform === 'number' ? 'number' : 'text'}
      min={item?.min} max={item?.max} step={item?.step}
      title={limitsText(item)}
      placeholder={item?.platform === 'time' ? 'HH:MM' : item?.uom ? `Value (${item.uom})` : 'Value'}
      value={action.value ?? ''}
      onInput={(e) => onChange({ value: item?.platform === 'number' && e.target.value !== ''
        ? Number(e.target.value) : e.target.value })} />
  );
}

function groupItems(list) {
  const groups = new Map();
  for (const item of list) {
    const group = item.group || 'Other';
    if (!groups.has(group)) groups.set(group, []);
    groups.get(group).push(item);
  }
  return [...groups.entries()];
}

function ActionEditor({ action, writableItems, onChange, onReplace, onDelete }) {
  const item = writableItems.find((x) => x.key === action.key);
  return (
    <div class="action-row">
      <select value={action.type}
        onChange={(e) => onReplace(e.target.value === 'write'
          ? { type: 'write', key: '', value: '' }
          : { type: 'device', id: '', on: true })}>
        <option value="device">Relay / socket</option>
        <option value="write">Inverter parameter</option>
      </select>
      {action.type === 'device' ? (
        <select value={action.id || ''} onChange={(e) => onChange({ id: e.target.value })}>
          <option value="">— device —</option>
          {devices.value.map((d) => <option value={d.id}>{d.name}</option>)}
        </select>
      ) : (
        <select value={action.key || ''} onChange={(e) => onChange({ key: e.target.value, value: '' })}>
          <option value="">— parameter —</option>
          {action.key && !item && <option value={action.key}>{action.key} (not in this profile)</option>}
          {groupItems(writableItems).map(([group, list]) => (
            <optgroup label={group}>
              {list.map((it) => <option value={it.key}>{it.name || it.key}</option>)}
            </optgroup>
          ))}
        </select>
      )}
      <ActionValue action={action} item={item} onChange={onChange} />
      <button class="danger" title="Delete action" onClick={onDelete}>✕</button>
      {item?.platform === 'number' && <div class="hint action-limits">{limitsText(item)}</div>}
    </div>
  );
}

const blankAction = () => ({ type: 'device', id: '', on: true });

// Names that mean the same on every Deye profile (resolved by the firmware
// through the profile's energy-flow map).
const COMMON_NAMES = [
  { id: 'soc', name: 'Battery SOC', flow: 'soc', uom: '%' },
  { id: 'pv_power', name: 'PV power', flow: 'pv', uom: 'W' },
  { id: 'load_power', name: 'Load power', flow: 'load', uom: 'W' },
  { id: 'grid_power', name: 'Grid power (+import / −export)', flow: 'grid', uom: 'W' },
  { id: 'battery_power', name: 'Battery power', flow: 'battery', uom: 'W' },
  { id: 'generator_power', name: 'Generator power', flow: 'generator', uom: 'W' },
];
const TIME_NAMES = [
  { id: 'hour', name: 'Hour 0–23' },
  { id: 'minute', name: 'Minute 0–59' },
  { id: 'weekday', name: 'Weekday 1=Mon … 7=Sun' },
];
const KEYWORDS = new Set(['true', 'false', 'abs', 'min', 'max']);

const blankForm = () => ({ name: '', mode: 'state', enabled: true, expression: '', hold: '',
  release: '', cooldown: '', from: '', to: '', onTrue: [blankAction()], onFalse: [] });

function formFromRule(rule) {
  const clean = (list) => (list || []).map(({ inv, ...action }) => ({ ...action }));
  return {
    name: rule.name || '', mode: rule.mode || 'event', enabled: rule.enabled !== false,
    expression: rule.expression || '',
    hold: rule.hold_s ? String(rule.hold_s) : '', release: rule.release_s ? String(rule.release_s) : '',
    cooldown: rule.cooldown_s ? String(rule.cooldown_s) : '',
    from: rule.window?.from || '', to: rule.window?.to || '',
    onTrue: clean(rule.on_true), onFalse: clean(rule.on_false),
  };
}

function ruleFromForm(form) {
  const number = (text) => (parseInt(text, 10) > 0 ? parseInt(text, 10) : 0);
  return {
    name: form.name.trim() || form.expression.trim(),
    enabled: form.enabled !== false, mode: form.mode, expression: form.expression.trim(),
    on_true: form.onTrue, on_false: form.onFalse,
    ...(number(form.hold) ? { hold_s: number(form.hold) } : {}),
    ...(number(form.release) ? { release_s: number(form.release) } : {}),
    ...(number(form.cooldown) ? { cooldown_s: number(form.cooldown) } : {}),
    ...(form.from && form.to ? { window: { from: form.from, to: form.to } } : {}),
  };
}

// Ready-made starting points; actions referring to missing parameters are
// dropped, relay actions use the first configured relay.
function templates(writableKeys) {
  const relay = devices.value[0]?.id || '';
  const write = (key, value) => (writableKeys.has(key) ? [{ type: 'write', key, value }] : []);
  return [
    { label: 'Boiler from PV surplus', form: { ...blankForm(), name: 'Boiler from PV surplus',
      expression: 'pv_power - load_power > 1500', hold: '120', release: '60',
      onTrue: [{ type: 'device', id: relay, on: true }],
      onFalse: [{ type: 'device', id: relay, on: false }] } },
    { label: 'Shed load at low SOC', form: { ...blankForm(), name: 'Shed load at low SOC',
      expression: 'soc < 25', hold: '60', release: '300',
      onTrue: [{ type: 'device', id: relay, on: false }],
      onFalse: [{ type: 'device', id: relay, on: true }] } },
    { label: 'Night grid charging', form: { ...blankForm(), name: 'Night grid charging',
      expression: 'soc < 60', from: '23:00', to: '07:00',
      onTrue: write('battery_grid_charging_switch', true),
      onFalse: write('battery_grid_charging_switch', false) } },
    { label: 'Daytime peak shaving', form: { ...blankForm(), name: 'Daytime peak shaving',
      expression: 'true', from: '07:00', to: '23:00',
      onTrue: write('grid_peak_shaving_switch', true),
      onFalse: write('grid_peak_shaving_switch', false) } },
  ];
}

function DryRun({ result }) {
  if (!result) return null;
  if (result.error) return <div class="rule-error">{result.error}</div>;
  return (
    <div class="dry-run">
      <strong>The rule is valid. Its actions would do:</strong>
      {result.actions.map((a) => {
        const now = a.current === undefined ? 'current value unknown'
          : `now ${typeof a.current === 'boolean' ? (a.current ? 'ON' : 'OFF') : a.current}`;
        const target = a.type === 'device'
          ? `relay ${a.id} → ${a.on ? 'ON' : 'OFF'}`
          : `${a.name || a.key} = ${JSON.stringify(a.value)}${a.uom ? ` ${a.uom}` : ''}` +
            (a.raw ? ` (register ${a.register} ← ${a.raw.join(', ')})` : '');
        const change = a.changes === false || (a.current !== undefined && a.type === 'write' &&
          String(a.current) === String(a.value)) ? ' · already set' : '';
        return <div class="dry-run-row">{a.branch === 'true' ? 'TRUE' : 'FALSE'}: {target} · {now}{change}</div>;
      })}
      <div class="hint">Nothing was written. Values are checked against this inverter profile.</div>
    </div>
  );
}

function RuleEditor() {
  const [form, setForm] = useState(blankForm());
  const [editIndex, setEditIndex] = useState(null);
  const [preview, setPreview] = useState(null);
  const [dryRun, setDryRun] = useState(null);
  const [cursor, setCursor] = useState(0);
  const [showSuggestions, setShowSuggestions] = useState(false);
  const [activeSuggestion, setActiveSuggestion] = useState(0);
  const [reading, setReading] = useState(false);
  const editor = useRef(null);
  const formTop = useRef(null);

  const allItems = items.value?.items || [];
  const flow = items.value?.flow || {};
  const itemsByKey = Object.fromEntries(allItems.map((item) => [item.key, item]));
  const writableItems = allItems.filter((item) => item.writable);
  const writableKeys = new Set(writableItems.map((item) => item.key));
  const commonNames = COMMON_NAMES.filter((name) => (flow[name.flow] || []).length);
  const commonById = Object.fromEntries(commonNames.map((name) => [name.id, name]));

  function commonValue(name) {
    const keys = flow[name.flow] || [];
    let sum = 0;
    for (const key of keys) {
      const value = values.value[key];
      if (typeof value !== 'number') return undefined;
      sum += value;
    }
    return Math.round(sum * 100) / 100;
  }

  // Candidates, best first: common names, GPIO inputs, live readings, then
  // settings and diagnostics (shown only when they match the typed text).
  const isPack = (item) => /^Battery \d+$/.test(item.group || '');
  const candidates = [
    ...commonNames.map((n) => ({ id: n.id, name: n.name, group: 'Any Deye', rank: 0 })),
    ...inputs.value.map((input) => ({ id: input.id, name: input.name, group: 'GPIO', rank: 1 })),
    ...TIME_NAMES.map((t) => ({ id: t.id, name: t.name, group: 'Time', rank: 2 })),
    ...allItems.filter((item) => !item.writable && item.group !== 'Info' && !isPack(item))
      .map((item) => ({ id: item.key, name: item.name || item.key, group: item.group, rank: 3 })),
    ...allItems.filter((item) => item.writable)
      .map((item) => ({ id: item.key, name: item.name || item.key, group: `Setting · ${item.group}`, rank: 4 })),
    ...allItems.filter((item) => !item.writable && (item.group === 'Info' || isPack(item)))
      .map((item) => ({ id: item.key, name: item.name || item.key, group: item.group, rank: 5 })),
  ];
  const beforeCursor = form.expression.slice(0, cursor);
  const tokenMatch = beforeCursor.match(/[A-Za-z_][A-Za-z0-9_]*$/);
  const token = tokenMatch?.[0] || '';
  const query = token.toLowerCase();
  const seen = new Set();
  const suggestions = candidates
    .filter((c) => {
      if (seen.has(c.id)) return false;
      seen.add(c.id);
      if (!query) return c.rank <= 3;
      return c.id.toLowerCase().includes(query) || c.name.toLowerCase().includes(query) ||
        (c.group || '').toLowerCase().includes(query);
    })
    .map((c) => ({ ...c, starts: c.id.toLowerCase().startsWith(query) ||
      c.name.toLowerCase().startsWith(query) ? 0 : 1 }))
    .sort((a, b) => a.starts - b.starts || a.rank - b.rank)
    .slice(0, 30);
  const names = [...new Set(form.expression
    .replace(/"[^"]*"|'[^']*'/g, ' ')
    .match(/[A-Za-z_][A-Za-z0-9_]*/g) || [])].filter((id) => !KEYWORDS.has(id));
  const referenced = names.filter((id) => itemsByKey[id] || commonById[id] ||
    inputs.value.some((input) => input.id === id) || TIME_NAMES.some((t) => t.id === id));

  function valueLabel(id) {
    const input = inputs.value.find((x) => x.id === id);
    if (input) return input.known ? (input.state ? 'ACTIVE' : 'INACTIVE') : 'no data';
    if (TIME_NAMES.some((t) => t.id === id)) return 'gateway clock';
    if (commonById[id]) {
      const value = commonValue(commonById[id]);
      return value === undefined ? 'no data' : `${value} ${commonById[id].uom}`;
    }
    const value = values.value[id];
    if (value === undefined || value === null) return 'no data';
    const uom = itemsByKey[id]?.uom;
    return `${value}${uom ? ` ${uom}` : ''}`;
  }

  // While the editor shows values, poll their groups like the Inverter tab does.
  const groupsKey = [...new Set(referenced.map((id) => itemsByKey[id]?.group).filter(Boolean))]
    .sort().join('|');
  useEffect(() => {
    setSubscriptions(currentInv.value, groupsKey ? groupsKey.split('|') : []);
  }, [groupsKey, currentInv.value]);
  useEffect(() => () => setSubscriptions(currentInv.value, []), []);

  useEffect(() => setActiveSuggestion(0), [token]);

  useEffect(() => {
    if (!showSuggestions) return;
    editor.current?.parentElement.querySelector('.suggestions button.active')
      ?.scrollIntoView({ block: 'nearest' });
  }, [activeSuggestion, showSuggestions]);

  useEffect(() => {
    if (!form.expression.trim()) {
      setPreview(null);
      return;
    }
    let active = true;
    const timer = setTimeout(async () => {
      try {
        const result = await previewExpression(currentInv.value, form.expression);
        if (active) setPreview({ state: result.state });
      } catch (e) {
        if (active) setPreview({ state: 'ERROR', error: e.message });
      }
    }, 280);
    return () => { active = false; clearTimeout(timer); };
  }, [form.expression, currentInv.value, values.value, inputs.value]);

  useEffect(() => setDryRun(null), [form]);

  function insertSuggestion(id) {
    const start = cursor - token.length;
    const expression = form.expression.slice(0, start) + id + form.expression.slice(cursor);
    const position = start + id.length;
    setForm({ ...form, expression });
    setCursor(position);
    setShowSuggestions(false);
    editor.current?.focus();
    requestAnimationFrame(() => editor.current?.setSelectionRange(position, position));
  }

  function onSuggestionKey(event) {
    if (event.key === 'Escape') {
      setShowSuggestions(false);
      return;
    }
    if (!['ArrowDown', 'ArrowUp', 'Enter', 'Tab'].includes(event.key)) return;
    if (!showSuggestions) {
      if (event.key === 'ArrowDown' || event.key === 'ArrowUp') {
        event.preventDefault();
        setShowSuggestions(true);
      }
      return;
    }
    if (!suggestions.length) return;
    event.preventDefault();
    if (event.key === 'ArrowDown')
      setActiveSuggestion((activeSuggestion + 1) % suggestions.length);
    else if (event.key === 'ArrowUp')
      setActiveSuggestion((activeSuggestion - 1 + suggestions.length) % suggestions.length);
    else insertSuggestion(suggestions[activeSuggestion]?.id || suggestions[0].id);
  }

  async function readReferenced() {
    const keys = [...new Set(referenced.flatMap((id) =>
      (itemsByKey[id] ? [id] : commonById[id] ? flow[commonById[id].flow] || [] : [])))];
    if (!keys.length) return toast('GPIO inputs and the clock update automatically; nothing to read');
    setReading(true);
    try {
      await requestRead(currentInv.value, keys);
      toast(`Read ${keys.length} parameter${keys.length === 1 ? '' : 's'}`);
    } catch (e) { toast(e.message, false); }
    finally { setReading(false); }
  }

  function setAction(branch, index, patch, replace = false) {
    setForm({ ...form, [branch]: form[branch].map((action, i) =>
      i === index ? (replace ? patch : { ...action, ...patch }) : action) });
  }

  function load(next, index = null) {
    setForm(next);
    setEditIndex(index);
    setPreview(null);
    setShowSuggestions(false);
    formTop.current?.scrollIntoView({ behavior: 'smooth', block: 'start' });
  }

  function cancel() {
    load(blankForm());
  }

  async function checkActions() {
    if (!form.expression.trim()) return toast('Expression is required', false);
    try {
      setDryRun(await validateRule(ruleFromForm(form)));
    } catch (e) {
      setDryRun({ error: e.message });
    }
  }

  async function save() {
    if (!form.expression.trim()) return toast('Expression is required', false);
    if (preview?.state === 'ERROR') return toast(preview.error, false);
    const rule = ruleFromForm(form);
    const editing = editIndex !== null && editIndex < rules.value.length;
    const next = editing
      ? rules.value.map((existing, i) => (i === editIndex ? rule : existing))
      : [...rules.value, rule];
    const saved = await saveRulesWithFeedback(next, editing ? 'Rule updated.'
      : form.mode === 'state'
        ? 'Rule saved. The current state is applied as soon as it is confirmed.'
        : 'Rule saved. No action runs on the initial reading.');
    if (saved) {
      setForm(blankForm());
      setEditIndex(null);
      setPreview(null);
    }
  }

  const strip = (rule) => Object.fromEntries(Object.entries(rule)
    .filter(([key]) => !RUNTIME_FIELDS.includes(key)));

  return (
    <div class="card">
      <h3>Automation rules</h3>
      <div class="hint">
        Clock for windows and hour/weekday: {{
          ntp: 'internet time (NTP)', inverter: 'inverter clock (no internet time)',
          none: 'not available — time-based rules stay UNKNOWN',
        }[status.value?.time_source] || 'unknown'}.
      </div>
      {rules.value.map((rule, index) => (
        <RuleRow rule={rule} index={index} itemsByKey={itemsByKey} editing={index === editIndex}
          onEdit={() => load(formFromRule(strip(rule)), index)}
          onDuplicate={() => load({ ...formFromRule(strip(rule)), name: `${rule.name} (copy)` })} />
      ))}
      {rules.value.length === 0 && <div class="hint">No rules yet.</div>}

      <h4 ref={formTop}>{editIndex !== null ? `Edit rule: ${rules.value[editIndex]?.name || ''}`
        : 'New expression rule'}</h4>
      {allItems.length === 0 && (
        <div class="banner">
          No inverter profile is loaded. Select deye_p3 or deye_hybrid in System;
          automation editing will then work even while the inverter is offline.
        </div>
      )}
      {editIndex === null && (
        <div class="templates">
          <span class="hint">Start from a template:</span>
          {templates(writableKeys).map((t) => (
            <button class="template" onClick={() => load(t.form)}>{t.label}</button>
          ))}
        </div>
      )}
      <input class="rule-name" placeholder="Name (optional)" value={form.name}
        onInput={(e) => setForm({ ...form, name: e.target.value })} />
      <div class="mode-select">
        <label class="chk">
          <input type="radio" name="rule-mode" checked={form.mode === 'state'}
            onChange={() => setForm({ ...form, mode: 'state' })} />
          <span><strong>Keep state</strong> (recommended) — while the condition is TRUE the
            TRUE actions describe the desired state, otherwise the FALSE actions. Applied after
            boot, after the inverter reconnects, after errors (retry 5 s → 15 s → 1 min → 5 min)
            and every 5 minutes.</span>
        </label>
        <label class="chk">
          <input type="radio" name="rule-mode" checked={form.mode === 'event'}
            onChange={() => setForm({ ...form, mode: 'event' })} />
          <span><strong>On change only</strong> — actions run once when the condition changes;
            the state at boot is only remembered; failed actions are not retried.</span>
        </label>
      </div>
      <div class="expression-wrap">
        <textarea ref={editor} class="expression-input" rows="3" spellcheck={false}
          placeholder="soc < 30 && (pv_power - load_power < 500 || gpio_4)"
          value={form.expression}
          onInput={(e) => {
            setForm({ ...form, expression: e.target.value });
            setCursor(e.target.selectionStart);
            setShowSuggestions(true);
          }}
          onFocus={(e) => { setCursor(e.target.selectionStart); setShowSuggestions(true); }}
          onClick={(e) => { setCursor(e.target.selectionStart); setShowSuggestions(true); }}
          onKeyDown={onSuggestionKey}
          onKeyUp={(e) => setCursor(e.target.selectionStart)}
          onBlur={() => setTimeout(() => setShowSuggestions(false), 150)} />
        {showSuggestions && suggestions.length > 0 && (
          <div class="suggestions" role="listbox">
            {suggestions.map((suggestion, index) => (
              <button class={index === activeSuggestion ? 'active' : ''} role="option"
                aria-selected={index === activeSuggestion}
                onMouseEnter={() => setActiveSuggestion(index)}
                onMouseDown={(e) => { e.preventDefault(); insertSuggestion(suggestion.id); }}>
                <span>{suggestion.name}<em class="suggestion-group">{suggestion.group}</em></span>
                <code>{suggestion.id}</code>
                <small>{valueLabel(suggestion.id)}</small>
              </button>
            ))}
          </div>
        )}
      </div>
      <div class="expression-status">
        <span>Live preview (cached values, no Modbus request)</span>
        {preview && <span class={`state-badge ${preview.state.toLowerCase()}`}>{preview.state}</span>}
      </div>
      {referenced.length > 0 && (
        <div class="referenced-values">
          <div class="referenced-head">
            <strong>Values used in this expression</strong>
            <button disabled={reading} onClick={readReferenced}>
              {reading ? 'Reading…' : 'Read values'}
            </button>
          </div>
          {referenced.map((id) => (
            <div class="referenced-row">
              <span>{itemsByKey[id]?.name || commonById[id]?.name ||
                inputs.value.find((input) => input.id === id)?.name ||
                TIME_NAMES.find((t) => t.id === id)?.name || id}
                <code>{id}</code>
              </span>
              <strong>{valueLabel(id)}</strong>
            </div>
          ))}
        </div>
      )}
      {preview?.error && <div class="rule-error">{preview.error}</div>}
      <div class="hint expression-help">
        Names, numbers, "strings", true/false, ( ), !, &&, ||, ==, !=, &lt;, &lt;=, &gt;, &gt;=,
        + − * /, abs(x), min(a, b), max(a, b). Common names work on any Deye: soc, pv_power,
        load_power, grid_power, battery_power; time: hour, minute, weekday.
        Example: <code>pv_power - load_power &gt; 1500 &amp;&amp; soc &gt; 60</code>.
        UNKNOWN never triggers an action.
      </div>

      {['onTrue', 'onFalse'].map((branch) => (
        <div class="action-group">
          <h4>{form.mode === 'state'
            ? (branch === 'onTrue' ? 'While the condition is TRUE' : 'While the condition is FALSE')
            : (branch === 'onTrue' ? 'When condition becomes TRUE' : 'When condition becomes FALSE')}</h4>
          {form[branch].map((action, index) => (
            <ActionEditor action={action} writableItems={writableItems}
              onChange={(patch) => setAction(branch, index, patch)}
              onReplace={(action) => setAction(branch, index, action, true)}
              onDelete={() => setForm({ ...form, [branch]: form[branch].filter((_, i) => i !== index) })} />
          ))}
          <button onClick={() => setForm({ ...form, [branch]: [...form[branch], blankAction()] })}>
            + Add action
          </button>
        </div>
      ))}

      <div class="form-grid timing-grid">
        <input type="number" min="0" max="86400" title="TRUE hold, seconds"
          placeholder="TRUE hold, seconds" value={form.hold}
          onInput={(e) => setForm({ ...form, hold: e.target.value })} />
        <input type="number" min="0" max="86400" title="FALSE hold, seconds"
          placeholder="FALSE hold, seconds" value={form.release}
          onInput={(e) => setForm({ ...form, release: e.target.value })} />
        <input type="number" min="0" max="86400" title="Cooldown between action runs, seconds"
          placeholder="Cooldown, seconds" value={form.cooldown}
          onInput={(e) => setForm({ ...form, cooldown: e.target.value })} />
        <input type="time" title="Window start" value={form.from}
          onInput={(e) => setForm({ ...form, from: e.target.value })} />
        <input type="time" title="Window end" value={form.to}
          onInput={(e) => setForm({ ...form, to: e.target.value })} />
      </div>
      <div class="rule-buttons">
        <button class="check-actions" onClick={checkActions}>Check actions</button>
        {editIndex !== null && <button onClick={cancel}>Cancel editing</button>}
        <button class="save" onClick={save}>{editIndex !== null ? 'Save changes' : 'Save rule'}</button>
      </div>
      <DryRun result={dryRun} />
      <div class="hint">
        TRUE/FALSE holds require the condition to stay stable before it counts, so short
        spikes are ignored. Cooldown is the minimum pause between action runs. Outside the
        time window the condition is FALSE; without a clock it is UNKNOWN.
        UNKNOWN (no fresh data) never runs actions and keeps the last applied state.
        Values older than three poll intervals (at least 30 s) count as UNKNOWN.
        Multiple actions run in order and stop at the first error.
      </div>
    </div>
  );
}

export function Automation() {
  return <div><DeviceEditor /><InputEditor /><RuleEditor /></div>;
}

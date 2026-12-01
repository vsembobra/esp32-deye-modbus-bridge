// Automation: relays, debounced GPIO inputs and safe expression rules.
import { useEffect, useRef, useState } from 'preact/hooks';
import {
  devices, inputs, rules, items, values, currentInv,
  saveDevices, saveInputs, saveRules, toggleDevice, previewExpression, requestRead, toast,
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

function actionText(action) {
  return action.type === 'write'
    ? `write ${action.key} = ${JSON.stringify(action.value)}`
    : `${action.id} → ${action.on ? 'ON' : 'OFF'}`;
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

function RuleRow({ rule, index, itemsByKey }) {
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
    ? [...(rule.on_true || []).map((a) => `TRUE: ${actionText(a)}`),
       ...(rule.on_false || []).map((a) => `FALSE: ${actionText(a)}`)]
    : [actionText(rule.then)];

  async function change(next) {
    await saveRulesWithFeedback(next);
  }

  return (
    <div class="rule-row">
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
            onChange={(e) => change(rules.value.map((x, i) =>
              i === index ? { ...x, enabled: e.target.checked } : x))} />
          enabled
        </label>
        <button class="danger" onClick={() => change(rules.value.filter((_, i) => i !== index))}>✕</button>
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
          (for example after adding a missing relay). Delete it if it is no longer needed.
        </div>
      )}
    </div>
  );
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
      placeholder={item?.uom ? `Value (${item.uom})` : 'Value'} value={action.value ?? ''}
      onInput={(e) => onChange({ value: item?.platform === 'number' && e.target.value !== ''
        ? Number(e.target.value) : e.target.value })} />
  );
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
          {writableItems.map((it) => <option value={it.key}>{it.name || it.key}</option>)}
        </select>
      )}
      <ActionValue action={action} item={item} onChange={onChange} />
      <button class="danger" title="Delete action" onClick={onDelete}>✕</button>
    </div>
  );
}

const blankAction = () => ({ type: 'device', id: '', on: true });

function RuleEditor() {
  const blank = { name: '', mode: 'state', expression: '', hold: '', release: '', cooldown: '',
    from: '', to: '', onTrue: [blankAction()], onFalse: [] };
  const [form, setForm] = useState(blank);
  const [preview, setPreview] = useState(null);
  const [cursor, setCursor] = useState(0);
  const [showSuggestions, setShowSuggestions] = useState(false);
  const [activeSuggestion, setActiveSuggestion] = useState(0);
  const [reading, setReading] = useState(false);
  const editor = useRef(null);

  const allItems = items.value?.items || [];
  const itemsByKey = Object.fromEntries(allItems.map((item) => [item.key, item]));
  const writableItems = allItems.filter((item) => item.writable);
  const sensorItems = allItems.filter((item) => !item.writable &&
    (item.platform === 'sensor' || item.platform === 'binary_sensor') &&
    item.group !== 'Info' && !/^Battery \d+$/.test(item.group || ''));
  const beforeCursor = form.expression.slice(0, cursor);
  const tokenMatch = beforeCursor.match(/[A-Za-z_][A-Za-z0-9_]*$/);
  const token = tokenMatch?.[0] || '';
  const query = token.toLowerCase();
  const suggestions = [
    ...sensorItems.map((item) => ({ id: item.key, name: item.name || item.key, uom: item.uom,
      value: values.value[item.key] })),
    ...inputs.value.map((input) => ({ id: input.id, name: input.name,
      value: input.known ? input.state : undefined })),
  ].filter((item, index, list) =>
    (!query || item.id.toLowerCase().includes(query) || item.name.toLowerCase().includes(query)) &&
    list.findIndex((x) => x.id === item.id) === index).slice(0, 12);
  const referenced = [...new Set(form.expression.match(/[A-Za-z_][A-Za-z0-9_]*/g) || [])]
    .filter((id) => itemsByKey[id] || inputs.value.some((input) => input.id === id));

  function valueLabel(id) {
    const input = inputs.value.find((x) => x.id === id);
    if (input) return input.known ? (input.state ? 'ACTIVE' : 'INACTIVE') : 'no data';
    const value = values.value[id];
    if (value === undefined || value === null) return 'no data';
    const uom = itemsByKey[id]?.uom;
    return `${value}${uom ? ` ${uom}` : ''}`;
  }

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
    const keys = referenced.filter((id) => itemsByKey[id]);
    if (!keys.length) return toast('GPIO inputs update automatically; no Modbus values to read');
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

  async function add() {
    if (!form.expression.trim()) return toast('Expression is required', false);
    if (preview?.state === 'ERROR') return toast(preview.error, false);
    const rule = {
      name: form.name.trim() || form.expression,
      enabled: true, mode: form.mode, expression: form.expression.trim(),
      on_true: form.onTrue, on_false: form.onFalse,
      ...(parseInt(form.hold, 10) > 0 ? { hold_s: parseInt(form.hold, 10) } : {}),
      ...(parseInt(form.release, 10) > 0 ? { release_s: parseInt(form.release, 10) } : {}),
      ...(parseInt(form.cooldown, 10) > 0 ? { cooldown_s: parseInt(form.cooldown, 10) } : {}),
      ...(form.from && form.to ? { window: { from: form.from, to: form.to } } : {}),
    };
    const saved = await saveRulesWithFeedback([...rules.value, rule], form.mode === 'state'
      ? 'Rule saved. The current state is applied as soon as it is confirmed.'
      : 'Rule saved. No action runs on the initial reading.');
    if (saved) {
      setForm(blank);
      setPreview(null);
    }
  }

  return (
    <div class="card">
      <h3>Automation rules</h3>
      {rules.value.map((rule, index) => (
        <RuleRow rule={rule} index={index} itemsByKey={itemsByKey} />
      ))}
      {rules.value.length === 0 && <div class="hint">No rules yet.</div>}

      <h4>New expression rule</h4>
      {allItems.length === 0 && (
        <div class="banner">
          No inverter profile is loaded. Select deye_p3 or deye_hybrid in System;
          automation editing will then work even while the inverter is offline.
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
          placeholder="battery_sensor < 30 && (!grid_binary_sensor || gpio_4)"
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
                <span>{suggestion.name}</span><code>{suggestion.id}</code>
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
              <span>{itemsByKey[id]?.name || inputs.value.find((input) => input.id === id)?.name || id}
                <code>{id}</code>
              </span>
              <strong>{valueLabel(id)}</strong>
            </div>
          ))}
        </div>
      )}
      {preview?.error && <div class="rule-error">{preview.error}</div>}
      <div class="hint expression-help">
        Names, numbers, "strings", true/false, parentheses, !, &&, ||, ==, !=, &lt;, &lt;=, &gt;, &gt;=.
        UNKNOWN never triggers an action.
      </div>

      {['onTrue', 'onFalse'].map((branch) => (
        <div class="action-group">
          <h4>{branch === 'onTrue' ? 'When condition becomes TRUE' : 'When condition becomes FALSE'}</h4>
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
        <button class="save" onClick={add}>Save rule</button>
      </div>
      <div class="hint">
        TRUE/FALSE holds require the condition to stay stable before it counts, so short
        spikes are ignored. Cooldown is the minimum pause between action runs. Outside the
        time window the condition is FALSE; without a synchronized clock it is UNKNOWN.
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

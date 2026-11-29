// Settings tab: structured like the inverter's own LCD menu.
// Pages come from the profile's "layout"; read-only sensors never appear here
// and the firmware re-validates every write (range/options + read-back).
//
// Editing is STAGED: changing a control only marks a local draft, nothing is
// sent to the inverter until "Save" is pressed. "Cancel" drops all drafts.
// Writes go out sequentially, one changed parameter at a time.
// Pages marked "locked" (Grid Setting, Advanced Function) require the UI
// password — same idea as the password prompt on the inverter display.
import { useEffect, useMemo, useRef, useState } from 'preact/hooks';
import {
  items, values, writeItem, requestRead, currentInv, toast, unlock,
} from '../store.js';

// ------------------------------------------------------- staged page state ---

// useDrafts: local edits for one page. draftOf(key) returns the pending value
// or undefined; setDraft stages a change (undefined value = back to current).
function useDrafts() {
  const [drafts, setDrafts] = useState({});
  const [saving, setSaving] = useState(false);

  const dirtyKeys = Object.keys(drafts).filter((k) => drafts[k] !== undefined);

  function setDraft(key, value, current) {
    setDrafts((d) => ({
      ...d,
      // Number inputs keep their raw text while typing, so backspace, a minus
      // sign and decimal separators are not overwritten by the old value.
      [key]: value === current ? undefined : value,
    }));
  }

  async function save() {
    if (!dirtyKeys.length) return;
    setSaving(true);
    const remaining = { ...drafts };
    for (const key of dirtyKeys) {
      const definition = items.value?.items.find((it) => it.key === key);
      let value = drafts[key];
      if (definition?.platform === 'number' && typeof value === 'string')
        value = value.trim() === '' ? NaN : Number(value);
      if (definition?.platform === 'number' && !Number.isFinite(value)) {
        toast(`${key}: invalid number`, false);
        break;
      }
      try {
        await writeItem(currentInv.value, key, value);
        delete remaining[key];
      } catch (e) {
        toast(`${key}: ${e.message}`, false);
        break;  // stop at the first failure, keep the rest staged
      }
    }
    if (!Object.keys(remaining).filter((k) => remaining[k] !== undefined).length) {
      toast('Saved and verified');
    }
    setDrafts(remaining);
    setSaving(false);
  }

  return { drafts, dirtyKeys, saving, setDraft, save, cancel: () => setDrafts({}) };
}

function SaveBar({ dirtyKeys, saving, onSave, onCancel }) {
  if (!dirtyKeys.length) return null;
  return (
    <div class="savebar">
      <span>{dirtyKeys.length} unsaved change{dirtyKeys.length > 1 ? 's' : ''}</span>
      <button class="save" disabled={saving} onClick={onSave}>
        {saving ? 'Saving…' : 'Save'}
      </button>
      <button disabled={saving} onClick={onCancel}>Cancel</button>
    </div>
  );
}

// ------------------------------------------------------------ field editor ---

function Editor({ it, drafts, setDraft, disabled }) {
  const current = values.value[it.key];
  const draft = drafts[it.key];
  const value = draft !== undefined ? draft : current;

  let control;
  if (it.platform === 'number') {
    control = (
      <span class="ctrl">
        <input
          type="number"
          value={value ?? ''}
          min={it.min}
          max={it.max}
          step={it.step || 1}
          disabled={disabled}
          onChange={(e) => setDraft(it.key, e.target.value, current)}
        />
        {it.uom && <span class="tile-unit">{it.uom}</span>}
        {it.min !== undefined && <div class="hint">{it.min}…{it.max}</div>}
      </span>
    );
  } else if (it.platform === 'select') {
    control = (
      <select value={value ?? ''} disabled={disabled}
        onChange={(e) => setDraft(it.key, e.target.value, current)}>
        <option value="" disabled>select…</option>
        {(it.options || []).map((o) => <option key={o} value={o}>{o}</option>)}
      </select>
    );
  } else if (it.platform === 'switch') {
    const onVal = it.on_val ?? 1;
    const isOn = value === onVal || value === 'on' || value === true;
    control = (
      <button class={`switch ${isOn ? 'on' : ''}`} disabled={disabled}
        onClick={() => setDraft(it.key, !isOn, current)}>
        {isOn ? 'ON' : 'OFF'}{current === undefined ? ' ?' : ''}
      </button>
    );
  } else if (it.platform === 'time') {
    control = (
      <input type="time" value={value ?? ''} disabled={disabled}
        onChange={(e) => setDraft(it.key, e.target.value, current)} />
    );
  } else if (it.platform === 'datetime') {
    control = (
      <span class="ctrl">
        <input type="datetime-local" step="1" disabled={disabled}
          value={value ? String(value).replace(' ', 'T') : ''}
          onChange={(e) => setDraft(it.key, e.target.value.replace('T', ' '), current)} />
        <button disabled={disabled} title="Take this device's time"
          onClick={() => setDraft(it.key, new Date().toLocaleString('sv-SE').slice(0, 19), current)}>
          now
        </button>
      </span>
    );
  }

  return (
    <div class={`setting-row ${draft !== undefined ? 'dirty' : ''}`}>
      <div class="setting-name">
        {it.name || it.key}
        {typeof current === 'string' && it.platform !== 'select' && it.platform !== 'datetime' && (
          <div class="hint">{current}</div>
        )}
      </div>
      {control}
    </div>
  );
}

// ------------------------------------------------------ time-of-use editor ---
//
// The inverter stores only the START time of each of the 6 segments; every
// segment runs until the next one starts, and the six segments tile the whole
// day. So editing a start time implicitly moves the end of the previous
// segment — the editor shows that coupling and keeps the starts strictly
// increasing, so the 24 h coverage can never get gaps or overlaps.
// Everything is staged and sent only on Save.

function toMin(s) {
  if (typeof s !== 'string') return null;
  const [h, m] = s.split(':').map(Number);
  return isNaN(h) || isNaN(m) ? null : h * 60 + m;
}
function toHHMM(min) {
  return `${String(Math.floor(min / 60)).padStart(2, '0')}:${String(min % 60).padStart(2, '0')}`;
}

function ToUEditor({ tou, disabled }) {
  const { drafts, dirtyKeys, saving, setDraft, save, cancel } = useDrafts();
  const defs = items.value?.items || [];
  const defsByKey = Object.fromEntries(defs.map((d) => [d.key, d]));
  const vals = values.value;
  const controlsDisabled = disabled || saving;

  const val = (key) => (drafts[key] !== undefined ? drafts[key] : vals[key]);
  const starts = (tou.time || []).map((k) => toMin(val(k)));
  const ready = starts.every((s) => s !== null);
  const daysDef = tou.days ? defsByKey[tou.days] : null;

  function stageStart(i, min) {
    const prev = i > 0 ? starts[i - 1] : -1;
    const next = i < starts.length - 1 ? starts[i + 1] : 24 * 60;
    // keep starts strictly increasing: the whole day stays covered
    if (min <= prev) {
      toast(`Segment ${i + 1} cannot start before the previous segment ends (${toHHMM(prev)})`, false);
      return;
    }
    if (min >= next) {
      toast(`Segment ${i + 1} would overlap the next segment (${toHHMM(next)})`, false);
      return;
    }
    setDraft(tou.time[i], toHHMM(min), vals[tou.time[i]]);
  }

  if (!ready) {
    return <div class="hint">Press Read to load all Time of Use values from the inverter.</div>;
  }

  return (
    <div>
      {daysDef && (
        <div class="setting-row">
          <div class="setting-name">Days (Setup)</div>
          <select
            value={val(daysDef.key) ?? ''}
            disabled={controlsDisabled}
            onChange={(e) => setDraft(daysDef.key, e.target.value, vals[daysDef.key])}
          >
            <option value="" disabled>select…</option>
            {(daysDef.options || []).map((o) => <option key={o} value={o}>{o}</option>)}
          </select>
        </div>
      )}
      <div class="tou-scroll">
      <table class="vals tou-table">
        <thead>
          <tr>
            <th></th>
            <th>Charge</th>
            <th>Start</th>
            <th>End</th>
            <th>Power</th>
            <th>SOC</th>
          </tr>
        </thead>
        <tbody>
          {(tou.time || []).map((timeKey, i) => {
            const endLabel = i < starts.length - 1
              ? toHHMM(starts[i + 1])
              : `${toHHMM(starts[0])} (next day)`;
            const chargingKey = tou.charging?.[i];
            const chargingDef = chargingKey ? defsByKey[chargingKey] : null;
            const powerDef = defsByKey[tou.power?.[i]];
            const socDef = defsByKey[tou.soc?.[i]];
            return (
              <tr key={timeKey}>
                <td class="hint">#{i + 1}</td>
                <td>
                  {chargingDef && (
                    <select
                      value={val(chargingKey) ?? ''}
                      disabled={controlsDisabled}
                      onChange={(e) => setDraft(chargingKey, e.target.value, vals[chargingKey])}
                    >
                      <option value="" disabled>—</option>
                      {(chargingDef.options || []).map((o) => <option key={o} value={o}>{o}</option>)}
                    </select>
                  )}
                </td>
                <td>
                  <input
                    type="time"
                    value={toHHMM(starts[i])}
                    disabled={controlsDisabled}
                    onChange={(e) => {
                      const v = toMin(e.target.value);
                      if (v !== null) stageStart(i, v);
                    }}
                  />
                </td>
                <td class="hint" title={i === starts.length - 1 ? 'until segment 1 starts tomorrow' : ''}>
                  {endLabel}
                </td>
                <td>
                  {powerDef && (
                    <input
                      type="number"
                      class="tou-num"
                      title={`Power, ${powerDef.uom || 'W'}`}
                      value={val(powerDef.key) ?? ''}
                      min={powerDef.min}
                      max={powerDef.max}
                      step={powerDef.step || 1}
                      disabled={controlsDisabled}
                      onChange={(e) => setDraft(powerDef.key, e.target.value, vals[powerDef.key])}
                    />
                  )}
                </td>
                <td>
                  {socDef && (
                    <input
                      type="number"
                      class="tou-num"
                      title="Battery SOC, %"
                      value={val(socDef.key) ?? ''}
                      min={socDef.min}
                      max={socDef.max}
                      step={socDef.step || 1}
                      disabled={controlsDisabled}
                      onChange={(e) => setDraft(socDef.key, e.target.value, vals[socDef.key])}
                    />
                  )}
                </td>
              </tr>
            );
          })}
        </tbody>
      </table>
      </div>
      <div class="hint">
        Segments tile the whole 24 h with no gaps: a segment ends when the next
        one starts. Changing a start time shifts the neighbouring end
        automatically; the order is protected against overlaps.
      </div>
      <SaveBar dirtyKeys={dirtyKeys} saving={saving} onSave={save} onCancel={cancel} />
    </div>
  );
}

// ---------------------------------------------------------------- pages ---

function Page({ page, defsByKey, open, onToggle, unlocked }) {
  const [password, setPassword] = useState('');
  const [checking, setChecking] = useState(false);
  const [hasRead, setHasRead] = useState(false);
  const [reading, setReading] = useState(false);
  const generation = useRef(0);
  const { drafts, dirtyKeys, saving, setDraft, save, cancel } = useDrafts();
  const locked = page.locked && !unlocked.value;

  const readKeys = useMemo(() => {
    const keys = [...(page.items || [])];
    if (page.tou) {
      for (const value of Object.values(page.tou)) {
        if (Array.isArray(value)) keys.push(...value);
        else keys.push(value);
      }
    }
    return [...new Set(keys)].filter((key) => defsByKey[key]);
  }, [page, defsByKey]);

  useEffect(() => {
    if (!open) {
      generation.current += 1;
      setHasRead(false);
      setReading(false);
      cancel();
    }
  }, [open]);

  async function readCurrent() {
    const token = ++generation.current;
    cancel();
    setHasRead(false);
    setReading(true);
    try {
      await requestRead(currentInv.value, readKeys);
      if (token !== generation.current) return;
      setHasRead(true);
      toast('Current settings read from the inverter');
    } catch (e) {
      if (token === generation.current) toast(`Read failed: ${e.message}`, false);
    } finally {
      if (token === generation.current) setReading(false);
    }
  }

  async function tryUnlock() {
    setChecking(true);
    try {
      await unlock(password);
      unlocked.value = true;
      sessionStorage.setItem('settings_unlocked', '1');
      toast('Section unlocked');
    } catch {
      toast('Wrong password', false);
    } finally {
      setChecking(false);
    }
  }

  const disabled = !hasRead || reading || saving;
  return (
    <div class="card group">
      <div class="group-head" onClick={onToggle}>
        <span>{page.locked ? '🔒 ' : ''}{page.title}</span>
        <span>{open ? '▲' : '▼'}</span>
      </div>
      {open && (locked ? (
        <div class="ctrl" style={{ marginTop: 8 }}>
          <input
            type="password"
            placeholder="Password (default 1234)"
            value={password}
            onInput={(e) => setPassword(e.target.value)}
            onKeyDown={(e) => e.key === 'Enter' && tryUnlock()}
          />
          <button disabled={checking || password.length < 4} onClick={tryUnlock}>
            Unlock
          </button>
          <div class="hint">
            Protected section, same as on the inverter display: a wrong change
            can disrupt grid operation.
          </div>
        </div>
      ) : (
        <>
          <div class="readbar">
            <button disabled={reading || !readKeys.length} onClick={readCurrent}>
              {reading ? 'Reading…' : hasRead ? 'Read again' : 'Read'}
            </button>
            <span class="hint">
              {hasRead
                ? 'Current values loaded. Changes are sent only when you press Save.'
                : 'Press Read before editing. Settings are never polled in the background.'}
            </span>
          </div>
          {page.tou ? (
            <ToUEditor tou={page.tou} disabled={!hasRead || reading} />
          ) : (
            <>
              {(page.items || []).map((key) => {
                const it = defsByKey[key];
                return it ? (
                  <Editor key={key} it={it} drafts={drafts} disabled={disabled} setDraft={setDraft} />
                ) : null;
              })}
              <SaveBar dirtyKeys={dirtyKeys} saving={saving} onSave={save} onCancel={cancel} />
            </>
          )}
        </>
      ))}
    </div>
  );
}

// ------------------------------------------------------------------- tab ---

export function InverterSettings() {
  const [openPage, setOpenPage] = useState(0);
  // module-level so it survives tab switches within the session
  if (!InverterSettings.unlocked) {
    InverterSettings.unlocked = { value: sessionStorage.getItem('settings_unlocked') === '1' };
  }
  const unlocked = InverterSettings.unlocked;

  const layout = items.value?.layout || [];
  const defs = items.value?.items || [];
  const defsByKey = useMemo(() => Object.fromEntries(defs.map((d) => [d.key, d])), [defs]);

  // writable items not covered by any page still get a safe place
  const covered = useMemo(() => {
    const set = new Set();
    for (const p of layout) {
      for (const k of p.items || []) set.add(k);
      if (p.tou) {
        for (const arr of Object.values(p.tou)) {
          if (Array.isArray(arr)) arr.forEach((k) => set.add(k));
          else set.add(arr);
        }
      }
    }
    return set;
  }, [layout]);
  const rest = defs.filter((d) => d.writable && !covered.has(d.key));

  if (!items.value) return <div class="card">Loading…</div>;

  return (
    <div>
      <div class="banner">
        Same structure as the inverter menu. Nothing is sent while you edit —
        press Save to apply the changes; the gateway validates every value and
        confirms each write by reading it back.
      </div>
      {layout.map((page, i) => (
        <Page
          key={page.title}
          page={page}
          defsByKey={defsByKey}
          open={openPage === i}
          onToggle={() => setOpenPage(openPage === i ? -1 : i)}
          unlocked={unlocked}
        />
      ))}
      {rest.length > 0 && (
        <Page
          page={{ title: 'Other parameters', items: rest.map((d) => d.key) }}
          defsByKey={defsByKey}
          open={openPage === layout.length}
          onToggle={() => setOpenPage(openPage === layout.length ? -1 : layout.length)}
          unlocked={unlocked}
        />
      )}
    </div>
  );
}

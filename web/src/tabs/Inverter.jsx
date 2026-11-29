// Inverter tab: only expanded groups are polled, updating over WebSocket.
import { useEffect, useMemo, useState } from 'preact/hooks';
import { currentInv, items, setSubscriptions, values } from '../store.js';

function fmt(it, v) {
  if (v === undefined || v === null) return '—';
  if (typeof v === 'number') {
    const rounded = Math.round(v * 100) / 100;
    return `${rounded}${it.uom ? ' ' + it.uom : ''}`;
  }
  return String(v);
}

function Group({ name, rows, open, onToggle }) {
  return (
    <div class="card group">
      <div class="group-head" onClick={onToggle}>
        <span>{name}</span>
        <span class="group-count">{rows.length} {open ? '▲' : '▼'}</span>
      </div>
      {open && (
        <table class="vals">
          <tbody>
            {rows.map((it) => (
              <tr key={it.key}>
                <td>{it.name || it.key}</td>
                <td class="val">{fmt(it, values.value[it.key])}</td>
              </tr>
            ))}
          </tbody>
        </table>
      )}
    </div>
  );
}

export function Inverter() {
  const [filter, setFilter] = useState('');
  const [showPacks, setShowPacks] = useState(false);
  const [openGroups, setOpenGroups] = useState(['PV', 'Battery', 'Grid']);
  const hasPacks = useMemo(() => (items.value?.items || [])
    .some((it) => /^Battery \d+$/.test(it.group)), [items.value]);
  const groups = useMemo(() => {
    if (!items.value) return [];
    const f = filter.trim().toLowerCase();
    const byGroup = new Map();
    for (const it of items.value?.items || []) {
      if (!showPacks && /^Battery \d+$/.test(it.group)) continue;
      if (f && !`${it.name} ${it.key}`.toLowerCase().includes(f)) continue;
      if (!byGroup.has(it.group)) byGroup.set(it.group, []);
      byGroup.get(it.group).push(it);
    }
    return [...byGroup.entries()];
  }, [items.value, filter, showPacks]);

  useEffect(() => {
    setSubscriptions(currentInv.value, openGroups);
    return () => setSubscriptions(currentInv.value, []);
  }, [currentInv.value, openGroups]);

  if (!items.value) return <div class="card">Loading…</div>;

  return (
    <div>
      <input
        class="search"
        placeholder="Search parameter…"
        value={filter}
        onInput={(e) => setFilter(e.target.value)}
      />
      <div class="hint" style={{ marginBottom: 10 }}>
        Only expanded groups are refreshed. Collapse a group to stop its polling.
      </div>
      {hasPacks && (
        <button
          style={{ marginBottom: 12 }}
          onClick={() => {
            setShowPacks(!showPacks);
            if (showPacks) setOpenGroups((current) =>
              current.filter((group) => !/^Battery \d+$/.test(group)));
          }}
        >
          {showPacks ? 'Hide battery packs' : 'Show battery packs (HV)'}
        </button>
      )}
      {groups.map(([name, rows]) => (
        <Group
          key={name}
          name={name}
          rows={rows}
          open={openGroups.includes(name)}
          onToggle={() => setOpenGroups((current) => (
            current.includes(name)
              ? current.filter((group) => group !== name)
              : [...current, name]
          ))}
        />
      ))}
    </div>
  );
}

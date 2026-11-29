// Dashboard: energy flow + the most important live numbers.
import { items, values, status, currentInv } from '../store.js';
import { EnergyFlow } from '../EnergyFlow.jsx';

function flowValue(keys, vals) {
  for (const k of keys || []) {
    const v = vals[k];
    if (typeof v === 'number') return v;
  }
  return null;
}

function Tile({ title, value, unit, hint }) {
  return (
    <div class="tile">
      <div class="tile-title">{title}</div>
      <div class="tile-value">
        {value == null ? '—' : Math.round(value)}
        {unit && <span class="tile-unit"> {unit}</span>}
      </div>
      {hint && <div class="tile-hint">{hint}</div>}
    </div>
  );
}

export function Dashboard() {
  if (!items.value) {
    return <div class="card">Loading data…</div>;
  }
  const flow = items.value?.flow || {};
  const vals = values.value;
  const inv = status.value?.inverters?.[currentInv.value];

  const grid = flowValue(flow.grid, vals);
  const batt = flowValue(flow.battery, vals);

  return (
    <div>
      <div class="card">
        {inv && !inv.online && (
          <div class="banner">Inverter is not responding — showing the last known data</div>
        )}
        <EnergyFlow />
      </div>
      <div class="tiles">
        <Tile title="PV" value={flowValue(flow.pv, vals)} unit="W" />
        <Tile
          title="Battery"
          value={flowValue(flow.soc, vals)}
          unit="%"
          hint={batt == null ? '' : batt > 0 ? `discharging ${Math.round(batt)} W` : `charging ${Math.round(-batt)} W`}
        />
        <Tile
          title="Grid"
          value={grid == null ? null : Math.abs(grid)}
          unit="W"
          hint={grid == null ? '' : grid > 0 ? 'import' : 'export'}
        />
        <Tile title="Load" value={flowValue(flow.load, vals)} unit="W" />
      </div>
    </div>
  );
}

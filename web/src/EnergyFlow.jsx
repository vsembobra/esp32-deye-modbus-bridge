// Live power distribution, visually modelled after power-flow-card-plus.
// Deye signs: battery > 0 = discharge, grid > 0 = import.
import { values, items } from './store.js';

const NODE_POS = {
  pv: { x: 300, y: 90 },
  grid: { x: 80, y: 200 },
  battery: { x: 300, y: 320 },
  home: { x: 520, y: 200 },
};

// Every route passes through the central distribution point. Separate paths
// keep direction unambiguous when several sources feed the same destination.
const PATHS = {
  'pv-home': 'M300 90 L300 180 Q300 200 320 200 L520 200',
  'home-pv': 'M520 200 L320 200 Q300 200 300 180 L300 90',
  'pv-battery': 'M300 90 L300 320',
  'battery-pv': 'M300 320 L300 90',
  'pv-grid': 'M300 90 L300 180 Q300 200 280 200 L80 200',
  'grid-pv': 'M80 200 L280 200 Q300 200 300 180 L300 90',
  'grid-home': 'M80 200 L520 200',
  'home-grid': 'M520 200 L80 200',
  'battery-grid': 'M300 320 L300 220 Q300 200 280 200 L80 200',
  'grid-battery': 'M80 200 L280 200 Q300 200 300 220 L300 320',
  'battery-home': 'M300 320 L300 220 Q300 200 320 200 L520 200',
  'home-battery': 'M520 200 L320 200 Q300 200 300 220 L300 320',
};

const COLORS = { pv: '#f6c453', grid: '#55a7ff', battery: '#42d392' };
const BASE_ROUTES = ['pv-home', 'pv-battery', 'pv-grid', 'grid-home', 'grid-battery', 'battery-home'];

function sumKeys(keys, vals) {
  let sum = 0;
  let found = false;
  for (const key of keys || []) {
    if (typeof vals[key] === 'number') {
      sum += vals[key];
      found = true;
    }
  }
  return found ? sum : null;
}

function powerFlows(pvValue, gridValue, loadValue, batteryValue) {
  const pv = Math.max(0, pvValue || 0);
  const load = Math.max(0, loadValue || 0);
  const charging = batteryValue < 0 ? -batteryValue : 0;
  const discharging = batteryValue > 0 ? batteryValue : 0;

  const pvHome = Math.min(pv, load);
  const pvLeft = pv - pvHome;
  const pvBattery = Math.min(pvLeft, charging);
  const pvGrid = Math.max(0, pvLeft - pvBattery);
  const batteryHome = Math.min(discharging, Math.max(0, load - pvHome));
  const batteryGrid = Math.max(0, discharging - batteryHome);
  const gridHome = Math.max(0, load - pvHome - batteryHome);
  const gridBattery = Math.max(0, charging - pvBattery);

  return [
    ['pv', 'home', pvHome],
    ['pv', 'battery', pvBattery],
    ['pv', 'grid', pvGrid],
    ['grid', 'home', gridHome],
    ['grid', 'battery', gridBattery],
    ['battery', 'home', batteryHome],
    ['battery', 'grid', batteryGrid],
  ].filter((edge) => edge[2] >= 1);
}

function formatPower(value, signed = false) {
  if (value == null || !Number.isFinite(value)) return '—';
  const v = signed ? value : Math.abs(value);
  if (Math.abs(v) >= 1000) return `${(v / 1000).toFixed(2)} kW`;
  return `${Math.round(v)} W`;
}

// Same duration model as power-flow-card-plus: 6 s at near-zero power,
// linearly accelerating to 0.9 s at 4 kW. Independent per active line.
function flowDuration(power) {
  const progress = Math.min(Math.max(power / 4000, 0), 1);
  return 6 + progress * (0.9 - 6);
}

function FlowLine({ from, to, power }) {
  const d = PATHS[`${from}-${to}`];
  const duration = flowDuration(power);
  return (
    <g class="flow-active">
      <path d={d} class="flow-wire live" style={{ stroke: COLORS[from] }} />
      {[0, 1, 2].map((dot) => (
        <circle key={dot} r="4" class="flow-dot" style={{ fill: COLORS[from] }}>
          <animateMotion
            path={d}
            dur={`${duration.toFixed(2)}s`}
            begin={`${(-duration * dot / 3).toFixed(2)}s`}
            repeatCount="indefinite"
          />
        </circle>
      ))}
    </g>
  );
}

function NodeIcon({ type }) {
  if (type === 'pv') {
    return (
      <g class="node-glyph">
        <circle cx="0" cy="0" r="7" />
        {Array.from({ length: 8 }, (_, i) => (
          <path key={i} d="M0 -13 L0 -17" transform={`rotate(${i * 45})`} />
        ))}
      </g>
    );
  }
  if (type === 'grid') {
    return (
      <g class="node-glyph">
        <path d="M-7 16 L-3 -15 L3 -15 L7 16 M-11 16 L11 16 M-9 -7 L9 -7 M-6 3 L6 3 M-5 -15 L-11 -9 M5 -15 L11 -9" />
      </g>
    );
  }
  if (type === 'battery') {
    return (
      <g class="node-glyph">
        <rect x="-13" y="-9" width="26" height="19" rx="3" />
        <path d="M-4 -12 L4 -12 M2 -6 L-3 1 L3 1 L-2 8" />
      </g>
    );
  }
  return (
    <g class="node-glyph">
      <path d="M-16 0 L0 -14 L16 0 M-11 -3 L-11 14 L11 14 L11 -3 M-3 14 L-3 4 L4 4 L4 14" />
    </g>
  );
}

function FlowNode({ id, label, power, secondary, state, soc }) {
  const radius = 54;
  const circumference = 2 * Math.PI * radius;
  const socOffset = soc == null ? circumference : circumference * (1 - Math.min(Math.max(soc, 0), 100) / 100);
  return (
    <div
      class={`flow-node flow-node-${id} ${state ? `is-${state}` : ''}`}
      style={{ left: `${NODE_POS[id].x / 6}%`, top: `${NODE_POS[id].y / 4}%` }}
    >
      <div class="flow-circle">
        {id === 'battery' && (
          <svg class="soc-ring" viewBox="0 0 120 120" aria-hidden="true">
            <circle cx="60" cy="60" r={radius} class="soc-track" />
            <circle
              cx="60" cy="60" r={radius} class="soc-value"
              stroke-dasharray={circumference}
              stroke-dashoffset={socOffset}
            />
          </svg>
        )}
        <svg class="node-icon" viewBox="-22 -22 44 44" aria-hidden="true">
          <NodeIcon type={id} />
        </svg>
        <div class="node-power">{formatPower(power)}</div>
        {secondary && <div class="node-secondary">{secondary}</div>}
      </div>
      <div class="node-name">{label}</div>
      {state && <div class="node-state">{state}</div>}
    </div>
  );
}

export function EnergyFlow() {
  const flow = items.value?.flow || {};
  const vals = values.value;
  const pv = sumKeys(flow.pv, vals) ?? sumKeys(flow.pv_parts, vals);
  const grid = sumKeys(flow.grid, vals);
  const load = sumKeys(flow.load, vals);
  const battery = sumKeys(flow.battery, vals);
  const soc = sumKeys(flow.soc, vals);
  const flows = powerFlows(pv, grid, load, battery);

  const gridState = grid == null || Math.abs(grid) < 1 ? 'Idle' : grid > 0 ? 'Import' : 'Export';
  const batteryState = battery == null || Math.abs(battery) < 1
    ? 'Idle'
    : battery > 0 ? 'Discharging' : 'Charging';

  return (
    <div class="flow-stage" role="img" aria-label="Real-time power flow">
      <svg class="flow-lines" viewBox="0 0 600 400" preserveAspectRatio="none" aria-hidden="true">
        {BASE_ROUTES.map((route) => (
          <path key={route} d={PATHS[route]} class="flow-wire" />
        ))}
        {flows.map(([from, to, power]) => (
          <FlowLine key={`${from}-${to}`} from={from} to={to} power={power} />
        ))}
      </svg>
      <FlowNode id="pv" label="Solar" power={pv} state={pv > 0 ? 'Producing' : 'Idle'} />
      <FlowNode id="grid" label="Grid" power={grid} state={gridState} />
      <FlowNode
        id="battery" label="Battery" power={battery} state={batteryState}
        secondary={soc == null ? null : `${Math.round(soc)}% SOC`} soc={soc}
      />
      <FlowNode id="home" label="Home" power={load} state="Consumption" />
    </div>
  );
}

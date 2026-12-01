// Production UI smoke test with real 390 px mobile emulation via Chrome CDP.
// The mock server and headless browser are child processes and are always stopped.
import { spawn } from 'node:child_process';
import { mkdtemp, readFile, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const root = new URL('..', import.meta.url).pathname;
const chromePath = '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome';
const port = 17123;
const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
let server;
let chrome;

async function waitFor(fn, timeout = 10000) {
  const end = Date.now() + timeout;
  while (Date.now() < end) {
    try { return await fn(); } catch { /* retry */ }
    await sleep(150);
  }
  throw new Error('browser test startup timed out');
}

class Cdp {
  constructor(url) {
    this.ws = new WebSocket(url);
    this.id = 0;
    this.pending = new Map();
    this.ws.addEventListener('message', (event) => {
      const msg = JSON.parse(event.data);
      if (!msg.id) return;
      const pending = this.pending.get(msg.id);
      if (!pending) return;
      this.pending.delete(msg.id);
      if (msg.error) pending.reject(new Error(JSON.stringify(msg.error)));
      else pending.resolve(msg.result);
    });
  }
  async open() {
    if (this.ws.readyState !== WebSocket.OPEN)
      await new Promise((resolve, reject) => {
        this.ws.addEventListener('open', resolve, { once: true });
        this.ws.addEventListener('error', reject, { once: true });
      });
  }
  call(method, params = {}) {
    const id = ++this.id;
    return new Promise((resolve, reject) => {
      this.pending.set(id, { resolve, reject });
      this.ws.send(JSON.stringify({ id, method, params }));
    });
  }
  close() { this.ws.close(); }
}

try {
  server = spawn('python3', ['tools/dev_server.py', String(port), 'deye_p3'], {
    cwd: root, stdio: 'ignore',
  });
  await waitFor(() => fetch(`http://127.0.0.1:${port}/api/state`).then((r) => r.json()));

  const profile = await mkdtemp(join(tmpdir(), 'deye-ui-check-'));
  chrome = spawn(chromePath, [
    '--headless=new', '--disable-gpu', '--no-sandbox', '--no-proxy-server',
    '--hide-scrollbars', '--remote-debugging-port=0', `--user-data-dir=${profile}`,
    'about:blank',
  ], { stdio: 'ignore' });
  const activePort = await waitFor(async () => {
    const text = await readFile(join(profile, 'DevToolsActivePort'), 'utf8');
    return text.split('\n')[0];
  });
  const pages = await fetch(`http://127.0.0.1:${activePort}/json/list`).then((r) => r.json());
  const cdp = new Cdp(pages.find((p) => p.type === 'page').webSocketDebuggerUrl);
  await cdp.open();
  await cdp.call('Page.enable');

  async function view(name, width, height, mobile, systemTab = false) {
    await cdp.call('Emulation.setDeviceMetricsOverride', {
      width, height, deviceScaleFactor: 1, mobile,
    });
    await cdp.call('Page.navigate', { url: `http://127.0.0.1:${port}/` });
    await sleep(1500);
    if (systemTab) {
      await cdp.call('Runtime.evaluate', {
        expression: "[...document.querySelectorAll('nav button')].find((b) => b.textContent === 'System').click()",
      });
      await sleep(1000);
    }
    const result = await cdp.call('Runtime.evaluate', {
      expression: `JSON.stringify({width: innerWidth, scrollWidth: document.documentElement.scrollWidth, wifiOptions: [...document.querySelectorAll('option')].map((o) => o.textContent)})`,
      returnByValue: true,
    });
    console.log(name, result.result.value);
    const shot = await cdp.call('Page.captureScreenshot', { format: 'png', captureBeyondViewport: false });
    await writeFile(join(root, 'artifacts', `ui-${name}.png`), Buffer.from(shot.data, 'base64'));
  }

  async function settingsCheck() {
    await cdp.call('Emulation.setDeviceMetricsOverride', {
      width: 390, height: 844, deviceScaleFactor: 1, mobile: true,
    });
    await cdp.call('Page.navigate', { url: `http://127.0.0.1:${port}/#set` });
    await sleep(1200);
    await cdp.call('Runtime.evaluate', {
      expression: `window.__writes = []; window.__realFetch = window.fetch;
        window.fetch = (...args) => {
          if (String(args[0]).includes('/api/write'))
            window.__writes.push(JSON.parse(args[1].body));
          return window.__realFetch(...args);
        };`,
    });
    const before = await cdp.call('Runtime.evaluate', {
      expression: `JSON.stringify({disabled: [...document.querySelectorAll('.setting-row input')].every((el) => el.disabled), readButtons: document.querySelectorAll('.readbar button').length})`,
      returnByValue: true,
    });
    console.log('settings-before-read', before.result.value);
    if (!JSON.parse(before.result.value).disabled) throw new Error('settings editable before Read');

    await cdp.call('Runtime.evaluate', {
      expression: "document.querySelector('.readbar button').click()",
    });
    await sleep(400);
    const after = await cdp.call('Runtime.evaluate', {
      expression: `(() => {
        const inputs = [...document.querySelectorAll('.setting-row input[type=number]')].slice(0, 2);
        for (const [i, input] of inputs.entries()) {
          input.value = String(i + 1);
          input.dispatchEvent(new Event('input', {bubbles: true}));
          input.dispatchEvent(new Event('change', {bubbles: true}));
        }
        return JSON.stringify({enabled: inputs.length === 2 && inputs.every((el) => !el.disabled)});
      })()`,
      returnByValue: true,
    });
    console.log('settings-after-read', after.result.value);
    if (!JSON.parse(after.result.value).enabled) throw new Error('Read did not enable settings');
    await cdp.call('Runtime.evaluate', {
      expression: `(() => {
        const input = document.querySelector('.setting-row input[type=number]');
        input.value = '';
        input.dispatchEvent(new Event('input', {bubbles: true}));
        input.dispatchEvent(new Event('change', {bubbles: true}));
      })()`,
    });
    await sleep(150);
    const blank = await cdp.call('Runtime.evaluate', {
      expression: "document.querySelector('.setting-row input[type=number]').value === ''",
      returnByValue: true,
    });
    console.log('settings-backspace', blank.result.value);
    if (!blank.result.value) throw new Error('number input restored old value after backspace');
    await cdp.call('Runtime.evaluate', {
      expression: `(() => {
        const input = document.querySelector('.setting-row input[type=number]');
        input.value = '1';
        input.dispatchEvent(new Event('input', {bubbles: true}));
        input.dispatchEvent(new Event('change', {bubbles: true}));
      })()`,
    });
    await sleep(200);
    const staged = await cdp.call('Runtime.evaluate', {
      expression: `JSON.stringify({writes: window.__writes.length, saveText: document.querySelector('.savebar')?.textContent})`,
      returnByValue: true,
    });
    console.log('settings-staged', staged.result.value);
    if (JSON.parse(staged.result.value).writes !== 0) throw new Error('editing wrote immediately');

    await cdp.call('Runtime.evaluate', {
      expression: "[...document.querySelectorAll('.savebar button')].find((b) => b.textContent === 'Save').click()",
    });
    await sleep(500);
    const saved = await cdp.call('Runtime.evaluate', {
      expression: `JSON.stringify(window.__writes)`,
      returnByValue: true,
    });
    console.log('settings-saved', saved.result.value);
    if (JSON.parse(saved.result.value).length !== 2) throw new Error('Save did not write exactly two dirty keys');

    await cdp.call('Runtime.evaluate', {
      expression: `(() => {
        const input = document.querySelector('.setting-row input[type=number]');
        input.value = '9';
        input.dispatchEvent(new Event('input', {bubbles: true}));
        input.dispatchEvent(new Event('change', {bubbles: true}));
      })()`,
    });
    await sleep(200);
    await cdp.call('Runtime.evaluate', {
      expression: "[...document.querySelectorAll('.savebar button')].find((b) => b.textContent === 'Cancel').click()",
    });
    await cdp.call('Runtime.evaluate', {
      expression: "document.querySelector('.group-head').click()",
    });
    await sleep(100);
    await cdp.call('Runtime.evaluate', {
      expression: "document.querySelector('.group-head').click()",
    });
    await sleep(100);
    const final = await cdp.call('Runtime.evaluate', {
      expression: `JSON.stringify({writes: window.__writes.length, saveBar: !!document.querySelector('.savebar'), disabled: [...document.querySelectorAll('.setting-row input')].every((el) => el.disabled), width: innerWidth, scrollWidth: document.documentElement.scrollWidth})`,
      returnByValue: true,
    });
    console.log('settings-final', final.result.value);
    const state = JSON.parse(final.result.value);
    if (state.writes !== 2 || state.saveBar || !state.disabled || state.scrollWidth !== state.width)
      throw new Error('Cancel/reopen/mobile settings check failed');
    const shot = await cdp.call('Page.captureScreenshot', { format: 'png', captureBeyondViewport: false });
    await writeFile(join(root, 'artifacts', 'ui-settings-mobile.png'), Buffer.from(shot.data, 'base64'));
  }

  async function inverterCheck() {
    await cdp.call('Page.navigate', { url: `http://127.0.0.1:${port}/#inv` });
    await sleep(1000);
    const hidden = await cdp.call('Runtime.evaluate', {
      expression: `JSON.stringify({packs: [...document.querySelectorAll('.group-head')].filter((el) => /Battery \\d/.test(el.textContent)).length, toggle: [...document.querySelectorAll('button')].some((b) => b.textContent === 'Show battery packs (HV)')})`,
      returnByValue: true,
    });
    console.log('battery-packs-hidden', hidden.result.value);
    const state = JSON.parse(hidden.result.value);
    if (state.packs !== 0 || !state.toggle) throw new Error('battery packs not hidden by default');
    await cdp.call('Runtime.evaluate', {
      expression: "[...document.querySelectorAll('button')].find((b) => b.textContent === 'Show battery packs (HV)').click()",
    });
    await sleep(200);
    const shown = await cdp.call('Runtime.evaluate', {
      expression: `[...document.querySelectorAll('.group-head')].filter((el) => /Battery \\d/.test(el.textContent)).length`,
      returnByValue: true,
    });
    console.log('battery-packs-shown', shown.result.value);
    if (shown.result.value !== 20) throw new Error('HV battery packs cannot be shown');
  }

  async function automationCheck() {
    await cdp.call('Emulation.setDeviceMetricsOverride', {
      width: 390, height: 844, deviceScaleFactor: 1, mobile: true,
    });
    await cdp.call('Page.navigate', { url: `http://127.0.0.1:${port}/#auto` });
    await sleep(1000);
    await cdp.call('Runtime.evaluate', {
      expression: `window.__writes = []; window.__savedRules = []; window.__reads = [];
        window.fetch = (...args) => {
          const body = args[1]?.body ? JSON.parse(args[1].body) : null;
          if (String(args[0]).includes('/api/read')) window.__reads.push(body);
          if (String(args[0]).includes('/api/write')) window.__writes.push(body);
          if (String(args[0]).includes('/api/automation') && args[1]?.method === 'POST')
            window.__savedRules.push(body);
          return window.__realFetch(...args);
        };
        window.__set = (el, value) => {
          el.value = value;
          el.dispatchEvent(new Event('input', {bubbles: true}));
          el.dispatchEvent(new Event('change', {bubbles: true}));
        };`,
    });
    // Add one relay and one GPIO input through the actual forms.
    await cdp.call('Runtime.evaluate', {
      expression: `(async () => {
        const card = [...document.querySelectorAll('.card')].find((c) => c.querySelector('h3')?.textContent === 'Relays and sockets');
        const fields = card.querySelectorAll('.form-grid input');
        __set(fields[0], 'pump'); await new Promise(requestAnimationFrame);
        __set(fields[1], 'Pump'); await new Promise(requestAnimationFrame);
        __set(fields[2], '192.0.2.10'); await new Promise(requestAnimationFrame);
        [...card.querySelectorAll('button')].find((b) => b.textContent === 'Add device').click();
      })()`,
      awaitPromise: true,
    });
    await sleep(300);
    await cdp.call('Runtime.evaluate', {
      expression: `(async () => {
        const card = [...document.querySelectorAll('.card')].find((c) => c.querySelector('h3')?.textContent === 'GPIO inputs');
        const fields = card.querySelectorAll(':scope > .form-grid input');
        __set(fields[0], 'gpio_4'); await new Promise(requestAnimationFrame);
        __set(fields[1], 'Dry contact'); await new Promise(requestAnimationFrame);
        __set(fields[2], '4'); await new Promise(requestAnimationFrame);
        [...card.querySelectorAll('button')].find((b) => b.textContent === 'Add input').click();
      })()`,
      awaitPromise: true,
    });
    await sleep(300);
    // The variable dropdown opens on focus even before typing.
    await cdp.call('Runtime.evaluate', {
      expression: `(() => { const el = document.querySelector('.expression-input'); el.focus(); el.click(); })()`,
    });
    await sleep(150);
    const emptyDropdown = await cdp.call('Runtime.evaluate', {
      expression: `document.querySelectorAll('.suggestions button').length`,
      returnByValue: true,
    });
    console.log('empty-dropdown', emptyDropdown.result.value);
    if (emptyDropdown.result.value < 1) throw new Error('variable dropdown did not open on focus');
    const dynamicOnly = await cdp.call('Runtime.evaluate', {
      expression: `![...document.querySelectorAll('.suggestions code')].some((el) => el.textContent === 'battery_capacity_number')`,
      returnByValue: true,
    });
    if (!dynamicOnly.result.value) throw new Error('configuration item leaked into sensor suggestions');
    await cdp.call('Runtime.evaluate', {
      expression: `document.querySelector('.expression-input').dispatchEvent(new KeyboardEvent('keydown', {key: 'ArrowDown', bubbles: true}))`,
    });
    await sleep(100);
    const keyboard = await cdp.call('Runtime.evaluate', {
      expression: `(() => {
        const active = document.querySelector('.suggestions button.active code')?.textContent;
        document.querySelector('.expression-input').dispatchEvent(new KeyboardEvent('keydown', {key: 'Enter', bubbles: true}));
        return active;
      })()`,
      returnByValue: true,
    });
    await sleep(100);
    const inserted = await cdp.call('Runtime.evaluate', {
      expression: `document.querySelector('.expression-input').value`,
      returnByValue: true,
    });
    console.log('keyboard-selection', keyboard.result.value, inserted.result.value);
    if (!keyboard.result.value || inserted.result.value !== keyboard.result.value)
      throw new Error('arrow/Enter suggestion selection failed');
    await cdp.call('Runtime.evaluate', {
      expression: `__set(document.querySelector('.expression-input'), 'VoLtAgE')`,
    });
    await sleep(150);
    const smartSearch = await cdp.call('Runtime.evaluate', {
      expression: `document.querySelectorAll('.suggestions button').length`,
      returnByValue: true,
    });
    console.log('smart-search', smartSearch.result.value);
    if (smartSearch.result.value < 1) throw new Error('case-insensitive name/key search failed');
    // Autocomplete replaces the current token with the selected real item key.
    await cdp.call('Runtime.evaluate', {
      expression: `(() => {
        const input = document.querySelector('.expression-input');
        input.focus(); __set(input, 'battery_s'); input.setSelectionRange(9, 9);
        input.dispatchEvent(new KeyboardEvent('keyup', {bubbles: true}));
      })()`,
    });
    await sleep(150);
    const autocomplete = await cdp.call('Runtime.evaluate', {
      expression: `JSON.stringify([...document.querySelectorAll('.suggestions code')].map((el) => el.textContent))`,
      returnByValue: true,
    });
    console.log('autocomplete', autocomplete.result.value);
    if (!JSON.parse(autocomplete.result.value).includes('battery_sensor'))
      throw new Error('expression autocomplete did not show battery_sensor');
    await cdp.call('Runtime.evaluate', {
      expression: `[...document.querySelectorAll('.suggestions button')].find((b) => b.querySelector('code')?.textContent === 'battery_sensor').click()`,
    });
    await cdp.call('Runtime.evaluate', {
      expression: `__set(document.querySelector('.expression-input'), 'battery_sensor >')`,
    });
    await sleep(500);
    const syntax = await cdp.call('Runtime.evaluate', {
      expression: `document.querySelector('.expression-status .state-badge')?.textContent`,
      returnByValue: true,
    });
    console.log('expression-syntax', syntax.result.value);
    if (syntax.result.value !== 'ERROR') throw new Error('syntax error was not previewed');
    await cdp.call('Runtime.evaluate', {
      expression: `__set(document.querySelector('.expression-input'), 'battery_sensor > 80 && (gpio_4 || grid_binary_sensor)')`,
    });
    await sleep(500);
    const preview = await cdp.call('Runtime.evaluate', {
      expression: `JSON.stringify({state: document.querySelector('.expression-status .state-badge')?.textContent,
        error: document.querySelector('.rule-error')?.textContent,
        expression: document.querySelector('.expression-input')?.value})`,
      returnByValue: true,
    });
    console.log('expression-preview', preview.result.value);
    if (JSON.parse(preview.result.value).state !== 'TRUE') throw new Error('live expression preview is not TRUE');
    await cdp.call('Runtime.evaluate', {
      expression: `[...document.querySelectorAll('button')].find((b) => b.textContent === 'Read values').click()`,
    });
    await sleep(300);
    const referenced = await cdp.call('Runtime.evaluate', {
      expression: `JSON.stringify({reads: window.__reads,
        rows: document.querySelectorAll('.referenced-row').length})`,
      returnByValue: true,
    });
    console.log('referenced-values', referenced.result.value);
    const referencedState = JSON.parse(referenced.result.value);
    if (referencedState.rows !== 3 || referencedState.reads.length !== 1 ||
        !referencedState.reads[0].keys.includes('battery_sensor') ||
        !referencedState.reads[0].keys.includes('grid_binary_sensor') ||
        referencedState.reads[0].keys.includes('gpio_4'))
      throw new Error('referenced values/manual Read check failed');

    await cdp.call('Runtime.evaluate', {
      expression: `__set(document.querySelector('.rule-name'), 'Peak shaving test')`,
    });
    await sleep(100);
    await cdp.call('Runtime.evaluate', {
      expression: `(() => {
        const groups = document.querySelectorAll('.action-group');
        const onTrueDevice = groups[0].querySelectorAll('select')[1];
        __set(onTrueDevice, 'pump');
      })()`,
    });
    await sleep(100);
    await cdp.call('Runtime.evaluate', {
      expression: `[...document.querySelectorAll('.action-group')[1].querySelectorAll('button')].find((b) => b.textContent === '+ Add action').click()`,
    });
    await sleep(100);
    await cdp.call('Runtime.evaluate', {
      expression: `(() => {
        const row = document.querySelectorAll('.action-group')[1].querySelector('.action-row');
        const selects = row.querySelectorAll('select');
        __set(selects[0], 'write');
      })()`,
    });
    await sleep(100);
    await cdp.call('Runtime.evaluate', {
      expression: `(() => {
        const row = document.querySelectorAll('.action-group')[1].querySelector('.action-row');
        const parameter = row.querySelectorAll('select')[1];
        const option = [...parameter.options].find((o) => o.value);
        __set(parameter, option.value);
      })()`,
    });
    await sleep(100);
    await cdp.call('Runtime.evaluate', {
      expression: `(() => {
        const row = document.querySelectorAll('.action-group')[1].querySelector('.action-row');
        const value = row.querySelector('input');
        if (value) __set(value, value.type === 'number' ? '1' : '00:00');
      })()`,
    });
    await sleep(100);
    await cdp.call('Runtime.evaluate', {
      expression: `(async () => {
        const fields = document.querySelectorAll('.timing-grid input[type=number]');
        __set(fields[0], '12'); await new Promise(requestAnimationFrame);
        __set(fields[1], '7'); await new Promise(requestAnimationFrame);
        __set(fields[2], '60'); await new Promise(requestAnimationFrame);
      })()`,
      awaitPromise: true,
    });
    await sleep(100);
    await cdp.call('Runtime.evaluate', {
      expression: `[...document.querySelectorAll('button')].find((b) => b.textContent === 'Save rule').click()`,
    });
    await sleep(500);
    const final = await cdp.call('Runtime.evaluate', {
      expression: `JSON.stringify({writes: window.__writes, saved: window.__savedRules,
        rules: document.querySelectorAll('.rule-row').length,
        inputs: document.querySelectorAll('.input-row').length,
        width: innerWidth, scrollWidth: document.documentElement.scrollWidth})`,
      returnByValue: true,
    });
    console.log('automation-final', final.result.value);
    const state = JSON.parse(final.result.value);
    const rule = state.saved[0]?.rules?.[0];
    if (state.writes.length || state.rules !== 1 || state.inputs !== 1 ||
        rule?.on_true?.length !== 1 || rule?.on_false?.length !== 1 ||
        rule.on_true[0].id !== 'pump' || rule.on_false[0].type !== 'write' ||
        rule.hold_s !== 12 || rule.release_s !== 7 || rule.cooldown_s !== 60 ||
        state.width !== state.scrollWidth)
      throw new Error('expression rule/timing/GPIO/mobile/no-write check failed');

    const evaluate = async (expression) => (await cdp.call('Runtime.evaluate',
      { expression, returnByValue: true, awaitPromise: true })).result.value;
    // Settings are searchable as variables once the user types.
    await evaluate(`(() => {
      const input = document.querySelector('.expression-input');
      input.focus(); __set(input, 'battery_capac'); input.setSelectionRange(13, 13);
      input.dispatchEvent(new KeyboardEvent('keyup', {bubbles: true}));
    })()`);
    await sleep(150);
    const settingSearch = JSON.parse(await evaluate(`JSON.stringify([...document.querySelectorAll('.suggestions code')].map((el) => el.textContent))`));
    console.log('setting-search', settingSearch);
    if (!settingSearch.includes('battery_capacity_number')) throw new Error('settings are not searchable');
    await evaluate(`__set(document.querySelector('.expression-input'), '')`);

    // Edit the saved rule in place.
    await evaluate(`document.querySelector('.rule-edit').click()`);
    await sleep(150);
    const editHeading = await evaluate(`[...document.querySelectorAll('h4')].find((h) => h.textContent.startsWith('Edit rule'))?.textContent`);
    const editedExpression = await evaluate(`document.querySelector('.expression-input').value`);
    if (!editHeading || !editedExpression.includes('battery_sensor > 80'))
      throw new Error('Edit did not load the rule into the editor');
    await evaluate(`__set(document.querySelector('.rule-name'), 'Peak shaving edited')`);
    await sleep(100);
    await evaluate(`[...document.querySelectorAll('button')].find((b) => b.textContent === 'Save changes').click()`);
    await sleep(500);
    const edited = JSON.parse(await evaluate(`JSON.stringify({saved: window.__savedRules.at(-1),
      rows: document.querySelectorAll('.rule-row').length})`));
    console.log('rule-edit', JSON.stringify(edited.saved));
    if (edited.rows !== 1 || edited.saved?.rules?.length !== 1 ||
        edited.saved.rules[0].name !== 'Peak shaving edited' || edited.saved.rules[0].hold_s !== 12 ||
        'state' in edited.saved.rules[0])
      throw new Error('editing replaced, duplicated or polluted the rule');

    // Templates fill the editor; Check actions is a dry run without writes.
    await evaluate(`[...document.querySelectorAll('.template')].find((b) => b.textContent === 'Shed load at low SOC').click()`);
    await sleep(150);
    const template = await evaluate(`document.querySelector('.expression-input').value`);
    if (template !== 'soc < 25') throw new Error(`template did not fill the editor: ${template}`);
    await evaluate(`document.querySelector('.check-actions').click()`);
    await sleep(400);
    const dryRun = await evaluate(`document.querySelector('.dry-run')?.textContent || document.querySelector('.rule-error')?.textContent`);
    console.log('dry-run', dryRun);
    if (!dryRun?.includes('would do') || (await evaluate('window.__writes.length')) !== 0)
      throw new Error('Check actions did not show a dry run');
    const shot = await cdp.call('Page.captureScreenshot', { format: 'png', captureBeyondViewport: false });
    await writeFile(join(root, 'artifacts', 'ui-automation-mobile.png'), Buffer.from(shot.data, 'base64'));
  }

  async function manualProfileCheck() {
    const initial = (await fetch(`http://127.0.0.1:${port}/api/config`).then((r) => r.json())).config;
    const injected = await cdp.call('Page.addScriptToEvaluateOnNewDocument', {source: `
      window.__probeCount = 0; window.__offlineProbe = false; window.__savedConfig = null;
      const nativeFetch = window.fetch.bind(window);
      window.fetch = (path, options) => {
        if (String(path).includes('/api/profile-recommendation')) {
          window.__probeCount++;
          if (window.__offlineProbe) return Promise.resolve(new Response(
            JSON.stringify({ok:false,error:'No inverter response'}),{status:503}));
        }
        if (path === '/api/config' && options?.method === 'POST')
          window.__savedConfig = JSON.parse(options.body);
        return nativeFetch(path, options);
      };`});
    const evaluate = async (expression) => (await cdp.call('Runtime.evaluate',
      {expression, returnByValue:true, awaitPromise:true})).result.value;
    try {
      await cdp.call('Page.navigate', {url:`http://127.0.0.1:${port}/#sys`});
      await sleep(1300);
      const before = await evaluate(`JSON.stringify({
        selected:document.querySelector('.inverter-profile')?.value,
        hint:document.querySelector('.profile-recommendation')?.textContent,
        count:window.__probeCount, saved:window.__savedConfig,
        options:[...document.querySelectorAll('.inverter-profile option')].map(o=>o.value)})`);
      const first = JSON.parse(before);
      console.log('manual-profile-initial', before);
      if (first.selected !== 'deye_p3:0' || first.count !== 1 || first.saved ||
          !first.hint?.includes('HV') || first.options.includes('auto'))
        throw new Error('manual LV selection was absent/changed by advisory HV detection');
      await evaluate(`window.__offlineProbe = true;
        document.querySelector('.check-profile').click()`);
      await sleep(200);
      const offline = JSON.parse(await evaluate(`JSON.stringify({
        selected:document.querySelector('.inverter-profile').value,
        hint:document.querySelector('.profile-recommendation').textContent})`));
      if (offline.selected !== 'deye_p3:0' || !offline.hint.includes('No inverter response'))
        throw new Error('offline recommendation must leave manual selection usable');
      await evaluate(`window.__offlineProbe = false;
        document.querySelector('.check-profile').click()`);
      await sleep(200);
      await evaluate(`document.querySelector('.use-profile-recommendation').click()`);
      await sleep(100);
      if (await evaluate(`document.querySelector('.inverter-profile').value`) !== 'deye_p3:1')
        throw new Error('explicit recommendation adoption did not select HV');
      if (await evaluate('window.__savedConfig') !== null)
        throw new Error('adoption must not save before the user presses Save');
      await evaluate(`[...document.querySelectorAll('button')]
        .find(b=>b.textContent==='Save and reboot').click()`);
      await sleep(150);
      const saved = await evaluate('JSON.stringify(window.__savedConfig)');
      const chosen = JSON.parse(saved)?.inverters?.[0];
      if (chosen?.profile !== 'deye_p3' || chosen.variant !== 1)
        throw new Error('manual profile/variant missing from saved configuration');
      await cdp.call('Page.reload');
      await sleep(1000);
      if (await evaluate(`document.querySelector('.inverter-profile').value`) !== 'deye_p3:1')
        throw new Error('saved manual HV selection did not survive page reload');
      const count = await evaluate('window.__probeCount');
      await evaluate(`[...document.querySelectorAll('nav button')]
        .find(b=>b.textContent==='Dashboard').click()`);
      await sleep(500);
      if (await evaluate('window.__probeCount') !== count)
        throw new Error('type probing continued outside the System menu');
      console.log('manual-profile-save', saved);
    } finally {
      await cdp.call('Page.removeScriptToEvaluateOnNewDocument', {identifier:injected.identifier});
      await fetch(`http://127.0.0.1:${port}/api/config`, {method:'POST',
        headers:{'Content-Type':'application/json'},body:JSON.stringify(initial)});
    }
  }

  async function firmwareCardCheck() {
    const evaluate = async (expression) => (await cdp.call('Runtime.evaluate',
      {expression, returnByValue:true, awaitPromise:true})).result.value;
    await cdp.call('Page.navigate', {url:`http://127.0.0.1:${port}/?firmware#sys`});
    await sleep(1200);
    const card = await evaluate(`JSON.stringify({text: document.querySelector('.firmware')?.textContent || '',
      upload: !!document.querySelector('.firmware input[type=file]'),
      previous: !!document.querySelector('.firmware-previous')})`).then(JSON.parse);
    console.log('firmware-card', card.text.slice(0, 80));
    if (!card.text.includes('mock-1.0') || !card.upload || !card.previous)
      throw new Error('firmware card is missing its version, upload or rollback control');
  }

  async function loginCheck() {
    const post = (path, body) => fetch(`http://127.0.0.1:${port}${path}`, {method:'POST',
      headers:{'Content-Type':'application/json'}, body:JSON.stringify(body)});
    const evaluate = async (expression) => (await cdp.call('Runtime.evaluate',
      {expression, returnByValue:true, awaitPromise:true})).result.value;
    const fill = (selector, value) => evaluate(`(() => { const el = document.querySelector('${selector}');
      el.value = ${JSON.stringify(value)}; el.dispatchEvent(new Event('input', {bubbles:true})); })()`);
    const submit = (form) => evaluate(`document.querySelector('${form} button[type=submit]').click()`);
    const view = () => evaluate(`JSON.stringify({login: !!document.querySelector('.login-form'),
      change: !!document.querySelector('.password-form.card'), nav: document.querySelectorAll('nav button').length,
      error: document.querySelector('.rule-error')?.textContent || ''})`).then(JSON.parse);
    await post('/api/__mock_auth', {enforce: true});
    try {
      await cdp.call('Page.navigate', {url:`http://127.0.0.1:${port}/?login#dash`});
      await sleep(1000);
      let state = await view();
      if (!state.login || state.nav) throw new Error(`login form missing: ${JSON.stringify(state)}`);
      await fill('.login-form input[name=username]', 'admin');
      await fill('.login-form input[name=password]', 'wrong');
      await sleep(50); await submit('.login-form'); await sleep(300);
      state = await view();
      if (!state.login || !state.error.includes('wrong')) throw new Error('wrong password was accepted');
      await fill('.login-form input[name=password]', 'admin');
      await sleep(50); await submit('.login-form'); await sleep(400);
      state = await view();
      if (!state.change || state.nav) throw new Error(`default password did not force a change: ${JSON.stringify(state)}`);
      await fill('.password-form input[name=current]', 'admin');
      await fill('.password-form input[name=new-password]', 'Str0ng-pass');
      await fill('.password-form input[name=confirm-password]', 'Str0ng-pas');
      await sleep(50); await submit('.password-form'); await sleep(200);
      state = await view();
      if (!state.change || !state.error.includes('match')) throw new Error('password mismatch was not caught');
      await fill('.password-form input[name=confirm-password]', 'Str0ng-pass');
      await sleep(50); await submit('.password-form'); await sleep(800);
      state = await view();
      if (state.login || state.change || state.nav < 5) throw new Error(`app did not open after the change: ${JSON.stringify(state)}`);
      await cdp.call('Page.navigate', {url:`http://127.0.0.1:${port}/?login-reload#dash`});
      await sleep(1000);
      state = await view();
      if (state.login || state.nav < 5) throw new Error('session did not survive a page reload');
      console.log('login', 'default login -> forced password change -> app -> reload ok');
    } finally {
      await post('/api/__mock_auth', {enforce: false});
    }
  }

  async function ruleCompatibilityCheck() {
    const evaluate = async (expression) => (await cdp.call('Runtime.evaluate',
      {expression, returnByValue:true, awaitPromise:true})).result.value;
    await cdp.call('Page.navigate', {url:`http://127.0.0.1:${port}/?compat#sys`});
    await sleep(1300);
    const current = await evaluate(`document.querySelector('.inverter-profile').value`);
    const other = current === 'deye_hybrid:0' ? 'deye_p3:1' : 'deye_hybrid:0';
    await evaluate(`(() => { const el = document.querySelector('.inverter-profile');
      el.value = '${other}'; el.dispatchEvent(new Event('change', {bubbles: true})); })()`);
    await sleep(600);
    const text = await evaluate(`document.querySelector('.rule-compat')?.textContent`);
    console.log('rule-compatibility', text);
    if (!text?.includes('will stop running') || !text.includes('grid_max_export_power_number'))
      throw new Error('changing the inverter type did not report incompatible rules');
  }

  async function keepStateStatusCheck() {
    const initial = (await fetch(`http://127.0.0.1:${port}/api/automation`).then(r=>r.json())).rules;
    const waiting = {...initial[0], expression:'gpio_4', mode:'state',
      state:'TRUE', phase:'WAITING_FOR_INVERTER', confirmed_state:'TRUE'};
    const save = rules => fetch(`http://127.0.0.1:${port}/api/automation`, {method:'POST',
      headers:{'Content-Type':'application/json'},body:JSON.stringify({rules})});
    await save([waiting]);
    const injected = await cdp.call('Page.addScriptToEvaluateOnNewDocument', {source:`
      window.WebSocket = class {
        static OPEN = 1;
        constructor() { this.readyState=1; window.__statusSocket=this;
          setTimeout(()=>this.onopen?.(),0); }
        send() {}
        close() {}
      };`});
    const read = async () => (await cdp.call('Runtime.evaluate', {returnByValue:true,
      expression:`JSON.stringify({phase: document.querySelector('.rule-phase')?.textContent,
        mode: document.querySelector('.mode-badge')?.textContent})`})).result.value;
    try {
      // A query string forces a real reload: a hash-only change would keep the
      // previous page state and skip the injected WebSocket stub.
      await cdp.call('Page.navigate', {url:`http://127.0.0.1:${port}/?keep-state#auto`});
      let result;
      for (let attempt = 0; attempt < 20; attempt++) {
        await sleep(150);
        result = JSON.parse(await read());
        if (result.phase) break;
      }
      if (!result.phase?.includes('Waiting for the inverter') || result.mode !== 'keep state')
        throw new Error(`keep-state status missing from REST-loaded rules: ${JSON.stringify(result)}`);
      await cdp.call('Runtime.evaluate', {expression:`window.__statusSocket.onmessage({data:JSON.stringify({
        t:'rule',index:0,state:'TRUE',phase:'ACTIVE',confirmed_state:'TRUE',last_error:''})})`});
      await sleep(100);
      result = JSON.parse(await read());
      if (!result.phase?.includes('TRUE state applied'))
        throw new Error(`WebSocket update did not refresh the rule phase: ${JSON.stringify(result)}`);
      console.log('keep-state-status', result.phase);
    } finally {
      await cdp.call('Page.removeScriptToEvaluateOnNewDocument', {identifier:injected.identifier});
      await save(initial);
    }
  }

  await manualProfileCheck();
  if (!process.argv.includes('--manual-profile-only')) {
  await view('mobile', 390, 844, true);
  await view('system-mobile', 390, 844, true, true);
  await settingsCheck();
  await inverterCheck();
  await automationCheck();
  await ruleCompatibilityCheck();
  await firmwareCardCheck();
  await loginCheck();
  await keepStateStatusCheck();
  await view('desktop', 1200, 900, false);
  }
  await cdp.call('Browser.close');
  cdp.close();
} finally {
  if (chrome && chrome.exitCode === null) chrome.kill('SIGTERM');
  if (server && server.exitCode === null) server.kill('SIGTERM');
}

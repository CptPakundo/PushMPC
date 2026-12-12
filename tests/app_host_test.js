// One real run of the companion app, hidden: its own page in its own window, on a scratch registry root and data folder.
//   node tests/app_host_test.js <PushMP.exe> <scratch folder>       (exit 0 = all pass)
// The page is driven from outside through the web view's own debug port, opened for this run only by an environment
// variable the browser part reads; the program itself has no test code and opens no port.
'use strict';
const { spawn, spawnSync } = require('child_process'), fs = require('fs'), path = require('path');
const names = require('../app/ui/pm_names.js');
const exe = path.resolve(process.argv[2]), dir = path.resolve(process.argv[3]);
const key = names.kRegRoot + '-test-apphost-' + process.pid, hkcu = 'HKCU\\' + key;
const data = names.kAppDataWin.replace('%LOCALAPPDATA%', () => dir);
const stray = path.join(process.env.APPDATA, names.kAppExeWin), hadStray = fs.existsSync(stray);   // where the web view library would put the browser part's data
const env = { ...process.env, LOCALAPPDATA: dir, PUSHMPC_REG_ROOT: key, [names.kEnvNoWindow]: '1',
  WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS: '--remote-debugging-port=0' };
const reg = (...a) => spawnSync('reg.exe', a, { encoding: 'utf8', windowsHide: true });
const seed = (name, v) => reg('add', hkcu, '/v', name, '/t', 'REG_SZ', '/d', v, '/f');
const stored = name => (reg('query', hkcu, '/v', name).stdout.match(/REG_SZ\s+(\S+)/) || [])[1];
const sleep = ms => new Promise(r => setTimeout(r, ms));
let failed = 0;
const check = (what, ok, got) => { console.log((ok ? 'PASS ' : 'FAIL ') + what + (ok ? '' : '  (got ' + JSON.stringify(got) + ')')); failed += !ok; };
// every wait ends with the state it waits for; this one limit only ends a run that hangs (on a full PC a start took more than 30 s, 12-10)
const LIMIT = 180000;
async function until(what, f, gone = () => false) {
  for (const end = Date.now() + LIMIT; Date.now() < end && !gone(); await sleep(100)) { const v = await Promise.resolve().then(f).catch(() => null); if (v) return v; }
  throw new Error('timed out: ' + what);
}
const start = () => { const p = spawn(exe, [], { env, windowsHide: true, stdio: 'ignore' }); p.done = new Promise(r => p.once('exit', r)); return p; };

// the running app's page: run(js) evaluates in it
async function page(app) {
  const portFile = path.join(data, 'EBWebView', 'DevToolsActivePort');
  const url = await until('the page', async () => {
    const port = fs.readFileSync(portFile, 'utf8').split('\n')[0];
    const t = (await (await fetch(`http://127.0.0.1:${port}/json`)).json()).find(x => x.type === 'page');
    return t && t.webSocketDebuggerUrl;
  }, () => app.exitCode !== null);
  const ws = new WebSocket(url), wait = new Map(); let id = 0;
  await new Promise((ok, no) => { ws.onopen = ok; ws.onerror = no; });
  ws.onmessage = m => { const r = JSON.parse(m.data); if (wait.has(r.id)) { wait.get(r.id)(r); wait.delete(r.id); } };
  const cmd = (method, params) => new Promise(ok => { wait.set(++id, ok); ws.send(JSON.stringify({ id, method, params })); });
  const run = async js => {
    const r = await cmd('Runtime.evaluate', { expression: js, awaitPromise: true, returnByValue: true });
    return r.result.exceptionDetails ? 'threw ' + (r.result.exceptionDetails.exception || {}).description : r.result.result.value;
  };
  await until('the rows', () => run(`!!document.getElementById('s-Osd')`));
  const mouse = (type, at) => cmd('Input.dispatchMouseEvent', { type, x: at[0], y: at[1], button: 'left', buttons: type === 'mousePressed' ? 1 : 0, clickCount: 1 });
  // the browser itself calls the list open, without one on the screen
  const listOpen = async (sel, on) => { await cmd('DOM.enable'); await cmd('CSS.enable'); const { root } = (await cmd('DOM.getDocument')).result;
    await cmd('CSS.forcePseudoState', { nodeId: (await cmd('DOM.querySelector', { nodeId: root.nodeId, selector: sel })).result.nodeId, forcedPseudoClasses: on ? ['open'] : [] }); };
  return { run, mouse, listOpen, close: () => ws.close() };
}
const shown = `document.getElementById('s-Osd').value`;
const pickOff = `{ const s = document.getElementById('s-Osd'); s.value = 'Off'; s.dispatchEvent(new Event('change')); }`;
const ask = (name, args) => `Bridge.ask('${name}', ${JSON.stringify(args)}).then(() => 'accepted', e => e.message)`;
// the same way a user closes it: WM_CLOSE to this process's window (taskkill without /F)
async function close(p) {
  spawnSync('taskkill.exe', ['/PID', String(p.pid)], { windowsHide: true });
  const code = await Promise.race([p.done, sleep(LIMIT).then(() => 'still running')]);
  if (code === 'still running') p.kill();
  return code;
}
// every process of this run, the browser part's included, names the scratch folder on its command line
const left = () => spawnSync('powershell.exe', ['-NoProfile', '-Command',
  `@(Get-CimInstance Win32_Process -Filter "Name='msedgewebview2.exe'" | ? { $_.CommandLine -like '*${dir}*' }).Count`], { encoding: 'utf8', windowsHide: true }).stdout.trim();

// Windows tells every window that a screen came, went or changed: the same message, to this process's window only
const screenChange = pid => spawnSync('powershell.exe', ['-NoProfile', '-Command', `$u = Add-Type -PassThru -Name U -Namespace T -MemberDefinition '
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr FindWindowEx(IntPtr p, IntPtr after, string cls, string title);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr w, out uint pid);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr w, uint m, IntPtr a, IntPtr b);'
  $w = [IntPtr]::Zero; [uint32]$p = 0
  while (($w = $u::FindWindowEx([IntPtr]::Zero, $w, '${names.kTrayTip}', '${names.kTrayTip}')) -ne [IntPtr]::Zero) { [void]$u::GetWindowThreadProcessId($w, [ref]$p); if ($p -eq ${pid}) { $u::PostMessage($w, 0x7E, [IntPtr]::Zero, [IntPtr]::Zero) } }`], { encoding: 'utf8', windowsHide: true }).stdout.trim();
const modules = pid => spawnSync('powershell.exe', ['-NoProfile', '-Command', `(Get-Process -Id ${pid}).Modules.ModuleName`], { encoding: 'utf8', windowsHide: true }).stdout.toLowerCase().split(/\s+/);

(async () => {
  fs.mkdirSync(dir, { recursive: true });
  seed('Osd', 'Always');
  seed('HdrPin', 'Off');   // the calibration page then asks Windows nothing about colour (proven below)
  let app = start(), p = await page(app), v;
  check('the page shows the stored value', (v = await p.run(shown)) === 'Always', v);
  await p.run(pickOff);
  check('a pick in the page is stored', await until('the write', () => stored('Osd') === 'Off').catch(() => false), stored('Osd'));
  const before = reg('query', hkcu).stdout;
  for (const [js, want] of [[ask('settings.erase', {}), 'unknownRequest'], [ask('settings.write', { key: 'Osd', value: 'Purple' }), 'badValue'],
    [`pmRequest('settings.read').then(r => r.error)`, 'badMessage'], [`pmRequest({ v: 9, name: 'settings.read' }).then(r => r.error)`, 'badVersion']])
    check('refused: ' + want, (v = await p.run(js)) === want, v);
  check('refused requests change nothing', reg('query', hkcu).stdout === before);
  check('a script the page did not bring does not run', (v = await p.run(`{ const s = document.createElement('script'); s.textContent = 'window.foreign = 1'; document.head.append(s); } typeof window.foreign`)) === 'undefined', v);
  // live: what another program stores shows at once, in place
  await p.run(`{ const ask = window.pmRequest; window.reads = 0; window.pmRequest = m => { reads += m.name === 'settings.read'; return ask(m); };
    document.querySelectorAll('details').forEach(d => d.open = true); window.osd = document.getElementById('s-Osd');
    [...document.querySelectorAll('select')].find(s => s.offsetParent).focus(); document.scrollingElement.scrollTop = 40; }`);
  const place = `[document.activeElement.id, document.querySelector('[role=tab][aria-selected=true]').id, document.scrollingElement.scrollTop, document.querySelectorAll('details[open]').length, osd === document.getElementById('s-Osd')].join()`;
  const at = await p.run(place), shows = want => until(want, async () => await p.run(shown) === want).catch(() => false);
  seed('Osd', 'Brief');
  check('live: a value another program stores shows', await shows('Brief'), await p.run(shown));
  check('and the focus, the tab, the scroll place and the folds stay', (v = await p.run(place)) === at && /^s-.*,true$/.test(v), [at, v]);
  reg('add', hkcu + '\\Learned', '/v', 'x', '/d', '1', '/f');   // a player's own record beside the settings
  let reads; await until('the reads to settle', async () => { reads = await p.run('reads'); await sleep(1000); return await p.run('reads') === reads; });
  reg('add', hkcu + '\\Learned', '/v', 'x', '/d', '2', '/f');
  await sleep(1000);
  check('nothing is read again while no setting changes', (v = await p.run('reads')) === reads && reads > 0, [reads, v]);
  const count = await p.run('reads');
  check('a screen that changes = the page reads again', screenChange(app.pid) === 'True' && await until('the read', async () => await p.run('reads') > count).catch(() => false), await p.run('reads'));
  // an open list and a slider pressed where it stands keep their place; let go without a pick, they take what was stored meanwhile
  const thumb = JSON.parse(await p.run(`{ const s = document.getElementById('s-Smoother'); document.getElementById(s.closest('[role=tabpanel]').getAttribute('aria-labelledby')).click(); s.scrollIntoView(); const r = s.getBoundingClientRect(); window.was = s.value; JSON.stringify([r.left + 8, r.top + r.height / 2]); }`));
  await p.mouse('mousePressed', thumb); await p.listOpen('#s-Upscaler', true);
  seed('Smoother', '4'); seed('Upscaler', 'RTX'); seed('Osd', 'Brief');
  check('a pressed slider and an open list keep their place while the rest follows', await shows('Brief') && (v = await p.run(`[document.querySelector('#s-Smoother:active') !== null, document.getElementById('s-Smoother').value === was, document.getElementById('s-Upscaler').value].join()`)) === 'true,true,Auto', v);
  await p.mouse('mouseReleased', thumb); await p.listOpen('#s-Upscaler', false);
  check('and take the stored value when let go', await until('both', async () => await p.run(`document.getElementById('s-Smoother').getAttribute('aria-valuetext') + document.getElementById('s-Upscaler').value`) === '4xRTX').catch(() => false) && stored('Smoother') === '4', stored('Smoother'));
  reg('delete', hkcu, '/v', 'Smoother', '/f'); await p.run(`document.getElementById('t-picture').click()`);
  // a row another setting leaves without effect is greyed, at once and in place, and nothing else is
  const grey = () => p.run(`[...document.querySelectorAll('[role=tabpanel] :is(select,input)[aria-disabled=true]:not([id^=pin-])')].map(e => e.id.slice(2)).sort().join(' ')`);
  const greyIs = (want, w = want.split(' ').sort().join(' ')) => until('the grey rows', async () => await grey() === w).catch(() => false);
  const usual = 'AnimeModel CleanUpStrength NrAutoPreset NrHdrProtect NrPriority NrStructure NrTone', parents = ['Smoother', 'Deband', 'GrainRemoval', 'SdrToHdr', 'Osd'];
  const usualOk = await greyIs(usual), usualGot = await grey();
  seed('GrainStrength', '0.8'); seed('DebandStrength', 'High'); for (const k of parents) seed(k, 'Off');
  check('every row another setting rules out is greyed at once, and only those', usualOk && await greyIs(usual + ' AnimationMode DebandStrength FgAntiFlicker FgBorderGuard FgQuality GrainStrength HdrBoost HdrLimit HdrMethod ' +
    'HoldTransients HoldUnexplained HudProtect ImplHud ImplRife ImplSubtitle LineArt OsdCorner OsdDetail SubtitleHold VfgFlowRes VfgHighFlowRes VfgMixedTiers'), [usualGot, await grey()]);
  const had = reg('query', hkcu).stdout;
  const spot = JSON.parse(await p.run(`{ const s = document.getElementById('s-GrainStrength'); s.scrollIntoView(); const r = s.getBoundingClientRect(); JSON.stringify([r.left + 8, r.top + r.height / 2]); }`));
  await p.mouse('mousePressed', spot); await p.mouse('mouseReleased', spot);
  v = await p.run(`(() => { const g = document.getElementById('s-GrainStrength'), d = document.getElementById('s-DebandStrength'), out = [g.getAttribute('aria-valuetext')];
    g.value = 0; g.dispatchEvent(new Event('change')); d.value = 'Low'; d.dispatchEvent(new Event('change')); d.focus();
    const key = new KeyboardEvent('keydown', { key: 'ArrowDown', bubbles: true, cancelable: true }); d.dispatchEvent(key);
    return [...out, g.getAttribute('aria-valuetext'), d.value, key.defaultPrevented, document.activeElement === d, document.getElementById(d.getAttribute('aria-describedby')).textContent].join('|'); })()`);
  check('a greyed row keeps its value against mouse and keys, takes the focus and says which setting it needs', v === '0.8|0.8|High|true|true|How strongly Deband smooths. Not used in PushMPC Capture. No effect while Deband is Off.' && reg('query', hkcu).stdout === had, v);
  await p.run(`{ const s = document.getElementById('s-Deband'); s.value = 'On'; s.dispatchEvent(new Event('change')); }`);
  check('a pick in the page gives the row back', await until('the row', async () => !/DebandStrength/.test(await grey()) && await p.run(`document.getElementById('s-DebandStrength').value`) === 'High').catch(() => false), await grey());
  for (const k of [...parents, 'DebandStrength', 'GrainStrength']) reg('delete', hkcu, '/v', k, '/f');
  await greyIs(usual); await p.run('window.told = reads');
  const second = start();
  check('a second start ends by itself', (v = await Promise.race([second.done, sleep(LIMIT).then(() => 'still running')])) === 0, v);
  check('and the first one is told: its page reads again', await until('the signal', async () => await p.run('reads > told')).catch(() => false), await p.run('reads'));
  await p.run(pickOff);
  await until('the second write', () => stored('Osd') === 'Off');
  check('the calibration block lists the screens, off', (v = await p.run(`Bridge.ask('hdrpin.read').then(m => [m.mode, m.screens.length > 0, document.querySelectorAll('.hp .hp-top').length, m.screens.every(s => !s.profiles.length && !s.windowsProfile)].join())`)) === 'off,true,2,true', v);
  // the block with another model: made-up answers in front of the program's own, then given back
  const model = chosen => p.run(`{ window.real ??= window.pmRequest; window.pmRequest = m => m.name !== 'hdrpin.read' ? real(m) : Promise.resolve({ ok: true, data: { mode: 'player', giveBack: { saved: false, state: 'idle', failedScreens: [] }, error: null,
    screens: [{ id: 'a', name: 'Screen A', edidMaxNits: 1000, profiles: [{ name: 'One', peakNits: 900 }, { name: 'Two', peakNits: 700 }], chosen: '${chosen}', decision: 'pinned', windowsProfile: '', blocked: null }] } }); dispatchEvent(new Event('pm-read')); }`);
  const pin = want => until('the block', async () => await p.run(`(document.getElementById('pin-a') || {}).value`) === want).catch(() => false);
  await p.run(`document.getElementById('t-hdr').click()`);
  await model('One'); await pin('One');
  await p.run(`window.pinA = document.getElementById('pin-a'); pinA.focus()`);
  await model('Two');
  check('the calibration block drawn again keeps the focus on the same screen', await pin('Two') && (v = await p.run(`[document.activeElement.id, document.activeElement !== pinA].join()`)) === 'pin-a,true', v);
  await p.listOpen('#pin-a', true); await model('One'); await sleep(1000);
  const open = await p.run(`document.getElementById('pin-a').value`);
  await p.listOpen('#pin-a', false);
  check('and an open list in it is left alone until it closes', open === 'Two' && await pin('One'), open);
  await p.run(`window.pmRequest = real; dispatchEvent(new Event('pm-read'))`);
  await until('the real block', () => p.run(`document.getElementById('pin-mode').value === 'off'`));
  await p.run(`document.getElementById('t-picture').click()`);
  check('every drop-down has its caption, none offers 0 or 1, and nothing to give back = the button is off', (v = await p.run(`[[...document.querySelectorAll('select')].every(s => s.labels.length === 1 && s.labels[0].textContent), [...document.querySelectorAll('option')].some(o => /^[01]$/.test(o.text)), document.querySelector('.hp .btn:last-of-type').getAttribute('aria-disabled')].join()`)) === 'true,false,true', v);
  check('tabs: one panel shows, the arrow key moves to the next; the page draws exactly the settings the host reads, each control with a caption and a tip', (v = await p.run(`(async () => {
    const panels = () => [...document.querySelectorAll('[role=tabpanel]')].filter(x => !x.hidden).map(x => x.id).join(), was = panels(), one = document.querySelector('[role=tab][aria-selected=true]');
    one.focus(); one.dispatchEvent(new KeyboardEvent('keydown', { key: 'ArrowRight', bubbles: true, cancelable: true }));
    const keys = (await Bridge.ask('settings.read')).settings.map(s => s.key), ctl = [...document.querySelectorAll('[id^="s-"]')];   // a block's keys: data-holds
    const drawn = ctl.map(c => c.id.slice(2)).concat(...[...document.querySelectorAll('[data-holds]')].map(b => b.dataset.holds.split(','))), bad = ctl.filter(c => c.labels.length !== 1 || !c.closest('[data-tip]'));
    return [was, panels(), document.activeElement.id, keys.length > 50, 'not drawn: ' + keys.filter(k => !drawn.includes(k)), 'not read: ' + drawn.filter(k => !keys.includes(k)), bad.map(c => c.id)].join(); })()`)) === 'p-picture,p-hdr,t-hdr,true,not drawn: ,not read: ,', v);
  // the slider's places: Auto, Off, then 2 to 16; moving shows the figure, letting go stores it
  check('a slider shows its figure while it moves', (v = await p.run(`{ const s = document.getElementById('s-Smoother'); s.value = 4; s.dispatchEvent(new Event('input')); } document.getElementById('s-Smoother').getAttribute('aria-valuetext')`)) === '4x' && stored('Smoother') !== '4', [v, stored('Smoother')]);
  await p.run(`document.getElementById('s-Smoother').dispatchEvent(new Event('change'))`);
  check('and stores it when let go', await until('the number', () => stored('Smoother') === '4').catch(() => false), stored('Smoother'));
  check('and the colour library was never loaded', (v = modules(app.pid)).includes('kernel32.dll') && !v.includes('mscms.dll'), v);
  reg('delete', hkcu, '/f');
  check('live: the settings key removed = the default shows', await shows((v = await p.run(`Bridge.ask('settings.read').then(m => m.settings.find(s => s.key === 'Osd').default)`))) && v !== 'Off', await p.run(shown));
  seed('HdrPin', 'Off'); seed('Osd', 'Always');
  check('and made again = the new value shows', await shows('Always'), await p.run(shown));
  await p.run(pickOff);
  await until('the third write', () => stored('Osd') === 'Off');
  check('the browser part runs while the window is open', (v = left()) !== '0' && v !== '', v);
  p.close();
  check('closing the window ends the program', (v = await close(app)) === 0, v);
  check('and the browser part with it', await until('no process left', () => left() === '0').catch(() => false), left());
  fs.rmSync(path.join(data, 'EBWebView', 'DevToolsActivePort'), { force: true });
  app = start(); p = await page(app);
  check('a later start reads what the page stored', (v = await p.run(shown)) === 'Off', v);
  check('the browser part keeps its data in the folder of the app only', fs.existsSync(path.join(data, 'EBWebView')) && fs.existsSync(stray) === hadStray && (v = fs.readdirSync(dir)).join() === 'PushMP', v);
  p.close(); await close(app);
})().catch(e => { console.log('FAIL ' + e.message); ++failed; }).finally(() => {
  reg('delete', hkcu, '/f');
  console.log('app_host_test: ' + (failed ? failed + ' failed' : 'all passed'));
  process.exit(failed ? 1 : 0);
});

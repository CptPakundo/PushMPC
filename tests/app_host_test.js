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
const env = { ...process.env, LOCALAPPDATA: dir, PUSHMPC_DATA_DIR: path.join(data, 'root'), PUSHMPC_REG_ROOT: key, [names.kEnvNoWindow]: '1',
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
const start = (...words) => { const p = spawn(exe, words, { env, windowsHide: true, stdio: 'ignore' }); p.done = new Promise(r => p.once('exit', r)); return p; };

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
    document.getElementById('t-motion').click(); [...document.querySelectorAll('[role=tabpanel] select')].find(s => s.offsetParent).focus(); document.scrollingElement.scrollTop = 40; }`);
  const place = `[document.activeElement.id, document.querySelector('[role=tab][aria-selected=true]').id, document.scrollingElement.scrollTop, document.querySelectorAll('details[open]').length, osd === document.getElementById('s-Osd')].join()`;
  const at = await p.run(place), shows = want => until(want, async () => await p.run(shown) === want).catch(() => false);
  seed('Osd', 'Brief');
  check('live: a value another program stores shows', await shows('Brief'), await p.run(shown));
  check('and the focus, the page, the scroll place and the folds stay', (v = await p.run(place)) === at && /^s-.*,true$/.test(v), [at, v]);
  reg('add', hkcu + '\\Learned', '/v', 'x', '/d', '1', '/f');   // a player's own record beside the settings
  let reads; await until('the reads to settle', async () => { reads = await p.run('reads'); await sleep(1000); return await p.run('reads') === reads; });
  reg('add', hkcu + '\\Learned', '/v', 'x', '/d', '2', '/f');
  await sleep(1000);
  check('nothing is read again while no setting changes', (v = await p.run('reads')) === reads && reads > 0, [reads, v]);
  const count = await p.run('reads');
  check('a screen that changes = the page reads again', screenChange(app.pid) === 'True' && await until('the read', async () => await p.run('reads') > count).catch(() => false), await p.run('reads'));
  // an open list and a slider pressed where it stands keep their place; let go without a pick, they take what was stored meanwhile
  const thumb = JSON.parse(await p.run(`{ const s = document.getElementById('s-Smoother'); document.getElementById(s.closest('[role=tabpanel]').getAttribute('aria-labelledby')).click(); s.scrollIntoView({ block: 'center' }); const r = s.getBoundingClientRect(); window.was = s.value; JSON.stringify([r.left + 8, r.top + r.height / 2]); }`));
  await p.mouse('mousePressed', thumb); await p.listOpen('#s-Upscaler', true);
  seed('Smoother', '4'); seed('Upscaler', 'RTX'); seed('Osd', 'Brief');
  check('a pressed slider and an open list keep their place while the rest follows', await shows('Brief') && (v = await p.run(`[document.querySelector('#s-Smoother:active') !== null, document.getElementById('s-Smoother').value === was, document.getElementById('s-Upscaler').value].join()`)) === 'true,true,Auto', v);
  await p.mouse('mouseReleased', thumb); await p.listOpen('#s-Upscaler', false);
  check('and take the stored value when let go', await until('both', async () => await p.run(`document.getElementById('s-Smoother').getAttribute('aria-valuetext') + document.getElementById('s-Upscaler').value`) === '4xRTX').catch(() => false) && stored('Smoother') === '4', stored('Smoother'));
  check('the overview says what another program stored: the page\'s own value, one set by hand by its name', (v = await p.run(`['motion', 'upscaling'].map(k => document.querySelector('#a-' + k + ' .hf').textContent + '|' + document.querySelector('#a-' + k).dataset.tip).join('|')`)) === '4x|Opens Motion.|Auto \u00b7 Upscaling engine: RTX VSR|Opens Upscaling. Set by hand: Upscaling engine: RTX VSR.', v);
  reg('delete', hkcu, '/v', 'Smoother', '/f'); await p.run(`document.getElementById('t-overview').click()`);
  // a row another setting leaves without effect is greyed, at once and in place, and nothing else is
  const grey = () => p.run(`[...document.querySelectorAll('[role=tabpanel] :is(select,input)[aria-disabled=true]:not([id^=pin-], [id^=v-])')].map(e => e.id.slice(2)).sort().join(' ')`);
  const greyIs = (want, w = want.split(' ').sort().join(' ')) => until('the grey rows', async () => await grey() === w).catch(() => false);
  const usual = 'AnimeModel CleanUpStrength ColourVisionStrength Hdr10PlusGaming NrAutoPreset NrHdrProtect NrPriority NrStructure NrTone', parents = ['Smoother', 'Deband', 'GrainRemoval', 'SdrToHdr', 'Osd'];
  const usualOk = await greyIs(usual), usualGot = await grey();
  seed('FgMethod', 'PushFlow');
  check('an engine picked by hand greys the steps it does not have, and only those', await greyIs(usual + ' FgAntiFlicker FgBorderGuard'), await grey());
  seed('ImplRife', 'RifeDml');
  check('and none while its version is picked that has them', await greyIs(usual), await grey());
  seed('FgMethod', 'VPL');
  check('which lifts that engine alone: Intel VPL has none of the three', await greyIs(usual + ' FgAntiFlicker FgBorderGuard HudProtect'), await grey());
  for (const k of ['FgMethod', 'ImplRife']) reg('delete', hkcu, '/v', k, '/f');
  seed('GrainStrength', '0.8'); seed('DebandStrength', 'High'); for (const k of parents) seed(k, 'Off');
  check('every row another setting rules out is greyed at once, and only those', usualOk && await greyIs(usual + ' AnimationMode DebandStrength FgAntiFlicker FgBorderGuard FgQuality GrainRestore GrainStrength HdrBoost HdrLimit HdrMethod ' +
    'HoldTransients HoldUnexplained HudProtect ImplHud ImplRife ImplSubtitle LineArt OsdCorner OsdDetail SubtitleHold VfgFlowRes VfgHighFlowRes VfgMixedTiers'), [usualGot, await grey()]);
  const had = reg('query', hkcu).stdout;
  const spot = JSON.parse(await p.run(`{ const s = document.getElementById('s-GrainStrength'); document.getElementById('t-cleanup').click(); s.scrollIntoView({ block: 'center' }); const r = s.getBoundingClientRect(); JSON.stringify([r.left + 8, r.top + r.height / 2]); }`));
  await p.mouse('mousePressed', spot); await p.mouse('mouseReleased', spot);
  v = await p.run(`(() => { const g = document.getElementById('s-GrainStrength'), d = document.getElementById('s-DebandStrength'), out = [g.getAttribute('aria-valuetext')];
    g.value = 0; g.dispatchEvent(new Event('change')); d.value = 'Low'; d.dispatchEvent(new Event('change')); d.focus();
    const key = new KeyboardEvent('keydown', { key: 'ArrowDown', bubbles: true, cancelable: true }); d.dispatchEvent(key);
    return [...out, g.getAttribute('aria-valuetext'), d.value, key.defaultPrevented, document.activeElement === d, document.getElementById(d.getAttribute('aria-describedby')).textContent].join('|'); })()`);
  check('a greyed row keeps its value against mouse and keys, takes the focus and says which setting it needs', v.startsWith('0.8|0.8|High|true|true|How strongly Deband smooths. ') && v.endsWith(' No effect while Deband is Off.') && reg('query', hkcu).stdout === had, v);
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
  // the whole way of an edit of Auto's preset: the page, the preset's file, the page drawn anew, the planner's reader; a built-in changes nothing
  const own = path.join(env.PUSHMPC_DATA_DIR, 'policy', 'user'), mine = () => fs.existsSync(own) ? fs.readdirSync(own).filter(f => f.endsWith('.json')) : [], press = t => p.run(`[...document.querySelectorAll('#p-overview button')].find(b => b.textContent === '${t}').click()`);
  const numbers = `document.getElementById('v-k-number').click()`, type = (id, x) => p.run(`{ const i = document.getElementById('v-n-${id}'); i.value = '${x}'; i.dispatchEvent(new Event('change')); }`), num = id => p.run(`document.getElementById('v-n-${id}').value`), note = () => p.run(`document.querySelector('.auto .note').textContent`);
  await p.run(`document.getElementById('t-overview').click(); document.getElementById('preset-edit').click(); ${numbers}`); await type('share', '0.5'); await sleep(500);
  check('preset: a built-in cannot be changed, only copied', mine().length === 0 && (v = await p.run(`document.getElementById('v-n-share').getAttribute('aria-disabled')`)) === 'true', [mine(), v]);
  await press('Copy'); await until('the copy', () => mine().length === 1 && stored('AutoPreset') === mine()[0].slice(0, -5)).catch(() => 0); const id = (mine()[0] || '').slice(0, -5), file = path.join(own, id + '.json'), text = () => JSON.parse(fs.readFileSync(file, 'utf8'));
  check('preset: a copy is the preset Auto runs', id !== '' && stored('AutoPreset') === id, [mine(), stored('AutoPreset')]);
  await type('share', '0.5');
  check('preset: a number changed on the page is in the preset\'s file', await until('the number', () => text().numbers[0].value === 0.5).catch(() => false), mine());
  const again = async () => { if (app.exitCode === null) { p.close(); await close(app); } fs.rmSync(path.join(data, 'EBWebView', 'DevToolsActivePort'), { force: true }); app = start(); p = await page(app); };   // the page is no address of its own: drawn anew = a new start
  await again(); await until('the presets', () => p.run(`!!document.getElementById('v-k-number')`)); await p.run(numbers);
  check('preset: and shown when the app starts again', (v = [await num('share'), await p.run(`document.querySelector('#s-AutoPreset input:checked').value`)]).join() === '0.5,' + id, v);
  const logic = path.join(path.dirname(exe), '../../contract/logic_test.exe');
  if (fs.existsSync(logic)) check('preset: the planner reads it', / share=0\.5 showMs4k=1 /.test(v = spawnSync(logic, ['--tool', 'policy_numbers', file], { encoding: 'utf8', windowsHide: true }).stdout), v);
  else console.log('SKIP preset: the planner reads it (no contract program built beside this app)');
  await type('share', '1.5');
  check('preset: a value out of range says the range and is not saved', (v = await p.run(`document.getElementById('vn-share').textContent`)) === "Must be 0.01 to 1 (of the time per frame)." && text().numbers[0].value === 0.5, v);
  fs.rmSync(file); fs.mkdirSync(file); await type('showMs4k', '2');   // a folder where the file belongs: the store cannot write it
  check('preset: a save that fails says why on the page', await until('the refusal', async () => (await note()).startsWith('Not saved: ')).catch(() => false), v = await note()); console.log('  the page says: ' + await note());
  fs.rmdirSync(file); await type('showMs4k', '3'); await until('the save', () => text().numbers.some(x => x.value === 3)); await press('Delete');
  check('preset: Delete takes the file away and Auto runs the built-in', await until('no file', () => mine().length === 0 && !stored('AutoPreset')).catch(() => false), [mine(), stored('AutoPreset')]);
  reg('delete', hkcu, '/v', 'AutoPreset', '/f');
  // the status box: a player of its own process shows without a click, its fold stays open, and it is gone after its kill
  const box = `document.querySelector('.live').textContent`, boxHas = t => until('the box', async () => (await p.run(box)).includes(t)).catch(() => false);
  if (fs.existsSync(logic)) {
    const film = () => { const q = spawn(logic, ['--tool', 'live_player', 'stay'], { env, windowsHide: true, stdio: 'ignore' }); q.done = new Promise(r => q.once('exit', r)); return q; };
    check('live: nothing plays: one quiet sentence', await boxHas('No video is playing.'), await p.run(box));
    const one = film();
    check('live: a player in another process shows without a click', await boxHas('logic_test plays with 2x DLSS Frame Generation'), await p.run(box));
    await p.run(`document.querySelector('.live details').open = true`);
    const two = film(); await until('the second', () => p.run(`document.querySelectorAll('.live .now-s').length === 2`)).catch(() => 0);
    check('live: a second one beside it; the first one\'s fold stays open', (v = await p.run(`[document.querySelectorAll('.live .now-s').length, document.querySelectorAll('.live details[open]').length].join()`)) === '2,1', v);
    one.kill(); two.kill(); await one.done; await two.done;
    check('live: gone after their kill', await boxHas('No video is playing.'), await p.run(box));
  } else console.log('SKIP live: a player in another process (no contract program built beside this app)');
  // the Updates card without an updater: said so, no check, and the choice is stored where the updater reads it
  check('updates: without an updater the page says so and cannot check', (v = await p.run(`Bridge.ask('updates.check').then(() => 'started', e => e.message + document.getElementById('p-updates').textContent.includes('The updater is not installed') + document.getElementById('u-check').getAttribute('aria-disabled'))`)) === 'notStartedtruetrue', v);
  await p.run(`Bridge.ask('updates.set', { on: false, early: true })`); v = reg('query', hkcu + '\\Update').stdout;
  check('updates: the choice is stored', /Enabled\s+REG_DWORD\s+0x0/.test(v) && /Channel\s+REG_SZ\s+Beta/.test(v), v);
  // the component manager's answers over this run's own data root (PUSHMPC_DATA_DIR)
  const recs = path.join(env.PUSHMPC_DATA_DIR, require('../schema/names.json').installRoot.store + '.json');
  fs.mkdirSync(env.PUSHMPC_DATA_DIR, { recursive: true }); fs.writeFileSync(recs, JSON.stringify({ version: 1, records: { artcnn: { status: 'removed', by: 'user', why: '' } } }));
  const recsWere = fs.readFileSync(recs, 'utf8');
  check('components: the list holds every row, the one the user removed too', (v = await p.run(`Bridge.ask('components.list').then(m => { const r = m.rows.find(x => x.id === 'artcnn'); return [m.rows.length > 20, r.status, r.by, r.wanted].join(); }, e => e.message)`)) === 'true,removed,user,false', v);
  check('components: the page draws a row for every optional part the host lists', (v = await p.run(`Bridge.ask('components.list').then(m => { const want = m.rows.filter(r => PmComponents.rows[r.row]).map(r => 'c-' + r.id).sort(), got = [...document.querySelectorAll('#p-updates .rh')].map(e => e.id).sort(); return [want.length > 15, want.join() === got.join()].join(); })`)) === 'true,true', v);
  check('components: a dry-run plan with a choice, and nothing is written', (v = await p.run(`Bridge.ask('components.plan', { choices: { artcnn: 'auto', cunny: 'removed' } }).then(m => ['artcnn', 'cunny'].map(id => m.want.some(r => r.id === id)).join(), e => e.message)`)) === 'true,false' && fs.readFileSync(recs, 'utf8') === recsWere, v);
  // the players: the list's shape alone (this PC's own are only looked for), and the refusals; nothing is started or opened
  check('players: every listed player has a state and a name', (v = await p.run(`Bridge.ask('players.list').then(m => [m.rows.length > 10, m.rows.every(r => r.id && r.name && ['absent', 'found', 'connected', 'repair'].includes(r.state))].join(), e => e.message)`)) === 'true,true', v);
  check('players: the page draws a row for each of them', (v = await p.run(`Bridge.ask('players.list').then(m => [...document.querySelectorAll('#p-players .rh')].map(e => e.id).sort().join() === m.rows.map(r => 'c-player/' + r.id).sort().join())`)) === true, v);
  check('players: connecting without an updater here is refused', (v = await p.run(ask('players.connect', { id: 'mpc-hc' }))) === 'notStarted', v);
  check('players: a word that is no player is refused', (v = await p.run(ask('players.homepage', { id: 'https://example.org' }))) === 'badArgs', v);
  check('components: an operation without an updater here is refused', (v = await p.run(ask('components.run', { op: 'repair', id: 'artcnn' }))) === 'notStarted', v);
  // a provision really started: the updater of the same build tree, with empty pin data (no row to fetch), saves the choice by itself
  const root = env.PUSHMPC_DATA_DIR, built = path.join(path.dirname(exe), '../../updater/bin', names.kUpdaterExe);
  if (fs.existsSync(built)) {
    fs.mkdirSync(path.join(root, 'lists'), { recursive: true }); fs.writeFileSync(path.join(root, 'lists', 'pins.json'), '{}'); fs.copyFileSync(built, path.join(root, names.kUpdaterExe));
    v = await p.run(ask('components.provision', { choices: { cunny: 'removed' } }));
    const rec = await until('the started updater', () => JSON.parse(fs.readFileSync(recs, 'utf8')).records.cunny).catch(e => e.message);
    check('components: a provision is started and keeps the choice', v === 'accepted' && rec.status === 'removed' && rec.by === 'user', [v, rec]);
    const work = id => p.run(`Bridge.ask('components.work').then(m => JSON.stringify(m.runs.find(r => r.id === '${id}')), e => JSON.stringify({ error: e.message }))`).then(JSON.parse);
    await p.run(ask('components.run', { op: 'repair', id: 'artcnn' }));
    v = await until('the run to end', async () => { const w = await work('artcnn'); return (!w.running || w.error) && w; }).catch(e => e.message);
    check('components: a run\'s end comes back, a refusal that leaves no record too', v.op === 'repair' && v.last && v.last.ok === false && v.last.why === 'removed by the user', v);
  } else console.log('SKIP components: a provision is started (no updater built beside this app)');
  // the HDR curves are the installed core's own list, read without an engine; the core is let go again, so an update can replace it
  const curve = `pmRequest({ v: 1, name: 'settings.read' }).then(r => { const s = r.data.settings.find(s => s.key === 'HdrCurve'); return [s.value, ...s.words.map(w => (s.texts || {})[w] || w)].join(); })`;
  check('HDR curve: Off is the only choice without a core', (v = await p.run(curve)) === 'Off,Off', v);
  const core = path.join(path.dirname(exe), '../../core/pushmpc');
  if (fs.existsSync(path.join(core, 'pushcore.dll'))) {
    fs.mkdirSync(path.join(root, 'core'), { recursive: true }); fs.readdirSync(core).filter(f => /\.dll$/i.test(f)).forEach(f => fs.copyFileSync(path.join(core, f), path.join(root, 'core', f)));
    v = (await p.run(curve)).split(',');
    check('HDR curve: the core\'s curves in plain words, Off first and set', v[0] === 'Off' && v[1] === 'Off' && v.length > 3 && v.slice(1).every(t => /^[A-Z][a-z]*( [a-z0-9]+)*$/.test(t)), v);
    const id = await p.run(`pmRequest({ v: 1, name: 'settings.read' }).then(r => r.data.settings.find(s => s.key === 'HdrCurve').words[1])`);
    check('HDR curve: a pick is stored, a curve the core does not have is refused', (v = [await p.run(ask('settings.write', { key: 'HdrCurve', value: id })), stored('HdrCurve'), await p.run(ask('settings.write', { key: 'HdrCurve', value: 'purple' }))])[0] === 'accepted' && v[1] === id && v[2] === 'badValue', v);
    check('HDR curve: the core is not kept loaded', !(v = modules(app.pid)).includes('pushcore.dll') && v.length > 10, v.length);
  } else console.log('SKIP HDR curve: the core\'s list (no core built beside this app)');
  fs.rmSync(root, { recursive: true, force: true, maxRetries: 50, retryDelay: 100 });
  // the block with another model: made-up answers in front of the program's own, then given back
  const model = chosen => p.run(`{ window.real ??= window.pmRequest; window.pmRequest = m => m.name !== 'hdrpin.read' ? real(m) : Promise.resolve({ ok: true, data: { mode: 'player', giveBack: { saved: false, state: 'idle', failedScreens: [] }, error: null,
    screens: [{ id: 'a', name: 'Screen A', edidMaxNits: 1000, profiles: [{ name: 'One', peakNits: 900 }, { name: 'Two', peakNits: 700 }], chosen: '${chosen}', decision: 'pinned', windowsProfile: '', blocked: null }] } }); dispatchEvent(new Event('pm-read')); }`);
  const pin = want => until('the block', async () => await p.run(`(document.getElementById('pin-a') || {}).value`) === want).catch(() => false);
  await p.run(`document.getElementById('t-screen').click()`);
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
  await p.run(`document.getElementById('t-overview').click()`);
  check('every drop-down has its caption, none offers 0 or 1, and nothing to give back = the button is off', (v = await p.run(`[[...document.querySelectorAll('select')].every(s => s.labels.length === 1 && s.labels[0].textContent), [...document.querySelectorAll('option')].some(o => /^[01]$/.test(o.text)), document.querySelector('#p-screen .hp .btn:last-of-type').getAttribute('aria-disabled')].join()`)) === 'true,false,true', v);
  check('pages: one shows, the arrow key moves to the next; the page draws exactly the settings the host reads, each control with a caption and a tip', (v = await p.run(`(async () => {
    const panels = () => [...document.querySelectorAll('[role=tabpanel]')].filter(x => !x.hidden).map(x => x.id).join(), was = panels(), one = document.querySelector('[role=tab][aria-selected=true]');
    one.focus(); one.dispatchEvent(new KeyboardEvent('keydown', { key: 'ArrowDown', bubbles: true, cancelable: true }));
    const keys = (await Bridge.ask('settings.read')).settings.map(s => s.key), ctl = [...document.querySelectorAll('[id^="s-"]:is(select, input)')];   // a block's keys: data-holds
    const drawn = ctl.map(c => c.id.slice(2)).concat(...[...document.querySelectorAll('[data-holds]')].map(b => b.dataset.holds.split(',').filter(Boolean))), bad = ctl.filter(c => c.labels.length !== 1 || !c.closest('[data-tip]'));
    return [was, panels(), document.activeElement.id, keys.length > 50, 'not drawn: ' + keys.filter(k => !drawn.includes(k)), 'not read: ' + drawn.filter(k => !keys.includes(k)), bad.map(c => c.id)].join(); })()`)) === 'p-overview,p-motion,t-motion,true,not drawn: ,not read: ,', v);
  // the slider's places: Auto, Off, then 2 to 16; moving shows the figure, letting go stores it
  check('a slider shows its figure while it moves', (v = await p.run(`{ const s = document.getElementById('s-Smoother'); s.value = 4; s.dispatchEvent(new Event('input')); } document.getElementById('s-Smoother').getAttribute('aria-valuetext')`)) === '4x' && stored('Smoother') !== '4', [v, stored('Smoother')]);
  await p.run(`document.getElementById('s-Smoother').dispatchEvent(new Event('change'))`);
  check('and stores it when let go', await until('the number', () => stored('Smoother') === '4').catch(() => false), stored('Smoother'));
  check('and the colour library was never loaded', (v = modules(app.pid)).includes('kernel32.dll') && !v.includes('mscms.dll'), v);
  // the user's own areas: the frame comes with My areas, and what the mouse makes of a box is stored in the players' own words
  seed('Areas', 'Mine'); await p.run(`document.getElementById('t-motion').click()`);
  const spot2 = (x, y) => p.run(`{ const f = document.querySelector('.ar-film'); f.scrollIntoView({ block: 'center' }); const r = f.getBoundingClientRect(); JSON.stringify([r.left + r.width * ${x}, r.top + r.height * ${y}]); }`).then(JSON.parse);
  await until('the frame', () => p.run(`document.querySelector('.ar-film').offsetParent !== null`));
  for (const [from, to] of [[[0.2, 0.2], [0.5, 0.6]], [[0.35, 0.4], [0.45, 0.4]]]) { await p.mouse('mousePressed', await spot2(...from)); await p.mouse('mouseMoved', await spot2(...to)); await p.mouse('mouseReleased', await spot2(...to)); await sleep(300); }
  const near = (t, want) => { const g = (t || '').split(',').map(Number); return g.length === 4 && g.every((x, i) => Math.abs(x - want[i]) < 0.6); };
  check('areas: a box drawn and dragged with the mouse is stored', await until('the box', () => near(stored('AreaList'), [30, 20, 30, 40])).catch(() => false), stored('AreaList'));
  seed('AreaList', 'TopRight;0,0,10,10'); check('areas: what another program stores shows in the frame', await until('two boxes', () => p.run(`document.querySelectorAll('.ar-box').length === 2`)).catch(() => false), await p.run(`document.querySelector('.ar').textContent`));
  seed('Areas', 'Off'); check('areas: Off hides the frame, the boxes stay stored', await until('no frame', () => p.run(`document.querySelector('.ar-film').offsetParent === null`)).catch(() => false) && stored('AreaList') === 'TopRight;0,0,10,10', stored('AreaList'));
  // the speeds: the one store's figures, of the card that was asked
  const cost = (card, method, ms) => ({ card, engine: 'core', method, level: 'high', times: 2, in: [1920, 1080], out: [3840, 2160], ms, figures: [{ at: 1750000000000, ms, pictures: 100, by: 'trial', atMost: false, driver: '1', version: '1' }] });
  fs.mkdirSync(path.join(env.PUSHMPC_DATA_DIR, 'costs'), { recursive: true }); fs.writeFileSync(path.join(env.PUSHMPC_DATA_DIR, 'costs', 'measured.json'), JSON.stringify({ format: 1, costs: [cost('Test card', 'nvidia.vfg', 12), cost('Another card', 'nvidia.dlssg', 3)] }));
  seed('MeasuredGpu', '1 ffffffff ffffffff 1 Test card'); await p.run(`document.getElementById('t-overview').click()`);
  check('speeds: the line and the list tell the store\'s figures of this card', await until('the line', async () => /^Speeds measured on this PC: 1 of \d+ methods\. \d+ are first estimates\.$/.test(await p.run(`document.querySelector('#sp-again').closest('.card').querySelector('.now-s').textContent`))).catch(() => false)
    && (v = await p.run(`[...document.querySelectorAll('.sp tr')].slice(1).filter(r => r.cells[2].textContent !== 'first estimate').map(r => r.cells[1].firstChild.data).join()`)) === '12.0 ms', v);
  // the way back to the defaults: every row of the page, through the one writer
  seed('Deband', 'Off'); seed('GrainStrength', '0.8');
  check('help: every setting goes back to its default', (v = await p.run(`Bridge.ask('help.defaults').then(m => m.changed >= 2).then(async ok => [ok, (await Bridge.ask('settings.read')).settings.filter(s => s.value !== s.default).map(s => s.key)].join('|'))`)) === 'true|', v);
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
  await again();
  check('a later start reads what the page stored', (v = await p.run(shown)) === 'Off', v);
  check('the browser part keeps its data in the folder of the app only', fs.existsSync(path.join(data, 'EBWebView')) && fs.existsSync(stray) === hadStray && (v = fs.readdirSync(dir)).join() === 'PushMP', v);
  p.close(); await close(app);
  for (const [what, word] of [['asked by setup, it opens its page, sees it read the settings and ends', '--check'], ['started by a player that is gone already, it ends by itself', '--tray']]) {
    app = start(word);
    check(what, (v = await Promise.race([app.done, sleep(LIMIT).then(() => 'still running')])) === 0, v);
    if (v !== 0) await close(app);
  }
})().catch(e => { console.log('FAIL ' + e.message); ++failed; }).finally(() => {
  reg('delete', hkcu, '/f');
  console.log('app_host_test: ' + (failed ? failed + ' failed' : 'all passed'));
  process.exit(failed ? 1 : 0);
});

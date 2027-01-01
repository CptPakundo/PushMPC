// Contract of the app's pages (app/ui), first the core of the Auto preset's editor (page.js), in node: the first edit of a built-in preset saves a user
// copy that keeps the built-in's ladder data and takes none of its place in the menus ("menuOrder" unset = types'
// defaultMenuOrder, after the built-ins; S25 ruling 1) and is listed (S26-1). Every built-in file in schema/auto/policy, no named list.
// Page.load takes its presets from the host's answer (S28).
//   node tests/page_test.js   (exit 0 = all pass)
'use strict';
const fs = require('fs'), path = require('path');
const Page = require('../app/ui/page.js'), dir = path.join(__dirname, '..', 'schema', 'auto', 'policy');
const files = fs.readdirSync(dir).filter(f => f.endsWith('.json')), all = files.map(f => JSON.parse(fs.readFileSync(path.join(dir, f), 'utf8')));
let bad = 0;
files.forEach((f, i) => {
  const p = all[i]; if (!p.readOnly) return;
  const S = Page.edit({ presets: all, sel: p.id, note: '' }, p), c = Page.cur(S), why = [];
  for (const k of ['menuOrder', 'listed']) if (k in c) why.push(k + ' kept');   // S26-1: a copy of any built-in is listed
  if (c.readOnly !== false || c.basedOn !== (p.basedOn || p.id) || c.id === p.id) why.push('not a user copy');
  for (const k of Object.keys(p)) if (!['id', 'name', 'readOnly', 'basedOn', 'menuOrder', 'listed'].includes(k) && JSON.stringify(c[k]) !== JSON.stringify(p[k])) why.push(k + ' differs');
  console.log('page: copy of ' + f + (why.length ? ' BAD ' + why.join(', ') : ' ok')); bad += why.length > 0;
});
// S28: the page's presets come from the host's one answer (bridge "policy.read"), never from named files: a fake host of every
// schema file + a user preset + a rejected file; fetch serves the schema files, so a fixed file list finds no user preset
const auto = path.join(dir, '..'), mine = { ...all.find(p => p.id === 'visuals'), id: 's28-mine', name: 'S28 mine', readOnly: false };
const reply = { types: JSON.parse(fs.readFileSync(path.join(auto, 'types.json'), 'utf8')), default: 'visuals',
  presets: [...all, mine].map(p => ({ id: p.id, policy: p })).concat({ id: 'bad', err: 'x', tip: 'bad: this preset could not be loaded.' }), note: 'The host says so.' };
global.fetch = async u => ({ json: async () => JSON.parse(fs.readFileSync(path.join(auto, u.replace(/^.*schema\/auto\//, '')), 'utf8')) });
const asks = [];
Page.load(n => { asks.push(n); return Promise.resolve(reply); }).then(d => {
  const want = reply.presets.filter(e => e.policy).map(e => e.id).join(), got = (d.presets || []).map(p => p.id).join(), why = [];
  if (asks.join() !== 'policy.read') why.push('asked [' + asks + ']');
  if (!got.includes('s28-mine')) why.push('s28-mine missing'); else if (got !== want) why.push('order ' + got);
  if (d.sel !== 'visuals') why.push('sel ' + d.sel);
  if (d.note !== 'The host says so. bad: this preset could not be loaded.') why.push('note ' + d.note);
  console.log('page: load ' + (why.length ? 'BAD ' + why.join(', ') : 'ok')); bad += why.length > 0;
}).then(async () => {
  // F30-1: the built-in a preset came from is the host's answer ("base"), never a rule of the page's own
  const far = { ...mine, id: 'f30-far', basedOn: 's28-mine' }, d = await Page.load(async () => ({ ...reply, presets: [...reply.presets, { id: far.id, policy: far, base: 'smoothness' }] }));
  const got = Page.base({ ...d, sel: far.id }).id, ok = got === 'smoothness';
  console.log('page: base ' + (ok ? 'ok' : 'BAD ' + got)); bad += !ok;
}).then(async () => {
  // F48 / B07-1: the host's facts ride in the same answer ("state"); a row offers only the levels the host sends (a = a provider this
  // PC cannot run is gone); no list sent (b) or a preset level the list lacks (c) is a locked row saying so, never tier 0
  const Rows = require('../app/ui/rows.js'), T = reply.types.types, all = T.find(t => t.id === 'fg.method').impls.map(i => i.provider);
  const sent = all.filter(p => p !== 'nvidia.dlssg'), lv = { ...reply, state: { levels: { 'fg.method': sent } } }, why = [];
  for (const [k, r, seg, L, lock] of [['a', lv, { block: 'fg.method' }, sent, ''], ['b', reply, { block: 'fg.method' }, [], 'sent no levels'],
    ['c', lv, { block: 'fg.method', from: 'nvidia.dlssg' }, sent, 'not in this PC']]) {
    const d = await Page.load(() => Promise.resolve(r)), row = Rows.rows(T, [seg], d.state)[0];
    if (row.L.join() !== L.join() || !(lock ? String(row.lock).includes(lock) : !row.lock)) why.push(k + ' shows [' + row.L + '] lock ' + row.lock);
  }
  console.log('page: levels ' + (why.length ? 'BAD ' + why.join('; ') : 'ok')); bad += why.length > 0;
}).then(async () => {
  // B07-12/13: the page booted offscreen (tests/e2e/page_boot.js) from the host's state, alone and with the dev stand-in facts merged in: every row drawn, Extra frames with its steps, none locked unless the fixture says so
  const boot = require('./e2e/page_boot.js'), dev = path.join(__dirname, '..', 'app', 'ui', 'dev'), why = [];
  for (const f of ['', 'facts.json']) {
    const o = await boot(path.join(dev, 'host-state.json'), f && path.join(dev, f)), x = o.find(l => l.includes('Extra frames')) || '';
    if (!/^rows [1-9]\d*, locked 0$/.test(o[o.length - 1]) || !x.includes(' to ')) why.push((f ? 'facts' : 'host') + ': ' + o.filter(l => /LOCKED|Extra|^rows/.test(l)).join(' / '));
  }
  console.log('page: boot ' + (why.length ? 'BAD ' + why.join('; ') : 'ok')); bad += why.length > 0;
}).then(async () => {
  // the rest of a preset's data (app/ui/values.js) and what the page stores (page.js keeper), over a made-up host; each row answers for itself
  const { open, schema } = require('./e2e/page_boot.js'), fake = require('../app/ui/dev/fake-policy.js'), ui = path.join(__dirname, '..', 'app', 'ui'), { types, built } = schema();
  const state = JSON.parse(fs.readFileSync(path.join(ui, 'dev', 'host-state.json'), 'utf8')), my = (more = {}) => { const { menuOrder, listed, ...v } = built.find(p => p.id === 'visuals'); return { ...v, id: 'my-t', name: 'My mix', readOnly: false, ...more }; };
  const start = async (user, T = types, st = state) => { const host = fake(T, built, st, user); if (user.length) host.runs = user[0].id; const p = await open(host), kind = k => p.id('v-k-' + k).onclick(); host.calls.length = 0;
    return { ...p, host, kind, all: () => ['switch', 'limit', 'order', 'wait', 'number'].map(k => { kind(k); return p.page.textContent; }).join(' '), file: id => JSON.parse(host.files.get(id || 'my-t') || '{}'), type: async (id, v) => { const i = p.id(id); i.value = v; i.onchange(); await p.settle(); }, click: async id => { p.id(id).onclick(); await p.settle(); },
      pick: async id => { p.id('preset-' + id).onchange(); await p.settle(); }, choices: () => p.page.querySelectorAll('.rad').map(r => r.querySelector('span').childNodes[0].data), picked: () => p.page.querySelectorAll('.rad').filter(r => r.querySelector('input').checked).map(r => r.querySelector('span').childNodes[0].data).join(),
      button: async t => { p.page.querySelectorAll('button').find(b => b.textContent === t).onclick(); await p.settle(); }, note: () => p.page.querySelector('.steps').querySelector('.note').textContent, trouble: () => p.page.querySelector('.note').textContent, off: id => p.id(id).getAttribute('aria-disabled') === 'true' }; };
  const row = async (what, f, want) => { let got; try { got = await f(); } catch (e) { got = 'threw ' + e.message; } const ok = JSON.stringify(got) === JSON.stringify(want); if (!ok) bad++;
    console.log('page: ' + what + (ok ? ' ok' : ' BAD got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want))); };
  // the data names no card in its orders, a user's preset may: one with two cards' cases for the rows about them
  const cards = types.orders.filter(r => r.type === 'fg.method'); cards.splice(1, 0, ...['kRtx50', 'kRdna4'].map(family => ({ type: 'fg.method', when: { family }, order: ['nvidia.vfg', { provider: 'nvidia.dlssg', when: { animation: false } }, 'push.flow'] })));
  const src = fs.readFileSync(path.join(ui, 'values.js'), 'utf8'), said = T => [...T.numbers, ...T.switches].flatMap(x => [x.label]).concat([...T.limits, ...T.orders].map(x => T.types.find(t => t.id === x.type).label));
  await row('values every number, switch, limit and order of the data is drawn, none named in the script', async () => { const p = await start([my()]), t = p.all();
    return [said(types).filter(x => !t.includes(x)), [...types.numbers, ...types.switches].filter(x => src.includes("'" + x.name + "'") || src.includes(x.label)).length]; }, [[], 0]);
  await row('values a new entry in the data appears by itself', async () => { const T = JSON.parse(JSON.stringify(types)); T.numbers.push({ name: 'zz', label: 'Zed', tip: '', unit: 'zeds', min: 1, max: 3, value: 2 }); T.switches.push({ name: 'yy', label: 'Why', tip: '' });
    T.limits.push({ type: 'nr.size', when: { drawn: 'cg' }, ceiling: 1, floor: 2 }); T.orders.push({ type: 'hud.lock', order: ['veyra.hudlock'] }); const p = await start([my()], T), t = p.all(), z = p.id('v-n-zz').value; p.kind('switch');
    return [z, t.includes('zeds'), p.id('v-s-yy').value, t.includes('Computer animation'), t.includes('Steady logos engine')]; }, ['2', true, 'off', true, true]);
  await row('values a built-in is read only', async () => { const p = await start([]), box = p.page.querySelectorAll('details')[0], live = ['switch', 'limit', 'order', 'wait', 'number'].flatMap(k => { p.kind(k); return box.querySelector('section').querySelectorAll('select,input,button').filter(e => e.getAttribute('aria-disabled') !== 'true').map(e => e.id); }); await p.type('v-n-share', '0.5');
    return [live, p.off('v-n-share'), p.host.calls]; }, [['v-every', 'v-o-fg.method'], true, []]);
  await row('values a changed number is in the file, marked, and goes back with one click', async () => { const p = await start([my()]), own = () => p.page.querySelectorAll('.own').map(e => e.textContent); p.kind('number'); await p.type('v-n-share', '0,5'); const a = [p.file().numbers, own()];
    await p.click('vb-number-share'); return [...a, 'numbers' in p.file(), own(), p.id('v-n-share').value]; }, [[{ name: 'share', value: 0.5 }], ['Graphics time Auto may use'], false, [], '0.85']);
  await row('values out of range: refused with the range, nothing saved', async () => { const p = await start([my()]), out = []; p.kind('number'); for (const [id, v] of [['share', '1.5'], ['cpuMaxHeight', '720.5'], ['share', 'x']]) { await p.type('v-n-' + id, v); out.push(p.id('vn-' + id).textContent, p.id('v-n-' + id).getAttribute('aria-invalid')); }
    return [...out, p.host.calls]; }, ["Must be 0.01 to 1 (of the time per frame).", 'true', 'Must be a whole number, 1 to 16384 (lines).', 'true', "Must be 0.01 to 1 (of the time per frame).", 'true', []]);
  await row('values a row edit keeps the numbers', async () => { const n = [{ name: 'share', value: 0.5 }], S = Page.edit({ presets: [...built, my({ numbers: n })], sel: 'my-t', note: '' }, { down: [], limits: [], avoidVisible: true }); return Page.cur(S).numbers; }, [{ name: 'share', value: 0.5 }]);
  await row('values a switch is written whole: some videos, then never', async () => { const p = await start([my()]); await p.type('v-s-holdUnexplained', 'some'); const t = p.page.querySelectorAll('input').find(i => i.id === 'v-s-holdUnexplained4'); t.checked = true; t.onchange(); await p.settle();
    const a = p.file().autoOn; await p.type('v-s-holdUnexplained', 'off'); const b = [p.file().autoOn, p.file().autoOff]; await p.type('v-s-holdUnexplained', 'on'); return [a, b, 'autoOff' in p.file() || 'autoOn' in p.file()]; },
    [[{ name: 'holdUnexplained', when: { bitrate: 'low' } }, { name: 'holdUnexplained', when: { drawn: 'hand' } }], [null, ['holdUnexplained']], false]);
  await row('values a switch read without the video offers no case', async () => { const p = await start([my()]); return ['subtitleHold', 'deband'].map(s => p.id('v-s-' + s).options.length); }, [2, 3]);
  await row('values a limit keeps what else its row says', async () => { const p = await start([my()]), s = (p.kind('limit'), p.page.querySelectorAll('select').filter(x => x.id.startsWith('v-l-'))), i = types.limits.findIndex(l => l.type === 'fg.multiplier'); const at = [...new Set(types.limits.map(l => JSON.stringify(l.when)))].flatMap(w => types.limits.filter(l => JSON.stringify(l.when) === w)).indexOf(types.limits[i]);
    const heard = p.page.querySelectorAll('.hp-grid').map(g => g.getAttribute('aria-label')).filter(Boolean), read = p.page.querySelectorAll('.val-h').map(x => x.textContent); s[at].value = '12'; s[at].onchange(); await p.settle();
    return [p.file().limits, heard.length > 1 && heard.join() === read.join()]; }, [[{ ...types.limits.find(l => l.type === 'fg.multiplier'), ceiling: '4x' }], true]);
  await row('values a wait: the planner\'s own holds only, written as a number, Auto takes it out', async () => { const p = await start([my()]); p.kind('wait'); const n = p.page.querySelectorAll('select').filter(s => s.id.startsWith('v-w-')).map(s => s.id); await p.type('v-w-fg.quality', '5'); const a = [p.file().holds, p.id('v-w-fg.quality').value];
    await p.type('v-w-fg.quality', 'auto'); return [n, ...a, p.file().holds]; }, [['v-w-fg.quality'], [{ type: 'fg.quality', spareMs: 5 }], '5', []]);
  await row('values the box shows what this PC cannot run, marked, and changes no file', async () => { const at = { ...state, levels: { ...state.levels, 'motion.source': ['push.motion-same', 'push.motion-fastest', 'amd.fidelityfx'] }, facts: { family: 'kRdna4' } }, p = await start([my({ orders: cards })], types, at); p.kind('order');
    const see = () => [p.id('v-a-motion.source').options.map(o => o.textContent).slice(1), p.id('v-o-fg.method').options.length]; const a = see(), b = p.id('v-every'); b.checked = true; b.onchange(); await p.settle(); return [a, see(), p.host.calls]; },
    [[['Fastest', 'AMD FidelityFX'], 3], [['Fastest', 'NVIDIA Optical Flow (not on this PC)', 'AMD FidelityFX'], cards.filter(r => r.type === 'fg.method').length], []]);
  await row('values figures in words a viewer knows: nits, no bits per pixel', async () => types.numbers.map(n => n.unit).filter(u => /cd\/m2|bits per pixel|video frame/.test(u)), []);
  await row('a preset is renamed in place: the same file, Undo takes it back', async () => { const p = await start([my()]), has = t => p.choices().includes(t); await p.type('p-name', ' Evening '); const a = [p.file().name, p.host.files.size, p.host.calls.filter(c => c !== 'policy.read'), has('Evening')];
    await p.button('Undo'); return [...a, p.file().name]; }, ['Evening', 1, ['policy.save my-t'], true, 'My mix']);
  await row('a name that is empty or taken is refused with the reason; a built-in has no name field', async () => { const p = await start([my()]), out = []; for (const v of ['  ', 'prefer VISUALS']) { await p.type('p-name', v); out.push(p.note()); } const n = p.host.calls.length; await p.pick('visuals'); return [...out, n, p.id('p-name')]; },
    ['A preset needs a name', 'Another preset has this name', 0, null]);
  await row('values an order: the cases of this card, a move writes the type whole, a left-out method joins at the end', async () => { const p = await start([my({ orders: cards })], types, { ...state, facts: { family: 'kRtx50' } }), s = (p.kind('order'), p.id('v-o-fg.method')); const cases = s.options.length; await p.type('v-o-fg.method', '1'); await p.click('v-o-fg.method2up');
    const o = p.file().orders, i = o.findIndex(r => r.when && JSON.stringify(r.when).includes('kRtx50')); await p.type('v-a-animation.mode', 'push.motion-camera'); return [cases, o.length, i, o[i].order.slice(0, 3), p.file().orders.find(r => r.type === 'animation.mode').order]; },
    [3, 4, 1, ['nvidia.vfg', 'push.flow', { provider: 'nvidia.dlssg', when: { animation: false } }], ['push.motion-full', 'push.motion-camera']]);
  await row('saving a copy: the file, then the pick; Undo picks the old one and removes the file', async () => { const p = await start([]); await p.button('Copy'); const id = p.host.runs, a = p.host.calls.map(c => c.replace(id, 'X')); p.host.calls.length = 0; await p.button('Undo'); return [a, p.host.calls.map(c => c.replace(id, 'X')), p.host.files.size]; },
    [['policy.save X', 'settings.write X', 'policy.read'], ['settings.write', 'policy.remove X', 'policy.read'], 0]);
  await row('saving a refusal says why and the edit stays', async () => { const p = await start([my()]); p.kind('number'); p.host.refuse = { 'policy.save': 'The disk is full' }; await p.type('v-n-share', '0.5'); const a = [p.note(), p.id('v-n-share').value]; p.host.refuse = {}; await p.button('Undo'); return [...a, p.note(), p.file().numbers === undefined]; }, ['Not saved: The disk is full', '0.5', '', true]);
  await row('saving a busy store says so', async () => { const p = await start([]); p.host.refuse = { 'settings.write': 'busy' }; await p.pick('smoothness'); return [p.note() === p.trouble(), p.trouble(), p.host.runs]; }, [true, 'Not saved: another program is writing; change it once more to try again', '']);
  await row('no pick is the first choice, named by what runs; the same preset by hand is a pick', async () => { const p = await start([]), a = [p.choices().length, p.picked()]; await p.pick('visuals'); const b = [p.picked(), p.host.runs]; await p.pick(''); return [...a, ...b, p.picked(), p.host.runs]; },
    [built.filter(p => p.listed !== false).length + 1, 'Auto (Prefer visuals)', 'Prefer visuals', 'visuals', 'Auto (Prefer visuals)', '']);
  await row('saving Delete removes the preset and Undo brings it back', async () => { const p = await start([my()]); await p.button('Delete'); const a = [p.host.files.size, p.host.runs, p.note()]; await p.button('Undo'); return [...a, p.host.files.size, p.host.runs]; }, [0, '', 'Deleted: My mix', 1, 'my-t']);
  await row('saving a read after our own save draws nothing anew, another program\'s change does', async () => { const p = await start([my()]); p.kind('number'); await p.type('v-n-share', '0.5'); await p.read(); const undo = () => p.page.querySelectorAll('button').find(b => b.textContent === 'Undo').getAttribute('aria-disabled'), a = undo();
    p.host.files.set('my-t', JSON.stringify(my({ numbers: [{ name: 'share', value: 0.6 }] }))); await p.read(); p.kind('number'); return [a, undo(), p.id('v-n-share').value]; }, ['false', 'true', '0.6']);
  await row('the choice: every listed preset with a line about it, Edit beside the picked one alone; the editor names what it edits', async () => { const p = await start([my()]), see = () => [p.page.querySelectorAll('.rad').map(r => r.querySelector('small').textContent), p.page.querySelectorAll('button').filter(b => b.textContent === 'Edit').map(b => b.getAttribute('aria-label')), p.page.all().find(e => e.tagName === 'H1').textContent]; const a = see(); await p.pick('smoothness'); return [a, see().slice(1)]; },
    [[['As it comes', 'Built-in preset', 'Built-in preset', 'Your preset'], ['Edit My mix'], 'My mix'], [['Edit Prefer smoothness'], 'Prefer smoothness']]);
}).then(async () => {
  // the Components page (app/ui/components.js) offscreen over a made-up host (app/ui/dev/fake-components.js): what it draws of each state, what
  // a click asks the host for, and what it says when a run ends. Every word it may show is the catalogue's.
  const vm = require('vm'), { blank } = require('./e2e/page_boot.js'), ui = path.join(__dirname, '..', 'app', 'ui'), fakeHost = require('../app/ui/dev/fake-components.js'), W = require('../app/ui/pm_components.js');
  const cat = JSON.parse(fs.readFileSync(path.join(__dirname, '..', 'schema', 'components.json'), 'utf8')), optional = os => cat.components.filter(r => r.group && ((r.applies || {}).os || ['windows']).includes(os) && ((r.applies || {}).arch || ['x64']).includes('x64'));
  const words = id => W.rows[cat.components.findIndex(r => r.id === id)];
  const open = async (os, over, host = fakeHost(cat, os, over), name = 'Components', pre = '') => {   // the page, its timers in the test's hand
    const { page, doc } = blank(), timers = new Map(); let n = 0;
    const ctx = { document: doc, console, setTimeout: f => { timers.set(++n, f); return n; }, clearTimeout: id => timers.delete(id) }; ctx.window = ctx; vm.createContext(ctx);
    for (const f of ['pm_components.js', 'pm_players.js', 'dom.js', 'components.js', 'players.js']) vm.runInContext(fs.readFileSync(path.join(ui, f), 'utf8'), ctx, { filename: f });
    const b = ctx[name].block(host.ask); page.append(b.el); await b.read();
    const settle = () => new Promise(r => setTimeout(r, 5)), id = k => doc.getElementById('c-' + pre + k);
    return { host, page, doc, timers, id, read: b.read, click: async k => { id(k).focus(); id(k).onclick(); await settle(); }, tick: async () => { const t = [...timers.values()]; timers.clear(); t.forEach(f => f()); await settle(); },
      says: k => id(k).querySelector('.st').textContent, below: k => id(k + 'd').textContent, live: () => page.querySelector('.unseen').textContent };
  };
  const t = (what, got, want) => { const ok = JSON.stringify(got) === JSON.stringify(want); if (!ok) bad++; console.log('page: components ' + what + (ok ? ' ok' : ' BAD got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want))); };
  for (const os of cat.catalogue.os) { const p = await open(os);
    t('every optional part of ' + os + ' once, in the groups\' order', p.page.querySelectorAll('.part').map(r => r.querySelector('.nm').textContent), W.groups.flatMap(g => optional(os).filter(r => r.group === g.id).map(r => r.name))); }
  const src = fs.readFileSync(path.join(ui, 'components.js'), 'utf8'), T9 = (W, names) => W.texts.tested + ' ' + W.texts.back.replace('{list}', names);
  t('no state or operation of a version named in the script', [...Object.keys(W.ops).filter(o => W.ops[o].newest), ...W.versions.map(v => v.is['found.state'])].filter(x => x && !W.states[x] && src.includes("'" + x + "'")), []);
  t('no part named in the script', cat.components.filter(r => src.includes("'" + r.id + "'") || src.includes(r.name)).map(r => r.id), []);
  const states = { xess: { state: 'update', newer: '3.1', version: '3.0.2' }, cunny: { state: 'removed' }, artcnn: { state: 'failed', note: 'artcnn: could not be downloaded' }, animesr: { state: 'absent' }, 'zluda-vsr': { state: 'unfit' },
    'dlssg-port': { state: 'off' }, winml: { state: 'unneeded' }, 'pmml-amdgpu': { state: 'outside' }, onnxruntime: { ops: ['repair', 'reinstall'], neededBy: ['ArtCNN', 'CuNNy'] }, 'nvidia-dlssg': { goes: ['HelixSR frame generation', 'HelixSR FSR 4 Lite'] }, plexnative: { version: '' } };
  let p = await open('windows', states);
  const line = k => { const b = p.id(k + 'm'); return [p.says(k), b ? b.textContent + '/' + b.getAttribute('aria-label') : '-', p.id(k).parentNode.parentNode.parentNode.getAttribute('aria-label')].join(' | '); };
  t('each state: its words, its main button and the button\'s spoken name, its group', ['content-model', 'xess', 'cunny', 'artcnn', 'animesr', 'zluda-vsr', 'dlssg-port', 'winml', 'pmml-amdgpu'].map(line), ['Installed | Repair/Repair CLIP ViT-B/32 | Anime', 'Update available, 98 MB | Update/Update Intel XeSS | Upscaling',
    'Removed by you, 98 MB | Install/Install CuNNy | Anime', 'Needs repair | Repair/Repair ArtCNN | Anime', 'Not installed, 98 MB | Install/Install AnimeSR | Anime', 'Not for this PC | - | Not used on this PC', 'Switched off | - | Not used on this PC', 'Not needed | - | Not used on this PC', 'Comes from Windows | - | Not used on this PC']);
  t('folds are closed', p.page.querySelectorAll('details').map(d => !!d.open), [false, false]);
  const seen = p.page.querySelectorAll('.card').filter(c => !c.className.includes('fold')).map(c => c.textContent.replace(/([a-z\d)])([A-Z])/g, '$1 $2')).join(' ').split(/\s+/).length;
  t('the closed page is at most 170 words', seen <= 170 || seen, true);
  await p.click('artcnn');
  t('an open row says what it does, what happened and what else can be done', [p.id('artcnn').getAttribute('aria-expanded'), p.below('artcnn'), p.doc.activeElement.id], ['true', 'ArtCNN could not be downloaded. ' + W.ends.failed + words('artcnn').about + 'Download98 MBReinstallRemove', 'c-artcnn']);
  await p.click('zluda-vsr'); t('a part that does not fit says why', p.below('zluda-vsr').includes(words('zluda-vsr').fits), true);
  t('a part that failed because of another names that one', (await (async () => { const q = await open('windows', { animesr: { state: 'failed', note: 'onnxruntime: could not be downloaded' } }); await q.click('animesr'); return q.below('animesr'); })()).startsWith('ONNX Runtime could not be downloaded. '), true);
  await p.click('onnxruntime'); t('a part others need names them and offers no removal', [p.below('onnxruntime').includes('Needed byArtCNN and CuNNy'), !!p.id('onnxruntimeuninstall')], [true, false]);
  p.id('cunny').onkeydown({ key: 'Enter', preventDefault() {} }); t('Enter opens a row', p.id('cunny').getAttribute('aria-expanded'), 'true');
  // clicks and runs
  await p.click('cunnym'); p.id('cunnym').onclick();
  t('one click starts one run, the second nothing, the focus on its row', [p.host.calls, p.says('cunny'), p.id('cunnym').getAttribute('aria-disabled'), p.id('xessm').getAttribute('aria-disabled'), p.doc.activeElement.id], [['install cunny'], 'Installing', 'true', 'false', 'c-cunny']);
  Object.assign(p.host.runs[0], { done: 2 }); await p.click('xessm'); await p.tick();
  t('files come, and another part is worked on beside it', [p.says('cunny'), p.says('xess'), p.host.calls.length], ['Installing, 2 of 5 files', 'Repairing', 2]);
  p.host.end('cunny', { ok: true, fetched: ['a'] }, { state: 'installed' }); await p.tick();
  t('done: the list\'s state, said aloud', [p.says('cunny'), p.live(), p.timers.size], ['Installed', 'CuNNy: Installed.', 1]);
  p.host.end('xess', { ok: false, inUse: true, why: 'in use by mpv.exe' }); await p.tick();
  t('refused: the reason and the next step, and nothing is asked any more', [p.says('xess'), p.below('xess').startsWith('In use by mpv.exe. ' + W.ends.inUse), p.live(), p.timers.size], ['Not finished', true, 'Intel XeSS: Not finished. In use by mpv.exe. ' + W.ends.inUse, 0]);
  await p.click('xessm'); p.host.end('xess', { ok: false, inUse: true, unsaid: true, why: 'this system did not say in time which programs use its files' }); await p.tick();
  t('nobody could say who uses it: nothing to close', p.below('xess').startsWith('This system did not say in time which programs use its files. ' + W.ends.unsaid), true); p.host.calls.pop();
  // an operation that takes others along, or touches a player, asks first
  await p.click('nvidia-dlssg'); await p.click('nvidia-dlssguninstall');
  t('a removal names the parts that go with it and waits', [p.host.calls.length, p.below('nvidia-dlssg'), p.doc.activeElement.id], [2, 'Also removed with it: HelixSR frame generation and HelixSR FSR 4 Lite.RemoveCancel', 'c-nvidia-dlssgyes']);
  p.id('nvidia-dlssgno').onclick(); t('cancel leaves all as it is', [p.host.calls.length, !!p.id('nvidia-dlssgyes')], [2, false]);
  await p.click('nvidia-dlssguninstall'); await p.click('nvidia-dlssgyes'); t('the answer starts it with them', p.host.calls[2], 'uninstall nvidia-dlssg +');
  await p.click('vsplugin'); await p.click('vspluginuninstall'); t('the players a removal reaches are named', ['SMPlayer', 'MPC-QT', 'Stremio', 'Jellyfin Desktop'].filter(n => !p.below('vsplugin').includes(n)), []);
  await p.click('plexnative'); await p.click('plexnativereinstall'); t('Plex: what to do when it fails here', [p.below('plexnative').includes('run Setup again'), p.host.calls.length], [true, 3]);
  p = await open('windows', { cunny: { state: 'removed', comes: ['ONNX Runtime'] }, artcnn: { state: 'absent' }, vsplugin: { state: 'absent' } });
  await p.click('cunnym'); t('a removed part that comes back with another is named first', [p.host.calls.length, p.below('cunny')], [0, 'Also installed with it: ONNX Runtime.InstallCancel']);
  p.host.refuse = 'notStarted'; await p.click('artcnnm'); t('a start that is refused says so', [p.says('artcnn'), p.below('artcnn').startsWith(W.ends.notStarted), p.timers.size], ['Not installed', true, 0]);
  await p.click('vsplugin'); await p.click('animesr'); p.host.refuse = 'notStarted'; await p.click('animesruninstall'); t('a removal that failed says it was the removal', p.says('animesr'), 'Not removed');
  p.host.refuse = ''; await p.click('vspluginm'); await p.click('vspluginyes'); p.host.end('vsplugin', { ok: true, why: 'nothing for it here' }); await p.tick();
  t('nothing to set up is no success', [p.says('vsplugin'), p.below('vsplugin').startsWith(W.ends.nothing)], [W.texts.nothing, true]);
  // versions: what is said of each, what its button asks the host for; every state word of the engine (taken.h kTold) has its own words
  const made = { found: (state, why = '', more = {}) => ({ follows: true, found: { version: '3.1', state, why }, ...more }) };
  const told = [...fs.readFileSync(path.join(__dirname, '..', 'logic', 'components', 'taken.h'), 'utf8').match(/kTold\[\] = \{([^}]*)\}/)[1].matchAll(/"(\w+)"/g)].map(m => m[1]);
  t('versions: the words know each state of the engine', told.filter(s => !W.versions.some(v => v.is['found.state'] === s)), []);
  for (const [what, part, list, want] of [
    ['up to date', { follows: true }, {}, ['Up to date', 'Repair', '']], ['not looked for yet', { follows: true }, { newest: { on: true, looked: '' } }, ['Installed', 'Repair', '']],
    ['loaded, waits for its place', made.found('ready'), {}, ['3.1 is ready', 'Put in place', 'It is downloaded and checked. It is tried and goes in when no player runs with PushMPC and nothing else uses the graphics card: at the next update, or with Put in place.']],
    ['held by an open player', made.found('ready', 'in use by mpv.exe'), {}, ['3.1 is ready', 'Put in place', 'It is downloaded and checked. It is tried and goes in when no player runs with PushMPC and nothing else uses the graphics card: at the next update, or with Put in place. In use by mpv.exe.']],
    ['waits for a PushMPC update', made.found('waits', 'CuNNy 3.1 is out. It waits for a PushMPC update.'), {}, ['3.1 is out, waits for a PushMPC update', 'Repair', 'CuNNy 3.1 is out. It waits for a PushMPC update.']],
    ['waits for another reason', made.found('waits', 'its signature could not be asked for'), {}, ['3.1 is out, waits for a PushMPC update', 'Repair', 'Its signature could not be asked for.']],
    ['a test without an answer', made.found('later'), {}, ['3.1 could not be tested yet', 'Put in place', 'Its test on this PC gave no answer, so the version you have stays. The next check tries it again.']],
    ['failed here', made.found('failed', 'it could not be loaded'), {}, ['3.1 failed here', 'Repair', 'The tested version is back. It could not be loaded.']],
    ['failed here, an earlier newer one is back', made.found('failed', 'no picture', { taken: true }), {}, ['3.1 failed here', 'Repair', 'The version before it is back. No picture.']],
    ['failed here, an older one than the list has stays', made.found('failed', 'no picture', { behind: true }), {}, ['3.1 failed here', 'Repair', 'The version before it is back. No picture.']],
    ['failed here, a player still holds it', made.found('failed', 'no picture', { moving: true }), {}, ['Being exchanged', 'Repair', 'Its files are changed back or forth at the next check that finds no player using them.']],
    ['one file could not come yet', made.found('click', 'could not be downloaded: there is no internet connection', { rest: true }), {}, ['Some files are still to come', 'Get it', 'This version is here, but not all of its files yet. The next check downloads the rest. Could not be downloaded: there is no internet connection.']],
    ['the core that is here needs the older one', { follows: true, behind: true }, {}, ['Waits for a PushMPC update', 'Repair', 'A newer version is in the list. The PushMPC that is here needs this one.']],
    ['its test was cut off twice', made.found('unfinished', 'the test was cut off, by the PC or the program ending, 2 times in a row'), {}, ['3.1 could not be tested here', 'Get it', 'Its test was cut off twice, for example by switching the PC off, so the version before it stays. "Get it" tries it once more, with the parts that belong to it. The test was cut off, by the PC or the program ending, 2 times in a row.']],
    ['out, with its size', made.found('click'), {}, ['3.1 is out', 'Get it', '']], ['a maker without numbers', { follows: true, found: { version: '', state: 'click', why: '' } }, {}, ['A newer version is out', 'Get it', '']],
    ['not tested on this card', { follows: true, tested: 'no' }, {}, ['Not tested on your card', 'Repair', 'PushMPC was tested with this version on other graphics cards.']],
    ['newer than tested', { follows: true, taken: true, listed: '1.3' }, {}, ['Not tested on your card', 'Repair', 'This version is newer than the one PushMPC was tested with. If it fails in a player, the version before comes back by itself.']],
    ['newer than tested, runs here', { follows: true, taken: true, listed: '1.3', proven: '2026-12-16' }, {}, ['Up to date', 'Repair', 'This version is newer than the one PushMPC was tested with. It passed its test on this PC.']],
    ['kept', { follows: true, keep: true }, {}, ['Kept at this version', 'Repair', 'No newer version is put in place until you let this part follow its maker again.']],
    ['the tested set', { follows: true }, { newest: { on: false, looked: '' } }, ['Tested version', 'Repair', 'Newer versions are switched off for every part.']],
    ['a state of a newer updater', made.found('resting', 'it rests until tomorrow'), {}, ['3.1: resting', 'Repair', 'it rests until tomorrow']],
    ['a row state and an operation of a newer updater', { state: 'frozen', why: 'frozen by its maker', ops: ['thaw'] }, {}, ['Frozen by its maker', '-', '']] ]) {
    const host = Object.assign(fakeHost(cat, 'windows', { cunny: part }), list), q = await open('windows', {}, host); await q.click('cunny');
    const b = q.id('cunnym'), about = words('cunny').about, x = q.below('cunny');
    t('version: ' + what, [q.says('cunny'), b ? b.textContent : '-', x.slice(0, x.indexOf(about))], want); }
  t('a part of a newer updater stands among the shared files', await (async () => { const host = fakeHost(cat, 'windows'); host.rows.push({ ...host.rows.find(r => r.id === 'cunny'), id: 'later', row: 999, name: 'Later' }); const q = await open('windows', {}, host);
    return q.id('later').parentNode.parentNode.parentNode.getAttribute('aria-label'); })(), 'Shared files');
  {
    const host = fakeHost(cat, 'windows', { cunny: made.found('click'), artcnn: { follows: true, keep: true }, animesr: { follows: true, taken: true, listed: '1.3' }, xess: made.found('ready') }), q = await open('windows', {}, host), top = () => q.id('*').textContent, seenB = () => q.page.querySelector('.every').querySelectorAll('.btn').map(b => b.textContent);
    t('the line above the parts: when it was looked, what can be done', [/^Newer versions were last looked for on .+2026/.test(top()), seenB()], [true, ['Get newer versions', 'Look for newer versions', 'Back to tested versions']]);
    await q.click('cunnym'); await q.click('xessm'); await q.click('artcnn'); await q.click('artcnnfollow'); await q.click('animesr'); await q.click('animesrkeep'); await q.click('*look');
    t('each action asks the host for itself', host.calls, ['take cunny', 'put xess', 'follow artcnn', 'keep animesr', 'look *']);
    Object.assign(host.runs.find(r => r.id === 'cunny'), { at: 'cunny', loaded: 45e6, total: 98e6, stop: true, last: { step: 'load' } }); await q.tick();
    t('bytes come, and it can be stopped', [q.says('cunny'), q.id('cunnystop').textContent, top()], ['Getting it, 45 MB of 98 MB', 'Stop', 'Looking for newer versions']);
    const run = host.runs.find(r => r.id === 'cunny'); run.looks = true; await q.tick(); t('it asks who uses the files, and that takes long', q.says('cunny'), 'Getting it, ' + W.texts.looks); delete run.looks; await q.tick();
    await q.click('cunnystop'); t('stop is asked for once', [host.calls.at(-1), q.says('cunny'), q.id('cunnystop').getAttribute('aria-disabled')], ['stop cunny', 'Stopping', 'true']);
    host.end('cunny', null); host.end('*', null); host.end('animesr', null, { state: 'installed', keep: true }); host.end('xess', { state: 'ready', version: '3.1', ok: true, why: 'in use by mpv.exe' }); host.end('artcnn', { ok: false, why: 'components-state.json could not be locked' }); await q.tick();
    t('what each ended with: stopped, saved without a word, waits, refused', [q.below('cunny').startsWith(W.ends.stopped), q.says('cunny'), q.says('animesr'), q.says('xess'), q.says('artcnn'), /^Newer versions were last/.test(top())], [true, '3.1 is out', 'Kept at this version', '3.1 is ready', 'Not saved', true]);
    await q.click('*tested'); t('back to tested versions says which parts go back, and waits', [host.calls.length, q.page.querySelector('.every').textContent.endsWith(T9(W, 'AnimeSR') + 'Back to tested versionsCancel')], [6, true]);
    await q.click('*yes'); t('the answer starts it', host.calls.at(-1), 'tested *');
    const m = await open('windows', {}, Object.assign(fakeHost(cat, 'windows'), { metered: true })); t('a connection paid for by the byte changes nothing', /metered|click/.test(m.id('*').textContent), false);
    const o = await open('windows', {}, Object.assign(fakeHost(cat, 'windows'), { newest: { on: false, looked: '' } })); await o.click('*newer'); t('the tested set: the way back to newer ones', [o.host.calls, o.page.querySelector('.every').querySelectorAll('.btn').length], [['newer *'], 1]);
  }
  // every part in one run: one button with its size, only where something is missing and nothing runs; what it does now; one result for the whole
  p = await open('windows', { xess: { state: 'absent' }, onnxruntime: { state: 'failed' }, vsplugin: { state: 'absent' }, cunny: { state: 'removed' } });
  const top = () => p.id('*').textContent, seenB = () => p.page.querySelector('.every').querySelectorAll('.btn').map(b => b.textContent), setUp = async last => { await p.click('*provision'); p.host.end('*', last); await p.tick(); return top(); }, parts = (ok, done, failed, inUse, why = '') => ({ ok, done, failed, inUse, why });
  t('all parts: the button counts what the plan wants and is not here', seenB(), ['Set up missing parts, 196 MB', 'Look for newer versions', 'Back to tested versions']);
  t('all parts: nothing missing, no button', (await open('windows', { vsplugin: { state: 'absent' } })).id('*provision'), null);
  await p.click('*provision'); t('all parts: one click, one run', [p.host.calls, top(), seenB(), p.id('xessm').getAttribute('aria-disabled')], [['provision *'], 'Setting up', ['Look for newer versions', 'Back to tested versions'], 'false']);
  const run = p.host.runs[0]; run.done = 3; await p.tick(); t('all parts: how far it is', top(), 'Setting up, 3 parts done');
  Object.assign(run, { at: 'xess', loaded: 45e6, total: 98e6, stop: true }); await p.tick(); t('all parts: the part it loads now', [top(), p.says('xess')], ['Setting up, 45 MB of 98 MB: Intel XeSS', 'Setting up, 45 MB of 98 MB']);
  await p.click('*stop'); p.host.end('*', parts(false, ['onnxruntime'], [], [], 'stopped')); await p.tick(); t('all parts: a stop names what was set up before it', [p.host.calls.at(-1), top()], ['stop *', W.ends.stopped + ' Set up before the stop: ONNX Runtime.']);
  t('all parts: done is said once for the whole', [(await setUp(parts(true, ['xess'], [], []))).startsWith(W.ops.provision.done + ' Newer versions were last'), p.live().startsWith(W.ops.provision.done), p.timers.size], [true, true, 0]);
  t('all parts: what failed and what is in use, by name, each with its next step', await setUp(parts(false, [], ['artcnn'], ['xess', 'cunny'])), 'Not set up: ArtCNN. ' + W.ends.failed + ' In use by a player: Intel XeSS and CuNNy. ' + W.ends.inUse);
  t('all parts: and those nobody could say it of', await setUp({ ...parts(false, [], [], ['xess']), unsaid: ['cunny'] }), 'In use by a player: Intel XeSS. ' + W.ends.inUse + ' ' + W.texts.unsaid.replace('{list}', 'CuNNy') + ' ' + W.ends.unsaid);
  t('all parts: a run that ended before its result', [await setUp({ ok: false, why: 'the pin data is not readable' }), await setUp(null)], ['The pin data is not readable. ' + W.ends.failed, W.ends.silent]);
  p.host.refuse = 'notStarted'; await p.click('*provision'); t('all parts: no updater', [top(), seenB()[0]], [W.ends.notStarted, 'Set up missing parts, 196 MB']);
  await p.click('onnxruntime'); t('a part the others need is no choice', ['uninstall', 'keep', 'reinstall'].map(o => !!p.id('onnxruntime' + o)), [false, false, true]);
  t('no parts at all', (await open('windows', {}, { ask: async n => n === 'components.list' ? { rows: [] } : { runs: [] } })).page.textContent, W.texts.none);
  t('no answer', (await open('windows', {}, { ask: async () => { throw new Error('noHost'); } })).page.textContent, W.texts.unread);
  // a system without some settings (app/host/settings_requests.h OnPage): the page draws the rows its host lists, no other, and asks for no block it does not draw
  const drawn = async (off, serves = ['players.list', 'components.list', 'updates.read', 'help.copy'], says = {}) => {
    const { page, doc } = blank(), asks = []; page.id = 'page';
    const ctx = { document: doc, console, scrollTo() {}, setTimeout: () => 0, clearTimeout() {}, requestAnimationFrame() {}, addEventListener() {}, Event: class {} }; ctx.window = ctx; vm.createContext(ctx);
    const rows = () => Object.keys(ctx.PmSettings.rows).filter(k => !off.includes(k)).map(key => ({ key, label: key, type: 'enum', words: ['a', 'b'], value: 'a', default: 'a' }));
    ctx.Bridge = { ask: async n => { asks.push(n); return says[n] ? says[n]() : n === 'settings.read' ? { settings: rows() } : n === 'requests.list' ? serves : n === 'hdrpin.read' ? { mode: 'off', screens: [] } : n.startsWith('components.') ? { rows: [], runs: [] } : Promise.reject(new Error('unknownRequest')); } };
    for (const f of [...fs.readFileSync(path.join(ui, 'app.html'), 'utf8').matchAll(/<script src="([^"]+)"/g)].map(m => m[1]).filter(f => !/^(bridge|tip)\.js$/.test(f))) vm.runInContext(fs.readFileSync(path.join(ui, f), 'utf8'), ctx, { filename: f });
    await new Promise(r => setTimeout(r, 20));
    return { asks, S: ctx.PmSettings, page, text: page.textContent, tabs: page.querySelectorAll('[role="tab"]').length, id: k => doc.getElementById(k), at: () => doc.activeElement && doc.activeElement.id, open: () => page.querySelectorAll('[role="tabpanel"]').filter(p => !p.hidden).map(p => p.id).join() };
  };
  const full = await drawn([]), tab = full.S.tabs.find(x => x.says && !x.cards.some(c => c.rows.some(r => typeof r !== 'string'))), gone = ['HdrPin', ...tab.cards.flatMap(c => c.rows)], some = await drawn(gone);
  const off = k => full.S.rows[k].notOn || [], colours = full.S.tabs.flatMap(x => x.cards).find(c => c.label === 'Colours').rows;
  t('a setting only some ways to play take names the others', [...new Set(colours.map(k => off(k).join()))].concat(off('Smoother').join()), ['NVIDIA\'s engine on Linux,Windows on Arm,a Mac,Vulkan,CPU,machine-learning frame generation', '']);
  {   // SDR to HDR in VLC on Windows and a Mac, and Upscaling in VLC on Linux and a Mac, are its output's work, whichever engine adds the pictures: the sentence leaves that player out; what the engine does names no exception
    const q = await drawn([], undefined, { 'settings.read': () => ({ settings: Object.keys(full.S.rows).map(k => ({ key: k, type: 'enum', label: k, tip: k + ':', words: ['a', 'b'], value: 'a', default: 'a' })) }) });
    const ends = k => /No effect where a player runs on [^.]*?(, except in [^.]*)?\.(?: |$)/.exec(q.page.all().map(e => (e.dataset || {}).tip || '').find(x => x.startsWith(k + ':')) || '');
    const hdr = ', except in VLC on Windows and VLC on a Mac'; t('no effect on some engines, except where the player\'s own output does it', ['SdrToHdr', 'HdrBoost', 'HdrLimit', 'Sharper', 'HudLock'].map(k => (ends(k) || [])[1]), [hdr, hdr, hdr, ', except in VLC on Linux and VLC on a Mac', undefined]);
  }
  t('a system with every row: every page, the calibration block asked', [full.tabs, full.asks.includes('hdrpin.read')], [full.S.tabs.length, true]);
  t('a system without a page\'s rows: no such page, row or line of the overview, no calibration block', [some.tabs, !!some.id('a-' + tab.id), !!full.id('a-' + tab.id), some.asks.includes('hdrpin.read'), gone.slice(1).some(k => some.text.includes(full.S.rows[k].label))], [full.S.tabs.length - 1, false, true, false, false]);
  {   // Linux and the Mac: no Players page (nothing serves it), Help with the buttons that work there, Updates without the choices Windows' updater stores
    const own = { here: true, running: false, installing: false, install: true, installed: '1.0.0', available: '1.1.0', says: 'It is out.' }, q = await drawn([], ['components.list', 'updates.read', 'updates.check', 'updates.install', 'help.defaults'], { 'updates.read': () => own }), ids = ['h-setup', 'h-copy', 'h-logs', 'h-back', 'u-on', 'u-early', 'u-check', 'u-install'];
    const see = x => ids.filter(i => x.page.all().some(e => e.id === i)).join(); const all = see(await drawn([], ['components.list', 'updates.read', 'help.copy', 'help.logs', 'help.defaults'], { 'updates.read': () => ({ ...own, install: undefined, on: true, early: false, checked: '' }) }));
    t('each system has the buttons its host serves', [q.tabs, see(q), q.text.includes('Last check'), all], [full.S.tabs.length - 1, 'h-setup,h-back,u-check,u-install', false, 'h-setup,h-copy,h-logs,h-back,u-on,u-early,u-check']);
    q.page.all().find(e => e.id === 'u-install').onclick(); await new Promise(r => setTimeout(r, 5)); t('updates: Update now asks for it', q.asks.includes('updates.install'), true);
  }
  {   // a setting that does nothing yet is greyed and says why; a screen that can't be pinned or tells no peak says why
    const why = 'Not yet.', row = k => ({ key: k, type: 'enum', label: k, tip: k, words: ['a', 'b'], value: 'a', default: 'a', ...(k === 'Hdr10PlusGaming' ? { shut: why } : {}) });
    const q = await drawn([], undefined, { 'settings.read': () => ({ settings: Object.keys(full.S.rows).map(row) }),
      'hdrpin.read': () => ({ mode: 'everywhere', giveBack: { saved: false, state: 'idle' }, screens: [{ id: 'v', name: 'V', edidMaxNits: 800, profiles: [], chosen: '', decision: 'none', windowsProfile: '', blocked: 'virtual', noPeak: 'virtual' }] }) });
    const at = id => q.page.all().find(e => e.id === id), still = id => at(id).getAttribute('aria-disabled');
    t('a setting not released yet: greyed, one sentence why; the others not', [still('s-Hdr10PlusGaming'), still('s-Osd'), q.text.split(why).length - 1], ['true', null, 1]);
    t('a virtual screen: no pick and no peak, with the reason', [still('pin-v'), q.text.includes('a virtual screen has no brightness of its own'), q.text.includes('800')], ['true', true, false]);
  }
  {   // Linux and the Mac: Neural Rendering has its page there with its one row, greyed, and says that it is for Windows; where a player has not something the tip gives the reason
    const why = 'Windows only.', row = k => ({ key: k, type: 'enum', label: k, tip: k + ':', words: ['a', 'b'], value: 'a', default: 'a', ...(k === 'NeuralRendering' ? { shut: why } : {}) }), nr = full.S.tabs.find(x => x.id === 'nr').cards.flatMap(c => c.rows);
    const q = await drawn([], undefined, { 'settings.read': () => ({ settings: Object.keys(full.S.rows).filter(k => k === 'NeuralRendering' || !nr.includes(k)).map(row) }) });
    t('a setting this system does without: on its page, greyed, with the reason, and none of its own beside it', [!!q.id('a-nr'), q.id('s-NeuralRendering').getAttribute('aria-disabled'), q.text.split(why).length - 1, nr.filter(k => q.id('s-' + k)).join()], [true, 'true', 1, 'NeuralRendering']);
    const tip = q.page.all().map(e => (e.dataset || {}).tip || '').find(x => x.startsWith('SdrToHdr:')) || '';
    t('SDR to HDR: where a player has it not, and why', Object.entries(full.S.rows.SdrToHdr.why).map(([p, w]) => tip.includes(' Not in ' + p + ': ' + w + '.')).concat(['VLC on Linux', 'Kodi on a Mac'].map(p => p in full.S.rows.SdrToHdr.why), tip.includes('Not used in')), [true, true, true, true, true, false]);
  }
  const few = await drawn([], ['components.list']);
  t('a system that does not serve a block\'s requests: no such page or card, none asked', [few.tabs, few.page.querySelectorAll('.card').some(c => c.getAttribute('aria-label') === 'Updates'), few.asks.filter(n => /^(players|updates|help)\./.test(n))], [full.S.tabs.length - 1, false, []]);
  {   // the ways between the pages: the arrow keys in the sidebar, a line of the overview, the narrow window's list, Edit and Back; the focus goes along
    const fake = require('../app/ui/dev/fake-policy.js'), { types, built } = require('./e2e/page_boot.js').schema(), auto = fake(types, built, {}), q = await drawn([], undefined, { 'policy.read': () => auto.ask('policy.read') }), ids = full.S.tabs.map(x => x.id), key = k => { q.id(q.at()).onkeydown({ key: k, preventDefault() {} }); return [q.open(), q.at()]; };
    q.id('t-' + ids[0]).focus(); t('pages: the arrow keys walk the sidebar, round its ends', [key('ArrowDown'), key('ArrowUp'), key('ArrowUp'), key('Home'), key('End')], [1, 0, ids.length - 1, 0, ids.length - 1].map(i => ['p-' + ids[i], 't-' + ids[i]]));
    q.id('t-' + ids[0]).onclick(); q.id('a-motion').onclick(); t('pages: a line of the overview opens its page', [q.open(), q.at()], ['p-motion', 't-motion']);
    q.id('t-motion').offsetParent = null; const f = q.id('nav-page'); f.value = 'overview'; f.onchange(); const was = q.open(); q.id('a-motion').onclick(); t('pages: without a sidebar the list opens one, and has the focus', [was, q.open(), q.at(), f.value], ['p-overview', 'p-motion', 'nav-page', 'motion']);
    q.id('t-overview').onclick(); q.id('preset-edit').focus(); q.id('preset-edit').onclick(); const box = x => q.id(x).parentNode.parentNode, on = [box('b-overview').hidden, q.at()]; q.id('b-overview').onclick(); t('pages: Edit opens the editor, Back returns to Edit', [on, box('b-overview').hidden, q.at()], [[false, 'b-overview'], true, 'preset-edit']);
    q.id('preset-edit').onclick(); q.id('t-motion').onclick(); q.id('t-overview').onclick(); t('pages: another page closes the editor', box('b-overview').hidden, true);
  }
  {   // the overview: what is in effect on each page; set by hand = named, but not where another setting leaves it without effect
    const set = { Upscaler: 'RTX', TwoSteps: 'b', Deblur: 'b', VsrStyle: 'b', OsdCorner: 'b', Osd: 'Off', HdrPin: 'Off', NeuralRendering: 'b' }, W = { HdrPin: ['Off', 'PushMPC', 'Everywhere'], Osd: ['Off', 'a'], Upscaler: ['a', 'RTX'] };
    const q = await drawn([], undefined, { 'settings.read': () => ({ settings: Object.keys(full.S.rows).map(key => { const words = W[key] || ['a', 'b'], d = key === 'HdrPin' ? 'Everywhere' : 'a'; return { key, label: key, tip: '', words, default: d, value: set[key] || d }; }) }), 'hdrpin.read': () => ({ mode: 'off', screens: [], giveBack: { saved: false, state: 'idle' } }) });
    const line = k => q.id('a-' + k).querySelector('.hf').textContent, tip = k => q.id('a-' + k).dataset.tip;
    t('overview: nothing set by hand: the page\'s own setting', [line('motion'), tip('motion')], ['a', 'Opens Motion. Nothing there is set by hand.']);
    t('overview: set by hand is named, two of them, the others counted and in the tip', [line('upscaling'), tip('upscaling'), line('nr')], ['a \u00b7 Upscaler: RTX VSR \u00b7 TwoSteps: b \u00b7 2 more', 'Opens Upscaling. Set by hand: Upscaler: RTX VSR, TwoSteps: b, VsrStyle: b, Deblur: b.', 'b']);
    t('overview: one without effect is not said to be in effect; a block\'s setting has its name', [line('screen'), tip('screen').endsWith('Set by hand, without effect now: OsdCorner: b.')], ['SdrToHdr: a \u00b7 Vrr: a \u00b7 HDR calibration: Off \u00b7 Osd: Off', true]);
    const s = q.id('s-Upscaler'); s.value = 'a'; s.onchange(); await new Promise(r => setTimeout(r, 5)); t('overview: a refused pick changes nothing there', line('upscaling').includes('RTX VSR'), true);
    t('a name set by hand is marked on its page', ['s-Upscaler', 's-Sharper', 'pin-mode'].map(k => q.page.querySelectorAll('.own').some(e => e.htmlFor === k)), [true, false, true]);
  }
  {   // what a pick did outside the settings stands in its row, and a question waits there for its answer
    const said = { done: true, note: 'On for vlc.exe', ask: ['mpc-hc64.exe'] }, p = await drawn([], undefined, { 'settings.write': () => ({ value: 'b', ...said }), 'vrr.allow': () => ({ done: true, note: 'On for mpc-hc64.exe', ask: [] }) });
    const f = p.page.all().find(e => e.id === 's-VrrSwitch'), at = f.parentNode.parentNode.children, note = at[at.indexOf(f.parentNode) + 1], tick = () => new Promise(r => setTimeout(r, 5)), see = () => [note.textContent, note.querySelectorAll('button').map(b => b.textContent)];
    const pick = async () => { f.value = 'b'; f.onchange(); await tick(); return see(); }, press = async t => { const b = note.querySelectorAll('button').find(b => b.textContent === t); if (b) b.onclick(); await tick(); return see(); };
    const asked = 'On for vlc.exe. Windows asks before it changes mpc-hc64.exe.AllowNot now', n = () => p.asks.filter(a => a === 'vrr.allow').length;
    t('a pick that needs an OK asks in its row; Not now leaves it, Allow does it', [await pick(), await press('Not now'), n(), await pick(), await press('Allow'), n()],
      [[asked, ['Allow', 'Not now']], ['On for vlc.exe.', []], 0, [asked, ['Allow', 'Not now']], ['On for mpc-hc64.exe.', []], 1]);
  }
  // the Players page (app/ui/players.js), the same rows over the players table: a made-up host (app/ui/dev/fake-players.js)
  const fakePlayers = require('../app/ui/dev/fake-players.js'), P = require('../app/ui/pm_players.js'), table = JSON.parse(fs.readFileSync(path.join(__dirname, '..', 'schema', 'players.json'), 'utf8'));
  const players = async (over, tab = table, os = 'win') => { const runs = [], own = fakePlayers(tab, os, over, runs), parts = fakeHost(cat, 'windows'); parts.runs = runs;
    const o = await open('windows', {}, { ...own, ask: (n, a) => n === 'components.work' ? Promise.resolve({ runs: JSON.parse(JSON.stringify(runs)) }) : own.ask(n, a) }, 'Players', 'player/'); o.own = own; return o; };
  const here = { 'mpc-hc': { state: 'connected', version: '2.4.3' }, vlc: { state: 'found' }, kodi: { state: 'repair' }, mpv: { state: 'connected', with: ['SMPlayer', 'MPC-QT'] }, smplayer: { state: 'connected', inUse: true }, 'zoom-player': { state: 'found' } };
  p = await players(here);
  const names = c => c.querySelectorAll('.nm').map(x => x.textContent), cards = p.page.querySelectorAll('.card');
  t('players: those on this PC first, the others behind a closed fold', [names(cards[0]), cards[1].getAttribute('aria-label'), !!cards[1].open, names(cards[1]).length], [['MPC-HC', 'mpv', 'SMPlayer', 'VLC', 'Kodi', 'Zoom Player'], 'More players', false, table.rows.filter(r => r.os === 'win' && r.homepage).length - 5]);
  t('players: each state: its words and its one main button', ['mpc-hc', 'vlc', 'kodi', 'smplayer', 'potplayer', 'jellyfin-desktop'].map(k => p.says(k) + ' | ' + p.id(k + 'm').getAttribute('aria-label')), ['Connected | Repair MPC-HC', 'Not connected | Connect VLC', 'Needs repair | Repair Kodi',
    'Connected, running now | Repair SMPlayer', 'Not installed | Install PotPlayer', 'Not installed | Homepage Jellyfin Desktop']);
  await p.click('kodi'); t('players: a repair says what is wrong', p.below('kodi').startsWith('A part PushMPC needs there is missing.'), true);
  await p.click('smplayerm'); t('players: one that runs waits and says why', [p.own.calls, p.id('smplayerm').getAttribute('aria-disabled'), p.id('smplayerm').dataset.tip], [[], 'true', 'Close SMPlayer first.']);
  await p.click('jellyfin-desktop'); await p.click('jellyfin-desktopm'); t('players: a homepage opens at once and is no run; why there is no install', [p.own.calls, p.says('jellyfin-desktop'), p.below('jellyfin-desktop').includes(P.texts.only)], [['homepage jellyfin-desktop'], 'Not installed', true]);
  { const q = await players({ celluloid: { state: 'found', shut: true }, mpv: { state: 'found' } }, table, 'linux'); await q.click('celluloid');
    t('players: one that takes nothing from outside says why and offers no Connect', [q.id('mpvm').getAttribute('aria-label'), q.id('celluloidm').getAttribute('aria-label'), q.below('celluloid').includes(P.texts.shut.replace('{name}', 'Celluloid'))], ['Connect mpv', 'Homepage Celluloid', true]); }
  await p.click('vlcm'); t('players: one click connects', [p.own.calls[1], p.says('vlc')], ['connect vlc', 'Connecting']);
  p.own.end('vlc', { ok: true }, { state: 'connected' }); await p.tick(); t('players: done', [p.says('vlc'), p.live()], ['Connected', 'VLC: Connected.']);
  await p.click('mpv'); await p.click('mpvdisconnect'); t('players: a disconnect names who goes along and waits', [p.own.calls.length, p.below('mpv')], [2, 'Also disconnected: SMPlayer and MPC-QT.DisconnectCancel']);
  await p.click('potplayerm'); p.own.end('potplayer', { ok: false, why: 'badSigner' }); await p.tick(); t('players: an install that was refused says why', [p.says('potplayer'), p.below('potplayer').startsWith(P.ends.badSigner)], ['Not installed', true]);
  p.own.refuse = 'notOpened'; p = await players({}); p.host.refuse = 0; t('players: none here: the one group, open', p.page.querySelectorAll('.card').map(c => [c.getAttribute('aria-label'), !!c.open]), [['More players', true]]);
  t('players: a new table row appears by itself', (await players({}, { ...table, rows: [...table.rows, { ...table.rows[0], player: 'new-one', name: 'New One' }] })).id('new-one') !== null, true);
  const psrc = fs.readFileSync(path.join(ui, 'players.js'), 'utf8'), ends = [...fs.readFileSync(path.join(ui, '..', '..', 'logic', 'players', 'install.h'), 'utf8').matchAll(/(?:end\(|return |\? |: )"(?!true|false)(\w+)"/g)].map(m => m[1]);
  t('players: no player named in the script', table.rows.filter(r => psrc.includes("'" + r.player + "'") || psrc.includes(r.name)).map(r => r.name), []);
  t('players: every end of the install module has its words', [ends.length > 4, ends.filter(e => !P.ends[e])], [true, []]);
}).then(async () => {
  // the status box above every page (app/ui/live.js) over made-up answers, its one timer in the test's hand
  const vm = require('vm'), { blank } = require('./e2e/page_boot.js'), ui = path.join(__dirname, '..', 'app', 'ui'), { page, doc } = blank(), timers = new Map(), on = {}; let n = 0, players = [];
  const ctx = { document: doc, console, Date, setTimeout: f => { timers.set(++n, f); return n; }, clearTimeout: id => timers.delete(id), addEventListener: (e, f) => { on[e] = f; } }; ctx.window = ctx; vm.createContext(ctx);
  for (const f of ['pm_names.js', 'pm_settings.js', 'dom.js', 'live.js']) vm.runInContext(fs.readFileSync(path.join(ui, f), 'utf8'), ctx, { filename: f });
  const b = ctx.Live.block(async () => ({ players })), says = () => page.querySelectorAll('.now-s').map(s => s.textContent).join(' / '), told = async p => { players = p; await on['pm-live'](); };
  const t = (what, got, want) => { const ok = got === want; if (!ok) bad++; console.log('page: live ' + what + (ok ? ' ok' : ' BAD got ' + got)); };
  const mpv = { id: '1-0', name: 'mpv', runs: ['2x DLSS Frame Generation', 'VRR'], off: '', video: '1920x1080', change: '3x \u2192 2x DLSS Frame Generation', why: 'the GPU could not keep up', changed: 0 };
  page.append(b.el); await b.read();
  t('nothing plays: one quiet sentence', says(), 'No video is playing.');
  await told([mpv]);
  t('what runs, in one sentence', says(), 'mpv plays with 2x DLSS Frame Generation and VRR.');
  t('the rest in a closed fold', page.querySelectorAll('details').map(d => d.open + d.querySelectorAll('dt').map(x => x.textContent).join()).join(), 'falseVideo,Auto\'s last change,Because');
  await told([mpv, { ...mpv, id: '2-0', name: 'MPC-HC', runs: [], off: 'the video is interlaced', change: '', why: '' }]);
  t('two players, one of them off and why', says(), 'mpv plays with 2x DLSS Frame Generation and VRR. / MPC-HC plays without PushMPC: the video is interlaced.');
  const lack = (why, takes = 0, left = 0) => ({ row: 'GrainRemoval', why, takes, left }), said = async l => { await told([{ ...mpv, lacks: [l] }]); return says().split(' / ')[1]; }, off = 'Grain removal is on, but does not run for this video';
  t('what was switched on and does not run', await said(lack('slow', 59.7, 24.4)), off + ': this PC needs 60 ms for each picture, and this video leaves 24 ms.');
  t('a video that stays on the card', await said(lack('onCard')), off + ': its pictures stay on the graphics card, and here it cannot be done there.');
  t('HDR by hand where the player shows none', (await said({ ...lack('screen'), row: 'SdrToHdr' })).startsWith('SDR to HDR is on, but does not run for this video: the screen shows no HDR now, and the player would only turn'), true);
  t('... and where a Mac\'s screen shows none', await said({ ...lack('macScreen'), row: 'SdrToHdr' }), 'SDR to HDR is on, but does not run for this video: this Mac\'s screen shows no HDR now. The film plays as it is.');
  t('a film of Dolby Vision\'s own colours', await said(lack('dolby')), off + ': its colours are Dolby Vision\'s own, and only the player can show them.');
  t('a player with too few pictures', await said(lack('fewPictures')), off + ': the player keeps too few pictures ready for it. Installing PushMPC for this player again puts that right.');
  t('... on a Mac without MoltenVK', await said(lack('noLibrary', 59.7, 8.25)), off + ': Vulkan was not found (on a Mac it comes with MoltenVK); the processor needs 60 ms for each picture, and this video leaves 8.3 ms.');
  t('an engine that a video before has left hanging', await said({ row: 'Engine', why: 'away', takes: 0, left: 0 }), 'PushMPC\'s engine is on, but does not run for this video: it has not answered since an earlier video. It runs again once it answers, or when the player is started again.');
  t('a core too old for the assist', await said({ ...lack('oldCore'), row: 'ColourVision' }), 'Colour vision assist (Experimental) is on, but does not run for this video: PushMPC\'s core here is older than this player\'s part of PushMPC. Update PushMPC to use it.');
  t('the assist in a film that does not keep up with it', await said({ row: 'ColourVision', why: 'stays', takes: 41, left: 20 }), 'Colour vision assist (Experimental) stays on, as you chose it, but this PC is too slow for it and this video together: it needs 41 ms for each picture, and this video leaves 20 ms. Some pictures may be dropped; switching it off helps.');
  t('the assist with another video output', await said({ ...lack('output'), row: 'ColourVision' }), 'Colour vision assist (Experimental) is on, but does not run for this video: only PushMPC\'s own video output for this player draws it, and another one shows the video.');
  t('NVIDIA\'s driver without CUDA', await said({ ...lack('noCuda'), row: 'NvidiaEngine' }), 'NVIDIA\'s engine cannot run: the graphics card\'s driver is there, but without its CUDA library (libcuda.so.1). Installing that part of the driver puts that right.');
  t('Auto left the enlarging out', await said({ ...lack('slow', 20, 12.7), row: 'Sharper' }), 'Upscaling is on, but does not run for this video: this PC needs 20 ms for each picture, and this video leaves 13 ms.');
  t('a driver that did not switch the film\'s screen', await said({ ...lack('refused'), row: 'VrrSwitch' }), 'VRR for players is on, but does not run for this video: the graphics card\'s driver did not switch it on for this screen.');
  t('a step that the method does not have', await said({ ...lack('method'), row: 'FgAntiFlicker' }), 'Sharpen added frames is on, but does not run for this video: the engine that draws its added frames has no such step.');
  t('... for a reason this app does not know yet', await said(lack('moon')), off + '.');
  await told([mpv]); await told([]); const gap = says(); await told([mpv]);
  t('a seek keeps the box', gap + timers.size, 'mpv plays with 2x DLSS Frame Generation and VRR.0');
  await told([]); [...timers.values()].forEach(f => f());
  t('the end of the video', says(), 'No video is playing.');
  // when a setting takes effect, in its tip: from the table's apply column alone
  const rows = require('../app/ui/pm_settings.js').rows, table = Object.values(require('./../schema/gen.js').settingsTable()).filter(Array.isArray).find(a => a[0] && a[0].ctype);
  t('tips: the next video for exactly the rows the table says', table.filter(r => rows[r.key] && (r.apply === 'stream') !== !rows[r.key].now).map(r => r.key).join() + '|' + rows.Enable.now + rows.VrrSwitch.now, '|trueundefined');
  // what nobody has tried yet on the hardware, or with the eyes, it is for says so where it is switched on, and in the guide
  { const x = rows.ColourVision, row = table.find(r => r.key === 'ColourVision'), guide = fs.readFileSync(path.join(__dirname, '..', 'docs/user-guide.md'), 'utf8'), says = guide.split('\n## Colour vision assist\n')[1].split('\n## ')[0];
    t('Colour vision assist: off, and Experimental with the reason, on its page and in the guide', [x.label, row.default, /Experimental: .*nobody .* tried it/.test(row.tip), /\| Colour vision assist \(Experimental\) \|/.test(guide), /Experimental.*nobody/s.test(says)].join(), 'Colour vision assist (Experimental),Off,true,true,true'); }
  // the Updates card (app/ui/updates.js): what the last check said, and a look for its end only while one runs
  ctx.PmComponents = require('../app/ui/pm_components.js');
  timers.clear(); vm.runInContext(fs.readFileSync(path.join(ui, 'updates.js'), 'utf8'), ctx, { filename: 'updates.js' });
  let m = { here: true, running: false, on: true, early: false, installed: '1.0.0', available: '', checked: '', says: '' }; const calls = [];
  let refuse = ''; const u = ctx.Updates.block(async (n, a) => { calls.push(n); if (n === 'updates.try' && refuse) throw new Error(refuse); if (n === 'components.list') return parts; if (n === 'components.work') return { runs: [] }; if (n === 'updates.check') m = { ...m, running: true }; if (n === 'updates.set') m = { ...m, ...a }; return m; }), id = k => u.el.all().find(e => e.id === k), settle = () => new Promise(r => setTimeout(r, 5));
  page.append(u.el); await u.read();
  const parts = { rows: [], newest: { on: true, looked: '' } };
  const line = () => [u.el.querySelector('.now-s').textContent, id('u-check').getAttribute('aria-disabled'), timers.size].join();
  t('updates: never checked', line(), 'Not checked yet.,false,0');
  id('u-check').onclick(); await settle();
  t('updates: a check runs and is looked at', line(), 'Looking for a newer version,true,1');
  m = { ...m, running: false, available: '1.1.0', says: 'Version 1.1.0 is available.' }; [...timers.values()].forEach(f => f()); timers.clear(); await settle();
  t('updates: its end, and nothing is asked any more', line() + u.el.textContent.includes('Newer version1.1.0'), 'Version 1.1.0 is available.,false,0true');
  id('u-on').value = 'off'; id('u-on').onchange(); await settle();
  t('updates: the choice is stored whole', [calls.at(-1), m.on, m.early].join(), 'updates.set,false,false');
  for (const [change, want] of [[{}, 'PartsNot checked yet'], [{ newest: { on: true, looked: 'x' } }, 'PartsUp to date'], [{ rows: [{ found: {} }, { found: {} }, {}] }, 'Parts2 newer versions: see Components below'], [{ newest: { on: false } }, 'PartsTested versions']]) { Object.assign(parts, change); await u.read(); t('updates: ' + want, u.el.textContent.includes(want), true); }
  m = { ...m, on: true }; await u.read();
  t('updates: Check now looked for the parts too', calls.includes('components.newest'), true);
  // what waits for a free graphics card: one sentence, and after a week the day and a button; the button asks for it, and is away while it runs
  { const since = new Date(2026, 0, 5).getTime(), day = new Date(since).toLocaleDateString([], { dateStyle: 'medium' }), wait = (what, long) => u.read(m = { ...m, says: 'x', card: { what, since, long } }), say = () => u.el.querySelector('.now-s').textContent, go = 'until nothing else uses the graphics card. ';
    await wait('update', false); t('updates: new parts wait', [say(), !!id('u-try')].join(), 'New parts wait to be tried ' + go + 'The ones you have go on working until then.,false');
    await wait('methods', false); t('updates: only a test waits', say(), 'The self-test of your parts waits ' + go + 'They go on working until then.');
    m = { ...m, waitsFor: 'mpv.exe' }; await wait('update', false); t('updates: a player to be closed is said first', say(), 'x'); m = { ...m, waitsFor: '' };
    await wait('parts', true); t('updates: for more than a week', [say().endsWith(' They have waited for a free graphics card since ' + day + '.'), id('u-try').textContent].join(), 'true,Try them now');
    calls.length = 0; id('u-try').onclick(); await settle(); t('updates: Try them now asks for it', calls[0], 'updates.try'); refuse = 'A video is open. Close it first, then try again.'; id('u-try').onclick(); await settle(); t('updates: a film is open', say(), refuse); refuse = '';
    m = { ...m, running: true, trying: true }; await u.read(); t('updates: it runs', [say(), !!id('u-try')].join(), 'Trying what waited; a few minutes at most,false'); m = { ...m, running: false, trying: false, card: null }; await u.read(); timers.clear(); calls.push('components.newest'); }
  m = { ...m, here: false }; await u.read();
  t('updates: no updater', line(), 'The updater is not installed. Run Setup again to get updates.,true,0');
  // the Help card (app/ui/help.js): nothing goes back to its default without a yes
  vm.runInContext(fs.readFileSync(path.join(ui, 'help.js'), 'utf8'), ctx, { filename: 'help.js' }); calls.length = 0;
  const help = ctx.Help.block(async n => { calls.push(n); return n === 'components.list' ? { rows: [{ name: 'CuNNy', state: 'failed' }, { name: 'RIFE', state: 'installed' }] } : n === 'help.defaults' ? { changed: 2 } : Promise.reject(new Error('busy')); });
  await help.read(); page.append(help.el); const hit = async k => { doc.getElementById(k).onclick(); await settle(); return help.el.querySelector('.now-s').textContent; };
  t('help: a damaged part is named', await hit('h-setup'), 'CuNNy needs a repair: see Components below.');
  t('help: a refusal says what to do', await hit('h-copy'), 'Copy diagnostics could not be done; try again.');
  t('help: the defaults wait for a yes', await hit('h-back') + calls.includes('help.defaults'), 'Every setting goes back to its default. Presets and parts stay.false');
  t('help: and come back with it', await hit('h-yes') + !!doc.getElementById('h-back'), 'All settings are at their defaults.true');
}).then(async () => {
  // the speeds (app/ui/speeds.js): the line and the list come from one answer; the run is looked at only while it runs and the page is on the screen
  const vm = require('vm'), { blank } = require('./e2e/page_boot.js'), ui = path.join(__dirname, '..', 'app', 'ui'), { page, doc } = blank(), timers = new Map(), calls = []; let n = 0, runs = [], m;
  const ctx = { document: doc, console, Date, setTimeout: f => { timers.set(++n, f); return n; }, clearTimeout: id => timers.delete(id), requestAnimationFrame: f => f() }; ctx.window = ctx; vm.createContext(ctx);
  for (const f of ['pm_names.js', 'pm_settings.js', 'dom.js', 'says.js', 'speeds.js', 'areas.js', 'live.js']) vm.runInContext(fs.readFileSync(path.join(ui, f), 'utf8'), ctx, { filename: f });
  const t = (what, got, want) => { const ok = JSON.stringify(got) === JSON.stringify(want); if (!ok) bad++; console.log('page: ' + what + (ok ? ' ok' : ' BAD got ' + JSON.stringify(got))); }, settle = () => new Promise(r => setTimeout(r, 5));
  const got = (label, ms, more) => ({ id: label, label, ms, at: Date.UTC(2026, 11, 20, 12), measured: true, level: 'high', times: 4, in: [1920, 1080], out: [3840, 2160], ...more }), none = label => got(label, 8, { at: 0, measured: false });
  const line = (known, ...rows) => ctx.Speeds.line({ known, rows });
  t('speeds: the count and what is left', [line(true, got('A', 3), got('B', 4), none('C')), line(true, got('A', 3), none('B'), none('C')), line(true, got('A', 3)), line(true, none('A')), line(false, got('A', 3))],
    ['Speeds measured on this PC: 2 of 3 methods. 1 is a first estimate.', 'Speeds measured on this PC: 1 of 3 methods. 2 are first estimates.', 'Speeds measured on this PC: 1 method.', 'No speed is measured on this PC yet. Auto uses first estimates.',
      'Speeds measured on this PC: 1 method. Auto uses first estimates for the others.']);
  m = { known: true, rows: [got('VFG', 12.34), none('FSR')] };
  const b = ctx.Speeds.block(async (q, a) => { calls.push(q); return q === 'speeds.read' ? m : q === 'components.work' ? { runs } : q === 'components.measure' && a.again ? { started: true } : Promise.reject(new Error('busy')); }), run = () => b.el.querySelector('.hp-note').textContent;
  page.append(b.el); await b.read();
  t('speeds: the list, folded: method, time and what it was taken at, day', [b.el.querySelector('details').open, b.el.querySelectorAll('tr').slice(1).map(r => r.children.map(c => c.textContent))], [false, [['VFG', '12.3 msHigh, 4x, 1920x1080 to 3840x2160', new Date(Date.UTC(2026, 11, 20, 12)).toLocaleDateString([], { dateStyle: 'medium' })], ['FSR', 'about 8.0 msHigh, 4x, 1920x1080 to 3840x2160', 'first estimate']]]);
  t('speeds: no clock while nothing is measured', timers.size, 0);
  runs = [{ id: 'measure', running: true, last: null }]; doc.getElementById('sp-again').onclick(); await settle();
  t('speeds: Measure again starts the run and says so', [calls.includes('components.measure'), run(), timers.size, doc.getElementById('sp-again').getAttribute('aria-disabled')], [true, 'Your PC is being measured. It ends by itself, and at once when you open a video.', 1, 'true']);
  const tick = async () => { const l = [...timers.values()]; timers.clear(); l.forEach(f => f()); await settle(); };
  m = { known: true, rows: [got('VFG', 9), got('FSR', 2)] }; await tick(); t('speeds: a figure shows as it comes', [b.el.querySelector('.now-s').textContent, timers.size], ['Speeds measured on this PC: all 2 methods.', 1]);
  Object.defineProperty(b.el, 'offsetParent', { value: null, configurable: true }); await tick(); t('speeds: another page is open: the clock stops', timers.size, 0);
  delete b.el.offsetParent; await b.open(); t('speeds: back on this page: it goes on', timers.size, 1);
  const REST = '. What was measured stays; the rest comes when this app starts again, or with Measure again.', ends = async last => { runs = [{ id: 'measure', running: false, last }]; await tick(); await b.read(); return [run(), timers.size]; };
  t('speeds: a run that was stopped is not finished', await ends({ step: 'keep', why: 'a video is open' }), ['Not finished: a video is open' + REST, 0]);
  t('speeds: nor is one that broke off', await ends(null), ['Not finished: the measuring broke off' + REST, 0]);
  t('speeds: the whole search', await ends({ step: 'got', why: 'this PC is measured', rest: false, lost: [] }), ['Your PC is measured.', 0]);
  t('speeds: a part given up is named, and no rest is promised that does not come', [(await ends({ step: 'got', why: 'this PC is measured', rest: false, lost: ['Capture mode'] }))[0], (await ends({ step: 'keep', why: 'no engine here could be measured', rest: false, lost: ['Capture mode', 'VLC module'] }))[0], (await ends({ step: 'keep', why: 'no engine here could be measured', rest: true, lost: [] }))[0]],
    ['Your PC is measured. Capture mode could not be measured; Measure again tries it once more.', 'Not finished: no engine here could be measured. Capture mode and VLC module could not be measured; Measure again tries them once more.', 'Not finished: no engine here could be measured' + REST]);

  // the user's own areas (app/ui/areas.js): what the hand and the keys make of the boxes, and what is stored of it
  const A = ctx.Areas, texts = { TopLeft: '0,0,20,15', TopRight: '80,0,20,15', BottomLeft: '0,85,20,15', BottomRight: '80,85,20,15' }, wrote = []; let refuse = 0, changed = 0;
  t('areas: a text is read as the players read it, and written back', ['', '10,20.5,30,40;TopRight', 'junk', '5,5,0,5', '90,0,20,15', '1.25,0,5,5', 'TopLeft;TopLeft;TopLeft;TopLeft;TopLeft'].map(x => { const l = A.read(x, texts); return l && A.text(l); }), ['', '10,20.5,30,40;80,0,20,15', null, null, null, null, null]);
  const areas = value => { const s = { key: 'AreaList', label: 'Areas drawn', value, default: '', words: ['', ...Object.keys(texts)], texts }, pick = { key: 'Areas', value: 'Mine', words: ['Off', 'Mine'] }, x = A.block(async (q, a) => { if (refuse) throw new Error('busy'); wrote.push(a.value); return { key: a.key, value: a.value }; });
    x.own({}, [s], () => pick, () => { ++changed; x.look(); }); page.replaceChildren(x.el); x.look(); const film = x.el.querySelector('.ar-film'), id = i => doc.getElementById('ar-' + i);
    const at = (px, py, target = film) => ({ clientX: px, clientY: py, target, button: 0, pointerId: 1, preventDefault() {} });
    return { x, s, pick, film, id, count: () => film.querySelectorAll('.ar-box').length, note: () => x.el.querySelector('.hp-note').textContent, hand: async (from, to, target) => { film.onpointerdown(at(...from, target)); film.onpointermove(at(...to)); film.onpointerup(at(...to)); await settle(); },
      key: async (i, key, shiftKey = false) => { id(i).onkeydown({ key, shiftKey, preventDefault() {} }); await settle(); } }; };
  let a = areas('');
  t('areas: empty: what to do, and nothing to remove', [a.note().startsWith('Drag a box'), a.id('off').getAttribute('aria-disabled'), a.x.el.hidden], [true, 'true', false]);
  a.id('BottomRight').onclick(); await settle(); t('areas: a corner button puts its box in, picked and stored', [wrote.pop(), doc.activeElement.id, a.note(), a.id('BottomRight').getAttribute('aria-disabled'), ctx.Says.value(a.pick), a.pick.says('Off')], ['80,85,20,15', 'ar-0', 'Area 1 of 1: 80 % from the left, 85 % from the top, 20 % wide, 15 % high.', 'true', '1 of your own', 'Off']);
  await a.hand([900, 920], [500, 500], a.id(0)); t('areas: dragged by its middle', wrote.pop(), '40,43,20,15');
  await a.hand([401, 500], [350.4, 500], a.id(0)); t('areas: sized by its left border, the right one stays', wrote.pop(), '34.9,43,25.1,15');
  await a.hand([598, 578], [2000, 2000], a.id(0)); t('areas: a corner stops at the picture\'s border', wrote.pop(), '34.9,43,65.1,57');
  await a.hand([100, 100], [300, 250]); t('areas: drawn on the empty frame', [wrote.pop(), a.count()], ['34.9,43,65.1,57;10,10,20,15', 2]);
  wrote.length = 0; await a.hand([50, 50], [50, 50]); t('areas: a click on the empty frame draws nothing', [wrote, a.count()], [[], 2]);
  await a.key(1, 'ArrowRight'); await a.key(1, 'ArrowUp'); await a.key(1, 'ArrowLeft', true); await a.key(1, 'ArrowDown', true); t('areas: the arrow keys move, with Shift they size', wrote.map(w => w.split(';')[1]), ['11,10,20,15', '11,9,20,15', '11,9,19,15', '11,9,19,16']);
  await a.key(1, 'Tab'); t('areas: any other key is left alone', wrote.length, 4);
  await a.key(0, 'Delete'); t('areas: Delete takes one out and the next is picked', [wrote.pop(), doc.activeElement.id], ['11,9,19,16', 'ar-0']);
  for (const c of ['TopLeft', 'TopRight', 'BottomLeft']) { a.id(c).onclick(); await settle(); } wrote.length = 0; await a.hand([500, 600], [600, 700]); t('areas: four at most, and why', [a.count(), wrote, a.note(), a.id('BottomRight').getAttribute('aria-disabled')], [4, [], 'Four areas at most: remove one first.', 'true']);
  a.pick.value = 'Off'; a.x.look(); const off = a.x.el.hidden; a.pick.value = 'Mine'; a.x.look(); t('areas: Off hides the frame and keeps the boxes', [off, a.x.el.hidden, a.count(), wrote], [true, false, 4, []]);
  refuse = 1; const was = a.s.value; await a.key(0, 'ArrowRight'); refuse = 0; t('areas: a refusal puts the stored boxes back and says so', [a.note(), a.s.value === was, a.id(0).style.left], ['Not saved; try again', true, '11%']);
  a.film.onpointerdown({ clientX: 210, clientY: 170, target: a.id(0), button: 0, pointerId: 1, preventDefault() {} }); a.s.value = 'TopRight'; a.x.look(); const inHand = a.count(); a.film.onpointercancel(); t('areas: another program\'s boxes wait for the hand', [inHand, a.count()], [4, 1]);
  a = areas('40,43,20,15'); await a.hand([500, 500], [5000, -500], a.id(0)); t('areas: a box stays whole inside the picture', wrote.pop(), '80,0,20,15');
  a = areas('junk'); t('areas: a text no player reads', [a.count(), a.note()], [0, 'The stored areas could not be read. A new area takes their place.']);
  const play = v => ctx.Live.shape([{ video: v }]); a.x.film(play('1920x800 → 3840x1600')); t('areas: the frame has the film\'s shape, 16:9 without one', [a.film.style.aspectRatio, play('1024x768') === 4 / 3, (a.x.film(play('')), a.film.style.aspectRatio)], ['2.4', true, String(16 / 9)]);
}).catch(e => { console.log('page: load BAD threw ' + e.message); bad++; }).then(() => {
  console.log(bad ? 'page_test: ' + bad + ' failed' : 'RESULT PASS');
  process.exit(bad ? 1 : 0);
});

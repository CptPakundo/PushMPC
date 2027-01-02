// IINA's plug-in (integrations/iina/PushMPC.iinaplugin/main.js) as IINA starts it, its window and the first film at once, with stand-ins for IINA's own objects; and what it
// changes in the user's player, which keeps its options here as mpv does: theirs stay, ours go out by name, what was found comes back.
//   node tests/unit/iina_plugin_test.js      exit 0 = every row passed
'use strict';
const fs = require('fs'), path = require('path'), vm = require('vm');
const src = fs.readFileSync(path.join(__dirname, '..', '..', 'integrations', 'iina', 'PushMPC.iinaplugin', 'main.js'), 'utf8');
const wait = () => new Promise((r) => setTimeout(r, 5));

const BUNDLE = { version: '1', files: { 'A.glsl': 'a', 'B.glsl': 'b' }, presets: { light: { live: ['A.glsl'], anime: ['A.glsl', 'B.glsl'] } } };

// chip: this Mac's; there: the folder that holds the bridge ('': none); says: what the bridge says of itself once it is loaded; prefs: the plug-in's own settings, o: the player's options
async function start(chip, there, says, prefs = {}, o = {}, shaders = []) {
  const done = [], on = {}, asked = [], timers = new Set();
  const iina = {
    core: { osd() {} }, console: { log: (s) => done.push('log ' + s) }, file: { exists: () => false, write() {}, read: () => '' }, preferences: { get: (k) => prefs[k], set() {} },
    mpv: {
      command: (c, a) => {
        done.push([c, ...a].join(' ')); if (c !== 'change-list') return;
        const [name, op, item] = a, at = shaders.indexOf(item); if (name !== 'glsl-shaders') throw new Error(name);
        if (op === 'append') shaders.push(item); else if (op === 'clr') shaders.length = 0; else if (op === 'remove') at >= 0 && shaders.splice(at, 1); else throw new Error(op);
      },
      set: (n, v) => { o[n] = typeof v === 'boolean' ? (v ? 'yes' : 'no') : String(v); }, getFlag: (n) => o[n] === 'yes',
      getString: (n) => (n === 'glsl-shaders' ? shaders.join(':') : n.endsWith('/bridge') ? (done.some((d) => d.startsWith('load-script')) ? JSON.stringify(says) : '') : o[n] || ''),
    },
    event: { on: (n, f) => { on[n] = f; } }, menu: { removeAllItems() {}, item: () => ({ addSubMenuItem() {} }), addItem() {}, forceUpdate() {} },
    utils: { resolvePath: (p) => p.replace('@data', '/data'), exec: async (c, a) => { await wait(); if (c.includes('sysctl')) return { status: 0, stdout: chip }; asked.push(a[1]); return { status: there && a[1].startsWith(there) ? 0 : 1 }; } },
  };
  const run = () => vm.runInNewContext(src, { iina, require: () => BUNDLE, setInterval: (f) => { const t = { f }; timers.add(t); return t; }, clearInterval: (t) => { timers.delete(t); } });
  const settle = async () => { for (let i = 0; i < 20; i++) await wait(); };
  const film = async () => { if (on['iina.file-loaded']) on['iina.file-loaded'](); await settle(); };
  run(); on['iina.window-loaded'](); const idle = timers.size; await film();
  const loads = done.filter((d) => d.startsWith('load-script')).length, graphs = done.filter((d) => d.startsWith('vf add')).length;
  return { loads, graphs, asked: asked.length, words: done.filter((d) => d.startsWith('log ')).join('\n'), o, shaders, prefs, film, run, settle, idle, timers, happens: (n) => on[n] && on[n]() };
}

(async () => {
  let rows = 0, good = 0;
  const row = (ok, name, got) => { rows++; if (ok) good++; else console.log(`FAIL iina_plugin_test: ${name}: ${JSON.stringify(got)}`); };
  let r = await start('Apple M2', '/usr/local', 'active');
  row(r.loads === 1 && r.asked === 2, 'the start and the first film at once: the bridge is looked for and loaded once', r);
  row(r.graphs === 2 && r.words.includes('PushMPC frame generation'), 'both wait for it, and take it', r);
  r = await start('Apple M2', '/opt', 'off: libmpv is arm64e');
  row(r.loads === 1 && r.graphs === 0 && r.words.includes('bridge off: libmpv is arm64e'), 'a bridge that cannot run says why, and gets no graph', r);
  r = await start('Apple M2', '', '');
  row(r.loads === 0 && r.graphs === 0 && r.words.includes('bridge not installed'), 'none installed: said, nothing loaded', r);
  r = await start('Intel(R) Core(TM) i7-9750H CPU @ 2.60GHz', '/opt', 'active');
  row(r.loads === 0 && r.asked === 0, 'an Intel Mac is not offered it', r);

  const theirs = () => ({ 'video-sync': 'audio', interpolation: 'yes', tscale: 'mitchell' }), same = (a, b) => JSON.stringify(a) === JSON.stringify(b), mine = '/my/Grain.glsl', ours = ['/data/shaders/A.glsl', '/data/shaders/B.glsl'];
  const smooth = { 'video-sync': 'display-resample', interpolation: 'yes', tscale: 'oversample' };
  r = await start('Apple M2', '', '', { quality: 'off', motion: false }, theirs(), [mine]);
  row(same(r.o, theirs()) && same(r.shaders, [mine]), 'quality and smooth motion off: nothing of the player is touched', r);
  r = await start('Apple M2', '', '', {}, theirs(), [mine]);
  row(same(r.o, smooth) && same(r.shaders, [mine, ours[0]]), "our shader goes behind the user's own", r);
  r.prefs.content = 'anime'; await r.film(); await r.film();
  row(same(r.shaders, [mine, ...ours]), 'the next films: each of ours once', r);
  r.run(); await r.settle();
  row(same(r.shaders, [mine, ...ours]), 'the plug-in loaded again in the same player: the same', r);
  r = await start('Apple M2', '', '', {}, theirs(), [mine]);
  r.shaders.unshift('/my/New.glsl'); r.o.tscale = 'gaussian'; Object.assign(r.prefs, { quality: 'off', motion: false }); await r.film();
  row(same(r.o, { ...theirs(), tscale: 'gaussian' }) && same(r.shaders, ['/my/New.glsl', mine]), 'switched off: as it was found, and what the user set meanwhile stays', r);
  r = await start('Apple M2', '/opt', 'active', { quality: 'off' }, theirs());
  row(same(r.o, { ...theirs(), interpolation: 'no' }), "frame generation: only mpv's own blending goes off", r);
  r.prefs.framegen = false; r.prefs.motion = false; await r.film();
  row(same(r.o, theirs()), 'and comes back without it', r);

  r = await start('Apple M2', '', '');
  const runs = [r.idle, r.timers.size], then = (n, pause) => { if (pause) r.o.pause = pause; r.happens(n); runs.push(r.timers.size); };
  then('mpv.pause.changed', 'yes'); then('mpv.pause.changed', 'no'); then('mpv.end-file'); then('iina.file-loaded'); then('iina.file-loaded'); then('mpv.end-file');
  row(same(runs, [0, 1, 0, 1, 0, 1, 1, 0]), 'the picture is asked about only while a film plays: before it, playing, paused, on, ended, the next, again, ended', runs);
  console.log(`iina_plugin_test: ${good} of ${rows} rows pass`);
  process.exit(good === rows ? 0 : 1);
})();

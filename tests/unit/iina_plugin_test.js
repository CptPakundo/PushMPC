// IINA's plug-in (integrations/iina/PushMPC.iinaplugin/main.js) as IINA starts it, its window and the first film at once, with stand-ins for IINA's own objects.
//   node tests/unit/iina_plugin_test.js      exit 0 = every row passed
'use strict';
const fs = require('fs'), path = require('path'), vm = require('vm');
const src = fs.readFileSync(path.join(__dirname, '..', '..', 'integrations', 'iina', 'PushMPC.iinaplugin', 'main.js'), 'utf8');
const wait = () => new Promise((r) => setTimeout(r, 5));

// chip: this Mac's; there: the folder that holds the bridge ('': none); says: what the bridge says of itself once it is loaded
async function start(chip, there, says) {
  const done = [], on = {}, asked = [];
  const iina = {
    core: { osd() {} }, console: { log: (s) => done.push('log ' + s) }, file: { exists: () => false, write() {}, read: () => '' }, preferences: { get() {}, set() {} },
    mpv: { command: (c, a) => done.push([c, ...a].join(' ')), set() {}, getString: (n) => (n.endsWith('/bridge') && done.some((d) => d.startsWith('load-script')) ? JSON.stringify(says) : '') },
    event: { on: (n, f) => { on[n] = f; } }, menu: { removeAllItems() {}, item: () => ({ addSubMenuItem() {} }), addItem() {}, forceUpdate() {} },
    utils: { resolvePath: (p) => p, exec: async (c, a) => { await wait(); if (c.includes('sysctl')) return { status: 0, stdout: chip }; asked.push(a[1]); return { status: there && a[1].startsWith(there) ? 0 : 1 }; } },
  };
  vm.runInNewContext(src, { iina, require: () => ({ version: '1', files: {}, presets: {} }) });
  on['iina.window-loaded'](); on['iina.file-loaded']();
  for (let i = 0; i < 20; i++) await wait();
  const loads = done.filter((d) => d.startsWith('load-script')).length, graphs = done.filter((d) => d.startsWith('vf add')).length;
  return { loads, graphs, asked: asked.length, words: done.filter((d) => d.startsWith('log ')).join('\n') };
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
  console.log(`iina_plugin_test: ${good} of ${rows} rows pass`);
  process.exit(good === rows ? 0 : 1);
})();

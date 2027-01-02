#!/usr/bin/env node
// Builds the folder a browser loads: the extension's files, the manifest and the words filled in from the project's own tables, and FlyHigh's files, each checked against flyhigh-pin.json.
//   node routes/browser/pack.js [--out <folder>] [--flyhigh <its web archive>]      out: build/browser/extension; without the archive it is fetched once and kept beside the folder
// The name and the version come from schema/names.json and packaging/version.txt, the switches, their names and what they are at first from schema/settings.json, the sites from extension/sites.js. Nothing of them is typed here.
'use strict';
const fs = require('fs'), path = require('path'), { createHash } = require('crypto'), { spawnSync } = require('child_process');
const gen = require('../../schema/gen.js'), HERE = path.join(__dirname, 'extension'), ICON = 'assets/logo/pushmpc-logo-1-clapper-push.png';
const json = f => JSON.parse(fs.readFileSync(f, 'utf8')), pin = b => createHash('sha256').update(b).digest('hex').toUpperCase() + ' ' + b.length;

/** every text with its {names} filled in, but for those a page fills in itself */
function texts(sites) {
  const names = Object.fromEntries(Object.values(gen.load().groups).flat().map(e => [e.id, e.value])), rows = gen.settingsTable().settings, { note, ...w } = json(path.join(__dirname, 'words.json'));
  const put = s => s.replace(/\{settings\.(\w+)\}/g, (m, k) => { const r = rows.find(x => x.key === k); if (!r || !r.label) throw new Error(`words.json: ${k} is no setting with a label`); return r.label; }).replace(/\{product\}/g, names.kProductName).replace(/\{sites\}/g, sites.map(s => s.name).join(', '));
  const walk = v => typeof v === 'string' ? put(v) : Object.fromEntries(Object.entries(v).map(([k, x]) => [k, walk(x)])); return { name: names.kProductName, words: walk(w) };
}
/** { path: text or bytes } of everything that is ours */
async function ours() {
  const { SITES } = await import('./extension/sites.js'), { name, words } = texts(SITES), out = {}, version = fs.readFileSync(path.join(gen.root, 'packaging/version.txt'), 'utf8').trim(), list = fs.readdirSync(HERE).filter(f => f !== 'manifest.json');
  for (const f of list) out[f] = fs.readFileSync(path.join(HERE, f), 'utf8');
  out['words.js'] = `// written by routes/browser/pack.js from words.json, schema/names.json and schema/settings.json\nexport const WORDS = ${JSON.stringify(words, null, 1)};\nexport const fill = (text, of = {}) => text.replace(/\\{(\\w+)\\}/g, (m, k) => k in of ? of[k] : m);\n`;
  out['switches.js'] = `// written by routes/browser/pack.js from schema/settings.json (browser)\nexport const SWITCHES = ${JSON.stringify(gen.browserSwitches(gen.settingsTable()))};\n`;
  out['icon.png'] = fs.readFileSync(path.join(gen.root, ICON));
  // a page may ask for the modules and the engine's files alone; what runs outside the page stays closed to it
  const files = [...Object.keys(out).filter(f => f.endsWith('.js') && !['background.js', 'options.js', 'start.js'].includes(f)), ...Object.keys(json(path.join(__dirname, 'flyhigh-pin.json')).web.files).filter(f => /\.(js|json|wasm|bin)$/.test(f))].sort(), v = { product: name, version: (version.match(/^\d+(\.\d+){0,3}/) || ['0'])[0], about: words.about, click: words.click, icons: { 128: 'icon.png' }, sites: SITES.map(s => s.match), files };
  const put = x => Array.isArray(x) ? x.map(put) : x && typeof x === 'object' ? Object.fromEntries(Object.entries(x).map(([k, y]) => [k, put(y)])) : typeof x === 'string' && /^@\w+@$/.test(x) ? v[x.slice(1, -1)] : x;
  out['manifest.json'] = JSON.stringify(put(json(path.join(HERE, 'manifest.json'))), null, 2) + '\n'; return out;
}
/** FlyHigh's files out of its archive; a byte that differs from the pin stops it */
function engine(archive) {
  const { web } = json(path.join(__dirname, 'flyhigh-pin.json')), out = {}; if (pin(archive) !== web.pin) throw new Error(`${web.url}: ${pin(archive)}, pinned is ${web.pin}`);
  for (const [to, [from, want]] of Object.entries(web.files)) { const r = spawnSync('tar', ['-xzOf', '-', from], { input: archive, maxBuffer: 64 << 20, windowsHide: true }); if (r.status !== 0 || pin(r.stdout) !== want) throw new Error(`${from}: not the pinned file`); out[to] = r.stdout; }
  return out;
}
async function main(args) {
  const opt = n => { const i = args.indexOf('--' + n); return i < 0 ? null : args[i + 1]; }, out = path.resolve(opt('out') || path.join(gen.root, 'build/browser/extension')), { web } = json(path.join(__dirname, 'flyhigh-pin.json')), kept = opt('flyhigh') || path.join(path.dirname(out), path.basename(web.url));
  if (!fs.existsSync(kept)) { const r = await fetch(web.url); if (!r.ok) throw new Error(`${web.url}: ${r.status}`); fs.mkdirSync(path.dirname(kept), { recursive: true }); fs.writeFileSync(kept, Buffer.from(await r.arrayBuffer())); }
  const all = { ...await ours(), ...engine(fs.readFileSync(kept)) };
  if (fs.existsSync(out)) { if (!fs.existsSync(path.join(out, 'manifest.json')) && fs.readdirSync(out).length) throw new Error(`${out} holds something else`); fs.rmSync(out, { recursive: true }); }
  for (const [f, b] of Object.entries(all)) { const p = path.join(out, f); fs.mkdirSync(path.dirname(p), { recursive: true }); fs.writeFileSync(p, b); }
  console.log(`${Object.keys(all).length} files in ${out}`);
}
module.exports = { ours, engine };
if (require.main === module) main(process.argv.slice(2)).catch(e => { console.error('pack: ' + e.message); process.exit(1); });

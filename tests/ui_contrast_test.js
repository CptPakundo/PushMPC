// Contract check of the companion app's shared style layer (app/ui/style.css): every colour pair the layer draws meets
// its floor (WCAG 2 contrast: control borders and rings >= 3:1, text >= 4.5:1), in the dark and in the light look. Reads the tokens from the stylesheet, so
// a token change that breaks a floor fails here. Usage: node tests/ui_contrast_test.js  (exit 0 = all pass)
'use strict';
const fs = require('fs'), path = require('path');
const css = fs.readFileSync(path.join(__dirname, '..', 'app', 'ui', 'style.css'), 'utf8');
const read = t => Object.fromEntries([...t.matchAll(/--([\w-]+):(#[0-9a-fA-F]{6}|[0-9.]+(?=;))/g)].map(m => [m[1], m[2]]));
const at = css.indexOf('@media (prefers-color-scheme:light)');
if (at < 0) { console.log('FAIL no light look: the sheet has no colours for a system set to light'); process.exit(1); }
const dark = read(css.slice(0, at)), sets = { dark, light: { ...dark, ...read(css.slice(at, css.indexOf('}}', at))) } };
const lum = hex => [1, 3, 5].map(i => parseInt(hex.substr(i, 2), 16) / 255)
  .map(c => c <= 0.03928 ? c / 12.92 : ((c + 0.055) / 1.055) ** 2.4)
  .reduce((s, c, i) => s + c * [0.2126, 0.7152, 0.0722][i], 0);
const ratio = (a, b) => { const x = lum(a), y = lum(b); return (Math.max(x, y) + 0.05) / (Math.min(x, y) + 0.05); };
const surfaces = ['page', 'row', 'rowh', 'grp', 'menu'];
const pairs = [];                       // [what, foreground token, background token, floor]
for (const s of surfaces) pairs.push(['control border', 'bd', s, 3], ['focus ring', 'blue', s, 3],
  ['primary border', 'pribd', s, 3], ['secondary text', 't2', s, 4.5], ['text', 'tx', s, 4.5]);
for (const s of ['ctl', 'ctlh', 'ctlp']) pairs.push(['control text', 'tx', s, 4.5], ['secondary text on control', 't2', s, 4.5]);
pairs.push(['selected segment text', 'white', 'seg-on', 4.5], ['primary label', 'white', 'pri', 4.5],
  ['primary label hover', 'white', 'prih', 4.5], ['primary label pressed', 'white', 'prip', 4.5],
  ['tooltip text', 'tx', 'menu', 4.5], ['tooltip border', 'tipbd', 'menu', 3]);
// row component (rows.js): handle, markers, saving bar, locked name, limits span, the frame-rate line
for (const s of ['row', 'rowh', 'grp']) pairs.push(['drag handle', 'hnd', s, 3], ['marker', 'tx', s, 3],
  ['saving bar', 'nb', s, 3], ['locked name', 'dim', s, 4.5], ['limits span', 'blue', s, 3]);
pairs.push(['saving bar on its track', 'nb', 'nb-trk', 3], ['frame-rate line text', 'amber', 'page', 4.5]);
// a disabled control: its text on its fill, both seen through the one dim (--dis) over the page: still readable
for (const tok of Object.values(sets)) for (const t of ['tx', 'ctl', 'white', 'seg-on'])
  tok[t + '-dis'] = '#' + [1, 3, 5].map(i => Math.round(tok.dis * parseInt(tok[t].substr(i, 2), 16) + (1 - tok.dis) * parseInt(tok.page.substr(i, 2), 16)).toString(16).padStart(2, '0')).join('');
pairs.push(['disabled control text', 'tx-dis', 'ctl-dis', 4.5], ['disabled selected segment', 'white-dis', 'seg-on-dis', 4.5], ['disabled row name', 'dim', 'page', 4.5]);
let fail = 0;
for (const [set, tok] of Object.entries(sets)) for (const [what, f, b, floor] of pairs) {
  if (!tok[f] || !tok[b]) { console.log(`FAIL ${set} missing token --${tok[f] ? b : f}`); fail++; continue; }
  const r = ratio(tok[f], tok[b]), ok = r >= floor;
  if (!ok) fail++;
  console.log(`${ok ? 'PASS' : 'FAIL'} ${set.padEnd(5)} ${what.padEnd(28)} ${tok[f]} on ${tok[b]} (${b.padEnd(6)}) ${r.toFixed(2)}:1 needs ${floor}`);
}
console.log(fail ? `${fail} FAILED` : `all ${pairs.length} pairs pass in ${Object.keys(sets).join(' and ')}`);
process.exit(fail ? 1 : 0);

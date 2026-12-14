// Contract of the "How Auto adjusts" page core (app/ui/page.js), in node: the first edit of a built-in preset saves a user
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
  for (const k of ['menuOrder', 'listed']) if (k in c) why.push(k + ' kept');   // S26-1: a copy of any built-in (the hidden auto-all too) is listed
  if (c.readOnly !== false || c.basedOn !== (p.basedOn || p.id) || c.id === p.id) why.push('not a user copy');
  for (const k of Object.keys(p)) if (!['id', 'name', 'readOnly', 'basedOn', 'menuOrder', 'listed'].includes(k) && JSON.stringify(c[k]) !== JSON.stringify(p[k])) why.push(k + ' differs');
  console.log('page: copy of ' + f + (why.length ? ' BAD ' + why.join(', ') : ' ok')); bad += why.length > 0;
});
// S28: the page's presets come from the host's one answer (bridge "policy.read"), never from named files: a fake host of every
// schema file + a user preset + a rejected file; fetch serves the schema files, so a fixed file list finds no user preset
const auto = path.join(dir, '..'), mine = { ...all.find(p => p.id === 'visuals'), id: 's28-mine', name: 'S28 mine', readOnly: false };
const reply = { types: JSON.parse(fs.readFileSync(path.join(auto, 'types.json'), 'utf8')), default: 'visuals',
  presets: [...all, mine].map(p => ({ id: p.id, policy: p })).concat({ id: 'bad', err: 'x', tip: 'bad: this preset could not be loaded.' }) };
global.fetch = async u => ({ json: async () => JSON.parse(fs.readFileSync(path.join(auto, u.replace(/^.*schema\/auto\//, '')), 'utf8')) });
const asks = [];
Page.load(n => { asks.push(n); return Promise.resolve(reply); }).then(d => {
  const want = reply.presets.filter(e => e.policy).map(e => e.id).join(), got = (d.presets || []).map(p => p.id).join(), why = [];
  if (asks.join() !== 'policy.read') why.push('asked [' + asks + ']');
  if (!got.includes('s28-mine')) why.push('s28-mine missing'); else if (got !== want) why.push('order ' + got);
  if (d.sel !== 'visuals') why.push('sel ' + d.sel);
  if (d.note !== 'bad: this preset could not be loaded.') why.push('note ' + d.note);
  console.log('page: load ' + (why.length ? 'BAD ' + why.join(', ') : 'ok')); bad += why.length > 0;
}).catch(e => { console.log('page: load BAD threw ' + e.message); bad++; }).then(() => {
  console.log(bad ? 'page_test: ' + bad + ' failed' : 'RESULT PASS');
  process.exit(bad ? 1 : 0);
});

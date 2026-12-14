// Contract of the "How Auto adjusts" page core (app/ui/page.js), in node: the first edit of a built-in preset saves a user
// copy that keeps the built-in's ladder data and takes none of its place in the menus ("menuOrder" unset = types'
// defaultMenuOrder, after the built-ins; S25 ruling 1) and is listed (S26-1). Every built-in file in schema/auto/policy, no named list.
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
console.log(bad ? 'page_test: ' + bad + ' failed' : 'RESULT PASS');
process.exit(bad ? 1 : 0);

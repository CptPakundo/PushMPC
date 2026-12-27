// The Auto preset's block, its choice and its editor (app/ui/page.js), drawn offscreen (B07-8, B07-13): its own scripts run as the browser runs them (no `module`) over a
// small DOM stand-in and a made-up host (app/ui/dev/fake-policy.js) with a host state fixture (app/ui/dev/host-state.json, kept equal to the host by
// logic_test app_bridge); facts = the dev stand-ins on top. open(host) -> the live page (tests/page_test.js clicks in it);
// boot(stateFile, factsFile?) -> the drawn page, one line per row.
'use strict';
const fs = require('fs'), path = require('path'), vm = require('vm'), fakePolicy = require('../../app/ui/dev/fake-policy.js'), Rows = require('../../app/ui/rows.js');
const W = path.join(__dirname, '..', '..'), json = f => JSON.parse(fs.readFileSync(f, 'utf8'));
class Txt { constructor(d) { this.data = String(d); this.parentNode = null; } get textContent() { return this.data; } }
class El {
  constructor(tag) { this.tagName = tag.toUpperCase(); this.childNodes = []; this.attrs = {}; this.dataset = {}; this.style = {}; this.className = ''; this.parentNode = null; this._si = -1; }
  replaceChildren(...xs) { this.childNodes = []; this.append(...xs); } contains(x) { for (; x; x = x.parentNode) if (x === this) return true; return false; }
  get classList() { return { add: c => { this.className += ' ' + c; }, toggle: (c, on) => { this.className = this.className.split(' ').filter(x => x && x !== c).concat(on ? c : []).join(' '); } }; }
  get children() { return this.childNodes.filter(c => c instanceof El); }
  get firstChild() { return this.childNodes[0] || null; }
  append(...xs) { for (let x of xs) { if (!(x instanceof El || x instanceof Txt)) x = new Txt(x); x.parentNode = this; this.childNodes.push(x); } }
  appendChild(x) { this.append(x); return x; }
  set textContent(t) { this.childNodes = []; if (t !== '' && t != null) this.append(String(t)); }
  get textContent() { return this.childNodes.map(c => c.textContent).join(''); }
  set innerHTML(v) { this.childNodes = []; }
  setAttribute(k, v) { this.attrs[k] = String(v); } getAttribute(k) { return k in this.attrs ? this.attrs[k] : null; } removeAttribute(k) { delete this.attrs[k]; }
  set tabIndex(v) { this.attrs.tabindex = String(v); }
  get options() { return this.children.filter(c => c.tagName === 'OPTION'); }
  get selectedIndex() { return this._si >= 0 ? this._si : this.options.length ? 0 : -1; }
  set value(v) { if (this.tagName === 'SELECT') this._si = this.options.findIndex(o => o._v === String(v)); else this._v = String(v); }
  get value() { return this.tagName === 'SELECT' ? (this.options[this.selectedIndex] || {})._v : this._v; }
  all() { return this.children.flatMap(c => [c, ...c.all()]); }
  matches(sel) { return sel.split(',').some(s => { const m = s.trim().match(/^([a-z]*)((?:\.[\w-]+)*)((?:\[[^\]]+\])*)$/i); if (!m) return false;
    if (m[1] && m[1].toUpperCase() !== this.tagName) return false;
    if (m[2] && !m[2].slice(1).split('.').every(c => this.className.split(' ').includes(c))) return false;
    return [...m[3].matchAll(/\[([\w-]+)(?:="([^"]*)")?\]/g)].every(([, k, v]) => { const a = k.startsWith('data-') ? this.dataset[k.slice(5)] : this.attrs[k];
      return a !== undefined && (v === undefined || a === v); }); }); }
  querySelectorAll(sel) { return this.all().filter(e => e.matches(sel)); }
  querySelector(sel) { return this.querySelectorAll(sel)[0] || null; }
  closest(sel) { let e = this; while (e && !(e.matches && e.matches(sel))) e = e.parentNode; return e || null; }
  focus() { this.ownerDocument.activeElement = this; if (this.onfocus) this.onfocus(); } addEventListener() {} setPointerCapture() {}
  // no layout: every box is its percents of a picture of 1000 x 1000
  getBoundingClientRect() { const [left, top, width, height] = ['left', 'top', 'width', 'height'].map((k, i) => k in this.style ? parseFloat(this.style[k]) * 10 : i > 1 ? 1000 : 0); return { left, top, width, height, right: left + width, bottom: top + height }; }
}
// an empty page: <div id="page"> in a document
const blank = () => {
  const page = new El('div'), doc = { createElement: t => Object.assign(new El(t), { ownerDocument: doc }), createElementNS: (_, t) => doc.createElement(t),
    createTextNode: t => new Txt(t), getElementById: id => id === 'page' ? page : page.all().find(e => e.id === id) || null, activeElement: null, addEventListener() {} };
  page.ownerDocument = doc; return { page, doc };
};
const open = async host => {
  const { page, doc } = blank(), ctx = { document: doc, console }; ctx.window = ctx; vm.createContext(ctx);
  for (const f of ['dom.js', 'rows.js', 'now.js', 'values.js', 'page.js']) vm.runInContext(fs.readFileSync(path.join(W, 'app/ui', f), 'utf8'), ctx, { filename: f });
  const b = ctx.Page.block(host.ask); b.own({ about: { '': 'As it comes' } }, [{ label: 'Preset', tip: '' }]); page.append(b.el, b.sub.el); await b.read();
  return { page, doc, read: b.read, id: k => doc.getElementById(k), settle: () => new Promise(r => setTimeout(r, 5)) };
};
const schema = () => { const A = path.join(W, 'schema/auto'); return { types: json(path.join(A, 'types.json')), built: fs.readdirSync(path.join(A, 'policy')).filter(f => f.endsWith('.json')).map(f => json(path.join(A, 'policy', f))) }; };
module.exports = async (stateFile, factsFile) => {
    const { types, built } = schema(), state = json(stateFile), { page } = await open(fakePolicy(types, built, factsFile ? Rows.merge(state, json(factsFile)) : state));
    const out = [], own = e => e.childNodes.filter(c => c instanceof Txt).map(c => c.data).join('');
    out.push('preset: ' + (page.querySelectorAll('.rad').map(r => (r.querySelector('input').checked ? '*' : '') + r.querySelector('span').textContent).join(' | ') || 'none'));
    let rows = 0, locked = 0;
    for (const r of page.querySelector('.rows').querySelectorAll('.row')) {
      const head = r.querySelector('.rh'), cells = head ? head.children.map(c => (own(c) + (c.querySelector('svg') ? ' [' + c.querySelector('svg').dataset.tip + ']' : '')).trim()) : [];
      const lock = r.className.includes('lock'); rows++; locked += lock;
      out.push((lock ? 'LOCKED ' : 'row ') + cells.filter(Boolean).join(' | ') + (lock ? ' :: ' + head.dataset.tip : ''));
    }
    out.push('rows ' + rows + ', locked ' + locked); return out;
};
Object.assign(module.exports, { blank, open, schema });

// Companion app: the one DOM helper set of every page script. h = element + class + text + tooltip; dd = the ONE
// drop-down: a field (span.dd) showing the current value, with a native <select> laid invisibly over it (style.css .dd>select:
// keyboard and list for free); num = the ONE slider, with its figure; typed = the ONE typed number, with its unit; radios = the ONE choice that shows all it offers; label = its caption, tied to it for a click and a screen reader; btn = the ONE button; card = the ONE card. Pure helpers; resolved like pm_names.js (window.Dom in a page, require in node).
(() => {
  const h = (tag, cls, txt, tip) => { const e = document.createElement(tag); if (cls) e.className = cls;
    if (txt !== undefined) e.textContent = txt; if (tip) e.dataset.tip = tip; return e; };
  // dd(opts = [[value, text]], cur, tip, pick, inert) -> the field; field.sel = its <select>; field.set(opts, cur) refills it.
  // inert = aria-disabled (UI-S1): stays focusable so its tooltip shows on focus; no key, click or drag changes it, and a change that
  // comes another way is put back. field.still(on) sets it later (a field's own "inert" is the browser's and takes the focus away).
  const still = (f, s, on) => {
    f.still = x => { on = x; [f, s].forEach(e => on ? e.setAttribute('aria-disabled', 'true') : e.removeAttribute('aria-disabled')); };
    s.onmousedown = s.onpointerdown = s.onkeydown = e => { if (on && e.key !== 'Tab') e.preventDefault(); };
    f.still(!!on); return () => on;
  };
  const dd = (opts, cur, tip, pick, inert) => {
    const f = h('span', 'dd', undefined, tip), val = document.createTextNode(''), s = h('select'), text = () => {
      const o = s.options[s.selectedIndex]; val.data = o ? o.textContent : ''; };
    f.sel = s; f.append(val, s);
    f.set = (o, c) => { s.textContent = ''; o.forEach(([v, t]) => { const x = h('option', '', t); x.value = v; s.append(x); });
      s.value = cur = c; text(); };
    f.set(opts, cur);
    const off = still(f, s, inert);
    s.onchange = () => { if (off()) s.value = cur; else { cur = s.value; pick(cur); } text(); };
    return f;
  };
  // num(stops = [[value, text]], cur, tip, pick, inert) -> the control: one stop per place of the slider (words such as Auto first), the
  // figure beside it; saved on release. A stored value between two stops is shown as it is. field.sel, field.set, field.still as in dd.
  const num = (stops, cur, tip, pick, inert) => {
    const f = h('span', 'num', undefined, tip), s = h('input'), o = h('output'); let st, last;
    const text = t => { o.textContent = t; s.setAttribute('aria-valuetext', t); };
    s.type = 'range'; s.min = 0; o.setAttribute('aria-hidden', 'true'); f.sel = s; f.append(s, o);
    f.set = (list, c, t = c) => { st = list; last = [c, t]; s.max = st.length - 1; const i = st.findIndex(x => x[0] === c), past = st.findIndex(x => +x[0] > +c);
      s.value = i >= 0 ? i : past < 0 ? st.length - 1 : past; text(i >= 0 ? st[i][1] : t); };
    f.set(stops, cur);
    const off = still(f, s, inert);
    s.oninput = () => text(st[s.value][1]); s.onchange = () => off() ? f.set(st, ...last) : pick(st[s.value][0]);
    return f;
  };
  // typed(cur, unit, tip, pick, inert) -> the control: pick(text) on Enter or on leaving the field; false = refused: the text stays, marked,
  // until it is right or Escape puts the value back (the caller says why). unit '' = a typed name. field.sel, field.still as in dd.
  const typed = (cur, unit, tip, pick, inert) => {
    const f = h('span', 'typed', undefined, tip), s = h('input'); s.type = 'text'; s.value = cur; s.setAttribute('inputmode', unit ? 'decimal' : 'text'); f.sel = s; f.append(s, ...(unit ? [h('span', 't2', unit)] : []));
    const bad = on => on ? s.setAttribute('aria-invalid', 'true') : s.removeAttribute('aria-invalid');
    const off = still(f, s, inert), key = s.onkeydown; s.readOnly = off();
    s.oninput = () => { s.dataset.typing = ''; };
    s.onchange = () => { if (off()) return; delete s.dataset.typing; bad(false); if (s.value !== cur && !pick(s.value)) bad(true); };
    s.onkeydown = e => { key(e); if (e.key === 'Escape') { s.value = cur; delete s.dataset.typing; bad(false); pick(cur); } };
    return f;
  };
  // radios(name, rows = [{id, value, text, about, tip, more}], cur, pick) -> one line per choice, all in sight: its name, a word about it, and more (an element beside
  // it, no part of its click). Native radio inputs: arrow keys and list for free
  const radios = (name, rows, cur, pick) => rows.map(r => {
    const row = h('div', 'rad'), l = h('label', '', undefined, r.tip), i = h('input'), t = h('span', '', r.text); i.type = 'radio'; i.name = name; i.id = r.id; i.value = r.value; i.checked = r.value === cur; l.htmlFor = r.id;
    if (r.about) t.append(h('small', '', r.about)); i.onchange = () => pick(r.value); l.append(i, t); row.append(l, ...(r.more ? [r.more] : [])); return row; });
  let ids = 0;
  const label = (cls, txt, f) => { const l = h('label', cls, txt); l.htmlFor = f.sel.id = f.sel.id || 'dd' + ++ids; return l; };
  // inert as in dd: the button stays focusable, so its tooltip can say why; it may change later (the attribute decides at the click)
  const btn = (cls, txt, tip, act, inert) => { const b = h('button', cls, txt, tip); b.type = 'button'; b.setAttribute('aria-disabled', String(!!inert));
    b.onclick = () => b.getAttribute('aria-disabled') !== 'true' && act(); return b; };
  // a control under el is in the user's hand: an open list, a half-typed number, a slider or a button being pressed (:is = a browser part without :open skips it)
  const held = el => !!el.querySelector(':is(select:open, input[data-typing], input:active, button:active)');
  // a heading or, folded, a closed fold over what the caller puts in
  const card = (text, fold) => { const el = h(fold ? 'details' : 'section', 'card' + (fold ? ' fold' : ''));
    if (text) { el.setAttribute('role', 'group'); el.setAttribute('aria-label', text); el.append(h(fold ? 'summary' : 'h2', '', text)); } return el; };
  // draw() fills el anew: the focus goes back to the control of the same id
  const redraw = (el, draw) => { const at = el.contains(document.activeElement) && document.activeElement.id; draw();
    const to = at && document.getElementById(at); if (to) to.focus({ preventScroll: true }); };
  const list = (a, and = 'and') => a.length > 1 ? a.slice(0, -1).join(', ') + ' ' + and + ' ' + a[a.length - 1] : a[0];
  const cap = s => String(s).charAt(0).toUpperCase() + String(s).slice(1);
  const api = { h, dd, num, typed, radios, label, btn, held, card, redraw, list, cap };
  if (typeof module !== 'undefined') module.exports = api; else window.Dom = api;
})();

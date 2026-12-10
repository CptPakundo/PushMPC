// Companion app: the one DOM helper set of every page script. h = element + class + text + tooltip; dd = the ONE
// drop-down: a field (span.dd) showing the current value, with a native <select> laid invisibly over it (style.css .dd>select:
// keyboard and list for free); num = the ONE number control: a slider with its figure; label = its caption, tied to it for a click and a screen reader; btn = the ONE button. Pure helpers; resolved like pm_names.js (window.Dom in a page, require in node).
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
  let ids = 0;
  const label = (cls, txt, f) => { const l = h('label', cls, txt); l.htmlFor = f.sel.id = f.sel.id || 'dd' + ++ids; return l; };
  // inert as in dd: the button stays focusable, so its tooltip can say why; it may change later (the attribute decides at the click)
  const btn = (cls, txt, tip, act, inert) => { const b = h('button', cls, txt, tip); b.type = 'button'; b.setAttribute('aria-disabled', String(!!inert));
    b.onclick = () => b.getAttribute('aria-disabled') !== 'true' && act(); return b; };
  // a control under el is in the user's hand: an open list, a slider or a button being pressed (:is = a browser part without :open skips it)
  const held = el => !!el.querySelector(':is(select:open, input:active, button:active)');
  const api = { h, dd, num, label, btn, held };
  if (typeof module !== 'undefined') module.exports = api; else window.Dom = api;
})();

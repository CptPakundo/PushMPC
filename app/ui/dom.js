// Companion app: the one DOM helper set of every page script. h = element + class + text + tooltip; dd = the ONE
// drop-down: a field (span.dd) showing the current value, with a native <select> laid invisibly over it (style.css .dd>select:
// keyboard and list for free). Pure helpers, no state; resolved like pm_names.js (window.Dom in a page, require in node).
(() => {
  const h = (tag, cls, txt, tip) => { const e = document.createElement(tag); if (cls) e.className = cls;
    if (txt !== undefined) e.textContent = txt; if (tip) e.dataset.tip = tip; return e; };
  // dd(opts = [[value, text]], cur, tip, pick, inert) -> the field; field.sel = its <select>; field.set(opts, cur) refills it.
  // inert = aria-disabled (UI-S1): stays focusable so its tooltip shows on focus; no key or click opens or changes it.
  const dd = (opts, cur, tip, pick, inert) => {
    const f = h('span', 'dd', undefined, tip), val = document.createTextNode(''), s = h('select'), text = () => {
      const o = s.options[s.selectedIndex]; val.data = o ? o.textContent : ''; };
    f.sel = s; f.append(val, s);
    f.set = (o, c) => { s.textContent = ''; o.forEach(([v, t]) => { const x = h('option', '', t); x.value = v; s.append(x); });
      s.value = cur = c; text(); };
    f.set(opts, cur);
    if (inert) { [f, s].forEach(e => e.setAttribute('aria-disabled', 'true')); s.onmousedown = s.onkeydown = e => e.key === 'Tab' || e.preventDefault(); }
    s.onchange = () => { if (inert) s.value = cur; else { cur = s.value; pick(cur); } text(); };
    return f;
  };
  const api = { h, dd };
  if (typeof module !== 'undefined') module.exports = api; else window.Dom = api;
})();

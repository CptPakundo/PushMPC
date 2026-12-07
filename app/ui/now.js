// PushMPC companion app: the "Right now" part of the "How Auto adjusts" page (design LAD-UI5 section 1). One sentence on
// Auto's last change, then a closed Details fold (the one fold component: <details class="fold">, shared with Advanced).
// Facts in only: the same model as Rows.render; the sentence comes from state.marks.justChanged (the step the status
// line's "why?" selects, via Rows.at) plus state.last = {dir: 'down' | 'up', why, member?} (member = the type id Auto
// changed when the step sits in the Auto group) and state.details = [[label, value], ...] (video, screen, what runs,
// room right now, next down / up), all as the evaluator passes them.
(() => {
  const cap = s => String(s).charAt(0).toUpperCase() + String(s).slice(1);
  const Rows = typeof module !== 'undefined' ? require('./rows.js') : window.Rows;
  function sentence(m) {
    const st = m.state || {}, n = st.marks && st.marks.justChanged, a = n && Rows.at(m.types, m.down, st, n), last = st.last || {};
    if (!a) return 'Auto has not changed anything yet.';
    const r = a.row, x = r.auto ? r.mem.find(y => y.type.id === last.member) : r;
    const what = x ? x.type.label.charAt(0).toLowerCase() + x.type.label.slice(1) : 'a setting in the Auto group';
    const k = a.k;                                  // group steps name the member only (the evaluator picks its level)
    const lv = !r.auto && x.L[k + 1] !== undefined ? (last.dir === 'up' ? ' from ' + cap(x.L[k + 1]) + ' to ' + cap(x.L[k])
      : ' from ' + cap(x.L[k]) + ' to ' + cap(x.L[k + 1])) : '';
    return 'Auto ' + (last.dir === 'up' ? 'raised ' : 'lowered ') + what + lv + ' a moment ago' + (last.why ? ', because ' + last.why : '') + '.';
  }
  function render(el, m) {
    const st = m.state || {}, h = (tag, cls, txt) => { const e = document.createElement(tag); if (cls) e.className = cls; if (txt !== undefined) e.textContent = txt; return e; };
    el.textContent = '';
    const s = h('p', 'now-s', sentence(m));
    s.dataset.tip = 'The on-screen status line\'s "why?" opens this page with this change selected.';
    const f = h('details', 'fold'), sum = h('summary', '', 'Details');
    sum.dataset.tip = 'Video, screen, what is running, room right now, next step down and up.';
    const dl = h('dl');
    (st.details || []).forEach(([k, v]) => dl.append(h('dt', '', k), h('dd', '', v)));
    f.append(sum, dl);
    el.append(h('h2', '', 'Right now'), s, f);
  }
  const api = { render, sentence };
  if (typeof module !== 'undefined') module.exports = api; else window.Now = api;
})();

// PushMPC companion app: the one settings-row component of the "How Auto adjusts" page (design LAD-UI5 section 2).
// Data in, change out: Rows.render(el, model) draws one row per segment of a policy "down" list (policy JSON shape of
// schema/auto/policy/*.json: {block|step: type, from?, to?} | {auto: [type | segment]}); every edit calls
// model.onChange({down, limits, avoidVisible}) at once in the same shape (the page owns Undo). Evaluator facts arrive in
// model.state (the host's policy.read "state"): levels (for every type, top first: a choice type only what this PC runs, a
// "context" type its full list until a playing screen picks, named in state.unmeasured; ruling B07-1: the rows read only these, and a type with no list or a preset level the list lacks is a
// locked row saying so, never tier 0), cost[type][edge] = {ms, measured},
// marks = {justChanged, next} (step numbers), now[type] = running tier, locked[type] = reason. model.select = a step
// number: selects (once) the row holding it, e.g. marks.justChanged when the status line's "why?" opens the page.
// model.everyStep = the "Every step" view: every row open with its figures, controls only on the selected row.
// Group members carry the same mode control as rows, so moving a setting into the Auto group is undone from the group.
// The pure core (Rows.rows/at/move/setMode) has no DOM and runs in node.
(() => {
  const { h, cap } = typeof module !== 'undefined' ? require('./dom.js') : window.Dom;   // the one DOM helper
  const lvls = (t, st) => (st.levels || {})[t.id];
  const bad = (t, L, a, b) => !L ? 'The app sent no levels for ' + t.id + '; kept as it is.'   // a contract failure: shown, never tier 0
    : Number.isNaN(a) || Number.isNaN(b) ? 'A level of this preset is not in this PC\'s list; kept as it is.' : '';
  const typeOf = s => typeof s === 'string' ? s : (s.block || s.step);
  const span = (s, L) => {                          // [from, to] tiers of a block/step segment; a level not in L = NaN
    const tier = e => typeof e === 'number' ? e : L.includes(e) ? L.indexOf(e) : NaN;
    return [s.from === undefined ? 0 : tier(s.from), s.to === undefined ? L.length - 1 : tier(s.to)];
  };
  // segments -> display rows; consecutive step segments of one type form one row
  function rows(types, down, st) {
    const T = id => types.find(t => t.id === id), out = [], seen = new Set(); let n = 1;
    for (let i = 0; i < down.length; i++) {
      const s = down[i];
      if (s.auto) {
        const mem = s.auto.map((m, k) => { const t = T(typeOf(m)); if (!t) return null; const L0 = lvls(t, st), L = L0 || [], [a, b] = span(typeof m === 'string' ? {} : m, L);
          return { type: t, from: a, to: b, L, k, lock: bad(t, L0, a, b) }; }).filter(Boolean);
        const steps = mem.reduce((c, m) => c + (m.lock ? 0 : Math.max(0, m.to - m.from)), 0);
        out.push({ auto: true, idx: [i], mem, first: n, steps, key: 'auto' + i }); n += steps; continue;
      }
      if (!T(typeOf(s))) { out.push({ type: { id: typeOf(s), label: typeOf(s), kind: '' }, idx: [i], L: [], from: 0, to: 0, steps: 0,
        lock: 'Not known to this version; kept as it is.', first: n, key: typeOf(s) + '@' + i }); continue; }
      const t = T(typeOf(s)), L0 = lvls(t, st), L = L0 || [], idx = [i];
      if (s.step) while (i + 1 < down.length && down[i + 1].step === s.step) idx.push(++i);
      const from = span(down[idx[0]], L)[0], to = span(down[idx[idx.length - 1]], L)[1];
      const lock = (st.locked && st.locked[t.id]) || bad(t, L0, from, to), steps = lock ? 0 : Math.max(0, to - from);
      out.push({ type: t, idx, L, from, to, step: !!s.step, lock, cont: seen.has(t.id), first: n, steps, key: t.id + '@' + idx[0] });
      seen.add(t.id); n += steps;
    }
    return out;
  }
  const flat = (down, rs) => rs.flatMap(r => r.idx.map(i => down[i]));
  // step number -> {row, k}: the row holding it and, for a plain row, the level edge k (L[k] -> L[k+1])
  function at(types, down, st, n) {
    const r = rows(types, down, st).find(x => n >= x.first && n < x.first + x.steps);
    return r ? { row: r, k: r.auto ? -1 : r.from + n - r.first } : null;
  }
  // a row or group member {type, from, to, L} as segments of one mode ('auto' = its form inside an Auto group)
  function segsFor(x, mode) {
    const id = x.type.id, range = { ...(x.from > 0 ? { from: x.from } : {}), ...(x.to < x.L.length - 1 ? { to: x.to } : {}) };
    return mode === 'step' ? Array.from({ length: x.to - x.from }, (_, k) => ({ step: id, from: x.from + k, to: x.from + k + 1 }))
      : mode === 'block' || Object.keys(range).length ? [{ block: id, ...range }] : [id];
  }
  function move(types, down, st, from, to) {        // row index -> row index; returns a new down list
    const rs = rows(types, down, st); if (to < 0 || to >= rs.length || to === from) return down;
    const [r] = rs.splice(from, 1); rs.splice(to, 0, r); return flat(down, rs);
  }
  // mode: 'auto' | 'block' | 'step'; mi = member index when row ri is the Auto group (the member leaves the group and
  // lands right after it with its span kept; an emptied group goes)
  function setMode(types, down, st, ri, mode, mi) {
    const rs = rows(types, down, st), r = rs[ri];
    if (r.auto) {
      if (mi === undefined || mode === 'auto') return down;
      const x = r.mem[mi], gi = r.idx[0], rest = down[gi].auto.filter((_, k) => k !== x.k), out = down.slice();
      out.splice(gi, 1, ...(rest.length ? [{ auto: rest }] : []), ...segsFor(x, mode)); return out;
    }
    const out = rs.flatMap((x, k) => k === ri ? (mode === 'auto' ? [] : segsFor(r, mode)) : x.idx.map(i => down[i]));
    if (mode === 'auto') {
      const g = out.findIndex(s => s.auto), m = segsFor(r, 'auto')[0];
      if (g < 0) out.splice(rs.slice(0, ri).reduce((c, x) => c + x.idx.length, 0), 0, { auto: [m] });
      else out[g] = { auto: [...out[g].auto, m] };
    }
    return out;
  }

  // ---- DOM ----
  const ICON = { pause: '<circle cx="7" cy="7" r="5.5"/><path d="M5.8 5v4M8.2 5v4"/>',
    link: '<path d="M3 2v5a2 2 0 0 0 2 2h6M8.5 6.5L11 9l-2.5 2.5"/>',
    lock: '<rect x="3" y="6.5" width="8" height="6" rx="1"/><path d="M4.8 6.5V4.5a2.2 2.2 0 0 1 4.4 0v2"/>' };
  const icon = (k, tip) => { const s = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
    s.setAttribute('viewBox', '0 0 14 14'); s.innerHTML = ICON[k]; s.dataset.tip = tip; s.setAttribute('tabindex', '0'); return s; };
  const ms = x => 'about ' + x.toFixed(x < 0.1 ? 2 : 1) + ' ms';
  const FOC = '[tabindex],button,input';
  const MODES = [['auto', 'Auto picks'], ['block', 'In one go'], ['step', 'One level at a time']];

  function render(el, m) {
    const st = m.state || {}, ui = el._rows || (el._rows = { open: new Set(), sel: null });
    const change = (down, extra) => {
      const f = document.activeElement, row = f && f.closest && f.closest('.row'), key = row && row.firstChild.dataset.key;
      const k = row ? [...row.querySelectorAll(FOC)].indexOf(f) : -1;
      m.down = down; m.onChange && m.onChange({ down, limits: m.limits, avoidVisible: m.avoidVisible, ...extra }); render(el, m);
      const nr = key && el.querySelector('.rh[data-key="' + key + '"]'), g = nr && [...nr.parentNode.querySelectorAll(FOC)][k]; if (g) g.focus(); };
    const rs = rows(m.types, m.down, st), cost = (r) => (st.cost && st.cost[r.type.id]) || [];
    if (m.select) { const a = at(m.types, m.down, st, m.select); if (a) ui.sel = a.row.key; delete m.select; }
    const save = r => r.auto ? r.mem.reduce((c, x) => c + sumc(x.type.id, x.from, x.to), 0) : sumc(r.type.id, r.from, r.to);
    const sumc = (id, a, b) => ((st.cost && st.cost[id]) || []).slice(a, b).reduce((c, x) => c + (x ? x.ms : 0), 0);
    const top = Math.max(1e-6, ...rs.map(save)), paid = !!st.cost;   // no figures at all = no column for them
    el.textContent = ''; el.classList.toggle('slim', !paid);
    const hd = h('div', 'hdr'); ['', '', '#', 'Given up first', 'How far', ...(paid ? ['Saves'] : [])].forEach((t, k) => hd.append(h('span', k > 3 ? 'r' : '', t)));
    el.append(hd);
    let line = false;
    rs.forEach((r, ri) => {
      if (!line && (r.auto ? r.mem.map(x => x.type) : [r.type]).some(t => t.onScreen === 'frameRate')) { line = true;
        el.append(h('div', 'fr', 'Frame rate changes below this line', 'Rows below this line change the frame rate on screen; Auto takes them last.')); }
      const row = h('div', 'row' + (r.auto ? ' grp' : '') + (r.lock ? ' lock' : '')); row.setAttribute('role', 'listitem');
      if (ui.sel === r.key) row.setAttribute('aria-current', 'true');
      const head = h('div', 'rh'), open = (m.everyStep || ui.open.has(r.key)) && !r.lock;
      head.tabIndex = 0; head.dataset.key = r.key;
      const name = r.auto ? 'Auto group' : r.type.label;
      head.dataset.tip = r.lock ? name + ': ' + r.lock : (r.auto ? 'Auto group: Auto picks whichever member costs the least picture at that moment.'
        : [r.type.lose, r.type.tip].filter(Boolean).join(' ')) + ' Drag, or Alt+Up / Alt+Down, to move.';
      if (!r.lock) { head.setAttribute('role', 'button'); head.setAttribute('aria-expanded', String(open)); }
      head.append(r.lock ? h('span') : h('span', 'cv'), r.lock ? h('span') : h('span', 'h grab'));
      const num = h('span', 'n', r.lock || !r.steps ? '' : (r.steps > 1 ? r.first + '–' + (r.first + r.steps - 1) : String(r.first)));
      const mk = st.marks || {}, has = k => mk[k] >= r.first && mk[k] < r.first + r.steps;
      if (has('justChanged')) num.append(h('span', 'mk jc', undefined, 'Just changed: Auto took this step a moment ago.'));
      else if (has('next')) num.append(h('span', 'mk nx', undefined, 'Next: Auto takes this step if the card runs short again.'));
      const nm = h('span', 'nm', name);
      if (r.lock) nm.append(icon('lock', 'Not used with this preset. ' + r.lock));
      else if (r.cont) nm.append(icon('link', 'Continued from an earlier row: the same setting, its lower levels sit here.'));
      else if (!r.auto && r.type.kind === 'choice') nm.append(icon('pause', 'Changes engine; the picture pauses briefly while it switches.'));
      const far = r.lock ? 'stays' : r.auto ? 'up to ' + r.steps + ' steps' : r.type.kind === 'choice' ? 'switch once'
        : r.L.length < 2 ? '' : r.L.length === 2 ? 'may turn off' : cap(r.L[r.from]) + ' to ' + cap(r.L[r.to]);
      head.append(num, nm, h('span', 'hf r', far));
      if (paid && r.lock) head.append(h('span'));
      else if (paid) { const s = save(r), bar = h('span', 'nb', undefined, s ? 'Saves ' + ms(s) + ' per frame.' : 'Saving not measured yet.'), i = h('i');
        i.style.width = Math.round(100 * s / top) + '%'; bar.append(i); head.append(bar); }
      row.append(head);
      if (open) row.append(details(r, ri));
      el.append(row);
      // whole head toggles open; the details below never fold the row
      head.onclick = () => { if (r.lock) return; ui.sel = r.key; if (!m.everyStep) open ? ui.open.delete(r.key) : ui.open.add(r.key); render(el, m); refocus(r.key); };
      head.onkeydown = e => {
        if (e.altKey && (e.key === 'ArrowUp' || e.key === 'ArrowDown')) { e.preventDefault(); ui.sel = null;
          const to = ri + (e.key === 'ArrowUp' ? -1 : 1); const d = move(m.types, m.down, st, ri, to);
          if (d !== m.down) { const seg = m.down[r.idx[0]], at = d.indexOf(seg), nr = rows(m.types, d, st).find(x => x.idx.includes(at));
            const nk = nr ? nr.key : null; ui.sel = nk; if (open && nk) { ui.open.delete(r.key); ui.open.add(nk); } change(d); if (nk) refocus(nk); } }
        else if ((e.key === 'Enter' || e.key === ' ') && e.target === head) { e.preventDefault(); head.onclick(); }
      };
      const grip = head.querySelector('.h');
      if (grip) { grip.draggable = true; grip.ondragstart = e => { e.dataTransfer.setData('text/plain', String(ri)); }; }
      row.ondragover = e => e.preventDefault();
      row.ondrop = e => { e.preventDefault(); const f = +e.dataTransfer.getData('text/plain'); if (f !== ri) change(move(m.types, m.down, st, f, ri)); };
    });
    function refocus(k) { const n = el.querySelector('.rh[data-key="' + k + '"]'); if (n) n.focus(); }
    function details(r, ri) {
      const d = h('div', 'det'), ctl = !m.everyStep || ui.sel === r.key;   // Every step: controls on the selected row only
      if (r.auto) {
        d.append(h('span', '', 'Members'));
        const l = h('div');
        r.mem.forEach((x, mi) => { const p = h('div', 'mem'); l.append(p);
          p.append(h('span', '', x.type.label), ctl ? modes(x, 'auto', k => change(setMode(m.types, m.down, st, ri, k, mi))) : ''); });
        d.append(l);
        if (!ctl) return d;
        const cb = h('label', 'cb', undefined, 'Auto avoids changes you can see, such as the frame rate, while other steps are left.'), i = h('input');
        i.type = 'checkbox'; i.checked = !!m.avoidVisible; i.onchange = () => { m.avoidVisible = i.checked; change(m.down); };
        cb.append(i, ' Keep the frame rate steady as long as possible'); d.append(h('span'), cb); return d;
      }
      d.append(h('span', '', 'Steps'));
      const sl = h('div'), cs = cost(r);
      for (let k = r.from; k < r.to; k++) { const p = h('div', 'stp'), c = cs[k];
        p.append(h('span', '', String(r.first + k - r.from)), h('span', '', cap(r.L[k]) + ' → ' + cap(r.L[k + 1])),
          paid ? h('span', 'f', c ? ms(c.ms) + ' · ' + (c.measured ? 'measured on this PC' : 'first estimate') : 'not measured yet') : '');
        sl.append(p); }
      d.append(sl); if (!ctl) return d;
      d.append(h('span', '', 'How it is lowered'));
      d.append(modes(r, r.step ? 'step' : 'block', k => change(setMode(m.types, m.down, st, ri, k))));
      if (r.type.kind === 'ordinal' && r.L.length > 2) d.append(h('span', '', 'Limits'), range(r));
      return d;
    }
    function modes(x, cur, pick) {                  // the one mode control (rows and Auto group members)
      const seg = h('span', 'seg sm', undefined, 'Auto picks: joins the Auto group. In one go: all levels at this row. One level at a time: each level is its own step and may sit anywhere.');
      MODES.slice(0, x.L.length > 2 && x.type.kind !== 'choice' ? 3 : 2).forEach(([k, t]) => {
        const b = h('button', '', t); b.type = 'button'; b.setAttribute('aria-pressed', String(k === cur));
        b.onclick = () => { if (k !== cur) pick(k); }; seg.append(b); });
      return seg;
    }
    function range(r) {
      const id = r.type.id, n = r.L.length - 1, own = x => x.type === id && !x.when;   // a limit with a "when" (the battery's) is not this slider's: kept as it is
      const at = v => typeof v === 'string' ? Math.max(0, r.L.indexOf(v)) : v, set = (m.limits || []).find(own) || { type: id, ceiling: 0, floor: n }, lim = { ...set, ceiling: at(set.ceiling), floor: at(set.floor) };
      const g = h('div', 'rng', undefined, 'Auto never goes outside your two limits. The small mark shows the level running now.');
      const pos = t => (100 * (n - t) / n) + '%', on = h('div', 'on');
      on.style.left = pos(lim.floor); on.style.right = (100 - parseFloat(pos(lim.ceiling))) + '%';
      g.append(h('div', 'trk'), on);
      [['floor', 'Lowest level Auto may use'], ['ceiling', 'Highest level Auto may use']].forEach(([k, t]) => {
        const kn = h('div', 'kn', undefined, t); kn.tabIndex = 0; kn.setAttribute('role', 'slider'); kn.setAttribute('aria-label', t);
        kn.setAttribute('aria-valuetext', cap(r.L[lim[k]])); kn.style.left = pos(lim[k]);
        kn.onkeydown = e => { const dir = e.key === 'ArrowRight' ? -1 : e.key === 'ArrowLeft' ? 1 : 0; if (!dir) return; e.preventDefault();
          const v = lim[k] + dir, ok = v >= 0 && v <= n && (k === 'floor' ? v >= lim.ceiling : v <= lim.floor); if (!ok) return;
          m.limits = [...(m.limits || []).filter(x => !own(x)), { ...lim, ceiling: r.L[lim.ceiling], floor: r.L[lim.floor], [k]: r.L[v] }]; change(m.down); };
        g.append(kn); });
      if (st.now && st.now[id] !== undefined) { const w = h('div', 'now'); w.style.left = pos(st.now[id]); g.append(w); }
      r.L.forEach((l, t) => { const lv = h('span', 'lv', cap(l)); lv.style.left = (t === 0 ? 95 : t === n ? 4 : 100 * (n - t) / n) + '%'; g.append(lv); });
      return g;
    }
  }
  // dev stand-in facts go INTO the host's state (B07-12): the host's list stays for every type the stand-ins do not name
  const merge = (host, f) => ({ ...host, ...f, levels: { ...host.levels, ...f.levels } });
  const api = { render, rows, at, move, setMode, merge };
  if (typeof module !== 'undefined') module.exports = api; else window.Rows = api;
})();

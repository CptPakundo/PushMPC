// Companion app: what an Auto preset's data holds beside its steps (page.js draws it in one fold): what Auto turns on by itself, how far it goes while
// something holds (the battery, a low bitrate), the order of its methods, its waits, its numbers. One control per KIND, filled from the data alone (schema/auto/
// types.json: labels, tips, units, ranges, the words of every fact): a new entry there appears by itself, nothing is named here.
// An item's answer is the first layer's that names it (logic/auto/policy.h Owner): the preset, what it stands on, the shipped defaults. A change writes the
// preset's whole answer for that item; the answer it would have anyway, or Put back, takes the item out of its file. The pure core runs in node.
(() => {
  const { h, dd, typed, label, btn, list, cap, redraw } = typeof module !== 'undefined' ? require('./dom.js') : window.Dom;
  const arr = v => [].concat(v === undefined ? [] : v), eq = (a, b) => JSON.stringify(a) === JSON.stringify(b);
  const some = a => a.length ? a : undefined;       // an empty list is left out of the file
  const key = w => JSON.stringify(Object.keys(w || {}).sort().map(k => [k, arr(w[k]).map(String).sort()]));   // the question a "when" asks
  const words = (T, w) => Object.entries(w || {}).map(([k, v]) => { const f = (T.facts || []).find(x => x.name === k);
    return list(arr(v).map(x => f && x in f.words ? f.words[x] : k + ' ' + x), 'or'); }).filter(Boolean).join(', ');
  const typeOf = (T, id) => T.types.find(t => t.id === id) || { id, label: id, tip: '', impls: [] };
  const may = (w, known) => Object.entries(w || {}).every(([k, v]) => !(k in known) || arr(v).map(String).includes(known[k]));   // a case this PC can be in
  // ---- pure core: a kind = its items from the layers, a layer's own answer, the preset's lists with that answer in (undefined = taken out) ----
  const named = (l, k, n) => arr(l[k]).map(x => typeof x === 'string' ? { name: x } : x).filter(x => x.name === n).map(x => x.when || {});
  const put = (p, k, mine, rows) => ({ [k]: some([...arr(p[k]).filter(x => !mine(x)), ...rows]) });
  const uniq = (xs, k) => [...new Map(xs.map(x => [k(x), x])).values()];
  const kinds = {
    switch: { title: 'Turned on', tip: 'What Auto turns on by itself, and for which video.', items: L => L.T.switches.map(s => ({ ...s, key: s.name })),
      own: (l, s) => { const on = named(l, 'autoOn', s.name), off = named(l, 'autoOff', s.name); return on.length || off.length ? { on, off } : undefined; },
      put: (p, s, v) => Object.assign({}, ...[['autoOn', 'on'], ['autoOff', 'off']].map(([k, x]) => put(p, k, y => (y.name || y) === s.name,
        v ? v[x].map(w => Object.keys(w).length ? { name: s.name, when: w } : s.name) : []))) },
    limit: { title: 'Limits', tip: 'How far Auto goes on battery and with a low bitrate.', items: L => uniq(L.all.flatMap(l => arr(l.limits).filter(x => x.when)), x => x.type + key(x.when)).map(x => ({ key: x.type + key(x.when), type: x.type, when: x.when, label: typeOf(L.T, x.type).label, tip: typeOf(L.T, x.type).tip })),
      own: (l, it) => arr(l.limits).find(x => x.type === it.type && x.when && key(x.when) === key(it.when)),
      put: (p, it, v) => ({ limits: put(p, 'limits', x => x.type === it.type && x.when && key(x.when) === key(it.when), arr(v)).limits || [] }) },
    order: { title: 'Methods', tip: 'Which method Auto tries first. It takes the first one that runs here.', items: L => [...new Set(L.all.flatMap(l => arr(l.orders).map(r => r.type)))].map(id => ({ key: id, label: typeOf(L.T, id).label, tip: typeOf(L.T, id).tip })),
      own: (l, it) => some(arr(l.orders).filter(r => r.type === it.key)),
      put: (p, it, v) => put(p, 'orders', r => r.type === it.key, v || []) },
    wait: { title: 'Waits', tip: 'How much time must be free before Auto goes back up.', items: L => arr(L.T.holds).map(x => ({ key: x.type, label: typeOf(L.T, x.type).label, tip: 'How much time must be free in every frame before Auto takes the better level again. With more it waits longer and changes less often.' })),
      own: (l, it) => (arr(l.holds).find(x => x.type === it.key) || {}).spareMs,
      put: (p, it, v) => ({ holds: put(p, 'holds', x => x.type === it.key, v === undefined ? [] : [{ type: it.key, spareMs: v }]).holds || [] }) },
    number: { title: 'Numbers', tip: 'The figures Auto plans with.', items: L => L.T.numbers.map(n => ({ ...n, key: n.name })),
      own: (l, n) => (arr(l.numbers).find(x => x.name === n.key) || {}).value,
      put: (p, n, v) => put(p, 'numbers', x => x.name === n.key, v === undefined ? [] : [{ name: n.key, value: v }]) } };
  // the layers of a preset: itself, what it stands on (on: id -> id), the shipped defaults
  const layers = (presets, on, p, T) => { const all = [], at = id => presets.find(q => q.id === id); let q = p;
    while (q && !all.includes(q)) { all.push(q); q = at((on || {})[q.id] || q.basedOn); } return { T, all: [...all, T] }; };
  const answer = (k, L, it, from = 0) => L.all.slice(from).map(l => kinds[k].own(l, it)).find(v => v !== undefined);
  const changed = (k, L, it) => kinds[k].own(L.all[0], it) !== undefined;
  const set = (k, L, it, v) => kinds[k].put(L.all[0], it, eq(v, answer(k, L, it, 1)) ? undefined : v);
  // a typed number: {v} or the sentence that refuses it (the loader's range, policy.h getNumbers)
  function parse(n, text) {
    const v = /^\s*-?\d*[.,]?\d+\s*$/.test(text) ? +text.replace(',', '.') : NaN;
    return v >= n.min && v <= n.max && (!n.whole || Number.isInteger(v)) ? { v } : { no: 'Must be ' + (n.whole ? 'a whole number, ' : '') + n.min + ' to ' + n.max + ' (' + n.unit + ').' };
  }
  const mode = a => a && !a.off.some(w => key(w) === '[]') && a.on.length ? a.on.some(w => key(w) === '[]') ? 'on' : 'some' : 'off';
  // the ticks of "Some videos": one per value of each fact the switch may use, then the answer's own finer cases
  const single = w => Object.keys(w).length === 1 ? arr(Object.values(w)[0]).map(v => ({ [Object.keys(w)[0]]: v })) : [w];
  const ticks = (T, s, a) => uniq([...arr(s.facts).flatMap(f => Object.keys(T.facts.find(x => x.name === f).words).map(v => ({ [f]: v === 'true' ? true : v === 'false' ? false : v }))), ...a.on.flatMap(single)], key);
  const tick = (a, w, on) => { const rows = uniq(a.on.flatMap(single), key).filter(x => key(x) !== key(w)); if (on) rows.push(w); return rows.length ? { ...a, on: rows } : { on: [], off: [{}] }; };
  // an order row as shown: the entries this PC can use (i: their place in the row), and its other methods, which Auto leaves out
  // every: also what this PC cannot run, marked (x.no)
  function shown(T, row, st, every) {
    const t = typeOf(T, row.type), L = (st.levels || {})[row.type] || t.impls.map(i => i.provider), known = st.facts || {}, name = p => (t.impls.find(i => i.provider === p) || {}).label || p;
    const e = row.order.map((x, i) => { const o = typeof x === 'string' ? { provider: x } : x; return { i, p: o.provider, when: o.when, text: name(o.provider) + (words(T, o.when) && ' (' + words(T, o.when) + ')'), no: !L.includes(o.provider) || !may(o.when, known) }; });
    return { vis: e.filter(x => every || !x.no), left: (every ? t.impls.map(i => i.provider) : L).filter(p => !e.some(x => x.p === p)).map(p => [p, name(p) + (L.includes(p) ? '' : ' (not on this PC)')]) };
  }
  // entry k of the shown list one place up or down
  function shift(row, vis, k, by) { const order = row.order.slice(), [x] = order.splice(vis[k].i, 1); order.splice(vis[k + by].i, 0, x); return { ...row, order }; }

  // ---- DOM: m = {L: layers(), state, readOnly, change(part)}; ui = what stays between draws (the kind shown, the case looked at per type) ----
  function render(el, m, ui) {
    const { T } = m.L, st = m.state || {}, known = st.facts || {}, off = m.readOnly, why = off ? ' Built-in preset: make a copy to change it.' : '';
    let n = 0;
    const row = (k, it, f, under, tip) => {           // name | control | Put back; what belongs to it below
      const own = changed(k, m.L, it), nm = f.sel ? label('hp-name', it.label, f) : h('span', 'hp-name', it.label);
      if (own) nm.className += ' own';
      const back = own && !off ? btn('btn q sm', 'Put back', 'Changed in this preset. Takes the change out again.', () => m.change(kinds[k].put(m.L.all[0], it, undefined))) : h('span');
      if (own && !off) { back.id = 'vb-' + k + '-' + it.key; back.setAttribute('aria-label', 'Put back ' + it.label); }
      return [nm, f, back, ...(under ? [under] : [])];
    };
    const id = (f, s) => { f.sel.id = 'v-' + s; return f; };
    const draw = {
      switch: s => { const a = answer('switch', m.L, s) || { on: [], off: [{}] }, now = mode(a), change = v => m.change(set('switch', m.L, s, v));
        const opts = [['on', 'Always'], ['off', 'Never'], ...(s.facts || now === 'some' ? [['some', 'Some videos']] : [])];
        const first = () => { const b = answer('switch', m.L, s, 1); return b && mode(b) === 'some' ? b : { on: [ticks(T, s, { on: [] })[0]], off: [] }; };
        const f = id(dd(opts, now, s.tip + why, v => change(v === 'on' ? { on: [{}], off: [] } : v === 'off' ? { on: [], off: [{}] } : first()), off), 's-' + s.key);
        let under; if (now === 'some') { under = h('div', 'val-in');
          if (off) under.textContent = cap(list(uniq(a.on.flatMap(single), key).map(w => words(T, w)), 'and')); else { under.setAttribute('role', 'group'); under.setAttribute('aria-label', s.label + ' for');
            const all = ticks(T, s, a), by = uniq(all, w => Object.keys(w).join()).map(x => Object.keys(x).join());
            by.forEach(g => { const line = h('div'); under.append(line); all.forEach((w, i) => { if (Object.keys(w).join() !== g) return;
              const c = h('label', 'cb', undefined, 'Auto turns ' + s.label + ' on for this video.'), x = h('input'); x.type = 'checkbox'; x.id = 'v-s-' + s.key + i;
              x.checked = a.on.flatMap(single).some(y => key(y) === key(w)); x.onchange = () => change(tick(a, w, x.checked)); c.append(x, ' ' + cap(words(T, w))); line.append(c); }); }); }
          const not = a.off.filter(w => key(w) !== '[]'); if (not.length) under.append(h('span', 't2', 'Never for ' + list(not.map(w => words(T, w)), 'and'))); }
        return row('switch', s, f, under); },
      limit: it => { const a = answer('limit', m.L, it), L = (st.levels || {})[it.type] || typeOf(T, it.type).impls[0].levels.map(x => x.id), at = L.indexOf(String(a.ceiling));
        return row('limit', it, id(dd(L.map((x, i) => [String(i), i && (i < L.length - 1 || /^\d/.test(x)) ? 'At most ' + x : cap(x)]), String(at), it.tip + ' This is the most Auto uses then.' + why,
          v => m.change(set('limit', m.L, it, { ...a, ceiling: L[v], floor: L[Math.max(v, L.indexOf(String(a.floor)))] })), off), 'l-' + ++n)); },
      order: it => { const all = answer('order', m.L, it), can = all.filter(r => ui.every || may(r.when, known)), at = Math.min(ui.at[it.key] || 0, can.length - 1), r = can[at], { vis, left } = shown(T, r, st, ui.every), under = h('div', 'val-in ord'), box = h('ol'), save = nr => m.change(set('order', m.L, it, all.map(x => x === r ? nr : x)));
        const text = x => x.when ? cap(words(T, x.when)) : can.length > 1 ? 'Every other case' : 'Always';
        const f = can.length > 1 ? id(dd(can.map((x, i) => [String(i), text(x)]), String(at), it.tip + ' Pick the case whose order you want to see.', v => { ui.at[it.key] = +v; m.again(); }), 'o-' + it.key) : h('span', 't2', '');
        vis.forEach((e, k) => { const li = h('li'), move = (by, t) => { const b = btn('btn sm', by < 0 ? '↑' : '↓', 'One place ' + t + '.' + why, () => { ui.focus = 'v-o-' + it.key + (k + by) + t; save(shift(r, vis, k, by)); }, off || !vis[k + by]);
            b.id = 'v-o-' + it.key + k + t; b.setAttribute('aria-label', 'Move ' + e.text + ' ' + t); return b; };
          li.append(h('span', 'nm', e.text), ...(e.no ? [h('span', 't2', 'not on this PC')] : []), ...(vis.length > 1 ? [move(-1, 'up'), move(1, 'down')] : [])); box.append(li); });
        under.append(box);
        if (left.length && !off) { const add = id(dd([['', 'Add a method'], ...left], '', 'Methods Auto leaves out here. The one picked joins at the end.', p => save({ ...r, order: [...r.order, p] })), 'a-' + it.key); add.sel.setAttribute('aria-label', 'Add a method to ' + it.label); under.append(add); }
        return row('order', it, f, under); },
      wait: it => { const a = String(answer('wait', m.L, it)), ms = uniq(['1', '2', '3', '5', '8', ...(a === 'auto' ? [] : [a])], x => x).sort((x, y) => x - y);
        return row('wait', it, id(dd([['auto', 'Auto'], ...ms.map(x => [x, x + ' ms free'])], a, it.tip + why, v => m.change(set('wait', m.L, it, v === 'auto' ? v : +v)), off), 'w-' + it.key)); },
      number: it => { const note = h('span', 'hp-note'); note.setAttribute('role', 'status'); note.id = 'vn-' + it.key;
        const f = typed(String(answer('number', m.L, it)), it.unit, it.tip + ' ' + it.min + ' to ' + it.max + '.' + why, t => { const x = parse(it, t); note.textContent = x.no || ''; if (!x.no) m.change(set('number', m.L, it, x.v)); return !x.no; }, off);
        id(f, 'n-' + it.key); f.sel.setAttribute('aria-errormessage', note.id); note.className += ' val-in'; return row('number', it, f, note); } };
    redraw(el, () => { el.textContent = '';
      const bar = h('div', 'seg'), k = ui.kind = ui.kind || 'switch', items = kinds[k].items(m.L), sec = h('section'); el.append(bar, sec);
      bar.setAttribute('role', 'group'); bar.setAttribute('aria-label', 'Auto\'s rules');
      for (const [x, kind] of Object.entries(kinds)) { const own = kind.items(m.L).some(it => changed(x, m.L, it)), b = btn('', kind.title + (own && !off ? ' \u2022' : ''), kind.tip + (own && !off ? ' Something here is changed.' : ''), () => { ui.kind = x; m.again(); }); b.id = 'v-k-' + x; b.setAttribute('aria-pressed', String(x === k)); bar.append(b); }
        if (k === 'order') { const c = h('label', 'cb', undefined, 'Also shows the methods and cases this PC cannot use. Auto skips them here; the preset keeps them for another PC.'), x = h('input'); x.type = 'checkbox'; x.id = 'v-every'; x.checked = !!ui.every;
          x.onchange = () => { ui.every = x.checked; ui.at = {}; ui.focus = 'v-every'; m.again(); }; c.append(x, ' Show what this PC can\'t run'); sec.append(c); }
        const groups = k === 'limit' ? uniq(items, x => key(x.when)).map(x => [cap(words(T, x.when)), items.filter(y => key(y.when) === key(x.when))]) : [['', items]];
        groups.forEach(([t, its]) => { const g = h('div', 'hp-grid val'); if (t) { sec.append(h('p', 't2 val-h', t)); g.setAttribute('role', 'group'); g.setAttribute('aria-label', t); } g.append(...its.flatMap(draw[k])); sec.append(g); }); });
    const go = ui.focus && document.getElementById(ui.focus); delete ui.focus; if (go) go.focus();
  }
  const api = { render, kinds, layers, answer, changed, set, parse, mode, ticks, tick, shown, shift, words, KEYS: ['autoOn', 'autoOff', 'limits', 'orders', 'holds', 'numbers'] };
  if (typeof module !== 'undefined') module.exports = api; else window.Values = api;
})();

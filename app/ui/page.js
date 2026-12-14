// PushMPC companion app: the "How Auto adjusts" page shell (design LAD-UI5 section 1; user 12-07: every edit takes
// effect at once, Undo/Redo walk the page's list of states, no Apply). Data in: {types, presets: policy JSONs
// (schema/auto/policy/*), state: evaluator facts (as Rows/Now take them), view: 'settings' | 'every', select: step
// number, onPolicy(policy)}. onPolicy fires with the active policy on every state change (edit, preset switch, Reset,
// Undo, Redo): the one seam the app host plugs into. A built-in (readOnly) preset never changes: its first edit makes a
// copy, selects it and says so in one inline line. The pure core (Page.edit/pick/reset/push/walk) runs in node.
(() => {
  const Rows = typeof module !== 'undefined' ? require('./rows.js') : window.Rows;
  const Now = typeof module !== 'undefined' ? require('./now.js') : window.Now;
  const { h, dd: field, label, btn } = typeof module !== 'undefined' ? require('./dom.js') : window.Dom;
  // ---- pure core: a state S = {presets, sel, note}; history H = {list, i} ----
  const KEYS = ['down', 'limits', 'avoidVisible'];
  const cur = S => S.presets.find(p => p.id === S.sel);
  const base = (S, p = cur(S)) => S.presets.find(q => q.readOnly && q.id === (p.basedOn || p.id)) || p;
  const same = (a, b) => KEYS.every(k => JSON.stringify(a[k]) === JSON.stringify(b[k]));
  function edit(S, ch) {                            // ch = {down, limits, avoidVisible} as Rows' onChange gives it
    const p = cur(S), v = Object.fromEntries(KEYS.map(k => [k, ch[k]]));
    if (!p.readOnly) return { ...S, note: '', presets: S.presets.map(q => q === p ? { ...q, ...v } : q) };
    let n = 1, name = 'My mix'; while (S.presets.some(q => q.name === name)) name = 'My mix ' + ++n;
    const { menuOrder, listed, ...own } = p;      // a copy is the user's own preset: no menu place (unset = after the built-ins, data), listed
    const c = { ...own, ...v, id: 'my-' + Date.now().toString(36) + n, name, readOnly: false, basedOn: p.basedOn || p.id };
    return { presets: [...S.presets, c], sel: c.id, note: 'Saved as a copy: ' + name };
  }
  const pick = (S, id) => ({ ...S, sel: id, note: '' });
  const reset = S => { const b = base(S); return { ...edit(S, b), note: '' }; };   // order and limits back to the built-in
  const push = (H, S) => ({ list: [...H.list.slice(0, H.i + 1), S], i: H.i + 1 });
  const walk = (H, d) => ({ ...H, i: Math.max(0, Math.min(H.list.length - 1, H.i + d)) });

  // ---- DOM: built once; edits update it in place (Rows re-renders its own list and keeps focus) ----
  function render(el, d) {
    let H = { list: [{ presets: d.presets, sel: d.sel || d.presets[0].id, note: d.note || '' }], i: 0 };
    const S = () => H.list[H.i];
    const m = { types: d.types, state: d.state || {}, everyStep: d.view === 'every', select: d.select, onChange: ch => go(push(H, edit(S(), ch)), false) };
    el.textContent = '';
    const main = h('div', 'main'), side = h('div', 'side');
    main.append(h('h1', '', 'How Auto adjusts'), h('p', 't2 intro', 'Auto gives these up from the top when the graphics card runs short.'));
    // bar: Preset (the primary control) | Reset... | note ...... Settings | Every step
    const bar = h('div', 'bar'), dd = field([], '', '', v => go(push(H, pick(S(), v)), true));
    dd.sel.id = 'preset'; const lbl = label('lbl', 'Preset', dd);
    const rst = btn('btn', 'Reset...', 'Puts this preset\'s order and limits back to the built-in it came from. Undo brings them back.', () => go(push(H, reset(S())), false));
    const note = h('span', 't2 note'); note.setAttribute('role', 'status');
    const seg = h('span', 'seg', undefined, 'Settings: one line per setting. Every step: every row open with its figures; controls on the selected row.');
    const views = [['settings', 'Settings'], ['every', 'Every step']].map(([k, t]) => { const b = btn('', t, '', () => {
      m.everyStep = k === 'every'; views.forEach(x => x.setAttribute('aria-pressed', String(x === b))); Rows.render(list, m); });
      b.setAttribute('aria-pressed', String(m.everyStep === (k === 'every'))); return b; });
    seg.append(...views);
    bar.append(lbl, dd, rst, note, h('span', 'sp'), seg);
    const list = h('div', 'rows'); list.setAttribute('role', 'list');
    const adv = h('details', 'fold'), sum = h('summary'), never = h('dl'); adv.append(sum, never);
    const foot = h('div', 'foot'), undo = btn('btn sm', 'Undo', 'Takes back your last change. Changes take effect at once.', () => go(walk(H, -1), true)),
      redo = btn('btn sm', 'Redo', 'Does the change you took back again.', () => go(walk(H, 1), true));
    foot.append(h('span', 'sp'), undo, redo);
    main.append(bar, list, adv, foot);
    el.append(main, side);

    function go(nh, redraw) {                       // new history -> page; redraw = the list did not draw it itself
      const fam = base(S()); H = nh; const s = S(), p = cur(s);
      KEYS.forEach(k => { m[k] = p[k]; });
      if (redraw) { if (base(s) !== fam) delete list._rows; Rows.render(list, m); }   // open rows stay within one family
      dd.set(s.presets.filter(q => q.listed !== false || q.id === s.sel).map(q => [q.id, q.name]), s.sel); dd.dataset.tip = (p.readOnly ? 'Built-in preset; an edit saves a copy. ' : 'Your preset. ') + 'Pick another preset here.';   // listed: the menus' rule (data)
      note.textContent = s.note;
      const dis = (b, off) => b.setAttribute('aria-disabled', String(off));
      dis(rst, p.readOnly || same(p, base(s))); dis(undo, H.i === 0); dis(redo, H.i === H.list.length - 1);
      const st = m.state, hid = (st.hidden || []).length, used = new Set(Rows.rows(m.types, p.down, st).flatMap(r => r.auto ? r.mem.map(x => x.type.id) : [r.type.id]));
      sum.textContent = 'Advanced' + (hid ? ' (' + hid + ' hidden option' + (hid > 1 ? 's' : '') + ')' : '');
      sum.dataset.tip = 'Options this PC cannot run, settings Auto never gives up, and more.';
      never.textContent = ''; never.append(h('dt', '', 'Never given up'), h('dd', '', m.types.filter(t => !used.has(t.id)).map(t => t.label).join(', ') || 'None'));
      Now.render(side, m);
      if (d.onPolicy && nh.list.length) d.onPolicy(p);
    }
    go(H, true);
  }
  // ---- load: the presets as the host has them loaded (bridge "policy.read": built-ins and the user's own, in the menus' order;
  // a rejected one brings its sentence for the note line). ask = Bridge.ask, or a fake host in node. ----
  async function load(ask) {
    const r = await ask('policy.read');
    return { types: r.types.types, presets: r.presets.filter(e => e.policy).map(e => e.policy), sel: r.default, note: r.presets.map(e => e.tip).filter(Boolean).join(' ') };
  }
  // ---- boot: load + evaluator facts. Without the app (a browser) the bridge refuses: one line, no list.
  // #why = opened from the status line's "why?" (selects the row Auto just changed); #every = the Every step view.
  async function boot() {
    const root = document.getElementById('page'); if (!root) return;
    let d; try { d = await load(window.Bridge.ask); } catch (e) { root.textContent = 'No presets: the app did not answer (' + e.message + ').'; return; }
    const facts = new URLSearchParams(location.search).get('facts'), state = facts ? await fetch(facts).then(r => r.json()) : {}, tags = location.hash.slice(1).split(',');
    render(root, { ...d, state, view: tags.includes('every') ? 'every' : 'settings',
      select: tags.includes('why') && state.marks ? state.marks.justChanged : undefined });
  }
  const api = { render, edit, pick, reset, push, walk, cur, base, load };
  if (typeof module !== 'undefined') module.exports = api; else { window.Page = api; boot(); }
})();

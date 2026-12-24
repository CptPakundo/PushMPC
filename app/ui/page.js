// Companion app: the Auto preset (design LAD-UI5 section 1; user 12-07: every edit takes effect at once, Undo/Redo walk the list of states,
// no Apply): a block of the settings (app.js, schema/layout.json) in two parts over one state: the choice of the preset Auto runs, all in sight,
// and behind its Edit, on a page of its own (app.js sub), the editor of that preset: its steps (rows.js) and the rest of its data in one fold
// (values.js). A built-in (readOnly) preset never changes: its first edit makes a copy, selects it and says so in one line. Everything comes from
// the host's one answer (bridge "policy.read") and every state goes back to it: the user's own presets that differ are saved (policy.save), then
// the pick (settings.write), then what is gone is removed (policy.remove), one request at a time; a refusal stands in the note line of both parts
// and the edit stays, so Undo takes it back. The pure core runs in node.
(() => {
  const Rows = typeof module !== 'undefined' ? require('./rows.js') : window.Rows;
  const Now = typeof module !== 'undefined' ? require('./now.js') : window.Now;
  const Values = typeof module !== 'undefined' ? require('./values.js') : window.Values;
  const { h, typed, radios, label, btn, held, redraw } = typeof module !== 'undefined' ? require('./dom.js') : window.Dom;
  // ---- pure core: a state S = {presets, sel ('' = no pick: Auto runs the default, S.auto), note}; history H = {list, i} ----
  const KEYS = [...new Set(['down', 'limits', 'avoidVisible', ...Values.KEYS])], ROWS = ['down', 'limits', 'avoidVisible'];   // ROWS: what the steps read
  const cur = S => S.presets.find(p => p.id === (S.sel || S.auto));
  const base = (S, p = cur(S)) => S.presets.find(q => q.id === ((S.bases || {})[p.id] || p.basedOn)) || p;   // bases: the host's answer (F30-1); a copy made here: the built-in it copies
  const same = (a, b) => KEYS.every(k => JSON.stringify(a[k]) === JSON.stringify(b[k]));
  const own = (S, p, v, note) => {                  // a copy of p with the changes v: the user's own, after the built-ins in the menus (no place of its own)
    let n = 1, name = 'My mix'; while (S.presets.some(q => q.name === name)) name = 'My mix ' + ++n;
    const { menuOrder, listed, ...rest } = p, c = { ...rest, ...v, id: 'my-' + Date.now().toString(36) + n, name, readOnly: false, basedOn: p.basedOn || p.id };
    return { ...S, presets: [...S.presets, c], sel: c.id, note: note + name };
  };
  function edit(S, ch) {                            // ch = some of KEYS; the others stay as they are
    const p = cur(S), v = Object.fromEntries(KEYS.filter(k => k in ch).map(k => [k, ch[k]]));
    return p.readOnly ? own(S, p, v, 'Saved as a copy: ') : { ...S, note: '', presets: S.presets.map(q => q === p ? { ...q, ...v } : q) };
  }
  const copy = S => own(S, cur(S), {}, 'Copied: ');
  const rename = (S, name) => { const n = name.trim(), p = cur(S); return !n || S.presets.some(q => q !== p && q.name.toLowerCase() === n.toLowerCase()) ? undefined   // the id, and with it the file, stays
    : { ...S, note: '', presets: S.presets.map(q => q === p ? { ...q, name: n } : q) }; };
  const pick = (S, id) => ({ ...S, sel: id, note: '' });
  const drop = S => { const p = cur(S), b = base(S).id; return { ...pick(S, b === S.auto ? '' : b), presets: S.presets.filter(q => q !== p), note: 'Deleted: ' + p.name }; };
  const reset = S => { const b = base(S); return { ...edit(S, Object.fromEntries(KEYS.map(k => [k, b[k]]))), note: '' }; };   // all back to the built-in
  const push = (H, S) => ({ list: [...H.list.slice(0, H.i + 1), S], i: H.i + 1 });
  const walk = (H, d) => ({ ...H, i: Math.max(0, Math.min(H.list.length - 1, H.i + d)) });

  // ---- the host: what is stored, and the steps from there to a state; say(sentence) = the first refusal ('' = all saved)
  const CODES = { busy: 'another program is writing; change it once more to try again' };
  function keeper(ask, d, say, done) {              // done: read what is stored now, before the next state goes
    const text = p => JSON.stringify(p), files = new Map(d.presets.filter(p => !p.readOnly).map(p => [p.id, text(p)]));
    let runs = d.sel, want, work;
    const one = async (name, args) => { try { const r = await ask(name, args); return r.error || ''; } catch (e) { return CODES[e.message] || 'the app did not take it'; } };
    async function go() {
      await 0;                                      // work is set before anything here ends
      while (want) {
        const s = want; want = undefined; let no = '';
        for (const p of s.presets) if (!p.readOnly && files.get(p.id) !== text(p)) { const e = await one('policy.save', { policy: text(p) }); if (e) no = no || e; else files.set(p.id, text(p)); }
        if (runs !== s.sel && (files.has(s.sel) || !s.presets.some(p => p.id === s.sel && !p.readOnly))) { const e = await one('settings.write', { key: 'AutoPreset', value: s.sel }); if (e) no = no || e; else runs = s.sel; }
        for (const id of [...files.keys()]) if (!s.presets.some(p => p.id === id)) { const e = await one('policy.remove', { id }); if (e) no = no || e; else files.delete(id); }
        if (!want) { say(no); await done(); }
      }
      work = undefined;
    }
    return { put: s => { want = s; work = work || go(); }, idle: () => work };
  }

  // ---- DOM: built once; edits update it in place (Rows re-renders its own list and keeps focus). choice, editor = the two parts' elements;
  // d = load's answer with store(state), title and about (the setting's own words: block own) and open() (shows the editor) ----
  function render(choice, editor, d) {
    let H = { list: [{ presets: d.presets, bases: d.bases, auto: d.auto, sel: d.sel ?? d.presets[0].id, note: d.note || '' }], i: 0 };
    const S = () => H.list[H.i], ui = { at: {} };
    const m = { types: d.types.types, state: d.state || {}, everyStep: false, onChange: ch => go(push(H, edit(S(), ch)), false) };
    const line = () => { const n = h('p', 't2 note'); n.setAttribute('role', 'status'); return n; }, trouble = line(), note = line();   // trouble: beside the choice, what could not be loaded or saved; note: in the editor, that and what an edit did
    // the choice: no pick (the host's word for it) and every preset the menus list
    const group = h('div', 'rads'), head = h('h2', '', d.title, d.tip); group.id = 's-AutoPreset'; head.id = 'preset-h'; group.setAttribute('role', 'radiogroup'); group.setAttribute('aria-labelledby', head.id);
    choice.replaceChildren(head, group, trouble); trouble.textContent = d.note || '';
    const pickers = s => radios('preset', (d.noPick ? [{ id: '', name: d.noPick, readOnly: true }] : []).concat(s.presets.filter(q => q.listed !== false || q.id === s.sel)).map(q => ({   // listed: the menus' rule (data)
      id: 'preset-' + q.id, value: q.id, text: q.name, about: d.about[q.id] || (q.readOnly ? 'Built-in preset' : 'Your preset'), tip: 'Auto runs the preset picked here.', more: q.id === s.sel && opener(q) })), s.sel, v => go(push(H, pick(S(), v)), true));
    const opener = q => { const b = btn('btn sm', 'Edit', 'Shows what this preset gives up first, its limits and Auto\'s rules.' + (q.readOnly ? ' A built-in preset stays as it is: an edit saves a copy.' : ''), () => d.open()); b.id = 'preset-edit'; b.setAttribute('aria-label', 'Edit ' + q.name); return b; };
    // the editor: which preset, then Copy | Reset | Delete | Undo | Redo ...... Settings | Every step
    const main = h('div', 'steps'), side = h('div', 'side'), title = h('h1'), bar = h('div', 'bar');
    const cpy = btn('btn', 'Copy', 'Makes a preset of your own from this one and selects it.', () => go(push(H, copy(S())), true)),
      rst = btn('btn', 'Reset', 'Puts all of this preset back to the built-in it came from. Undo brings your changes back.', () => go(push(H, reset(S())), true)),
      del = btn('btn', 'Delete', 'Deletes this preset of yours. Undo brings it back while this window is open.', () => go(push(H, drop(S())), true)),
      undo = btn('btn', 'Undo', 'Takes back your last change. Changes take effect at once.', () => go(walk(H, -1), true)),
      redo = btn('btn', 'Redo', 'Does the change you took back again.', () => go(walk(H, 1), true));
    const seg = h('span', 'seg', undefined, 'Settings: one line per setting. Every step: every row open with its figures; controls on the selected row.');
    const views = [['settings', 'Settings'], ['every', 'Every step']].map(([k, t]) => { const b = btn('', t, '', () => {
      m.everyStep = k === 'every'; views.forEach(x => x.setAttribute('aria-pressed', String(x === b))); Rows.render(list, m); });
      b.setAttribute('aria-pressed', String(m.everyStep === (k === 'every'))); return b; });
    seg.append(...views);
    const called = h('div', 'hp-ask');
    bar.append(cpy, rst, del, undo, redo, h('span', 'sp'), seg);
    const list = h('div', 'rows'); list.setAttribute('role', 'list');
    const rules = h('details', 'fold'), more = h('div'); rules.append(h('summary', '', 'Auto\'s rules', 'What this preset turns on by itself, its limits, the order of its methods and its numbers.'), more);
    const adv = h('details', 'fold'), never = h('p', 't2'); adv.append(h('summary', '', 'Never given up', 'The settings Auto leaves alone however short the graphics card runs.'), never);
    main.append(title, h('p', 't2 intro', 'Auto gives these up from the top when the graphics card runs short.'), called, bar, note, list, rules, adv);
    editor.replaceChildren(main);

    function go(nh, redrawn) {                      // new history -> page; redrawn = the list did not draw it itself
      const fam = base(S()); H = nh; const s = S(), p = cur(s);
      ROWS.forEach(k => { m[k] = p[k]; });
      if (redrawn) { if (base(s) !== fam) delete list._rows; Rows.render(list, m); }   // open rows stay within one family
      redraw(group, () => group.replaceChildren(...pickers(s)));
      title.textContent = p.name; note.textContent = s.note;
      called.textContent = ''; if (!p.readOnly) { const f = typed(p.name, '', 'The name of this preset in every menu.', t => { if (t === p.name) { note.textContent = ''; return true; } const n = rename(S(), t); if (n) go(push(H, n), true); else note.textContent = t.trim() ? 'Another preset has this name' : 'A preset needs a name'; return !!n; });
        f.sel.id = 'p-name'; called.append(label('lbl', 'Name', f), f); }
      const dis = (b, off) => b.setAttribute('aria-disabled', String(off));
      dis(rst, p.readOnly || same(p, base(s))); dis(del, p.readOnly); dis(undo, H.i === 0); dis(redo, H.i === H.list.length - 1);
      const st = m.state, used = new Set(Rows.rows(m.types, p.down, st).flatMap(r => r.auto ? r.mem.map(x => x.type.id) : [r.type.id]));
      never.textContent = m.types.filter(t => !used.has(t.id)).map(t => t.label).join(', ') || 'None';
      values();
      if (st.marks || st.last || st.details) { Now.render(side, m); editor.append(side); }   // facts of a playing video, where the host has them
      if (d.onState) d.onState(s);
    }
    function values() { const s = S(), p = cur(s); Values.render(more, { L: Values.layers(s.presets, d.on, p, d.types), state: m.state, readOnly: p.readOnly, change: v => go(push(H, edit(S(), v)), true), again: values }, ui); }
    go(H, true);
    d.onState = d.store;                            // the first drawing stores nothing
    return { say: no => { trouble.textContent = no && 'Not saved: ' + no; note.textContent = trouble.textContent || S().note; } };
  }
  // ---- load: the presets as the host has them loaded (bridge "policy.read": built-ins and the user's own, in the menus' order;
  // a rejected one brings its sentence for the note line) and the host's evaluator facts in the same answer ("state", as Rows takes
  // it; none sent = {}). ask = Bridge.ask, or a fake host in node. ----
  async function load(ask) {
    const r = await ask('policy.read'), all = k => Object.fromEntries(r.presets.map(e => [e.id, e[k]]));
    return { types: r.types, presets: r.presets.filter(e => e.policy).map(e => e.policy), bases: all('base'), on: all('on'), auto: r.default, noPick: r.noPick, sel: r.pick === '' ? '' : r.runs || r.default, note: [r.note, ...r.presets.map(e => e.tip)].filter(Boolean).join(' '), state: r.state || {} };
  }
  // ---- the block (app.js): el (the choice), sub (the editor, a page of its own), own (its layout row and the setting it holds: name, tip and a
  // line about each word) and read: drawn once, then again only when the host's answer is another one than after our own last save. It
  // answers true when a control in the user's hand kept it from drawing (app.js reads again once that is let go)
  function block(ask) {
    const el = h('div'), sub = { el: h('div', 'auto'), open() {} }, words = { title: '', tip: '', about: {} }; let drawn, keep;
    const read = async () => {
      if (keep) await keep.idle();
      let d; try { d = await load(ask); } catch (e) { if (!drawn) el.replaceChildren(h('span', 'hp-note', 'Presets could not be read')); return; }
      const now = JSON.stringify(d); if (now === drawn) return;
      if (drawn && (held(el) || held(sub.el))) return true;
      drawn = now; let page;
      keep = keeper(ask, d, no => page.say(no), async () => { try { drawn = JSON.stringify(await load(ask)); } catch (e) { } });
      page = render(el, sub.el, { ...d, ...words, open: () => sub.open(), store: keep.put });
    };
    return { el, sub, read, own: (r, [s]) => Object.assign(words, { title: s.label, tip: s.tip, about: r.about || {} }) };
  }
  const api = { render, edit, copy, rename, drop, pick, reset, push, walk, cur, base, load, block };
  if (typeof module !== 'undefined') module.exports = api; else window.Page = api;
})();

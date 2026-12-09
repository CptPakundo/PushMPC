// Companion app: the settings page, drawn from data: the tabs, cards and their order (schema/layout.json, in PmSettings with each
// row's texts), the rows themselves from the host's table (label, tip, words, range, value). A row = its name, one control (a
// drop-down, or a slider where the row has a range) and a note that is empty unless a save failed. A pick is saved at once; a
// refusal puts the stored value back and says so. A block of the layout is a page script of its own (hdrpin.js), drawn again
// from every answer. pm-shown = the host brought the window forward: read again, another program may have written.
(() => {
  const { h, dd, num, label } = window.Dom, ask = window.Bridge.ask, S = window.PmSettings, root = document.getElementById('page');
  const list = a => a.length > 1 ? a.slice(0, -1).join(', ') + ' and ' + a[a.length - 1] : a[0];
  let tab = S.tabs[0].id; const open = new Set();   // kept over a read: the tab and the open folds
  const row = s => {
    const x = S.rows[s.key], note = h('span', 'hp-note'); note.setAttribute('role', 'status');
    const said = w => (x.say && x.say[w]) || (s.texts && s.texts[w]) || w, figure = v => v + (x.unit || '');
    const opts = s.words.map(w => [w, said(w)]);
    if (s.range) for (let i = 0, v; (v = +(s.range[0] + i * x.step).toFixed(3)) <= s.range[1]; ++i) opts.push([String(v), figure(v)]);
    else if (!s.words.includes(s.value)) opts.push([s.value, s.value]);   // a stored text no list has: shown, so a look changes nothing
    const tip = s.tip + (x.notIn.length ? ' Not used in ' + list(x.notIn) + '.' : '');
    const f = (s.range ? num : dd)(opts, s.value, tip, async v => {
      try { s.value = (await ask('settings.write', { key: s.key, value: v })).value; note.textContent = ''; }
      catch (e) { note.textContent = 'Not saved; try again'; }
      f.set(opts, s.value, figure(s.value));
    }, !s.writable);
    if (s.range) f.set(opts, s.value, figure(s.value));
    f.sel.id = 's-' + s.key;
    return [label('hp-name', s.label, f), f, note];
  };
  const pins = h('div');
  async function pin(change) {   // no change = read; a refusal (a screen went away) reads again
    try { HdrPin.render(pins, { ...await (change ? ask('hdrpin.change', change) : ask('hdrpin.read')), onChange: pin }); }
    catch (e) { if (change) return pin(); pins.replaceChildren(h('span', 'hp-note', 'Screens could not be read')); }
  }
  const blocks = { hdrpin: pins };
  const card = (c, id, byKey) => {
    const el = h(c.fold ? 'details' : 'section', 'card' + (c.fold ? ' fold' : '')), grid = h('div', 'hp-grid');
    if (c.label) { el.setAttribute('role', 'group'); el.setAttribute('aria-label', c.label); }
    if (c.label) el.append(h(c.fold ? 'summary' : 'h2', '', c.label));
    if (c.fold) { el.open = open.has(id); el.ontoggle = () => el.open ? open.add(id) : open.delete(id); }
    el.append(grid);
    c.rows.forEach(r => typeof r === 'string' ? grid.append(...row(byKey.get(r))) : el.append(blocks[r.block]));
    return el;
  };
  async function draw() {
    let byKey;
    try { byKey = new Map((await ask('settings.read')).settings.map(s => [s.key, s])); }
    catch (e) { root.replaceChildren(h('span', 'hp-note', 'Settings could not be read')); return; }
    const main = h('div', 'main hp'), bar = h('div', 'seg tabs'), tabs = [], panels = [];
    bar.setAttribute('role', 'tablist'); bar.setAttribute('aria-label', 'Settings');
    const show = (i, focus) => { tab = S.tabs[i].id;
      tabs.forEach((b, k) => { b.setAttribute('aria-selected', String(k === i)); b.tabIndex = k === i ? 0 : -1; panels[k].hidden = k !== i; });
      if (focus) tabs[i].focus(); };
    S.tabs.forEach((t, i) => {
      const b = h('button', '', t.label), p = h('div'); b.type = 'button'; b.id = 't-' + t.id; p.id = 'p-' + t.id;
      b.setAttribute('role', 'tab'); b.setAttribute('aria-controls', p.id); p.setAttribute('role', 'tabpanel'); p.setAttribute('aria-labelledby', b.id);
      b.onclick = () => show(i);
      b.onkeydown = e => { const n = S.tabs.length, to = { ArrowRight: (i + 1) % n, ArrowLeft: (i + n - 1) % n, Home: 0, End: n - 1 }[e.key];
        if (to !== undefined) { e.preventDefault(); show(to, true); } };
      t.cards.forEach((c, k) => p.append(card(c, t.id + k, byKey)));
      tabs.push(b); panels.push(p); bar.append(b);
    });
    show(S.tabs.findIndex(t => t.id === tab));
    main.append(bar, ...panels);
    root.replaceChildren(main);
    await pin();
  }
  window.addEventListener('pm-shown', draw);
  draw();
})();

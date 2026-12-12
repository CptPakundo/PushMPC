// Companion app: the settings page, drawn from data: the tabs, cards and their order (schema/layout.json, in PmSettings with each
// row's texts), the rows themselves from the host's table (label, tip, words, range, value). A row = its name, one control (a
// drop-down, or a slider where the row has a range) and a note that is empty unless a save failed. A pick is saved at once; a
// refusal puts the stored value back and says so. A block of the layout is a page script of its own (hdrpin.js), drawn again
// from an answer that differs. pm-read = the host says something changed (app/host/platform.h OnReadAgain): read again. The page
// A row another setting leaves without effect (needs: schema/settings.json enabledIf) is greyed, keeps its value and says why. The page
// is drawn once; a later read sets the values that differ in place, and a control in the user's hand once it is let go.
(() => {
  const { h, dd, num, label, held } = window.Dom, ask = window.Bridge.ask, S = window.PmSettings, root = document.getElementById('page');
  const list = a => a.length > 1 ? a.slice(0, -1).join(', ') + ' and ' + a[a.length - 1] : a[0];
  let takes, greys, reading = false, again = false, missed = false, waiting = false;   // takes: key -> take a value another program stored; greys: each row's look at what it needs, after any value changed; missed: a held control was left
  const said = (s, w) => (S.rows[s.key].say || {})[w] || (s.texts || {})[w] || w;
  const row = (s, byKey) => {
    const x = S.rows[s.key], note = h('span', 'hp-note'); note.setAttribute('role', 'status');
    const figure = v => v + (x.unit || '');
    const base = s.words.map(w => [w, said(s, w)]);
    if (s.range) for (let i = 0, v; (v = +(s.range[0] + i * x.step).toFixed(3)) <= s.range[1]; ++i) base.push([String(v), figure(v)]);
    const opts = () => s.range || s.words.includes(s.value) ? base : [...base, [s.value, s.value]];   // a stored text no list has: shown, so a look changes nothing
    const put = () => { f.set(opts(), s.value, figure(s.value)); greys.forEach(g => g()); };
    const tip = s.tip + (x.notIn.length ? ' Not used in ' + list(x.notIn) + '.' : '');
    const f = (s.range ? num : dd)(opts(), s.value, tip, async v => {
      try { s.value = (await ask('settings.write', { key: s.key, value: v })).value; note.textContent = ''; }
      catch (e) { note.textContent = 'Not saved; try again'; }
      put();
    });
    greys.push(() => {
      const n = (x.needs || []).find(n => { const v = byKey.get(n.key).value; return n.is ? !n.is.includes(v) : n.not.includes(v); }), by = n && byKey.get(n.key);
      f.still(!!n);
      f.dataset.tip = tip + (n ? ' No effect while ' + by.label + ' is ' + said(by, by.value) + '.' : '');
    });
    put();
    takes.set(s.key, v => {
      if (v === s.value) return;
      if (held(f)) { missed = true; return; }
      s.value = v; note.textContent = ''; put();
    });
    f.sel.id = 's-' + s.key;
    return [label('hp-name', s.label, f), f, note];
  };
  const pins = h('div'); let drawn;
  async function pin(change) {   // no change = read; a refusal (a screen went away) reads again
    try {
      const m = await (change ? ask('hdrpin.change', change) : ask('hdrpin.read')), now = JSON.stringify([m.mode, m.screens, m.giveBack.saved]);
      if (!change && now === drawn && !m.error) return;   // the same: what the block said about the last change stays
      if (!change && held(pins)) { missed = true; return; }
      drawn = now; HdrPin.render(pins, { ...m, onChange: pin });
    } catch (e) { drawn = undefined; if (change) return read(); pins.replaceChildren(h('span', 'hp-note', 'Screens could not be read')); }
  }
  const blocks = { hdrpin: pins };
  const card = (c, byKey) => {
    const el = h(c.fold ? 'details' : 'section', 'card' + (c.fold ? ' fold' : '')), grid = h('div', 'hp-grid');
    if (c.label) { el.setAttribute('role', 'group'); el.setAttribute('aria-label', c.label); }
    if (c.label) el.append(h(c.fold ? 'summary' : 'h2', '', c.label));
    el.append(grid);
    c.rows.forEach(r => typeof r === 'string' ? grid.append(...row(byKey.get(r), byKey)) : (blocks[r.block].dataset.holds = r.holds, el.append(blocks[r.block])));   // a block names the keys it draws
    return el;
  };
  function draw(byKey) {
    takes = new Map(); greys = [];
    const main = h('div', 'main hp'), bar = h('div', 'seg tabs'), tabs = [], panels = [];
    bar.setAttribute('role', 'tablist'); bar.setAttribute('aria-label', 'Settings');
    const show = (i, focus) => {
      tabs.forEach((b, k) => { b.setAttribute('aria-selected', String(k === i)); b.tabIndex = k === i ? 0 : -1; panels[k].hidden = k !== i; });
      if (focus) tabs[i].focus(); };
    S.tabs.forEach((t, i) => {
      const b = h('button', '', t.label), p = h('div'); b.type = 'button'; b.id = 't-' + t.id; p.id = 'p-' + t.id;
      b.setAttribute('role', 'tab'); b.setAttribute('aria-controls', p.id); p.setAttribute('role', 'tabpanel'); p.setAttribute('aria-labelledby', b.id);
      b.onclick = () => show(i);
      b.onkeydown = e => { const n = S.tabs.length, to = { ArrowRight: (i + 1) % n, ArrowLeft: (i + n - 1) % n, Home: 0, End: n - 1 }[e.key];
        if (to !== undefined) { e.preventDefault(); show(to, true); } };
      t.cards.forEach(c => p.append(card(c, byKey)));
      tabs.push(b); panels.push(p); bar.append(b);
    });
    show(0);
    main.append(bar, ...panels);
    root.replaceChildren(main);
  }
  async function once() {
    let all;
    try { all = (await ask('settings.read')).settings; }
    catch (e) { if (!takes) root.replaceChildren(h('span', 'hp-note', 'Settings could not be read')); return; }
    if (!takes) draw(new Map(all.map(s => [s.key, s])));
    else all.forEach(s => takes.has(s.key) && takes.get(s.key)(s.value));
    await pin();
  }
  async function read() {   // one at a time; a signal during a read = one more after it
    if (reading) { again = true; return; }
    reading = true;
    do { again = missed = false; await once(); } while (again);
    reading = false;
    if (missed && !waiting) letGo();
  }
  // a browser says nothing when a list closes without a pick: looked at once per drawn frame, only while a control that missed a value is held
  const letGo = () => { waiting = held(document); if (waiting) requestAnimationFrame(letGo); else read(); };
  window.addEventListener('pm-read', read);
  read();
})();

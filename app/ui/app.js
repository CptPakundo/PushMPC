// Companion app: the settings page, drawn from data: the tabs, cards and their order (schema/layout.json, in PmSettings with each
// row's texts), the rows themselves from the host's table (label, tip, words, range, value). A row = its name, one control (a
// drop-down, or a slider where the row has a range) and a note that is empty unless a save failed. A pick is saved at once; a
// refusal puts the stored value back and says so. A block of the layout is a page script of its own (hdrpin.js, components.js, players.js, page.js): its element and
// its read, drawn again from an answer that differs (true = a control in the user's hand kept it from that). pm-read = the host says something changed (app/host/platform.h OnReadAgain): read again. The page
// A row another setting leaves without effect (needs: schema/settings.json enabledIf) is greyed, keeps its value and says why. The page
// is drawn once; a later read sets the values that differ in place, and a control in the user's hand once it is let go.
(() => {
  const { h, dd, num, label, held, card: box, list } = window.Dom, ask = window.Bridge.ask, S = window.PmSettings, root = document.getElementById('page');
  let takes, greys, reading = false, again = false, missed = false, waiting = false;   // takes: key -> take a value another program stored; greys: each row's look at what it needs, after any value changed; missed: a held control was left
  const said = (s, w) => (S.rows[s.key].say || {})[w] || (s.texts || {})[w] || w;
  const row = (s, byKey) => {
    const x = S.rows[s.key], note = h('span', 'hp-note'); note.setAttribute('role', 'status');
    const figure = v => v + (x.unit || '');
    const word = s.words.map(w => [w, said(s, w)]), base = x.at === undefined ? [...word] : [];   // at: the figure the row's own word stands for, so the word has its place on the slider
    if (s.range) for (let i = 0, v; (v = +(s.range[0] + i * x.step).toFixed(3)) <= s.range[1]; ++i) base.push(v === x.at ? word[0] : [String(v), figure(v)]);
    const opts = () => s.range || s.words.includes(s.value) ? base : [...base, [s.value, s.value]];   // a stored text no list has: shown, so a look changes nothing
    const put = () => { f.set(opts(), s.value, figure(s.value)); greys.forEach(g => g()); };
    const tip = s.tip + (x.now ? ' Takes effect at once in ' + list(x.now) + (x.next ? ', at the next video in other players.' : '.') : ' Takes effect at the next video.') + (x.notIn.length ? ' Not used in ' + list(x.notIn) + '.' : '') + (x.notOn ? ' No effect where a player runs on ' + list(x.notOn, 'or') + '.' : '');
    const f = (s.range ? num : dd)(opts(), s.value, tip, async v => {
      try { s.value = (await ask('settings.write', { key: s.key, value: v })).value; note.textContent = ''; }
      catch (e) { note.textContent = 'Not saved; try again'; }
      put();
    });
    greys.push(() => {
      const n = (x.needs || []).find(n => { if (!byKey.has(n.key)) return false; const v = byKey.get(n.key).value; return n.is ? !n.is.includes(v) : n.not.includes(v); }), by = n && byKey.get(n.key);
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
  const blocks = { hdrpin: { el: pins, read: pin }, components: Components.block(ask), players: Players.block(ask), page: Page.block(ask), live: Live.block(ask), updates: Updates.block(ask), help: Help.block(ask) };
  const card = (c, byKey) => {
    const el = box(c.label, c.fold), grid = h('div', 'hp-grid'); el.append(grid);
    c.rows.forEach(r => typeof r === 'string' ? grid.append(...row(byKey.get(r), byKey)) : (r.holds.length && (blocks[r.block].el.dataset.holds = r.holds), el.append(blocks[r.block].el)));   // a block names the keys it draws
    return el;
  };
  // what this system has: a row the host does not list is not drawn, nor a block that holds one, nor a block without settings whose requests the host
  // does not serve (its name is theirs), nor a card or tab left empty
  const here = (byKey, serves) => S.tabs.map(t => ({ ...t, cards: t.cards.map(c => ({ ...c, rows: c.rows.filter(r => typeof r === 'string' ? byKey.has(r) : r.holds.length ? r.holds.every(k => byKey.has(k)) : serves.has(r.block)) })).filter(c => c.rows.length) })).filter(t => t.cards.length);
  function draw(byKey, serves) {
    takes = new Map(); greys = [];
    const shown = here(byKey, serves);
    const main = h('div', 'main hp'), bar = h('div', 'seg tabs'), tabs = [], panels = [];
    bar.setAttribute('role', 'tablist'); bar.setAttribute('aria-label', 'Settings');
    const show = (i, focus) => {
      tabs.forEach((b, k) => { b.setAttribute('aria-selected', String(k === i)); b.tabIndex = k === i ? 0 : -1; panels[k].hidden = k !== i; });
      if (focus) tabs[i].focus(); };
    shown.forEach((t, i) => {
      const b = h('button', '', t.label), p = h('div'); b.type = 'button'; b.id = 't-' + t.id; p.id = 'p-' + t.id;
      b.setAttribute('role', 'tab'); b.setAttribute('aria-controls', p.id); p.setAttribute('role', 'tabpanel'); p.setAttribute('aria-labelledby', b.id);
      b.onclick = () => show(i);
      b.onkeydown = e => { const n = shown.length, to = { ArrowRight: (i + 1) % n, ArrowLeft: (i + n - 1) % n, Home: 0, End: n - 1 }[e.key];
        if (to !== undefined) { e.preventDefault(); show(to, true); } };
      t.cards.forEach(c => p.append(card(c, byKey)));
      tabs.push(b); panels.push(p); bar.append(b);
    });
    show(0);
    main.append(...S.top.map(b => blocks[b].el), bar, ...panels);
    root.replaceChildren(main);
  }
  async function once() {
    let all, serves;
    try { all = (await ask('settings.read')).settings; if (!takes) serves = new Set((await ask('requests.list')).map(n => n.split('.')[0])); }
    catch (e) { if (!takes) root.replaceChildren(h('span', 'hp-note', 'Settings could not be read')); return; }
    if (!takes) draw(new Map(all.map(s => [s.key, s])), serves);
    else all.forEach(s => takes.has(s.key) && takes.get(s.key)(s.value));
    if ((await Promise.all(Object.values(blocks).filter(b => b.el.parentNode).map(b => b.read()))).includes(true)) missed = true;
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

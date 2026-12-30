// Companion app: the settings, drawn from data: the pages of the sidebar (nav.js), their cards and the order (schema/layout.json, in PmSettings with each
// row's texts), the rows themselves from the host's table (label, tip, words, range, value). A row = its name, one control (a
// drop-down, or a slider where the row has a range) and a note: empty, or what a save did outside the settings (its "note"; "ask" = the
// players Windows' permission is needed for, app/host/vrr_requests.h), or that it failed. A pick is saved at once; a
// refusal puts the stored value back and says so. A block of the layout is a page script of its own (hdrpin.js, components.js, players.js, page.js): its element,
// what it shows on a page of its own (sub: {el, open}; open is set here), what it takes of its layout row and the settings it holds (own: any other row by its key and the word that one of them changed), its look after any changed value, what it does when its page is opened (open) and its read, drawn again from an answer that differs (true = a control in the user's hand kept it from that). pm-read = the host says something changed (app/host/platform.h OnReadAgain): read again. The page
// A row another setting leaves without effect (needs: schema/settings.json enabledIf) is greyed, keeps its value and says why. The page
// is drawn once; a later read sets the values that differ in place, and a control in the user's hand once it is let go.
(() => {
  const { h, dd, num, label, btn, held, card: box, list } = window.Dom, Says = window.Says, ask = window.Bridge.ask, S = window.PmSettings, root = document.getElementById('page');
  let takes, looks, reading = false, again = false, missed = false, waiting = false;   // takes: key -> take a value another program stored; looks: what follows any changed value: each row's look at what it needs and the overview's lines; missed: a held control was left
  const row = (s, at) => {
    const x = S.rows[s.key], note = h('span', 'hp-note'); note.setAttribute('role', 'status');
    const figure = v => v + (x.unit || '');
    const word = s.words.map(w => [w, Says.word(s, w)]), base = x.at === undefined ? [...word] : [];   // at: the figure the row's own word stands for, so the word has its place on the slider
    if (s.range) for (let i = 0, v; (v = +(s.range[0] + i * x.step).toFixed(3)) <= s.range[1]; ++i) base.push(v === x.at ? word[0] : [String(v), figure(v)]);
    const opts = () => s.range || s.words.includes(s.value) ? base : [...base, [s.value, s.value]];   // a stored text no list has: shown, so a look changes nothing
    const put = () => { f.set(opts(), s.value, figure(s.value)); looks.forEach(g => g()); };
    const why = x.why || {}, none = x.notIn.filter(p => !why[p]);   // the players without this row, those with a reason apart
    const tip = s.tip + (x.now ? ' Takes effect at once.' : ' Takes effect at the next video.') + (none.length ? ' Not used in ' + list(none) + '.' : '') + Object.entries(why).map(([p, w]) => ' Not in ' + p + ': ' + w + '.').join('') + (x.notOn ? ' No effect where a player runs on ' + list(x.notOn, 'or') + (x.but ? ', except in ' + list(x.but) : '') + '.' : '') + (x.noLevels ? ' Where a player runs on ' + list(x.noLevels, 'or') + ' only ' + list(word.map(w => w[1])) + ' count, not the levels.' : '');
    const tell = r => {
      const who = r.ask || [], text = r.note ? r.note + (/[.!?]$/.test(r.note) ? '' : '.') : ''; note.textContent = text; if (!who.length) return;
      const allow = btn('btn sm', 'Allow', 'Windows asks for permission once. Removing the app puts the player\'s setting back.', async () => { try { tell(await ask('vrr.allow')); } catch (e) { note.textContent = 'Not changed; try again'; } });
      note.textContent = (text && text + ' ') + 'Windows asks before it changes ' + list(who) + '.';
      const ok = h('span', 'hp-ask'); ok.append(allow, btn('btn sm', 'Not now', '', () => { tell({ note: r.note }); f.sel.focus(); })); note.append(ok);
    };
    const f = (s.range ? num : dd)(opts(), s.value, tip, async v => {
      try { const r = await ask('settings.write', { key: s.key, value: v }); s.value = r.value; tell(r); }
      catch (e) { note.textContent = 'Not saved; try again'; }
      put();
    });
    const name = label('hp-name', s.label, f);
    looks.push(() => {
      const by = Says.stops(s, at);
      f.still(!!by || !!s.shut); name.classList.toggle('own', Says.byHand(s));
      f.dataset.tip = tip + Says.hand(s) + (by ? ' No effect while ' + by.label + ' is ' + Says.word(by, by.value) + '.' : '');
    });
    put(); note.textContent = s.shut || '';   // shut: a setting that does nothing yet says why
    takes.set(s.key, v => {
      if (v === s.value) return;
      if (held(f)) { missed = true; return; }
      s.value = v; note.textContent = s.shut || ''; put();
    });
    f.sel.id = name.htmlFor = 's-' + s.key;
    return [name, f, note];
  };
  const pins = h('div'); let drawn, pinned;   // pinned: the setting the block holds; the overview follows it at once
  async function pin(change) {   // no change = read; a refusal (a screen went away) reads again
    try {
      const m = await (change ? ask('hdrpin.change', change) : ask('hdrpin.read')), now = JSON.stringify([m.mode, m.screens, m.giveBack.saved]);
      if (!change && now === drawn && !m.error) return;   // the same: what the block said about the last change stays
      if (!change && held(pins)) { missed = true; return; }
      drawn = now; pinned.value = HdrPin.stored(m.mode, pinned); looks.forEach(g => g());
      HdrPin.render(pins, { ...m, hand: Says.hand(pinned), onChange: pin });
    } catch (e) { drawn = undefined; if (change) return read(); pins.replaceChildren(h('span', 'hp-note', 'Screens could not be read')); }
  }
  let serves; const has = n => serves.has(n);   // the requests this system's host serves, known before anything is drawn
  const blocks = { hdrpin: { el: pins, read: pin, own: (r, [s]) => { pinned = Object.assign(s, HdrPin.words(s)); } }, areas: Areas.block(ask), speeds: Speeds.block(ask), components: Components.block(ask), players: Players.block(ask), page: Page.block(ask), live: Live.block(ask, x => blocks.areas.film(x)), updates: Updates.block(ask), help: Help.block(ask, has) };
  // the overview's lines: one per page, in the list's order
  const lines = (ids, at) => {
    const el = h('div', 'areas');
    ids.forEach(id => {
      const p = S.tabs.find(t => t.id === id), box = h('div', 'row'), b = btn('rh lk', '', ' ', () => nav.go(id)), says = h('span', 'hf'); b.id = 'a-' + id;
      looks.push(() => { const x = Says.page(p, at); says.textContent = x.text; b.dataset.tip = x.tip; });
      b.append(h('span', 'nm', p.label), says, h('span', 'cv')); box.append(b); el.append(box);
    });
    return el;
  };
  const card = (c, at) => {
    const el = box(c.label, c.fold); let grid;   // rows next to each other share a grid; a block or a list between them ends it
    c.rows.forEach(r => {
      if (typeof r === 'string') { if (!grid) el.append(grid = h('div', 'hp-grid')); grid.append(...row(at(r), at)); return; }
      grid = undefined; if (r.pages) return el.append(lines(r.pages, at));
      const b = blocks[r.block], held = r.holds.map(at); if (b.own) b.own(r, held, at, () => looks.forEach(g => g())); if (b.look) looks.push(b.look);
      if (held.length) b.el.dataset.holds = r.holds;   // a block names the keys it draws
      held.forEach(s => takes.set(s.key, v => { if (v !== s.value) { s.value = v; looks.forEach(g => g()); } }));
      el.append(b.el);
    });
    return el;
  };
  // what this system has: a row the host does not list is not drawn, nor a block that holds one, nor a block without settings whose requests the host
  // does not serve (its name is theirs), nor a card or page left empty, nor a list's line for such a page
  const here = at => {
    const kept = (l, f) => l.map(t => ({ ...t, cards: t.cards.map(c => ({ ...c, rows: c.rows.flatMap(f) })).filter(c => c.rows.length) })).filter(t => t.cards.length);
    const pages = kept(S.tabs, r => (typeof r === 'string' ? at(r) : r.pages || (r.holds.length ? r.holds.every(at) : [...serves].some(n => n.startsWith(r.block + '.')))) ? [r] : []);
    return kept(pages, r => { if (!r.pages) return [r]; const l = r.pages.filter(id => pages.some(p => p.id === id)); return l.length ? [{ pages: l }] : []; });
  };
  let nav;
  function draw(byKey) {
    takes = new Map(); looks = [];
    const at = k => byKey.get(k), shown = here(at), main = h('div', 'main hp');
    nav = Nav.make(shown.map(t => { const el = h('div'); el.append(...t.cards.map(c => card(c, at))); return { ...t, el, open: () => { if (nav) t.cards.forEach(c => c.rows.forEach(r => { const b = blocks[r.block]; if (b && b.open) b.open(); })); } }; }));
    shown.forEach(t => t.cards.forEach(c => c.rows.forEach(r => { const b = blocks[r.block]; if (b && b.sub) b.sub.open = nav.under(t.id, b.sub.el); })));
    looks.forEach(g => g());
    main.append(nav.pick, ...S.top.map(b => blocks[b].el), ...nav.panels);
    root.replaceChildren(nav.side, main);
  }
  async function once() {
    let all;
    try { all = (await ask('settings.read')).settings; if (!takes) serves = new Set(await ask('requests.list')); }
    catch (e) { if (!takes) root.replaceChildren(h('span', 'hp-note', 'Settings could not be read')); return; }
    if (!takes) draw(new Map(all.map(s => [s.key, s])));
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

// Companion app: the settings page's first form: one row per setting whose words are its whole choice, from the host's table
// (no list here),
// then the HDR calibration block (hdrpin.js) from its own request, drawn again from every answer. A pick is saved at once; a refusal puts the stored value back and says so in the row. The tabs (layout
// data) come on top of this. pm-shown = the host brought the window forward: read again, another program may have written.
(() => {
  const { h, dd } = window.Dom, ask = window.Bridge.ask, root = document.getElementById('page');
  const row = s => {
    const note = h('span', 'hp-note'); note.setAttribute('role', 'status');
    const opts = s.words.map(w => [w, w]);
    const f = dd(opts, s.value, s.tip, async v => {
      try { s.value = (await ask('settings.write', { key: s.key, value: v })).value; note.textContent = ''; }
      catch (e) { note.textContent = 'Not saved; try again'; }
      f.set(opts, s.value);
    }, !s.writable);
    f.sel.id = 's-' + s.key;
    const l = h('label', 'hp-name', s.label); l.htmlFor = f.sel.id;
    return [l, f, note];
  };
  const pins = h('div');
  async function pin(change) {   // no change = read; a refusal (a screen went away) reads again
    try { HdrPin.render(pins, { ...await (change ? ask('hdrpin.change', change) : ask('hdrpin.read')), onChange: pin }); }
    catch (e) { if (change) return pin(); pins.replaceChildren(h('span', 'hp-note', 'Screens could not be read')); }
  }
  async function draw() {
    const main = h('div', 'main hp'), grid = h('div', 'hp-grid');
    main.append(h('h1', '', 'Settings'), grid);
    try { (await ask('settings.read')).settings.filter(s => s.label && !s.range && s.words.includes(s.value)).forEach(s => grid.append(...row(s))); }
    catch (e) { grid.append(h('span', 'hp-note', 'Settings could not be read')); }
    main.append(h('h2', '', 'HDR'), pins);
    root.replaceChildren(main);
    await pin();
  }
  window.addEventListener('pm-shown', draw);
  draw();
})();

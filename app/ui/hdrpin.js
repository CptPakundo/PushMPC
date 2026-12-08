// PushMPC companion app: the "HDR calibration" block (HDRPIN design: one confirmed calibration profile per screen).
// Data in, change out, like rows.js: HdrPin.render(el, model) draws from ONE model object and every user action calls
// model.onChange({mode} | {screen, profile} | {screen, keep: true} | {screen, switchBack: true} | {giveBack: true}); the
// host maps them to the store (UpdatePinStore + PickProfile / UndoAllPins) and renders again with the result.
// model = {mode: 'off'|'player'|'everywhere', screens: [{id, name, edidMaxNits, profiles: [{name, peakNits}], chosen,
//          decision: 'none'|'pinned'|'askKeepMine', windowsProfile}], giveBack: {state: 'idle'|'done'|'partial',
//          failedScreens: [id]}, error: null|'busy'|'reset'} (the host's key from PinSaveNote). Shared controls only (style.css .dd/.btn, tip.js).
(() => {
  const P = (typeof module !== 'undefined' ? require('./pm_names.js') : window.PmNames).kProductName;   // the names table
  const MODES = [['off', 'Off'], ['player', 'Use for ' + P + ' only'], ['everywhere', 'Use everywhere']];
  const ERR = { busy: 'Couldn\'t save the choice; try again', reset: 'Saved choices were damaged and were reset' };
  const h = (tag, cls, txt, tip) => { const e = document.createElement(tag); if (cls) e.className = cls;
    if (txt !== undefined) e.textContent = txt; if (tip) e.dataset.tip = tip; return e; };
  // inert = aria-disabled (UI-S1): stays focusable so its tooltip shows on focus; no key or click opens or changes it
  const select = (opts, cur, tip, pick, inert) => { const s = h('select', 'dd', undefined, tip);
    opts.forEach(([v, t]) => { const o = h('option', '', t); o.value = v; o.selected = v === cur; s.append(o); });
    if (inert) { s.setAttribute('aria-disabled', 'true'); s.onmousedown = s.onkeydown = e => e.key === 'Tab' || e.preventDefault(); }
    s.onchange = () => inert ? (s.value = cur) : pick(s.value); const w = h('span', 'ddw'); w.append(s); return w; };
  const btn = (cls, txt, tip, act) => { const b = h('button', cls, txt, tip); b.type = 'button'; b.onclick = act; return b; };

  function render(el, m) {
    const send = x => m.onChange && m.onChange(x), off = m.mode === 'off', gb = m.giveBack || { state: 'idle', failedScreens: [] };
    el.textContent = ''; el.classList.add('hp');
    const top = h('div', 'hp-top');
    top.append(h('label', '', 'HDR calibration'), select(MODES, m.mode,
      'Keeps each screen on the HDR calibration profile you pick. Use everywhere: Windows uses it in every app. ' +
      'Use for ' + P + ' only: ' + P + ' takes the profile\'s brightness, Windows stays as it is. Off: nothing is changed.',
      v => send({ mode: v })));
    if (m.error) top.append(h('span', 'hp-note', ERR[m.error]));
    el.append(top);
    const grid = h('div', 'hp-grid');
    (m.screens || []).forEach(s => {
      const opts = [['', 'None'], ...s.profiles.map(p => [p.name, p.name + ' - ' + p.peakNits + ' nits'])];
      const dd = select(opts, s.chosen || '', 'Calibration profile for ' + s.name + '. The figure is the peak brightness stored in ' +
        'the profile; screen max is what the screen itself reports. None leaves this screen alone.' +
        (off ? ' Turn HDR calibration on to pick.' : ''), v => send({ screen: s.id, profile: v }), off);
      grid.append(h('span', 'hp-name', s.name), dd, h('span', 't2', 'screen max ' + s.edidMaxNits));
      if (s.decision === 'askKeepMine' && !off) {
        const k = h('div', 'hp-ask');
        k.append(h('span', 't2', 'Windows uses ' + (s.windowsProfile || 'no profile') + ' now'),
          btn('btn sm', 'Keep', 'Keep the profile Windows uses now and pick it for this screen from here on.', () => send({ screen: s.id, keep: true })),
          btn('btn sm', 'Switch back', 'Set this screen back to ' + (s.chosen || 'your pick') + '.', () => send({ screen: s.id, switchBack: true })));
        grid.append(h('span'), k);
      }
    });
    el.append(grid);
    const end = h('div', 'hp-top');
    end.append(btn('btn', 'Give Windows its old profiles back', 'Turns HDR calibration off and sets every screen back to the ' +
      'profile it had before ' + P + ' changed it.', () => send({ giveBack: true })));
    const name = id => ((m.screens || []).find(s => s.id === id) || { name: id }).name;
    if (gb.state === 'done') end.append(h('span', 'hp-note', 'Done'));
    else if (gb.state === 'partial') end.append(h('span', 'hp-note', 'Not given back: ' + gb.failedScreens.map(name).join(', ')));
    el.append(end);
  }
  const api = { render };
  if (typeof module !== 'undefined') module.exports = api; else window.HdrPin = api;
})();

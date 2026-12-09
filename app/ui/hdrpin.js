// PushMPC companion app: the "HDR calibration" block (HDRPIN design: one confirmed calibration profile per screen).
// Data in, change out, like rows.js: HdrPin.render(el, model) draws from ONE model object and every user action calls
// model.onChange({mode} | {screen, profile} | {screen, keep: true} | {screen, switchBack: true} | {giveBack: true}); the
// host maps them to the store (UpdatePinStore + PickOnScreen / UndoAllPins) and renders again with the result.
// model = {mode: 'off'|'player'|'everywhere', screens: [{id, name, edidMaxNits, profiles: [{name, peakNits}], chosen,
//          decision: 'none'|'pinned'|'askKeepMine', windowsProfile,
//          blocked: null|'virtual'|'remote'|'unknown'|'cloned' (PinBlocked's key)}], giveBack: {saved: is there an earlier
//          profile to give back, state: 'idle'|'done'|'partial', failedScreens: [id]}, error: null|'busy'|'reset'} (the host's key from PinSaveNote). Shared controls only (style.css .dd/.btn, tip.js).
(() => {
  const P = (typeof module !== 'undefined' ? require('./pm_names.js') : window.PmNames).kProductName;   // the names table
  const MODES = [['off', 'Off'], ['player', 'Use for ' + P + ' only'], ['everywhere', 'Use everywhere']];
  const ERR = { busy: 'Couldn\'t save the choice; try again', reset: 'Saved choices were damaged and were reset' };
  const WHY = { virtual: 'This is a virtual screen; it has no calibration of its own.', remote: 'This is a remote session; its screen can\'t be calibrated from here.',
    unknown: 'This screen doesn\'t say what it is, so a pick could land on the wrong one.', cloned: 'This screen shows the same picture as another one. Extend the desktop to pick.' };
  const { h, dd: select, label, btn } = typeof module !== 'undefined' ? require('./dom.js') : window.Dom;   // the shared controls
  const nits = n => n + ' nits';

  function render(el, m) {
    const send = x => m.onChange && m.onChange(x), off = m.mode === 'off', gb = m.giveBack || { saved: false, state: 'idle', failedScreens: [] };
    const at = el.contains(document.activeElement) && document.activeElement.id;   // drawn anew: the focus goes back to the same control
    el.textContent = ''; el.classList.add('hp');
    const top = h('div', 'hp-top');
    const mode = select(MODES, m.mode,
      'Keeps each screen on the HDR calibration profile you pick. Use everywhere: Windows uses it in every app, from the next time a player opens. ' +
      'Use for ' + P + ' only: ' + P + ' takes the profile\'s brightness, Windows stays as it is. Off: nothing is changed.',
      v => send({ mode: v }));
    mode.sel.id = 'pin-mode';
    top.append(label('', 'HDR calibration', mode), mode);
    if (m.error) top.append(h('span', 'hp-note', ERR[m.error]));
    el.append(top);
    const grid = h('div', 'hp-grid');
    (m.screens || []).forEach(s => {
      const opts = [['', 'None'], ...s.profiles.map(p => [p.name, p.name + ' - ' + nits(p.peakNits)])];
      if (s.chosen && !opts.some(o => o[0] === s.chosen)) opts.push([s.chosen, s.chosen + (off ? '' : ' - not installed')]);   // Off: no profile is read
      const dd = select(opts, s.blocked ? '' : s.chosen || '', WHY[s.blocked] || 'Calibration profile for ' + s.name + '. The figure is the peak brightness stored in ' +
        'the profile; screen max is what the screen itself reports. None leaves this screen alone.' +
        (off ? ' Turn HDR calibration on to pick.' : ''), v => send({ screen: s.id, profile: v }), off || !!s.blocked);
      dd.sel.id = 'pin-' + s.id;
      grid.append(label('hp-name', s.name, dd), dd, h('span', 't2', s.edidMaxNits ? 'screen max ' + nits(s.edidMaxNits) : ''));
      if (s.decision === 'askKeepMine' && !off && !s.blocked) {
        const k = h('div', 'hp-ask');
        k.append(h('span', 't2', 'Windows uses ' + (s.windowsProfile || 'no profile') + ' now'),
          btn('btn sm', 'Keep', 'Keep the profile Windows uses now and pick it for this screen from here on.', () => send({ screen: s.id, keep: true })),
          btn('btn sm', 'Switch back', 'Set this screen back to ' + (s.chosen || 'your pick') + '.', () => send({ screen: s.id, switchBack: true })));
        grid.append(h('span'), k);
      }
    });
    el.append(grid);
    const end = h('div', 'hp-top');
    end.append(btn('btn', 'Restore Windows profiles', gb.saved ? 'Turns HDR calibration off and sets every screen back to the ' +
      'profile it had before ' + P + ' changed it.' : 'Nothing to give back: ' + P + ' has not changed a screen\'s profile.', () => send({ giveBack: true }), !gb.saved));
    const name = id => ((m.screens || []).find(s => s.id === id) || { name: 'a screen not connected now' }).name;
    if (gb.state === 'done') end.append(h('span', 'hp-note', 'Done'));
    else if (gb.state === 'partial') end.append(h('span', 'hp-note', 'Not given back: ' + gb.failedScreens.map(name).join(', ')));
    el.append(end);
    const to = at && document.getElementById(at); if (to) to.focus({ preventScroll: true });
  }
  const api = { render };
  if (typeof module !== 'undefined') module.exports = api; else window.HdrPin = api;
})();

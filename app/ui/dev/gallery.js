// Dev only (not shipped): draws the row component and "Right now" from the REAL built-in policy data
// (schema/auto/types.json + policy/*.json) with stand-in evaluator facts. "#why" = arrival from the status line's "why?".
(async () => {
  const get = f => fetch('../../../schema/auto/' + f).then(r => r.json());
  const [{ types }, visuals, all] = await Promise.all([get('types.json'), get('policy/visuals.json'), get('policy/auto-all.json')]);
  const c = (ms, measured) => ({ ms, measured });
  const state = { levels: { 'fg.multiplier': ['4x', '3x', '2x'] },       // context levels as the evaluator passes them
    cost: { 'upscale.anime': [c(0.3, 1)], 'upscale.level': [c(0.2, 1), c(0.15, 1), c(0.15, 0)], deband: [c(0.05, 1)],
      'nr.size': [c(0.9, 1), c(0.7, 0)], 'fg.multiplier': [c(0.6, 1), c(0.5, 1)], 'fg.on': [c(1.1, 1)] },
    marks: { justChanged: 2, next: 3 }, now: { 'upscale.level': 1 }, last: { dir: 'down', why: 'the graphics card ran short' },
    details: [['Video', '1080p, 23.976 fps, SDR'], ['Screen', '3840 x 2160, 240 Hz'], ['Running', 'Upscaler level 3, 4x extra frames'],
      ['Room', 'about 0.4 ms per frame'], ['Next down', 'Upscaler level 3 to 2'], ['Next up', 'Upscaler level 3 to 4']] };
  const page = { types, down: visuals.down, limits: visuals.limits, avoidVisible: visuals.avoidVisible, state, onChange: () => {} };
  if (location.hash === '#why') page.select = state.marks.justChanged;
  Rows.render(document.getElementById('rows'), page);
  Now.render(document.getElementById('now'), page);
  // the Auto group open (every member carries the mode control; one click takes it back out)
  const grp = document.getElementById('grp'), gst = { levels: state.levels, cost: state.cost };
  grp._rows = { open: new Set([Rows.rows(types, all.down, gst)[0].key]), sel: null };
  Rows.render(grp, { types, down: all.down, limits: [], avoidVisible: all.avoidVisible, state: gst, onChange: () => {} });
  const f = document.querySelector('[autofocus]'); if (f) { f.blur(); f.focus(); }   // re-place its tooltip after the async layout
})();

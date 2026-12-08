// Dev only (not shipped): draws the row component and "Right now" from the REAL built-in policy data
// (schema/auto/types.json + policy/*.json) with stand-in evaluator facts (dev/facts.json, also page.html?facts=dev/facts.json).
// "#why" = arrival from the status line's "why?".
(async () => {
  const get = f => fetch(f).then(r => r.json()), s = '../../../schema/auto/';
  const [{ types }, visuals, all, state] = await Promise.all([get(s + 'types.json'), get(s + 'policy/visuals.json'), get(s + 'policy/auto-all.json'), get('facts.json')]);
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

// Dev only (not shipped): draws the row component and "Right now" from the REAL built-in policy data
// (schema/auto/types.json + policy/*.json) with stand-in evaluator facts (dev/facts.json, also page.html?facts=dev/facts.json) over the host's level lists.
// "#why" = arrival from the status line's "why?".
(async () => {
  const get = f => fetch(f).then(r => r.json()), s = '../../../schema/auto/';
  const [{ types }, visuals, facts, host] = await Promise.all([get(s + 'types.json'), get(s + 'policy/visuals.json'), get('facts.json'), get('host-state.json')]);
  const state = Rows.merge(host, facts);   // the host's state (host-state.json, kept equal to the host by logic_test app_bridge), the stand-ins on top
  const page = { types, down: visuals.down, limits: visuals.limits, avoidVisible: visuals.avoidVisible, state, onChange: () => {} };
  if (location.hash === '#why') page.select = state.marks.justChanged;
  Rows.render(document.getElementById('rows'), page);
  Now.render(document.getElementById('now'), page);
  // the Auto group open (every member carries the mode control; one click takes it back out)
  const all = [{ auto: visuals.down.map(s => s.block) }], grp = document.getElementById('grp'), gst = { levels: state.levels, cost: state.cost };
  grp._rows = { open: new Set([Rows.rows(types, all, gst)[0].key]), sel: null };
  Rows.render(grp, { types, down: all, limits: [], avoidVisible: visuals.avoidVisible, state: gst, onChange: () => {} });
  const f = document.querySelector('[autofocus]'); if (f) { f.blur(); f.focus(); }   // re-place its tooltip after the async layout
})();

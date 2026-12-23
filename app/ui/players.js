// Companion app: the Players page: every supported player, those on this PC first, the others behind a fold. The rows, their states and what
// a click does are the Components page's own (components.js of); here only what a player is in those words: the host's list (app/host/
// player_requests.h players.list) as rows, and the request behind each operation. Every word is the table's (schema/players.json page and
// levels, in PmPlayers). No player is known here: a new table row appears by itself.
(() => {
  const node = typeof module !== 'undefined', W = node ? require('./pm_players.js') : window.PmPlayers;
  const { of, fill } = node ? require('./components.js') : window.Components, { list } = node ? require('./dom.js') : window.Dom, T = W.texts;
  const STATE = { absent: 'absent', found: 'found', connected: 'installed', repair: 'failed' };   // the host's word -> the page's
  const ops = p => [p.state === 'found' && !p.shut && 'connect', p.state === 'absent' && p.install && 'install', ['connected', 'repair'].includes(p.state) && 'repair',
    ['connected', 'repair'].includes(p.state) && 'disconnect', p.homepage && 'homepage'].filter(Boolean);
  const row = p => {
    const state = STATE[p.state], busy = p.inUse && state !== 'absent';
    return { id: 'player/' + p.id, name: p.name, version: p.version, state, ops: ops(p), goes: [], comes: [], neededBy: [], newer: '', note: T.gone,
      now: busy ? W.states[state].say + ', ' + T.open : '', held: busy ? fill(T.close, { name: p.name }) : '',
      about: [W.levels[p.level], p.needs.length && fill(T.needs, { list: list(p.needs) }), state === 'absent' && !p.install && T.only, p.shut && fill(T.shut, { name: p.name })].filter(Boolean).join(' '),
      before: { disconnect: p.with.length ? fill(T.goes, { list: list(p.with) }) : '' } };
  };
  const block = of(W, { list: 'players.list', rows: m => m.rows.map(row), about: r => r, run: (r, op) => ['players.' + op, { id: r.id.slice('player/'.length) }] });
  const api = { block };
  if (node) module.exports = api; else window.Players = api;
})();

// Dev only (not shipped): a made-up host for the Players page: answers as app/host/player_requests.h does, over the rows of the real table
// (schema/players.json), each in the state a caller names. Its runs stand in the made-up components host's list (fake-components.js), as in the app.
//   fakePlayers(table, os, over = {id: fields of its list row}, runs) -> {ask, rows, calls, end(id, last, row)}
(() => {
  const fakePlayers = (table, os, over = {}, runs = []) => {
    const rows = table.rows.filter(r => r.os === os && (r.homepage || over[r.player])).map(r => ({ id: r.player, name: r.name, state: 'absent', inUse: false, level: r.level, version: '',
      install: r.sources.some(s => s.state === 'offer' && (table.kinds[s.kind].tool || {}).os === os), homepage: !!r.homepage, with: [], needs: [], ...over[r.player] }));
    const calls = [];
    const ask = async (name, a) => {
      const op = name.split('.')[1];
      if (op === 'list') return { rows: JSON.parse(JSON.stringify(rows)) };
      calls.push(op + ' ' + a.id);
      if (host.refuse) throw new Error(host.refuse);
      if (op === 'homepage') return { opened: true };
      const at = runs.findIndex(r => r.id === 'player/' + a.id); if (at >= 0) runs.splice(at, 1);
      runs.push({ op, id: 'player/' + a.id, running: true, done: 0, last: null });
      return { started: true };
    };
    const end = (id, last, row) => { Object.assign(runs.find(r => r.id === 'player/' + id), { running: false, last: { why: '', ...last } }); Object.assign(rows.find(x => x.id === id), row); };
    const host = { ask, rows, calls, end };
    return host;
  };
  if (typeof module !== 'undefined') module.exports = fakePlayers; else window.fakePlayers = fakePlayers;
})();

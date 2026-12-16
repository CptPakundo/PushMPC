// Dev only (not shipped): a made-up host for the Components page: answers as app/host/component_requests.h does, over the rows of the real
// catalogue (schema/components.json), each in the state a caller names. Used by components.html here and by tests/page_test.js.
//   fakeHost(catalogue, os, over = {id: fields of its list row}) -> {ask, rows, runs, calls, end(id, last, row)}: end = the run is over, and the list row now; newest, metered = what the list says beside its rows
(() => {
  const all = ['repair', 'reinstall', 'uninstall'], OPS = { installed: all, update: all, failed: all, removed: ['install'], absent: ['install'] };
  const fakeHost = (cat, os, over = {}) => {
    const here = r => { const a = r.applies || {}; return (a.os || ['windows']).includes(os) && (a.arch || ['x64']).includes('x64'); };
    const rows = cat.components.filter(here).map(r => {
      const x = { id: r.id, row: cat.components.indexOf(r), name: r.name, provision: r.provision || (r.install === 'required' ? 'required' : 'offer'), state: r.install === 'required' ? 'outside' : 'installed',
        version: '1.4.0', newer: '', files: 5, size: 98e6, neededBy: [], goes: [], comes: [], note: '', ...over[r.id] };
      const choice = !['required', 'dependency'].includes(x.provision), mine = o => choice || !(o === 'uninstall' || (o === 'install' && x.state === 'absent'));
      return { choice, wanted: x.provision !== 'offer', ops: (OPS[x.state] || []).filter(mine), ...x };
    });
    const runs = [], calls = [];
    const ask = async (name, a) => {
      if (name === 'components.list') return { rows: JSON.parse(JSON.stringify(rows)), newest: host.newest, metered: host.metered };
      if (name === 'components.work') return { runs: JSON.parse(JSON.stringify(runs)) };
      if (name === 'components.stop') { calls.push('stop ' + a.id); return { stopping: true }; }
      if (name === 'components.provision') a = { op: 'provision', id: '*' }; else if (name === 'components.newest') a = { op: a.do, id: a.id || '*' };
      else if (name === 'components.run' && ![...all, 'install'].includes(a.op)) throw new Error('badArgs');
      calls.push(a.op + ' ' + a.id + (a.withDependants ? ' +' : ''));
      if (host.refuse) throw new Error(host.refuse);
      const at = runs.findIndex(r => r.id === a.id); if (at >= 0) runs.splice(at, 1);
      runs.push({ op: a.op, id: a.id, running: true, done: 0, last: null, code: -1, stop: false, at: '', loaded: 0, total: 0 });
      return { started: true };
    };
    const end = (id, last, row) => { Object.assign(runs.find(r => r.id === id), { running: false, stop: false, code: last && last.ok === false ? 1 : 0, last: last && { fetched: [], removed: [], why: '', ...last } }); const r = rows.find(x => x.id === id); if (row) Object.assign(r, { ops: OPS[row.state] }, row); };
    const host = { ask, rows, runs, calls, end, newest: { on: true, looked: '2026-12-16T04:00:00Z' }, metered: false };
    return host;
  };
  if (typeof module !== 'undefined') module.exports = fakeHost; else window.fakeHost = fakeHost;
})();

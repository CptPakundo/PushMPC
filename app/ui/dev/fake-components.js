// Dev only (not shipped): a made-up host for the Components page: answers as app/host/component_requests.h does, over the rows of the real
// catalogue (schema/components.json), each in the state a caller names. Used by components.html here and by tests/page_test.js.
//   fakeHost(catalogue, os, over = {id: fields of its list row}) -> {ask, rows, runs, calls, end(id, last, row)}: end = the run is over, and the list row now
(() => {
  const all = ['repair', 'reinstall', 'uninstall'], OPS = { installed: all, update: all, failed: all, removed: ['install'], absent: ['install'] };
  const fakeHost = (cat, os, over = {}) => {
    const rows = cat.components.filter(r => (((r.applies || {}).os) || ['windows']).includes(os)).map(r => {
      const x = { id: r.id, name: r.name, provision: r.provision || (r.install === 'required' ? 'required' : 'offer'), state: r.install === 'required' ? 'outside' : 'installed',
        version: '1.4.0', newer: '', files: 5, size: 98e6, neededBy: [], goes: [], comes: [], note: '', ...over[r.id] };
      return { ops: OPS[x.state] || [], ...x };
    });
    const runs = [], calls = [];
    const ask = async (name, a) => {
      if (name === 'components.list') return { rows: JSON.parse(JSON.stringify(rows)) };
      if (name === 'components.work') return { runs: JSON.parse(JSON.stringify(runs)) };
      calls.push(a.op + ' ' + a.id + (a.withDependants ? ' +' : ''));
      if (host.refuse) throw new Error(host.refuse);
      const at = runs.findIndex(r => r.id === a.id); if (at >= 0) runs.splice(at, 1);
      runs.push({ op: a.op, id: a.id, running: true, done: 0, last: null });
      return { started: true };
    };
    const end = (id, last, row) => { Object.assign(runs.find(r => r.id === id), { running: false, last: { fetched: [], removed: [], why: '', ...last } }); const r = rows.find(x => x.id === id); if (row) Object.assign(r, { ops: OPS[row.state] }, row); };
    const host = { ask, rows, runs, calls, end };
    return host;
  };
  if (typeof module !== 'undefined') module.exports = fakeHost; else window.fakeHost = fakeHost;
})();

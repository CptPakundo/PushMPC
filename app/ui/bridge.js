// Companion app: the page's side of the one message bridge (app/host/bridge.h). Bridge.ask(name, args) -> a promise of the
// reply's data; a refusal rejects with the host's error word. Without a host (a page opened in a browser) every ask rejects.
(() => {
  const V = 1;
  const ask = (name, args = {}) => (window.pmRequest ? window.pmRequest({ v: V, name, args }) : Promise.resolve({ error: 'noHost' }))
    .then(r => { if (r.ok) return r.data; throw new Error(r.error); });
  window.Bridge = { ask };
})();

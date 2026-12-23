// Companion app: the status box above every page: per player that plays a video, one sentence of what runs; the video and Auto's last change
// behind a closed fold. The players write the words (logic/status/live.h), this page only places them. pm-live = the host says one of
// them came, changed or went (app/host/main.cpp). A player that builds its filters again at a seek is gone for a moment: the box waits for it.
(() => {
  const { h, list } = typeof module !== 'undefined' ? require('./dom.js') : window.Dom;
  const P = (typeof module !== 'undefined' ? require('./pm_names.js') : window.PmNames).kProductName;
  const NONE = 'No video is playing.', WAIT = 1000;
  const clock = s => new Date(s * 1000).toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' });
  const sentence = p => p.name + (p.off ? ' plays without ' + P + ': ' + p.off + '.' : p.runs.length ? ' plays with ' + list(p.runs) + '.' : ' plays the video as it is.');
  const shape = players => { const m = players.map(p => /(\d+)x(\d+)$/.exec(p.video)).find(Boolean); return m ? m[1] / m[2] : 0; };   // width / height of the first film's picture as shown; 0 = none plays
  const details = p => [['Video', p.video], ['Auto\'s last change', p.change ? p.change + ' at ' + clock(p.changed) : 'None in this video'], ['Because', p.why]].filter(([, v]) => v);
  function render(el, players, open = new Set()) {
    el.replaceChildren(...players.flatMap(p => {
      const s = h('p', 'now-s', sentence(p)); s.setAttribute('role', 'status');
      if (p.off) return [s];
      const f = h('details', 'fold'), dl = h('dl'); f.open = open.has(p.id); f.dataset.id = p.id;
      details(p).forEach(([k, v]) => dl.append(h('dt', '', k), h('dd', '', v)));
      f.append(h('summary', '', 'Details'), dl);
      return [s, f];
    }));
    if (!players.length) { const s = h('p', 'now-s t2', NONE); s.setAttribute('role', 'status'); el.append(s); }
  }
  function block(ask, film = () => {}) {   // film: told the shape of what plays
    const el = h('section', 'card live'); el.setAttribute('aria-label', 'Now playing');
    let drawn, last = 0, wait = 0;
    const draw = players => { const now = JSON.stringify(players); if (now === drawn) return; drawn = now; film(shape(players));
      render(el, players, new Set([...el.querySelectorAll('details[open]')].map(f => f.dataset.id))); };
    async function read() {   // a later read's answer is the newer one
      const at = ++last; let players;
      try { players = (await ask('live.read')).players; } catch (e) { return; }
      if (at !== last) return;
      clearTimeout(wait);
      if (!players.length && drawn && drawn !== '[]') wait = setTimeout(() => draw([]), WAIT); else draw(players);
    }
    if (typeof window !== 'undefined') window.addEventListener('pm-live', read);
    return { el, read };
  }
  const api = { block, render, sentence, details, shape, NONE };
  if (typeof module !== 'undefined') module.exports = api; else window.Live = api;
})();

// Companion app: the status box above every page: per player that plays a video, one sentence of what runs; the video and Auto's last change
// behind a closed fold. The players write the words (logic/status/live.h), this page only places them. pm-live = the host says one of
// them came, changed or went (app/host/main.cpp). A player that builds its filters again at a seek is gone for a moment: the box waits for it.
(() => {
  const { h, list } = typeof module !== 'undefined' ? require('./dom.js') : window.Dom;
  const R = (typeof module !== 'undefined' ? require('./pm_settings.js') : window.PmSettings).rows, P = (typeof module !== 'undefined' ? require('./pm_names.js') : window.PmNames).kProductName;
  const NONE = 'No video is playing.', WAIT = 1000;
  const clock = s => new Date(s * 1000).toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' });
  const sentence = p => p.name + (p.off ? ' plays without ' + P + ': ' + p.off + '.' : p.runs.length ? ' plays with ' + list(p.runs) + '.' : ' plays the video as it is.');
  // what was switched on and does not run in this film (logic/status/lack.h): the one place of its words. The setting is called as its page calls it, but for a switch whose name is an order, and what is no setting. A reason this app does not know yet: that it does not run
  const LACK = { VrrSwitch: 'VRR for players', Engine: P + '\'s engine', NvidiaEngine: 'NVIDIA\'s engine' }, ms = v => (v < 10 ? v.toFixed(1) : Math.round(v)) + ' ms';
  const long = l => `needs ${ms(l.takes)} for each picture, and this video leaves ${ms(l.left)}`;
  const WHY = { slow: l => 'this PC ' + long(l), noCard: l => 'no graphics card here can do it; the processor ' + long(l), noLibrary: l => 'Vulkan was not found (on a Mac it comes with MoltenVK); the processor ' + long(l),
    away: () => 'it has not answered since an earlier video. It runs again once it answers, or when the player is started again',
    size: l => `the grain of a picture of ${l.takes}x${l.left} cannot be measured`,
    onCard: () => 'its pictures stay on the graphics card, and here it cannot be done there', fewPictures: () => 'the player keeps too few pictures ready for it. Installing ' + P + ' for this player again puts that right',
    screen: () => 'the screen shows no HDR now, and the player would only turn the picture back into an ordinary one. Switch HDR on in your system\'s display settings (on Linux that takes a Wayland desktop)', macScreen: () => 'this Mac\'s screen shows no HDR now. The film plays as it is', failed: () => 'it could not go on',
    oldCore: () => P + '\'s core here is older than this player\'s part of ' + P + '. Update ' + P + ' to use it',
    output: () => 'only ' + P + '\'s own video output for this player draws it, and another one shows the video',
    dolby: () => 'its colours are Dolby Vision\'s own, and only the player can show them',
    method: () => 'the engine that draws its added frames has no such step',
    refused: () => 'the graphics card\'s driver did not switch it on for this screen' };
  // what nobody switched on, and what stays on though the film does not keep up: a sentence of its own
  const name = l => LACK[l.row] || (R[l.row] || {}).label || l.row;
  const WHOLE = { stays: l => `${name(l)} stays on, as you chose it, but this PC is too slow for it and this video together: it ${long(l)}. Some pictures may be dropped; switching it off helps.`,
    noCuda: () => 'NVIDIA\'s engine cannot run: the graphics card\'s driver is there, but without its CUDA library (libcuda.so.1). Installing that part of the driver puts that right.' };
  const lacks = p => (p.off ? [] : p.lacks || []).map(l => WHOLE[l.why] ? WHOLE[l.why](l) : name(l) + ' is on, but does not run for this video' + (WHY[l.why] ? ': ' + WHY[l.why](l) : '') + '.');
  const shape = players => { const m = players.map(p => /(\d+)x(\d+)$/.exec(p.video)).find(Boolean); return m ? m[1] / m[2] : 0; };   // width / height of the first film's picture as shown; 0 = none plays
  const details = p => [['Video', p.video], ['Auto\'s last change', p.change ? p.change + ' at ' + clock(p.changed) : 'None in this video'], ['Because', p.why]].filter(([, v]) => v);
  function render(el, players, open = new Set()) {
    el.replaceChildren(...players.flatMap(p => {
      const s = h('p', 'now-s', sentence(p)); s.setAttribute('role', 'status');
      if (p.off) return [s];
      const f = h('details', 'fold'), dl = h('dl'); f.open = open.has(p.id); f.dataset.id = p.id;
      details(p).forEach(([k, v]) => dl.append(h('dt', '', k), h('dd', '', v)));
      f.append(h('summary', '', 'Details'), dl);
      return [s, ...lacks(p).map(t => h('p', 'now-s t2', t)), f];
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
  const api = { block, render, sentence, lacks, details, shape, NONE };
  if (typeof module !== 'undefined') module.exports = api; else window.Live = api;
})();

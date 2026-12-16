// Companion app: the Updates tab: the version here, what the last check said, Check now, and the user's choice (app/host/update_requests.h).
// A check's end is looked for only while the one started here runs.
(() => {
  const { h, dd, label, btn, held, redraw } = typeof module !== 'undefined' ? require('./dom.js') : window.Dom;
  const LOOK = 1000, SWITCH = [['on', 'On'], ['off', 'Off']], KIND = [['off', 'Finished versions'], ['on', 'Early versions too']];
  const when = t => t ? new Date(t).toLocaleString([], { dateStyle: 'medium', timeStyle: 'short' }) : 'Never';
  const says = m => m.running ? 'Looking for a newer version' : !m.here ? 'The updater is not installed. Run Setup again to get updates.' : m.says || 'Not checked yet.';
  function block(ask) {
    const el = h('div'), note = h('p', 'now-s'); note.setAttribute('role', 'status');
    let m, drawn, timer = 0;
    const set = async change => { try { m = await ask('updates.set', { on: m.on, early: m.early, ...change }); draw(); } catch (e) { note.textContent = 'Not saved; try again'; } };
    const check = async () => { try { await ask('updates.check'); } catch (e) { note.textContent = 'The check could not be started'; return; } await read(); };
    function fill() {
      const grid = h('div', 'hp-grid'), pair = (id, name, opts, on, tip, put) => { const f = dd(opts, on ? 'on' : 'off', tip, v => put(v === 'on')); f.sel.id = id; grid.append(label('hp-name', name, f), f); };
      const fact = (name, v) => grid.append(h('span', 'hp-name', name), h('span', 't2', v));
      fact('Version', m.installed || 'Not known yet'); if (m.available) fact('Newer version', m.available); fact('Last check', when(m.checked));
      pair('u-on', 'Automatic updates', SWITCH, m.on, 'Looks for a newer version once a day while a video plays or this window is open, and installs it when no player is open. A version that does not work here is taken back.', on => set({ on }));
      pair('u-early', 'Versions', KIND, m.early, 'Early versions have new features first and are tested less.', early => set({ early }));
      const b = btn('btn', 'Check now', m.here ? 'Looks for a newer version now.' : 'The updater is not installed.', check, !m.here || m.running); b.id = 'u-check';
      note.textContent = says(m); el.replaceChildren(note, grid, b);
    }
    function draw() { const now = JSON.stringify(m); if (now === drawn) return; if (held(el)) return void setTimeout(draw, LOOK / 10); drawn = now; redraw(el, fill); }
    async function read() {
      try { m = await ask('updates.read'); } catch (e) { drawn = undefined; el.replaceChildren(h('span', 'hp-note', 'Updates could not be read')); return; }
      draw(); clearTimeout(timer); if (m.running) timer = setTimeout(read, LOOK);
    }
    return { el, read };
  }
  const api = { block, says, when };
  if (typeof module !== 'undefined') module.exports = api; else window.Updates = api;
})();

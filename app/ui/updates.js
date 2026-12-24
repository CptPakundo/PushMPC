// Companion app: the Updates card: the version here, what the last check said, Check now, and the user's choice (app/host/update_requests.h).
// A check's end is looked for only while the one started here runs. The parts' newer versions are looked for with it; what was found stands with the Components, here only how many.
(() => {
  const { h, dd, label, btn, held, redraw } = typeof module !== 'undefined' ? require('./dom.js') : window.Dom;
  const LOOK = 1000, SWITCH = [['on', 'On'], ['off', 'Off']], KIND = [['off', 'Finished versions'], ['on', 'Early versions too']];
  const when = t => t ? new Date(t).toLocaleString([], { dateStyle: 'medium', timeStyle: 'short' }) : 'Never';
  const says = m => m.installing ? 'Installing the newer version' : m.running ? 'Looking for a newer version' : !m.here ? 'The updater is not installed. Run Setup again to get updates.' : m.says || 'Not checked yet.';
  function block(ask) {
    const el = h('div'), note = h('p', 'now-s'); note.setAttribute('role', 'status');
    let m, parts, drawn, timer = 0;
    const set = async change => { try { m = await ask('updates.set', { on: m.on, early: m.early, ...change }); draw(); } catch (e) { note.textContent = 'Not saved; try again'; } };
    const check = async () => { try { await ask('updates.check'); } catch (e) { note.textContent = 'The check could not be started'; return; } if (!parts || parts.on) await ask('components.newest', { do: 'look' }).catch(() => {}); await read(); };
    const install = async () => { try { await ask('updates.install'); } catch (e) { note.textContent = 'It could not be started'; return; } await read(); };
    function fill() {
      const grid = h('div', 'hp-grid'), pair = (id, name, opts, on, tip, put) => { const f = dd(opts, on ? 'on' : 'off', tip, v => put(v === 'on')); f.sel.id = id; grid.append(label('hp-name', name, f), f); };
      const fact = (name, v) => grid.append(h('span', 'hp-name', name), h('span', 't2', v));
      fact('Version', m.installed || 'Not known yet'); if (m.available) fact('Newer version', m.available); if (parts) fact('Parts', parts.says); if (m.checked !== undefined) fact('Last check', when(m.checked));   // where the updater runs only when asked, there is no last check and no choice
      if (m.on !== undefined) pair('u-on', 'Automatic updates', SWITCH, m.on, 'Looks for a newer version once a day while a video plays or this window is open, and installs it when no player is open. A version that does not work here is taken back.', on => set({ on }));
      if (m.early !== undefined) pair('u-early', 'Versions', KIND, m.early, 'Early versions have new features first and are tested less.', early => set({ early }));
      const b = btn('btn', 'Check now', m.here ? 'Looks for a newer version now.' : 'The updater is not installed.', check, !m.here || m.running); b.id = 'u-check';
      note.textContent = says(m); const row = h('div', 'hp-ask'); if (m.install) { const i = btn('btn', 'Update now', 'Installs the newer version. Close your players first.', install); i.id = 'u-install'; row.append(i); }
      row.append(b); el.replaceChildren(note, grid, row);
    }
    function draw() { const now = JSON.stringify([m, parts]); if (now === drawn) return; if (held(el)) return void setTimeout(draw, LOOK / 10); drawn = now; redraw(el, fill); }
    async function read() {
      try { m = await ask('updates.read'); } catch (e) { drawn = undefined; el.replaceChildren(h('span', 'hp-note', 'Updates could not be read')); return; }
      try {
        const l = await ask('components.list'), n = l.rows.filter(r => r.found).length, w = (await ask('components.work')).runs.some(r => r.op === 'look' && r.running);
        parts = l.newest && { on: l.newest.on, says: !l.newest.on ? 'Tested versions' : n ? n + (n > 1 ? ' newer versions: ' : ' newer version: ') + 'see Components below' : l.newest.looked ? 'Up to date' : 'Not checked yet' };
        m = { ...m, running: m.running || w };
      } catch (e) { parts = null; }
      draw(); clearTimeout(timer); if (m.running) timer = setTimeout(read, LOOK);
    }
    return { el, read };
  }
  const api = { block, says, when };
  if (typeof module !== 'undefined') module.exports = api; else window.Updates = api;
})();

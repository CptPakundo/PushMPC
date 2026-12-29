// Companion app: the Help card: is every part in order, the diagnostics for a bug report, the logs, and the way back to the defaults
// (app/host/help_requests.h). Each answer stands in the one line below the buttons.
(() => {
  const { h, btn, list } = typeof module !== 'undefined' ? require('./dom.js') : window.Dom;
  const END = ' could not be done; try again.';
  function block(ask, has = () => true) {   // has(request): the host of this system serves it
    const el = h('div'), row = h('div', 'hp-ask'), note = h('p', 'now-s'); note.setAttribute('role', 'status');
    const act = (id, name, tip, run) => { const b = btn('btn', name, tip, async () => { try { note.textContent = await run(); } catch (e) { note.textContent = name + END; } }); b.id = id; return b; };
    const setup = async () => { const bad = (await ask('components.list')).rows.filter(r => r.state === 'failed').map(r => r.name);
      return bad.length ? list(bad) + (bad.length > 1 ? ' need' : ' needs') + ' a repair: see Components below.' : 'Every installed part is in order.'; };
    const copy = async () => (await ask('help.copy')).copied ? 'Copied, and kept in the log folder. Your name, folders and video names are left out.' : 'Kept in the log folder; the clipboard was in use.';
    const defaults = async () => { const n = (await ask('help.defaults')).changed; menu(); return n ? 'All settings are at their defaults.' : 'All settings were at their defaults already.'; };
    const back = btn('btn', 'Restore defaults', 'Puts every setting on these pages back to its default.', sure), no = btn('btn', 'Cancel', '', () => { note.textContent = ''; menu(); back.focus(); });
    back.id = 'h-back'; no.id = 'h-no';
    function menu() {
      row.replaceChildren(...[has('components.list') && act('h-setup', 'Check my setup', 'Looks whether an installed part is damaged.', setup), has('help.copy') && act('h-copy', 'Copy diagnostics', 'For a bug report: versions, graphics card, screens, settings and the newest log.', copy),
        has('help.logs') && act('h-logs', 'Open the log folder', 'Shows the logs in the file manager.', async () => (await ask('help.logs')).opened ? '' : 'The folder could not be opened.'),
        has('help.defaults') && back].filter(Boolean));
    }
    function sure() {
      note.textContent = 'Every setting goes back to its default. Presets and parts stay.';
      row.replaceChildren(act('h-yes', 'Restore defaults', '', defaults), no); no.focus();
    }
    let drawn; el.append(row, note);
    return { el, read: async () => { if (!drawn) { drawn = true; menu(); } } };
  }
  const api = { block };
  if (typeof module !== 'undefined') module.exports = api; else window.Help = api;
})();

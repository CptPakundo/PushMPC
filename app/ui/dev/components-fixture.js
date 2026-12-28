// Dev only (not shipped): app.html's host: the made-up Components answers, the schema's own presets (window.user = the user's, window.facts = this PC's), and for the other tabs a settings table of bare rows.
(async () => {
  const cat = await (await fetch('../../../schema/components.json')).json(), host = window.host = fakeHost(cat, window.os || 'windows', window.over);
  const players = window.players = fakePlayers(await (await fetch('../../../schema/players.json')).json(), window.playersOs || 'win', window.overPlayers, host.runs);
  const settings = Object.keys(PmSettings.rows).map(key => ({ key, label: key, tip: '', words: ['Auto'], value: 'Auto', default: 'Auto' }));
  const screens = { mode: 'off', error: null, screens: [], giveBack: { saved: false, state: 'idle', failedScreens: [] } };
  const get = f => fetch(f).then(r => r.json()), A = '../../../schema/auto/', [types, state, ...built] = await Promise.all([A + 'types.json', 'host-state.json', ...['visuals', 'smoothness', 'auto-all'].map(p => A + 'policy/' + p + '.json')].map(get));
  const auto = window.auto = fakePolicy(types, built, { ...state, ...(window.facts ? { facts: window.facts } : {}) }, window.user || []); if (window.user) auto.runs = window.user[0].id;
  window.pmRequest = m => (m.name === 'settings.read' ? Promise.resolve({ settings }) : m.name === 'requests.list' ? Promise.resolve(['players.list', 'components.list', 'updates.read', 'help.copy']) : m.name === 'live.read' ? Promise.resolve({ players: window.playing || [] }) : m.name === 'updates.read' ? Promise.resolve({ here: true, running: false, on: true, early: false, installed: '1.0.0', available: '', checked: '2026-12-16T04:00:00Z', says: PmNames.kProductName + ' 1.0.0 is up to date.', ...window.updates }) : m.name === 'hdrpin.read' ? Promise.resolve(screens) : m.name.startsWith('policy.') || m.name === 'settings.write' && m.args.key === 'AutoPreset' ? auto.ask(m.name, m.args) : (m.name.startsWith('players.') ? players : host).ask(m.name, m.args))
    .then(data => ({ ok: true, data }), e => ({ ok: false, error: e.message }));
  const app = document.createElement('script'); app.src = '../app.js'; document.body.append(app);
  const on = window.tab || 'updates', tab = () => { const t = document.getElementById('t-' + on); t && document.querySelector(`#p-${on} .part, #p-${on} .hp-note, #p-${on} .row, #p-${on} .now-s`) ? t.click() : requestAnimationFrame(tab); }; tab();
})();

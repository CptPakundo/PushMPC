// Companion app: what a setting's value says in words, whether another setting leaves it without effect, and the few words the overview has
// for a page of settings (app.js draws them). s = a row of the host's table (settings.read; says = the words of a block for it, quiet = another row's words tell of it), at(key) = such a row or nothing. Pure; runs in node.
(() => {
  const R = (typeof module !== 'undefined' ? require('./pm_settings.js') : window.PmSettings).rows;
  const SHOWN = 2;   // settings set by hand that a page's line names; the rest is counted there and named in the tooltip
  const word = (s, w) => (R[s.key].say || {})[w] || (s.texts || {})[w] || w;
  const value = s => s.says ? s.says(s.value) : s.words.includes(s.value) ? word(s, s.value) : s.value + (R[s.key].unit || '');
  const byHand = s => s.value !== s.default;
  // for a tooltip: that s is set by hand and what it would be otherwise ('' = it is not)
  const hand = s => byHand(s) ? ' Set by hand' + (s.words.includes(s.default) ? '; the default is ' + word(s, s.default) : '') + '.' : '';
  // the first setting that leaves s without effect now
  const stops = (s, at) => { const n = (R[s.key].needs || []).find(n => { const p = at(n.key), l = p && n.unless && n.unless[p.value], u = l && at(l.key); return p && (n.is ? !n.is.includes(p.value) : n.not.includes(p.value)) && !(u && l.is.includes(u.value)); }); return n && at(n.key); };
  // page = one of PmSettings.tabs -> {text, tip}: its own settings (says), then what else is set by hand and has an effect
  const page = (p, at) => {
    const all = p.cards.flatMap(c => c.rows).flatMap(r => typeof r === 'string' ? r : r.holds || []).map(at).filter(s => s && !s.quiet), named = s => s.label + ': ' + value(s);
    const own = p.says.map(at).filter(Boolean), set = all.filter(s => !own.includes(s) && byHand(s)), idle = s => s.shut || stops(s, at);
    const works = set.filter(s => !idle(s)).map(named), still = set.filter(idle).map(named), more = works.length - SHOWN;
    return { text: [...own.map(s => p.says.length > 1 ? named(s) : value(s)), ...works.slice(0, SHOWN), ...(more > 0 ? [more + ' more'] : [])].join(' \u00b7 '),
      tip: 'Opens ' + p.label + '.' + (works.length ? ' Set by hand: ' + works.join(', ') + '.' : '') + (still.length ? ' Set by hand, without effect now: ' + still.join(', ') + '.' : '') + (set.length || own.some(byHand) ? '' : ' Nothing there is set by hand.') };
  };
  const api = { word, value, byHand, hand, stops, page };
  if (typeof module !== 'undefined') module.exports = api; else window.Says = api;
})();

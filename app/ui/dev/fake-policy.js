// Dev only (not shipped): a made-up host of the Auto presets (app/host/policy_requests.h): policy.read / save / remove and the stored pick, over the
// schema's own files. tests/page_test.js and the dev page draw from it. host.files = the user's presets by id (text, as a save sends it),
// host.calls = what was asked, host.refuse = {name: sentence} refuses that request with the sentence, host.runs = the stored pick ('' = none).
((root) => {
  const fakePolicy = (types, built, state, user = []) => {
    const files = new Map(user.map(p => [p.id, JSON.stringify(p)])), all = () => [...built, ...[...files.values()].map(t => JSON.parse(t))], at = id => all().find(p => p.id === id);
    const on = p => p.readOnly || !at(p.basedOn) ? p.id : p.basedOn, base = p => p.readOnly ? p.id : base(at(p.basedOn) || at(types.defaultPolicy));
    const place = p => p.menuOrder === undefined ? types.defaultMenuOrder : p.menuOrder;
    const host = { files, calls: [], refuse: {}, runs: '', ask: async (name, args) => {
      host.calls.push([name, ...(args && (args.id || args.value) ? [args.id || args.value] : args && args.policy ? [JSON.parse(args.policy).id] : [])].join(' '));
      const no = host.refuse[name]; if (no && name === 'settings.write') throw new Error(no); if (no) return { id: '', error: no };
      if (name === 'policy.save') { files.set(JSON.parse(args.policy).id, args.policy); return { id: JSON.parse(args.policy).id, error: null }; }
      if (name === 'policy.remove') { files.delete(args.id); return { id: args.id, error: null }; }
      if (name === 'settings.write') { if (args.value && !at(args.value)) throw new Error('badArgs'); host.runs = args.value; return { value: args.value }; }
      if (name !== 'policy.read') throw new Error('unknownRequest');
      return JSON.parse(JSON.stringify({ types, pick: host.runs, noPick: 'Auto (' + at(types.defaultPolicy).name + ')', runs: host.runs || types.defaultPolicy, default: types.defaultPolicy, state, presets: all().sort((a, b) => place(a) - place(b)).map(p => ({ id: p.id, name: p.name, user: !p.readOnly, listed: p.listed !== false, policy: p, on: on(p), base: base(p) })) }));
    } };
    return host;
  };
  if (typeof module !== 'undefined') module.exports = fakePolicy; else root.fakePolicy = fakePolicy;
})(typeof window !== 'undefined' ? window : globalThis);

// Dev only (not shipped): draws the row component from a policy-shaped segment list with stand-in evaluator figures.
// Types are a trimmed copy of schema/auto/types.json (feat/auto-policy); labels/levels as the evaluator would pass them.
(() => {
  const T = (id, kind, onScreen, label, tip, levels) => ({ id, kind, onScreen, label, tip,
    impls: kind === 'choice' ? levels.map(p => ({ provider: p })) : [{ provider: 'x', levels: levels ? levels.map(l => ({ id: l })) : 'context' }] });
  const types = [
    T('fg.on', 'ordinal', 'frameRate', 'Frame generation', 'Generated frames between the video\'s own frames. Turning it off is the last step.', ['on', 'off']),
    T('fg.multiplier', 'ordinal', 'frameRate', 'Extra frames', 'How many frames are generated per video frame.'),
    T('fg.quality', 'ordinal', 'picture', 'Frame generation quality', 'Quality of the generated frames.', ['high', 'medium', 'low']),
    T('fg.method', 'choice', 'picture', 'Frame generation engine', 'Which engine makes the generated frames.', ['nvidia.vfg', 'amd.fsrfg']),
    T('lineart.hold', 'ordinal', 'picture', 'Line art and sign hold', 'Keeps drawn lines and on-screen text steady in generated frames.', ['on', 'off']),
    T('guard.flow', 'ordinal', 'picture', 'Scene-cut guard', 'Extra motion check around scene cuts.', ['on', 'off']),
    T('upscale.level', 'ordinal', 'picture', 'Upscaler level', 'How much work the upscaler puts in.', ['4', '3', '2', '1']),
    T('upscale.anime', 'ordinal', 'picture', 'Drawn-video upscaler', 'The upscaler made for drawn videos.', ['on', 'off']),
    T('nr.size', 'ordinal', 'picture', 'Neural rendering size', 'The size neural rendering works at.', ['native', '5', 'realtime']),
    T('deband', 'ordinal', 'picture', 'Deband', 'Smooths colour banding.', ['on', 'off'])];
  const down = [{ step: 'upscale.level', from: 0, to: 1 }, { block: 'deband' }, { step: 'upscale.level', from: 1, to: 2 },
    { step: 'upscale.level', from: 2, to: 3 }, { block: 'upscale.anime' }, { block: 'nr.size' }, { auto: ['guard.flow', 'lineart.hold'] },
    { step: 'fg.quality', from: 0, to: 1 }, { step: 'fg.quality', from: 1, to: 2 }, { block: 'fg.method' }, { block: 'fg.multiplier' }, { block: 'fg.on' }];
  const c = (ms, measured) => ({ ms, measured });
  const state = { levels: { 'fg.multiplier': ['4x', '3x', '2x'], 'fg.method': ['RTX', 'FSR'] },
    cost: { 'upscale.level': [c(0.2, 1), c(0.15, 1), c(0.15, 1)], deband: [c(0.05, 1)], 'upscale.anime': [c(0.3, 1)],
      'guard.flow': [c(0.05, 1)], 'lineart.hold': [c(0.1, 0)], 'fg.quality': [c(0.4, 1), c(0.2, 0)], 'fg.method': [c(0.5, 0)],
      'fg.multiplier': [c(0.6, 1), c(0.5, 1)], 'fg.on': [c(1.1, 1)] },
    marks: { justChanged: 1, next: 2 }, now: { 'fg.quality': 0 },
    locked: { 'nr.size': 'The neural rendering preset keeps its size.' } };
  const init = () => {
    const el = document.getElementById('rows');
    el._rows = { open: new Set(['fg.quality@7']), sel: 'fg.quality@7' };
    Rows.render(el, { types, down, limits: [], avoidVisible: true, state, onChange: () => {} });
  };
  init();   // loaded right after #rows, so the layout is final before the focused control shows its tooltip
})();

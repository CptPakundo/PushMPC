// FlyHigh (github.com/getflyhigh/flyhigh-engine) as an engine of ours. Nothing else in the extension knows its name or its files; another engine is another file with the same few calls:
//   open(base)  -> engine { name, device, lost: a promise, film({ width, height, fps, times, made: how many made pictures may wait }), close() }
//   film        -> { place(used): a free picture or null, texture(picture), pair(picture, pts): { ready, judged: a promise of 'motion' | 'cut' | 'hold' }, between(t, used): a picture or null,
//                    forget(): another place in the film, report(), close() }
// `used` is the set of pictures that must not be written over. An engine that works on the compressed video (NVIDIA's, through our app) has no single pictures: it is a second way beside inpage.js, not a second file like this one.
const INPUTS = 6;   // the pair, the one on screen, one waiting to be shown, and one each for a late call and a hole

/** One movement, a cut, or a repeat? FlyHigh's own word, and where it says movement its own figures once more: it takes a change for a cut only when the pairs of the last second were calmer,
 *  so the second cut within about a second passed as a movement (22 of 45 in a montage). mean: how much changed, lost: the share of the picture's places found nowhere in the other one.
 *  Four minutes of a public film (Tears of Steel): its 42 cuts have a mean of 0.155 and a lost of 0.679 at least; of 5717 other pairs these two limits hold 9, flashes among them */
export const SEEN = { mean: .06, lost: .6 };
export const verdict = v => v.busy ? null : v.kind === 'motion' && v.mean > SEEN.mean && v.lost >= SEEN.lost ? 'cut' : v.kind;

export async function open(base = new URL('./engine/', import.meta.url)) {
  const fh = await import(new URL('flyhigh_web.js', base).href); await fh.default({ module_or_path: new URL('flyhigh_web_bg.wasm', base) });
  const text = f => fetch(new URL(f, base)).then(r => r.text()), bytes = f => fetch(new URL(f, base)).then(r => r.arrayBuffer());
  const engine = await fh.FhEngine.create({}), device = engine.device(), [graph, manifest, weights] = await Promise.all([text('graph.json'), text('flyhighfg.json'), bytes('flyhighfg.bin')]);
  const model = engine.loadModel(graph, manifest, new Uint8Array(weights));
  return { name: 'FlyHigh', version: fh.version(), device, lost: device.lost, film: o => film(engine, model, device, o), close() { try { model.free(); engine.free(); } finally { device.destroy(); } } };
}

async function film(engine, model, device, { width, height, fps, times, made: outputs }) {
  // what Framegen's "Balanced" asks for on a large card, tried in the user's Chrome; the engine takes the most precise stage that fits the card
  const stream = engine.stream(model, { width, height, repair: 1, render: 'bicubic', staticProtection: true, fastRender: true, linearT: true, preciseMotion: 'auto', sourceFps: fps, factor: Math.max(2, times) }, { mode: 'realtime', inputs: INPUTS, outputs });
  try { stream.warmUp(); await device.queue.onSubmittedWorkDone(); await stream.settlePrecise(); await device.queue.onSubmittedWorkDone(); } catch (e) { stream.free(); throw e; }
  const own = [], out = Array.from({ length: outputs }, (_, slot) => ({ slot, made: true })); let last = null, ready = false, open = true;
  return {
    texture: p => p.made ? stream.outputTexture(p.slot) : stream.inputTexture(p.slot),
    place(used) {
      const busy = [...used].filter(p => !p.made).map(p => p.slot); if (last && !busy.includes(last.slot)) busy.push(last.slot); if (busy.length >= INPUTS) return null;
      const slot = stream.nextInput(busy); return Number.isInteger(slot) && slot >= 0 && !busy.includes(slot) ? own[slot] ||= { slot, made: false } : null;
    },
    pair(picture, pts) {
      // the verdict is read back from the card, so it is asked for before the heavier work is queued; "busy" is no verdict
      const judged = last ? stream.classify(last.slot, picture.slot).then(verdict, () => null) : Promise.resolve(null);
      ready = !!stream.push(picture.slot, pts).ready && !!last; last = picture; return { ready, judged };
    },
    between(t, used) { const free = ready && out.find(p => !used.has(p)); return free && stream.generate(t, free.slot) ? free : null; },
    forget() { stream.reset(); last = null; ready = false; },
    report() { const r = stream.report(); return { model: r.model, precise: r.precise_motion, iterations: r.precise_iterations, k: r.k, dropped: r.dropped }; },
    async close() { if (!open) return; open = false; try { await device.queue.onSubmittedWorkDone(); } finally { stream.free(); } },
  };
}

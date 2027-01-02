// The video's pictures: each one once, numbered by the film's own time, as a texture. Count is pure (tests/unit/browser_route_test.js).

/** Numbers the pictures and finds their rate. Sites cut the times to whole milliseconds and the browser leaves pictures out, so the rate comes from a stretch of film, never from one step. */
export class Count {
  constructor() { this.restart(); this.interval = NaN; }
  restart() { this.times = []; this.index = -1; this.odd = []; this.last = NaN; }
  get fps() { return 1000 / this.interval; }
  /** -> { index, gap: 1 = the one after the last, 0 = another place in the film, state: 'measuring' | 'sure' | 'uneven' } */
  picture(ms) {
    const d = ms - this.last; this.last = ms; if (d === 0) return null;
    const sure = Number.isFinite(this.interval); if (!(d > 0 && d < 1000)) { const keep = this.interval; this.restart(); this.last = ms; this.times = [ms]; this.index = 0; this.interval = keep; return { index: 0, gap: 0, state: sure ? 'sure' : 'measuring' }; }
    if (!sure) { this.times.push(ms); return { index: 0, gap: 0, state: this.measure() }; }
    const n = d / this.interval, gap = Math.max(1, Math.round(n)); this.index += gap; this.odd.push(Math.abs(n - gap) > .25 && Math.abs(n - gap) * this.interval > 2); if (this.odd.length > 40) this.odd.shift();
    if (this.odd.length >= 20 && this.odd.filter(Boolean).length > this.odd.length * .3) { this.restart(); this.interval = NaN; this.last = ms; this.times = [ms]; return { index: 0, gap: 0, state: 'measuring' }; }
    return { index: this.index, gap, state: 'sure' };
  }
  measure() {
    const t = this.times, span = t[t.length - 1] - t[0]; if (t.length < 12 || span < 600) return 'measuring';
    const d = t.slice(1).map((x, i) => x - t[i]), one = [...d].sort((a, b) => a - b)[Math.floor(d.length * .2)], whole = d.map(x => Math.max(1, Math.round(x / one))), interval = span / whole.reduce((a, b) => a + b, 0);
    if (d.filter((x, i) => Math.abs(x - whole[i] * interval) > Math.max(2, interval * .25)).length > d.length * .2) { t.splice(0, t.length >> 1); return 'uneven'; }
    this.interval = interval; this.index = 0; return 'sure';
  }
}

// ---- the page
/** calls on(now, { pts, when, seen: how many the browser has shown by now, width, height }) for each new picture of the video; pts and when in ms of the PC's clock at the speed it is played */
export function follow(video, on) {
  let id = 0, alive = true; const next = () => { id = video.requestVideoFrameCallback(call); }, call = (now, m) => { if (!alive) return; next(); on(now, { pts: m.mediaTime * 1000 / (video.playbackRate || 1), when: m.expectedDisplayTime, seen: m.presentedFrames, width: m.width, height: m.height }); };
  next(); return () => { alive = false; video.cancelVideoFrameCallback(id); };
}
/** how the picture's light is coded ('pq' and 'hlg' are HDR); null: the browser does not let it be read. Copies nothing */
export function transferOf(video) { try { const f = new VideoFrame(video), t = f.colorSpace.transfer || ''; f.close(); return t; } catch (e) { return e.name === 'SecurityError' ? null : ''; } }

const COPY = `@group(0) @binding(0) var t: texture_external; @group(0) @binding(1) var s: sampler;
struct V { @builtin(position) p: vec4f, @location(0) uv: vec2f }
@vertex fn vs(@builtin(vertex_index) i: u32) -> V { let q = vec2f(f32(i & 1u) * 2.0, f32(i >> 1u) * 2.0); return V(vec4f(q.x * 2.0 - 1.0, 1.0 - q.y * 2.0, 0.0, 1.0), q); }
@fragment fn fs(v: V) -> @location(0) vec4f { return vec4f(textureSampleBaseClampToEdge(t, s, v.uv).rgb, 1.0); }`;
export const SHADERS = { COPY };
/** the video's present picture into a texture of its size */
export class Taker {
  constructor(device) {
    this.device = device; this.sampler = device.createSampler({ magFilter: 'linear', minFilter: 'linear' }); const module = device.createShaderModule({ code: COPY });
    this.pipe = device.createRenderPipeline({ layout: 'auto', vertex: { module, entryPoint: 'vs' }, fragment: { module, entryPoint: 'fs', targets: [{ format: 'rgba8unorm' }] } });
  }
  write(video, texture) {
    const d = this.device, group = d.createBindGroup({ layout: this.pipe.getBindGroupLayout(0), entries: [{ binding: 0, resource: d.importExternalTexture({ source: video }) }, { binding: 1, resource: this.sampler }] });
    const e = d.createCommandEncoder(), p = e.beginRenderPass({ colorAttachments: [{ view: texture.createView(), loadOp: 'clear', storeOp: 'store' }] }); p.setPipeline(this.pipe); p.setBindGroup(0, group); p.draw(3); p.end(); d.queue.submit([e.finish()]);
  }
}

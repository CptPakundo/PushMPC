// The picture over the video: a canvas of ours right behind it in the page, so it lies over the video and under everything the site draws (controls, captions). placing() is pure.
import { WAYS, wayFor } from './enlarge.js';

// On a full PC the browser may leave the whole page without a turn for seconds (five were recorded) while it plays the plain video on by itself. Then nothing of ours could take the canvas away,
// so it goes by itself: an animation that the browser's own drawing runs without the page makes it clear after this many ms, and every picture of ours winds it up again
const STALE = 300, WIND = 80;

/** Where the video's picture lies inside its box, and which part of it is seen: what the browser does for object-fit. all in the box's own pixels */
export function placing(width, height, pw, ph, fit = 'contain', pos = [.5, .5]) {
  if (fit === 'fill') return { left: 0, top: 0, width, height, src: [0, 0, pw, ph] };
  const contain = Math.min(width / pw, height / ph), scale = fit === 'cover' ? Math.max(width / pw, height / ph) : fit === 'none' ? 1 : fit === 'scale-down' ? Math.min(1, contain) : contain;
  const w = pw * scale, h = ph * scale, x = (width - w) * pos[0], y = (height - h) * pos[1], left = Math.max(0, x), top = Math.max(0, y), right = Math.min(width, x + w), bottom = Math.min(height, y + h);
  return { left, top, width: right - left, height: bottom - top, src: [(left - x) / scale, (top - y) / scale, (right - left) / scale, (bottom - top) / scale] };
}

// ---- the page
export class Screen {
  constructor(device, video, way = 'plain') {
    this.device = device; this.video = video; this.way = way; this.pipes = {}; this.groups = new Map(); this.picture = null; this.on = false; this.box = '';
    const c = this.canvas = document.createElement('canvas'); Object.assign(c.style, { position: 'absolute', margin: 0, padding: 0, border: 0, pointerEvents: 'none', visibility: 'hidden' }); c.setAttribute('aria-hidden', 'true');
    this.format = navigator.gpu.getPreferredCanvasFormat(); this.context = c.getContext('webgpu'); this.context.configure({ device, format: this.format, alphaMode: 'opaque' });
    this.sampler = device.createSampler({ magFilter: 'linear', minFilter: 'linear' }); this.sizes = device.createBuffer({ size: 32, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST }); video.after(c);
    this.life = c.animate([{ opacity: 1 }, { opacity: 1, offset: .99 }, { opacity: 0 }], { duration: STALE, fill: 'forwards' }); this.life.pause(); this.wound = 0;
    this.sized = new ResizeObserver(() => this.fit()); this.sized.observe(video);   // called before the page is painted, so the canvas never lags behind the box
  }
  pipe(way) {
    if (this.pipes[way]) return this.pipes[way]; const d = this.device, module = d.createShaderModule({ code: WAYS[way].code });
    return this.pipes[way] = d.createRenderPipeline({ layout: 'auto', vertex: { module, entryPoint: 'vs' }, fragment: { module, entryPoint: 'fs', targets: [{ format: this.format }] }, primitive: { topology: 'triangle-list' } });
  }
  /** lays the canvas where the picture is now. A size change empties a canvas, so the picture is drawn again in the same turn */
  fit(pw = this.video.videoWidth, ph = this.video.videoHeight) {
    const v = this.video, c = this.canvas; if (!pw || !v.isConnected) return; if (c.previousSibling !== v) v.after(c);
    const s = getComputedStyle(v), pos = s.objectPosition.split(' ').map(x => x.endsWith('%') ? parseFloat(x) / 100 : .5), p = placing(v.offsetWidth, v.offsetHeight, pw, ph, s.objectFit, pos), r = devicePixelRatio;
    const w = Math.max(1, Math.round(p.width * r)), h = Math.max(1, Math.round(p.height * r)), box = [v.offsetLeft + p.left, v.offsetTop + p.top, p.width, p.height, w, h, s.transform, s.transformOrigin, s.zIndex, ...p.src].join(); if (box === this.box) return;
    this.box = box; Object.assign(c.style, { left: v.offsetLeft + p.left + 'px', top: v.offsetTop + p.top + 'px', width: p.width + 'px', height: p.height + 'px', transform: s.transform, transformOrigin: s.transformOrigin, zIndex: s.zIndex });
    if (c.width !== w || c.height !== h) { c.width = w; c.height = h; } this.src = p.src; this.device.queue.writeBuffer(this.sizes, 0, new Float32Array([...p.src, w, h, 0, 0])); if (this.on && this.picture) this.draw(this.picture);
  }
  get used() { return this.src ? wayFor(this.way, this.src[3], this.canvas.height) : 'plain'; }
  draw(texture) {
    this.picture = texture; const d = this.device, pipe = this.pipe(this.used), key = this.used; let g = this.groups.get(texture);
    if (!g || g.key !== key) { g = { key, group: d.createBindGroup({ layout: pipe.getBindGroupLayout(0), entries: [{ binding: 0, resource: { buffer: this.sizes } }, { binding: 1, resource: texture.createView() }, { binding: 2, resource: this.sampler }] }) }; this.groups.set(texture, g); }
    const e = d.createCommandEncoder(), p = e.beginRenderPass({ colorAttachments: [{ view: this.context.getCurrentTexture().createView(), loadOp: 'clear', storeOp: 'store' }] }); p.setPipeline(pipe); p.setBindGroup(0, g.group); p.draw(3); p.end(); d.queue.submit([e.finish()]);
  }
  /** seen from the first picture on, never before one is drawn */
  show(texture, now = 0) { this.draw(texture); if (!(now - this.wound < WIND)) { this.wound = now; this.life.currentTime = 0; if (this.life.playState === 'paused') this.life.play(); } if (!this.on) { this.on = true; this.canvas.style.visibility = ''; } }
  /** the video is paused: our picture stays as long as it does */
  still() { this.life.pause(); this.life.currentTime = 0; this.wound = 0; }
  /** the plain video is there again at once: it played on behind us all the time */
  hide() { this.on = false; this.picture = null; this.canvas.style.visibility = 'hidden'; }
  /** the engine's pictures are gone, so are our handles of them */
  forget() { this.groups.clear(); this.picture = null; }
  close() { this.sized.disconnect(); this.life.cancel(); this.hide(); this.forget(); this.canvas.remove(); this.context.unconfigure(); this.sizes.destroy(); }
}

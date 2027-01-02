// An engine that makes no pictures (the calls: flyhigh.js): for a video that is only enlarged. Its pictures are textures of our own.
export async function open() {
  const card = await navigator.gpu.requestAdapter({ powerPreference: 'high-performance' }), device = await card.requestDevice();
  return { name: '', version: '', device, lost: device.lost, close() { device.destroy(); }, async film({ width, height }) {
    const all = Array.from({ length: 4 }, () => ({ texture: device.createTexture({ size: [width, height], format: 'rgba8unorm', usage: GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.TEXTURE_BINDING }) })); let last = null;
    return { texture: p => p.texture, place: used => all.find(p => p !== last && !used.has(p)) || null, pair(p) { last = p; return { ready: false, judged: Promise.resolve(null) }; }, between: () => null, forget() {}, report: () => ({}), async close() { for (const p of all) p.texture.destroy(); } };
  } };
}

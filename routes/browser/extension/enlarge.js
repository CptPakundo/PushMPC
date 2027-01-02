// How a picture gets from its own size to the size it is seen at: the ONE table of ways. A better one (ArtCNN for drawn films) is another row here and another word in the options.
// Each row is a fragment program `at(p)`: the colour of screen place p. src: where the picture lies in its texture (left, top, width, height), out: the size on screen.
const HEAD = `struct Sizes { src: vec4f, out: vec4f } @group(0) @binding(0) var<uniform> z: Sizes; @group(0) @binding(1) var t: texture_2d<f32>; @group(0) @binding(2) var s: sampler;
@vertex fn vs(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f { return vec4f(f32(i & 1u) * 4.0 - 1.0, f32(i >> 1u) * 4.0 - 1.0, 0.0, 1.0); }
@fragment fn fs(@builtin(position) p: vec4f) -> @location(0) vec4f { return vec4f(at(p.xy), 1.0); }
`;
// the browser's own way: the four nearest pixels. Made smaller, four looks a picture's pixel, so that fine lines don't flicker
const plain = `fn tap(p: vec2f) -> vec3f { return textureSampleLevel(t, s, (z.src.xy + p * z.src.zw / z.out.xy) / vec2f(textureDimensions(t)), 0.0).rgb; }
fn at(p: vec2f) -> vec3f { if (z.src.z <= z.out.x) { return tap(p); } let o = 0.25; return (tap(p + vec2f(-o, -o)) + tap(p + vec2f(o, -o)) + tap(p + vec2f(-o, o)) + tap(p + vec2f(o, o))) * 0.25; }`;
// AMD FidelityFX Super Resolution 1, EASU: ffx_fsr1.h of the FidelityFX SDK 1.1.4, Copyright (C) 2024 Advanced Micro Devices, Inc., MIT, written as WGSL; the players' engine runs the same one (engines/gpu/shaders/easu.comp)
const fsr = `var<private> dir: vec2f; var<private> len: f32; var<private> sum: vec4f;
fn rcp(x: f32) -> f32 { return bitcast<f32>(0x7ef07ebbu - bitcast<u32>(x)); }   // the maker's own quick reciprocals: part of how it looks
fn rsq(x: f32) -> f32 { return bitcast<f32>(0x5f347d74u - (bitcast<u32>(x) >> 1u)); }
fn luma(r: vec4f, g: vec4f, b: vec4f) -> vec4f { return b * 0.5 + (r * 0.5 + g); }
fn edge(w: f32, a: f32, b: f32, c: f32, d: f32, e: f32) {
  let x = d - b; let y = e - a; dir += vec2f(x, y) * w;
  let lx = saturate(abs(x) * rcp(max(abs(d - c), abs(c - b)))); let ly = saturate(abs(y) * rcp(max(abs(e - c), abs(c - a)))); len += (lx * lx + ly * ly) * w;
}
fn tap(off: vec2f, d: vec2f, l: vec2f, lob: f32, clp: f32, c: vec3f) {
  let v = vec2f(dot(off, d), dot(off, vec2f(-d.y, d.x))) * l; let q = min(dot(v, v), clp); var b = 0.4 * q - 1.0; var a = lob * q - 1.0; b *= b; a *= a; let w = (1.5625 * b - 0.5625) * a; sum += vec4f(c * w, w);
}
fn at(p: vec2f) -> vec3f {
  let size = vec2f(textureDimensions(t)); let place = z.src.xy + p * z.src.zw / z.out.xy - 0.5; let base = floor(place); let f = place - base; let u = (base + vec2f(1.0, -1.0)) / size; let px = 1.0 / size;
  let u1 = u + vec2f(-1.0, 2.0) * px; let u2 = u + vec2f(1.0, 2.0) * px; let u3 = u + vec2f(0.0, 4.0) * px;
  let r0 = textureGather(0, t, s, u); let g0 = textureGather(1, t, s, u); let b0 = textureGather(2, t, s, u); let r1 = textureGather(0, t, s, u1); let g1 = textureGather(1, t, s, u1); let b1 = textureGather(2, t, s, u1);
  let r2 = textureGather(0, t, s, u2); let g2 = textureGather(1, t, s, u2); let b2 = textureGather(2, t, s, u2); let r3 = textureGather(0, t, s, u3); let g3 = textureGather(1, t, s, u3); let b3 = textureGather(2, t, s, u3);
  let l0 = luma(r0, g0, b0); let l1 = luma(r1, g1, b1); let l2 = luma(r2, g2, b2); let l3 = luma(r3, g3, b3);
  let bL = l0.x; let cL = l0.y; let iL = l1.x; let jL = l1.y; let fL = l1.z; let eL = l1.w; let kL = l2.x; let lL = l2.y; let hL = l2.z; let gL = l2.w; let oL = l3.z; let nL = l3.w;
  edge((1.0 - f.x) * (1.0 - f.y), bL, eL, fL, gL, jL); edge(f.x * (1.0 - f.y), cL, fL, gL, hL, kL); edge((1.0 - f.x) * f.y, fL, iL, jL, kL, nL); edge(f.x * f.y, gL, jL, kL, lL, oL);
  let q = dot(dir, dir); let d = select(dir * rsq(q), vec2f(1.0, dir.y), q < 1.0 / 32768.0); let e = (len * 0.5) * (len * 0.5);
  let stretch = dot(d, d) * rcp(max(abs(d.x), abs(d.y))); let l = vec2f(1.0 + (stretch - 1.0) * e, 1.0 - 0.5 * e); let lob = 0.5 + (0.21 - 0.5) * e; let clp = rcp(lob);
  let cf = vec3f(r1.z, g1.z, b1.z); let cg = vec3f(r2.w, g2.w, b2.w); let cj = vec3f(r1.y, g1.y, b1.y); let ck = vec3f(r2.x, g2.x, b2.x);
  tap(vec2f(0.0, -1.0) - f, d, l, lob, clp, vec3f(r0.x, g0.x, b0.x)); tap(vec2f(1.0, -1.0) - f, d, l, lob, clp, vec3f(r0.y, g0.y, b0.y)); tap(vec2f(-1.0, 1.0) - f, d, l, lob, clp, vec3f(r1.x, g1.x, b1.x));
  tap(vec2f(0.0, 1.0) - f, d, l, lob, clp, cj); tap(-f, d, l, lob, clp, cf); tap(vec2f(-1.0, 0.0) - f, d, l, lob, clp, vec3f(r1.w, g1.w, b1.w)); tap(vec2f(1.0, 1.0) - f, d, l, lob, clp, ck);
  tap(vec2f(2.0, 1.0) - f, d, l, lob, clp, vec3f(r2.y, g2.y, b2.y)); tap(vec2f(2.0, 0.0) - f, d, l, lob, clp, vec3f(r2.z, g2.z, b2.z)); tap(vec2f(1.0, 0.0) - f, d, l, lob, clp, cg);
  tap(vec2f(1.0, 2.0) - f, d, l, lob, clp, vec3f(r3.z, g3.z, b3.z)); tap(vec2f(0.0, 2.0) - f, d, l, lob, clp, vec3f(r3.w, g3.w, b3.w));
  return clamp(sum.rgb / sum.w, min(min(cf, cg), min(cj, ck)), max(max(cf, cg), max(cj, ck)));
}`;
export const WAYS = { plain: { code: HEAD + plain }, fsr: { code: HEAD + fsr, name: 'FSR', grows: true } };   // grows: for pictures drawn larger than they are; else plain
export const wayFor = (name, from, to) => WAYS[name] && (!WAYS[name].grows || to > from * 1.01) ? name : 'plain';

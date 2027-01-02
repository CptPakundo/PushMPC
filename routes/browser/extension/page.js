// One tab: which video, may it be drawn over, what runs, what is said. Knows no site (sites.js) and no browser call (start.js hands both in), so the test page runs these very files.
import { advert, find, look, playerOf, quiet, refuse } from './find.js';
import { RULES, Watch } from './rhythm.js';
import { InPage } from './inpage.js';
import { Button, Line } from './button.js';
import * as sound from './sound.js';
import { WORDS, fill } from './words.js';

const GLANCE = 250;      // ms between two looks at the page while a video plays
const KEEP = 60000;      // ms of rest or pause after which the graphics card gets everything back (the design's 60 s: coming back then costs a second)
const EVENTS = ['playing', 'pause', 'ended', 'seeked', 'emptied', 'encrypted', 'ratechange', 'loadedmetadata'];
const ENGINES = { true: () => import('./flyhigh.js').then(e => e.open()), false: () => import('./bare.js').then(e => e.open()) };   // with added pictures, without

/** host: { site, settings: { frames, enlarge, sound }, tell({ on, text }) }; calls: the screen's refreshes (a test may hold them back), make: its engines. -> { click, set, close, report } */
export function begin(host, { calls = f => requestAnimationFrame(f), stop = id => cancelAnimationFrame(id), make = ENGINES } = {}) {
  let settings = { ...host.settings }, on = true, video = null, way = null, why = null, said = '', timer = 0, raf = 0, idle = NaN, closed = false, broken = false; const engines = {}, lost = [], watch = new Watch(), line = new Line(), log = [], spoken = new Map();
  const box = () => playerOf(video, host.site) || video?.parentElement || null, ad = () => advert(video, host.site), bar = () => (host.site.controls && box()?.querySelector(host.site.controls)) || null;

  const engine = added => {
    if (engines[added]) return engines[added]; const mine = engines[added] = make[added](); mine.catch(() => { if (engines[added] === mine) delete engines[added]; });
    mine.then(e => e.lost).then(() => { if (engines[added] !== mine) return; delete engines[added]; lost.push(performance.now()); way?.free(); if (lost.filter(t => performance.now() - t < KEEP).length > 1) broken = true; glance(); }, () => {});   // once is a driver's reset, twice in a minute is not for us to try again
    return mine;
  };
  const letGo = () => { way?.free(); for (const k of Object.keys(engines)) { const e = engines[k]; delete engines[k]; e.then(x => x.close()).catch(() => {}); } };

  const state = () => { const n = way?.now, parts = []; if (why) return fill(WORDS.off) + ': ' + WORDS.why[why]; if (!n) return fill(way && !video.paused ? WORDS.opening : WORDS.on);
    if (n.added) parts.push(fill(WORDS.frames, { from: Math.round(n.from), to: Math.round(n.to) })); if (n.way !== 'plain') parts.push(fill(WORDS.enlarged, { from: n.source, to: n.height })); return [fill(WORDS.on), ...parts].join(' · '); };
  // what is so: in the browser's own bar, on our button, and for a moment over the picture; in an advert in the browser's bar alone
  const tell = () => { const text = on ? state() : fill(WORDS.off); inAd = ad(); if (inAd) { button.close(); line.close(); } else button.put(bar(), on && !why, text); if (text === said) return; said = text; log.push([Math.round(performance.now()), text]); if (log.length > 60) log.shift(); host.tell({ on: on && !why, text }); if (!on || !video || inAd || quiet(why) || !(why || way?.now)) return; const now = performance.now(), again = now - spoken.get(text) < (way?.byTurns ? RULES.longest : KEEP); spoken.set(text, now); if (!again) line.say(box(), text); };   // a PC that is full by turns is not worth a line each time
  const button = new Button(() => click());
  let inAd = false, marked = null; const marks = new MutationObserver(() => { if (ad() !== inAd) glance(); });   // the site marks its player the moment an advert begins: also switched off our button goes then
  const mark = () => { const p = playerOf(video, host.site); if (p === marked) return; marks.disconnect(); marked = p; if (p) marks.observe(p, { attributes: true }); };

  const loop = now => { raf = calls(loop); watch.call(now); way?.tick(now); if (video?.paused && !way?.awake) { stop(raf); raf = 0; way?.paused(); } };
  const run = () => { if (!raf) { watch.restart(); way?.started(); raf = calls(loop); } };

  function glance() {
    if (closed) return; if (!on) return tell(); const now = performance.now(), v = find(host.site);
    if (v !== video) { way?.close(); line.close(); video = v; why = null; way = v && new InPage(v, { engine, settings, told: () => queueMicrotask(glance) }); }
    mark(); if (!video) { if (timer) { clearInterval(timer); timer = 0; } if (raf) { stop(raf); raf = 0; } button.close(); letGo(); return; }
    const plays = !video.paused && !video.ended; if (plays) run(); if (!timer) timer = setInterval(glance, GLANCE);
    const away = plays && raf ? watch.look(now) : watch.away; why = refuse({ ...settings, card: !!navigator.gpu, ...look(video, host.site), covered: away, broken, ...way.facts });
    if (why) way.rest(why); else { way.wake(); way.screen?.fit(); }
    if ((why && why !== 'advert') || !plays) { if (Number.isNaN(idle)) idle = now; else if (now - idle > KEEP) { letGo(); if (!plays) { clearInterval(timer); timer = 0; } } } else idle = NaN;
    tell(); hear();
  }
  let heardOf = new WeakMap();   // what came of asking for a video's sound
  const follows = () => on && settings.sound && !ad();
  /** the sound follows our picture, where the viewer wants it: beside the plain video it is led back to no delay, and where it is not ours to touch (off, an advert) it has none at once */
  const hear = () => {
    if (!video) return; const mine = follows(), late = mine ? way.late : 0; if (sound.has(video)) return mine ? sound.aim(video, late) : sound.release(video); if (!late || heardOf.get(video) === 'asked' || heardOf.get(video) === 'taken') return;
    const v = video, before = heardOf.get(v); heardOf.set(v, 'asked'); sound.take(v, () => v === video && follows()).then(s => { const say = v === video && follows(); heardOf.set(v, s === 'ours' || say ? s : before); if (s === 'ours') hear(); else if (s && say && s !== before) line.say(box(), fill(WORDS.sound[s])); }, () => heardOf.set(v, 'taken'));
  };
  const heard = e => { if (!(e.target instanceof HTMLVideoElement)) return; if (way && e.target === video) { if (e.type === 'emptied') way.screen?.hide(); if (e.type === 'emptied' || e.type === 'ratechange') way.fresh(); } glance(); };   // no way: we are off
  const sized = () => { if (way?.facts.steps === 0) way.facts.steps = null; if (on) glance(); };
  for (const t of EVENTS) document.addEventListener(t, heard, true); document.addEventListener('visibilitychange', glance); document.addEventListener('fullscreenchange', sized); addEventListener('resize', sized);
  const off = () => { on = false; hear(); why = null; broken = false; way?.close(); way = null; line.close(); clearInterval(timer); timer = 0; if (raf) stop(raf); raf = 0; letGo(); };
  const click = () => { if (on) { off(); tell(); } else { on = true; video = null; said = ''; spoken.clear(); glance(); } };
  glance(); if (!video) host.tell({ on: true, text: fill(WORDS.on) });
  return {
    get on() { return on; }, click, set(next) { settings = { ...settings, ...next }; if (way) { way.settings = settings; way.drop(); } glance(); },
    /** off, and nothing of ours left on the page */
    close() { closed = true; off(); marks.disconnect(); button.close(); for (const t of EVENTS) document.removeEventListener(t, heard, true); document.removeEventListener('visibilitychange', glance); document.removeEventListener('fullscreenchange', sized); removeEventListener('resize', sized); host.tell({ on: false, text: fill(WORDS.off) }); },
    report: () => ({ on, why, text: said, log: [...log], facts: way && { ...way.facts }, now: way?.now, sound: video && (sound.report(video) || heardOf.get(video) || null), way, video }),
  };
}

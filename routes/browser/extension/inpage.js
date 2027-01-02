// The way in the page: the video's pictures go through an engine and are shown over it in an even rhythm. One video, from its first picture to the last; page.js says when it rests.
// The video itself is never touched: it plays on behind our canvas, sound, controls and all, so stepping back is one line and nobody waits for anything.
import { RULES, Clock, Pace, Plan, at, between, middle, refreshRate, steps, waiting } from './rhythm.js';
import { Count, Taker, follow, transferOf } from './take.js';
import { Screen } from './show.js';

const ROOM = 640 * 1024 * 1024;   // bytes of made pictures that may wait: the page is not told how much memory the card has. 4K at five for one takes 465 MB; the trial used 800
const AGAIN = 64;                 // pictures until the video's colours are looked at again: a site may change to an HDR version in the middle

export class InPage {
  /** engine(added): a promise of an engine; told(): something a viewer may want to know has changed */
  constructor(video, { engine, settings, told }) { Object.assign(this, { video, engine, told, settings }); this.calls = []; this.before = NaN; this.errors = []; this.ready = []; this.trace = null; this.stats = { taken: 0, missed: 0, made: 0, own: 0, cuts: 0, held: 0, unread: 0, unjudged: 0, failed: 0, due: 0, full: 0, longest: 0, gaps: [], lag: [], judged: [], steps: [] }; this.fresh(); }
  /** nothing is known of this video yet */
  fresh() { this.facts = { transfer: '', closed: false, uneven: false, steps: null, busy: false }; this.count = new Count(); this.size = ''; this.turn = (this.turn || 0) + 1; this.drop(); }
  /** the engine's part goes and the plain video is seen; what the pace has learnt of this PC stays, so while it is full the pace goes on waiting for room without the card */
  free() { this.screen?.close(); const f = this.film; this.facts.steps = null; this.film = this.screen = this.run = this.coming = null; return f?.close().catch(() => {}); }
  /** and the pace with it: the next picture begins anew */
  drop() { this.pace = null; this.facts.busy = false; return this.free(); }
  wake() { if (this.stop) return; this.restart = true; if (this.blind) { this.pace = this.run ? this.start() : null; if (this.run) this.run = this.at(this.pace.step); } this.blind = false; this.stop = follow(this.video, (now, m) => this.guard(() => this.picture(now, m))); }
  /** why: where the browser did not draw us, what the calls said of the PC is void */
  rest(why) { if (why === 'covered' || why === 'hidden') { this.blind = true; this.facts.busy = false; }
    this.stop?.(); this.stop = null; this.screen?.hide(); this.run?.plan.forget(); this.coming = null; }
  close() { this.rest(); this.turn++; return this.drop(); }
  /** three faults in ten seconds: this engine does not work here */
  guard(f) { const t = performance.now(); try { return f(); } catch (e) { const now = performance.now(); this.errors.push({ at: now, what: String(e) }); if (this.errors.length > 20) this.errors.shift(); if (e.name === 'SecurityError') this.facts.closed = true; else if (this.errors.filter(x => now - x.at < 10000).length >= 3) this.facts.engine = false; this.told(); } finally { const ms = performance.now() - t; if (ms > this.stats.longest) this.stats.longest = ms; } }
  /** it comes and goes with a full PC: each turn is not worth a line of its own */
  get byTurns() { return !!this.pace?.gone; }
  /** is there work although the video stands still? */
  get awake() { return !!this.run && this.run.plan.todo.size > 0; }
  /** what runs, for the line on screen and for a report */
  get now() { const s = this.run?.step; return s && this.screen?.on ? { from: this.fps, to: s.rate, added: s.times !== 1, source: this.video.videoHeight, height: this.screen.canvas.height, way: this.screen.used } : null; }

  /** ms our picture is behind the plain one, as it was seen lately; 0: the plain one is seen */
  get late() { return this.now ? middle(this.stats.lag.slice(-240)) || 0 : 0; }

  async open() {
    const hz = refreshRate(this.calls); if (!hz || this.opening) return;
    const turn = this.turn, w = this.video.videoWidth, h = this.video.videoHeight, fps = this.count.fps, { frames, enlarge } = this.settings;
    const grows = enlarge && this.video.offsetHeight * devicePixelRatio > h * 1.01, list = steps(fps, hz, { added: frames, alone: grows }).filter(s => waiting(s) * w * h * 4 <= ROOM || s.times === 1);
    this.facts.steps = list.length; if (!list.length) return this.told();
    this.opening = true; const began = performance.now(); let film = null;
    try {
      const added = list[0].times !== 1, engine = await this.engine(added); this.openedIn = [performance.now() - began]; if (turn !== this.turn) return;
      film = await engine.film({ width: w, height: h, fps, times: Math.ceil(list[0].per), made: waiting(list[0]) }); if (turn !== this.turn) return;
      this.taker = this.device === engine.device ? this.taker : new Taker(engine.device); this.device = engine.device; this.screen = new Screen(engine.device, this.video, enlarge ? 'fsr' : 'plain'); this.screen.fit(w, h);
      Object.assign(this, { film, hz, fps, list, name: engine.name, restart: true }); this.openedIn.push(performance.now() - began); film = null; if (this.pace) this.pace.go(list, hz, this.calls); else this.pace = this.start(); this.run = this.at(this.pace.step);
    } catch (e) { this.errors.push({ at: performance.now(), what: String(e) }); if (turn === this.turn) { this.facts.engine = false; this.told(); } }
    finally { this.opening = false; film?.close().catch(() => {}); }
  }
  start() { return new Pace(this.list, this.hz, this.calls); }
  at(step) { this.stats.steps.push([Math.round(performance.now()), Math.round(step.rate)]); return { step, clock: new Clock(step, this.fps, this.hz), plan: new Plan(step, this.fps), last: -Infinity }; }
  used() { const u = this.run.plan.used(); if (this.coming) for (const p of this.coming.plan.used()) u.add(p); return u; }

  /** a new picture of the video */
  picture(now, m) {
    this.came = now; const size = m.width + 'x' + m.height; if (this.size && size !== this.size) this.fresh(); this.size = size;
    if (this.stats.taken % AGAIN === 0 || this.facts.transfer === '') { const t = transferOf(this.video); if (t === null || (t && t !== this.facts.transfer)) { this.facts.closed = t === null; this.facts.transfer = t || ''; this.told(); } }
    const c = this.count.picture(m.pts); if (!c) return; const was = this.facts.uneven; this.facts.uneven = c.state === 'uneven' || (was && c.state !== 'sure'); if (was !== this.facts.uneven) this.told();
    if (c.state !== 'sure') { if (this.run) this.drop(); this.stats.taken++; return; }
    this.stats.taken++; if (!this.run) { if (this.facts.steps === null) this.open(); return; }
    this.trace?.pictures.push([now, m.when, c.index, m.seen]); const S = this.stats, moved = this.run.clock.saw(c.index, m.when) || c.gap === 0 || this.restart; this.coming?.clock.saw(c.index, m.when);
    if (moved) { if (this.restart || c.gap === 0) { this.run.clock.forget(); this.run.clock.saw(c.index, m.when); } this.coming = null; this.run.plan.forget(); this.run.last = -Infinity; this.film.forget(); }
    if (!moved && c.gap > 0) this.pace.plain(m.when - this.when, Math.max(1, m.seen - this.seen)); this.when = m.when; this.seen = m.seen;   // the browser may have shown pictures of its own that it did not tell us of
    let p = this.film.place(this.used()); while (!p && this.run.plan.drop()) p = this.film.place(this.used()); if (!p) { S.full++; this.film.forget(); return; }
    try { this.taker.write(this.video, this.film.texture(p)); this.unread = 0; } catch (e) { S.unread++; this.film.forget(); if (e.name === 'SecurityError' || ++this.unread > 60) throw e; return; }   // on a full PC the browser sometimes says that a picture is not there yet: it is left out
    const pair = { judged: null }, asked = now, due = this.run.clock.anchor + c.index * this.run.clock.interval, g = this.film.pair(p, m.pts); g.judged.then(v => { pair.judged = v; if (!v || !this.run) return; const t = performance.now(); S.judged.push(t - asked); if (S.judged.length > 600) S.judged.shift(); this.trace?.verdicts.push([t, c.index, v]);
      this.ready.push(t - due); if (this.ready.length > 60) this.ready.shift(); const wants = at(this.ready, .85) + 500 / this.hz; for (const r of [this.run, this.coming]) r?.clock.wants(wants); });   // pictures are shown as late as this card answers, within RULES.most
    const to = this.coming || this.run; if (!moved && c.gap > 1) S.missed += c.gap - 1;
    if (!moved && c.gap === 1 && to.step.times !== 1) for (const { n, t } of between(c.index, to.step, this.fps)) to.plan.made(n, t < .5 ? this.near : p, g.ready ? this.film.between(t, this.used()) : null, pair);
    to.plan.own(c.index, p); this.near = p;
    if (moved) { this.screen.fit(m.width, m.height); this.run.plan.shown = p; this.screen.show(this.film.texture(p), now); if (this.video.paused) this.screen.still(); this.restart = false; this.drawn = now; this.told(); }   // another place in the film is seen at once, as the plain video shows it
  }

  /** the calls begin again after a stop that was ours, or end with the video's pause */
  started() { this.before = NaN; this.calls = []; } paused() { if (this.screen?.on) this.screen.still(); }
  /** a refresh of the screen */
  tick(now) {
    this.trace?.calls.push(now); this.calls.push(now); if (this.calls.length > 300) this.calls.shift(); const gap = now - this.before; this.before = now; const judges = this.pace && !this.video.paused && (this.facts.busy || (this.stop && this.run)); if (gap > 0 && judges) this.pace.call(gap);
    if (this.run && this.stop && this.screen.on) this.guard(() => this.step(now));
    if (judges && this.pace?.look(now)) { const s = this.pace.step; this.facts.busy = !s; if (s && this.run) { if (this.stop && this.screen.on) { this.coming = this.at(s); this.coming.clock.like(this.run.clock); } else this.run = this.at(s); } this.told(); }
  }
  step(now) {
    const S = this.stats; if (this.coming) { const n = this.coming.clock.at(now); if (this.coming.plan.has(n)) { this.coming.plan.shown = this.run.plan.shown; this.run = this.coming; this.run.last = n - 1; this.coming = null; } }
    const r = this.run, n = r.clock.at(now), due = n - r.last; if (!(due > 0) || n === -Infinity) return; const first = r.last === -Infinity, was = r.plan.shown, e = r.plan.take(n); r.last = n;
    if (!first && !this.video.paused && (e || now - this.came < 2000 / this.fps + r.clock.delay)) { S.due++; if (!e || e.behind) S.failed++; if (e?.unjudged) S.unjudged++; if (e?.wanted) this.pace.asked(e.unjudged); }   // where no picture came, the film waits, not we
    if (!e) return; if (e.cut) S.cuts++; if (e.picture === was) { S.held++; return; }
    this.screen.show(this.film.texture(e.picture), now); if (e.made) S.made++; else S.own++; if (!first && Number.isFinite(this.drawn)) { S.gaps.push(now - this.drawn); if (S.gaps.length > 2400) S.gaps.shift(); this.pace.stood(now - this.drawn); } this.drawn = now; this.trace?.shown.push([now, n, e.made ? 1 : 0]); S.lag.push(now - (r.clock.anchor + n * r.step.step)); if (S.lag.length > 600) S.lag.shift();
  }
}

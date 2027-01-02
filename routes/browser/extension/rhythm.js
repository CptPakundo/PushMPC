// When each picture is shown, and how many there are. Pure: no page, no clock, no graphics card; tests/unit/browser_route_test.js plays whole films through it.
// A step is a whole number of screen refreshes, so every picture stands equally long. Each made picture is made for the film time of its own step.
export const RULES = {
  exact: .005,      // a multiple is even when it misses the screen's refreshes by less than this share: 23.976 and 59.94 on a 240 Hz screen are 0.001 off and slip one refresh every 4 s; 24 on 165 Hz is 0.018 off
  near: .02,        // of a step: a step this near to one of the video's own pictures shows that picture
  least: 1.5,       // a step gives at least this many times the video's pictures (not measured)
  margin: 10,       // ms after its time at which a picture is shown, for the work that makes it (the trial's value: 4K60 twice, 2 ms of card time) ...
  most: 35,         // ... and what it may grow to where the card answers late: on a PC at 100 % half of the answers took 14 to 25 ms. More, and the sound is audibly ahead
  settle: 1500,     // ms after the first picture that are not judged: the card builds its programs at their first use
  look: 1000,       // ms of one look at how it goes
  failed: .1,       // of the steps had their call, but the card had not answered for their picture: the next step asks less of it
  missed: 1 / 3,    // of the steps had no call: too many, if a lower step would get nearly all of its own
  served: .1,       // nearly all
  worse: 1.25,      // times the plain video's stray, over three looks: we do harm. On a PC at 100 % both are ruled by its holes, and single seconds go 0.4 to 2 either way
  apart: 2,         // times the plain video's stray in two looks, one after the other: no step helps, we are gone at once
  wait: 20000,      // ms of good looks before it goes up
  rest: 5000,       // ms of plain video before we try again, and twice as long after each time we had to go; not as long as the calls alone stray more than the plain video did
  tried: 10000,     // ms: a fall this soon after a try was a failed one, and the next wait is twice as long
  settled: 60000,   // ms on a step after which the waits are short again
  longest: 300000,  // ms: no wait for a higher step is longer, and a quarter of it for coming back
  jump: 80,         // ms the film's clock may move against the PC's before it is another place in the film
  calls: 5,         // refresh calls a second, for three seconds, below which the browser does not draw us: behind another window 1 to 3 were measured; on a PC at 100 % single seconds with a few calls come and go
};
/** the value that the share f of a lies below */
export const at = (a, f) => { const s = [...a].sort((x, y) => x - y); return s.length ? s[Math.min(s.length - 1, Math.floor(s.length * f))] : NaN; };
/** the mean without the tenth at either end: where a rate does not meet the screen its pictures come early and late by turns, and a median would jump between the two */
export const middle = a => { const s = [...a].sort((x, y) => x - y), cut = Math.floor(s.length / 10), m = s.slice(cut, s.length - cut); return m.reduce((x, y) => x + y, 0) / m.length; };

/** the screen's refreshes a second from the times of its calls; missed ones don't count, 0 = too few to say */
export function refreshRate(times) {
  const g = times.slice(1).map((x, i) => x - times[i]).filter(x => x > 1), one = at(g, .2); if (g.length < 30) return 0;
  const whole = g.filter(x => Math.abs(x / one - 1) < .25); return 1000 * whole.length / whole.reduce((a, b) => a + b, 0);
}

/** every way to show `fps` on `hz`, the most pictures first. times: pictures for each of the video's (0: no even multiple, so each step is made for its own moment), alone: the picture is worth drawing without added ones */
export function steps(fps, hz, { added = true, alone = false } = {}) {
  const per = hz / fps, out = [], put = (refreshes, times) => out.push({ refreshes, times, step: times ? 1000 / fps / times : refreshes * 1000 / hz, rate: times ? fps * times : hz / refreshes, per: times || hz / refreshes / fps });
  const even = (r, k) => k >= 1 && Math.abs(per / (k * r) - 1) < RULES.exact;
  if (added) for (let r = 1; per / r >= RULES.least; r++) put(r, even(r, Math.round(per / r)) ? Math.round(per / r) : 0);
  if (!out.length && alone && even(Math.round(per), 1)) put(Math.round(per), 1);
  return out;
}
/** how long after its time a picture is shown: its later neighbour has to be there first */
export const delayOf = (s, fps) => (s.times ? 1000 / fps - s.step : 1000 / fps + s.step / s.refreshes / 2) + RULES.margin;   // no even multiple: the video's own pictures come up to half a refresh off their time

/** made pictures that wait at once: one pair's, those of the margin, the one on screen and one to write into */
export const waiting = s => Math.ceil(s.rate * RULES.most / 1000) + (s.times || Math.ceil(s.per)) + 2;

/** the film's clock against the PC's, in steps */
export class Clock {
  constructor(step, fps, hz) { this.step = step.step; this.interval = 1000 / fps; this.refresh = 1000 / hz; this.base = delayOf(step, fps) - RULES.margin; this.delay = this.goal = this.base + RULES.margin; this.hold = 0; this.forget(); }
  /** the same film at another step: what is known of its clock stays */
  like(other) { this.places = [...other.places]; this.anchor = other.anchor; this.wants(other.goal - other.base); this.delay = this.goal; return this; }
  /** ms a picture needs after its time; the walk slows down by a hundredth or two until it is there, and comes back slower still */
  wants(margin) { const g = this.base + Math.max(RULES.margin, Math.min(RULES.most, margin)); if (g > this.goal + 1 || g < this.goal - 4) this.goal = g; }
  forget() { this.places = []; this.anchor = NaN; }
  /** picture `index` of the video is due at `when`; true: this is another place in the film, what was planned is void */
  saw(index, when) {
    const place = when - index * this.interval, moved = Math.abs(place - this.anchor) > RULES.jump; if (moved) this.forget();
    this.places.push(place); if (this.places.length > 90) this.places.shift(); this.anchor = middle(this.places); return moved;
  }
  /** the step to be seen now. The calls are held in the middle of a step, so that a call a little early or late changes nothing; what the film and the screen drift apart is paid in single refreshes */
  at(now) {
    if (!Number.isFinite(this.anchor)) return -Infinity;
    this.delay += Math.max(-.02, Math.min(.1, this.goal - this.delay));
    const x = (now - this.anchor - this.delay + this.hold) / this.step, n = Math.floor(x); this.hold += Math.max(-.2, Math.min(.2, (.5 - (x - n)) * this.step * .02));
    if (this.hold > this.refresh * .75) this.hold -= this.refresh; else if (this.hold < -this.refresh * .75) this.hold += this.refresh;   // not at one half: there it would go to and fro
    return n;
  }
}

/** the steps between the video's pictures index - 1 and index: [{ n, t }], t = 0 to 1 */
export function between(index, step, fps) {
  const g = 1000 / fps / step.step, out = [];
  for (let n = Math.ceil((index - 1) * g - RULES.near); n < index * g - RULES.near; n++) { const t = n / g - (index - 1); if (n > (index - 1) * g + RULES.near) out.push({ n, t }); }
  return out;
}

/** What is to be shown at which step. A made picture is shown only once its pair is known to be one movement; on a cut, and as long as nobody knows, the nearer real one stands. */
export class Plan {
  constructor(step, fps) { this.per = 1000 / fps / step.step; this.todo = new Map(); this.shown = null; }
  /** the video's own picture; its step stays open for a made one where the steps don't meet the video's pictures */
  own(index, picture) { const n = Math.ceil(index * this.per - RULES.near); this.todo.set(n, { near: picture }); }
  /** a step between two: near = the real picture nearer to it, made = null where none could be made; pair.judged: 'motion', 'cut', or nothing yet */
  made(n, near, made, pair) { this.todo.set(n, { near, made, pair }); }
  /** the picture for step n: { picture, behind: it belongs to an earlier step, wanted: a made one was meant to be here, made, cut, unjudged }, or null: nothing is there */
  take(n) {
    let best = -Infinity; for (const k of this.todo.keys()) if (k <= n) best = Math.max(best, k); if (best === -Infinity) return null;
    const e = this.todo.get(best); for (const k of [...this.todo.keys()]) if (k <= best) this.todo.delete(k);
    const use = e.made && e.pair.judged === 'motion'; this.shown = use ? e.made : e.near;
    return { picture: this.shown, behind: best < n, made: !!use, cut: !!e.pair && e.pair.judged === 'cut', unjudged: !!e.made && !e.pair.judged, wanted: !!e.pair };
  }
  /** the pictures that must not be written over */
  used() { const s = new Set(this.shown ? [this.shown] : []); for (const e of this.todo.values()) { s.add(e.near); if (e.made) s.add(e.made); } return s; }
  /** is there something for step n? */
  has(n) { for (const k of this.todo.keys()) if (k <= n) return true; return false; }
  /** room is short: the oldest step goes; false: there is none */
  drop() { const k = Math.min(...this.todo.keys()); return this.todo.delete(k); }
  forget() { this.todo.clear(); }
}

/** How far a picture that moves in steps strays from an even walk, in ms on average: half of each stand, the long ones weighing more. The one measure for ours and for the plain video */
class Stray { constructor() { this.sum = this.time = 0; } add(ms) { this.sum += ms * ms / 2; this.time += ms; } get ms() { return this.time ? this.sum / this.time : NaN; } }

/** Which step the PC holds: down one at a time when a lower one helps, up rarely, and a failed try teaches the wait. The plain video (level = list.length) only where the lowest step does harm or nothing: a full PC makes the plain video stumble too. */
export class Pace {
  /** times: of the last calls */
  constructor(list, hz, times) { this.wait = RULES.wait; this.rest = RULES.rest; this.tried = -Infinity; this.risen = this.gone = false; this.known = NaN; this.theirs = new Stray(); this.go(list, hz, times); }
  /** the engine was opened (again), perhaps with other steps: begins at the step for the last calls, and the waits stay as they were learnt */
  go(list, hz, times = []) { this.list = list; this.refresh = 1000 / hz; this.gaps = []; for (let i = 1; i < times.length; i++) this.call(times[i] - times[i - 1]); this.change(this.start()); }
  get step() { return this.list[this.level] || null; }
  /** the share of a step's times that the calls of this look leave out */
  missed(i) { const r = this.list[i].refreshes, all = this.gaps.reduce((a, g) => a + g, 0); return all ? this.gaps.reduce((a, g) => a + Math.max(0, g - r), 0) / all : 0; }
  /** too many calls missing, and a lower step would do better; where holes are the trouble none does */
  helps(i) { return this.missed(i) > RULES.missed && this.list.some((s, k) => k > i && this.missed(k) <= RULES.served); }
  /** the step to begin with: even, with a refresh to spare if that leaves it three quarters of the pictures, and served by the last calls */
  start() {
    const from = (r, even) => this.list.findIndex(s => s.refreshes >= r && (s.times || !even)), any = from(2), spare = from(2, true), even = from(1, true); let i = spare >= 0 && this.list[spare].rate >= this.list[any].rate * .75 ? spare : even >= 0 ? even : any >= 0 ? any : this.list.length - 1;
    while (i < this.list.length - 1 && this.helps(i)) i++; return i;
  }
  change(level) { this.known = this.theirs.ms || this.known; this.level = level; this.weak = []; this.looks = []; this.from = this.good = NaN; this.clear(); }
  clear() { this.due = this.failed = 0; this.gaps = []; this.ours = new Stray(); this.theirs = new Stray(); }
  call(ms) { this.gaps.push(Math.max(1, Math.round(ms / this.refresh))); }
  /** a picture of ours stood for so long; `n` pictures of the plain video did together */
  stood(ms) { this.ours.add(ms); } plain(ms, n = 1) { for (let i = 0; i < n; i++) this.theirs.add(ms / n); }
  /** a call for a made picture came; failed: the card had not answered for its picture */
  asked(failed) { this.due++; if (failed) this.failed++; }
  /** ends a look when its time is over; true: the step is another one now */
  look(now) {
    const n = this.list.length; if (Number.isNaN(this.from) && (this.level === n || this.ours.time)) { this.from = now + (this.level === n ? 0 : RULES.settle); this.began = this.good = now; }
    if (Number.isNaN(this.from)) return false; if (now < this.from) { this.clear(); this.began = this.good = now; return false; } if (now - this.began < RULES.look) return false;
    const was = this.level, failed = this.due ? this.failed / this.due : 0, over = now - this.tried < RULES.tried; if (was < n && this.risen && now - this.tried > RULES.settled) { this.risen = this.gone = false; this.wait = RULES.wait; this.rest = RULES.rest; }
    if (was === n) { const calls = new Stray(); for (const g of this.gaps) calls.add(g * this.refresh); if (calls.ms > this.known * RULES.worse) this.good = Math.max(this.good, now - this.rest + RULES.look);   // we can be no better than the calls we get
      if (now - this.good >= this.rest) { this.change(this.start()); this.tried = now; this.risen = true; return true; } this.clear(); this.began = now; return false; }
    this.looks = [...this.looks, { ours: this.ours.ms, theirs: this.theirs.ms, failed }].slice(-3); this.weak = [...this.weak, failed > RULES.failed || this.helps(was)].slice(-3);
    const sum = k => this.looks.reduce((a, l) => a + (l[k] || 0), 0), harm = this.looks.length === 3 && (sum('ours') > sum('theirs') * RULES.worse || sum('failed') > 1.5), weak = this.weak.filter(Boolean).length, apart = this.looks.length > 1 && this.looks.slice(-2).every(l => l.ours > l.theirs * RULES.apart);   // more than half of the pictures not there: the work is for nothing
    if (weak || harm || (was > 0 && this.helps(was - 1))) this.good = now;
    let to = was; if (apart || (harm && was === n - 1)) { to = n; if (this.gone) this.rest = Math.min(RULES.longest / 4, this.rest * 2); this.gone = true; }
    else if ((weak > 1 || harm) && was < n - 1) { if (over && this.risen) { this.wait = Math.min(RULES.longest, this.wait * 2); this.risen = false; } to = was + 1; }
    else if (was > 0 && now - this.good >= this.wait) { to = was - 1; this.tried = now; this.risen = true; }
    if (to !== was) this.change(to); else { this.clear(); this.began = now; } return to !== was;
  }
}

/** Does the browser draw us at all? Behind another window it calls 1 to 3 times a second and still says "visible". */
export class Watch {
  constructor() { this.restart(); }
  call(now) { this.times.push(now); }
  /** asked by a timer, which runs on when the calls stop; was the timer itself held up, the page stood still and nothing is known */
  look(now) {
    if (now - this.asked > 750) { this.times = []; this.since = now; } if (Number.isNaN(this.since)) this.since = now; this.asked = now; while (this.times.length && this.times[0] <= now - 3000) this.times.shift();
    if (this.away) this.away = this.times.filter(t => t > now - 1000).length < RULES.calls * 2; else if (now - this.since >= 3000) this.away = this.times.length < RULES.calls * 3; return this.away;
  }
  restart() { this.times = []; this.since = this.asked = NaN; this.away = false; }
}

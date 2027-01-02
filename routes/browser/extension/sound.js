// The sound as late as our picture. A page's video gives its sound away once: from then on it runs through a delay of ours until the tab is loaded again, so this happens only where the viewer switched it on,
// and what is taken stays here, whatever becomes of the rest of us. The browser does not know of the way's own delay (72 to 112 ms were measured with a hint of 60 ms), so ours is the lag less that.
const HINT = .02;        // s: what the browser is asked for as the way's own delay; less, and a full PC may make it crackle
const GLIDE = .002;      // s of delay a second: a change of pitch of two thousandths, which nobody hears
const ENOUGH = .004;     // s: a smaller difference is left alone
const DIP = .008;        // s in which the sound goes quiet, and again in which it comes back, where the delay goes at once: a jump in the sound would click
const SLEEP = 60000;     // ms of pause after which the sound clock stands still
/** the delay to set, in s, for a picture that is `lag` s late on a way that takes `own` s by itself; never below none */
export const need = (lag, own) => Math.max(0, lag - own);
/** how long a change takes */
export const glide = (from, to) => Math.abs(to - from) / GLIDE;

const taken = new WeakMap(); let clock = null;   // one sound clock for the page
const running = async c => { if (c.state !== 'running') await Promise.race([c.resume(), new Promise(r => setTimeout(r, 1500))]); return c.state === 'running'; };
/** s between a sound's going into our way and its being heard */
export function own(c) { const t = c.getOutputTimestamp(); return t.performanceTime ? Math.max(0, c.currentTime - t.contextTime - (performance.now() - t.performanceTime) / 1000) : (c.baseLatency || 0) + (c.outputLatency || 0); }
export const has = video => taken.has(video);

/** 'ours', 'wait': the browser wants a click in the page first, 'taken': the page uses this sound itself, null: not wanted() any more. The video is touched only once our clock runs, or it would fall silent */
export async function take(video, wanted) {
  if (taken.has(video)) return 'ours'; if (!navigator.userActivation?.hasBeenActive) return 'wait';
  clock ||= new AudioContext({ latencyHint: HINT }); if (!await running(clock)) return 'wait'; await new Promise(r => setTimeout(r, 400)); if (taken.has(video)) return 'ours'; if (!wanted()) return null;   // after which the clock knows its own delay
  let source; try { source = clock.createMediaElementSource(video); } catch { return 'taken'; }
  const c = clock, delay = c.createDelay(.5), loud = c.createGain(); c.destination.channelCount = Math.max(2, c.destination.maxChannelCount); source.connect(delay).connect(loud).connect(c.destination);
  let sleep = 0; taken.set(video, { c, source, delay, loud, to: 0, till: 0, own: own(c) });
  video.addEventListener('play', () => { clearTimeout(sleep); c.resume(); }); video.addEventListener('pause', () => { clearTimeout(sleep); sleep = setTimeout(() => { if (video.paused) c.suspend(); }, SLEEP); });
  c.addEventListener('statechange', () => { if (c.state !== 'running' && !video.paused) c.resume(); }); return 'ours';
}
/** the picture is `lag` ms late now (0: the plain video is seen). at once: nothing was heard on this way yet */
export function aim(video, lag) {
  const s = taken.get(video); if (!s || s.c.state !== 'running') return; const t = s.c.currentTime, now = s.delay.delayTime.value; s.own += (own(s.c) - s.own) * .1; s.lag = lag;
  const to = need(lag / 1000, s.own); if (!s.begun) { s.begun = true; s.delay.delayTime.setValueAtTime(to, t); s.to = to; return; }
  if (Math.abs(to - s.to) < ENOUGH) return; s.to = to; s.free = false; s.delay.delayTime.cancelScheduledValues(t); s.delay.delayTime.setValueAtTime(now, t); s.delay.delayTime.linearRampToValueAtTime(to, t + glide(now, to));
}
/** nothing of ours is wanted in this sound: no delay from now on. The page cannot give the video its own way back, so the browser's way through the sound clock stays until the tab is loaded again */
export function release(video) {
  const s = taken.get(video); if (!s || s.free) return; const t = s.c.currentTime, d = s.delay.delayTime, l = s.loud.gain, now = d.value, loud = l.value; s.free = s.begun = true; s.to = s.lag = 0;
  d.cancelScheduledValues(t); d.setValueAtTime(now, t); d.setValueAtTime(0, t + DIP); if (!now) return;
  l.cancelScheduledValues(t); l.setValueAtTime(loud, t); l.linearRampToValueAtTime(0, t + DIP); l.linearRampToValueAtTime(1, t + 2 * DIP);
}
/** by calculation, in ms; apart: above 0 the sound is later than the picture that is seen */
export function report(video) {
  const s = taken.get(video); if (!s) return null; const d = s.delay.delayTime.value * 1000, w = s.own * 1000, p = s.c.playbackStats || s.c.playoutStats;
  return { pictureLate: Math.round(s.lag || 0), wayItself: Math.round(w), delay: Math.round(d), apart: Math.round(w + d - (s.lag || 0)), crackles: p ? p.underrunEvents ?? p.fallbackFramesEvents ?? null : null, clock: s.c.state };
}
/** for the test page alone: where to listen in */
export const wire = video => { const s = taken.get(video); return s && { clock: s.c, out: s.loud }; };

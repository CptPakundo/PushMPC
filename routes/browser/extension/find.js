// Which video is being watched, and may we draw over it? The rows are pure (tests/unit/browser_route_test.js); what the page looks like is read at the end of the file.

/** the one that plays and shows the most of itself; seen: [{ playing, width, height, area, leave }] -> its place in the list, or -1 */
export function choose(seen) {
  let best = -1; seen.forEach((v, i) => { if (!v.leave && v.width > 0 && v.area > 0 && (best < 0 || v.playing > seen[best].playing || (v.playing === seen[best].playing && v.area > seen[best].area))) best = i; });
  return best;
}

// Why the plain video stays, the first that is true. Each name has its line in words.json. `quiet`: the viewer sees why by himself, so nothing is said over the picture
const WHY = [
  ['nothing', f => !f.frames && !f.enlarge], ['card', f => f.card === false], ['engine', f => f.engine === false], ['lost', f => f.broken], ['hidden', f => f.hidden, 'quiet'], ['advert', f => f.advert, 'quiet'],
  ['protected', f => f.protected], ['hdr', f => /^(pq|hlg|smpte2084|arib-std-b67)$/.test(f.transfer || '')], ['closed', f => f.closed], ['window', f => f.window], ['bare', f => f.bare], ['captions', f => f.captions],
  ['covered', f => f.covered, 'quiet'], ['uneven', f => f.uneven], ['full', f => f.steps === 0], ['busy', f => f.busy],
];
export const quiet = why => why === 'paused' || WHY.some(([w, , q]) => w === why && q);
export const reasons = WHY.map(([w]) => w);
export const refuse = facts => (WHY.find(([, is]) => is(facts)) || [null])[0];

// ---- the page
const seenOf = (v, leave) => { const r = v.getBoundingClientRect(), side = (a, b, n) => Math.max(0, Math.min(b, n) - Math.max(a, 0));
  return { playing: !v.paused && !v.ended && v.readyState >= 2 ? 1 : 0, width: v.videoWidth, height: v.videoHeight, area: side(r.left, r.right, innerWidth) * side(r.top, r.bottom, innerHeight), leave: !!leave && !!v.closest(leave) }; };
export function find(site) { const all = [...document.querySelectorAll('video')]; return all[choose(all.map(v => seenOf(v, site.leave)))] || null; }
/** the site's own box around the video, which also says that an advert plays */
export const playerOf = (video, site) => (site.player && video?.closest(site.player)) || null;
export const advert = (video, site) => !!(site.advert && playerOf(video, site)?.matches(site.advert));
/** what the page says of this video now */
export function look(video, site) {
  const full = document.fullscreenElement;
  return { hidden: document.visibilityState !== 'visible', advert: advert(video, site), protected: !!video.mediaKeys, window: document.pictureInPictureElement === video, bare: full === video,
    captions: [...video.textTracks].some(t => t.mode === 'showing' && /^(subtitles|captions)$/.test(t.kind)) };
}

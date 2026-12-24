// Companion app: the "Areas drawn" block, the frame in which the user marks the parts of the picture that added frames leave alone. It holds the
// AreaList row (its text: logic/picture/areas.h Read) and shows while the Areas row is My areas; Off and the corner words leave the boxes stored. A box
// is dragged by its middle, sized by an edge or a corner, drawn anew on the empty frame; the keys do the same. A change is stored when the hand lets go
// and acts in the running film at once. The corners' words and boxes are the host's (the row's texts). The frame has the shape of the film that plays.
// Pure core: read(text, corners) -> boxes | null (a text no reader takes), text(boxes); a box = [left, top, width, height] in tenths of a percent.
(() => {
  const { h, btn, redraw } = typeof module !== 'undefined' ? require('./dom.js') : window.Dom;
  const Says = typeof module !== 'undefined' ? require('./says.js') : window.Says;
  const MOST = 4, WHOLE = 1000, LEAST = 10, STEP = 10, EDGE = 9, SHAPE = 16 / 9;   // LEAST, STEP: 1 %; EDGE: px from a box's border that size it; the host refuses a fifth box
  const SIDES = [['w', 'l'], ['n', 't'], ['e', 'r'], ['s', 'b']], KEYS = { ArrowLeft: [-STEP, 0], ArrowRight: [STEP, 0], ArrowUp: [0, -STEP], ArrowDown: [0, STEP] };
  const cut = (v, lo, hi) => Math.max(lo, Math.min(hi, Math.round(v)));
  function read(text, corners = {}) {
    const boxes = text ? text.split(';').map(t => (corners[t] || t).split(',').map(x => /^\d+(\.\d)?$/.test(x) ? Math.round(x * 10) : NaN)) : [];
    return boxes.length <= MOST && boxes.every(b => b.length === 4 && b.every(x => x >= 0) && b[2] && b[3] && b[0] + b[2] <= WHOLE && b[1] + b[3] <= WHOLE) ? boxes : null;
  }
  const text = boxes => boxes.map(b => b.map(x => x / 10).join()).join(';');
  const move = ([l, t, w, b], x, y) => [cut(l + x, 0, WHOLE - w), cut(t + y, 0, WHOLE - b), w, b];
  // on = the sides that follow the hand; each stops at the picture's border and at the least size
  const size = ([l, t, w, b], on, x, y) => {
    const r = l + w, u = t + b, L = on.l ? cut(l + x, 0, r - LEAST) : l, T = on.t ? cut(t + y, 0, u - LEAST) : t;
    return [L, T, (on.r ? cut(r + x, l + LEAST, WHOLE) : r) - L, (on.b ? cut(u + y, t + LEAST, WHOLE) : u) - T];
  };
  const place = ([l, t, w, b]) => { const p = x => x / 10 + ' %'; return p(l) + ' from the left, ' + p(t) + ' from the top, ' + p(w) + ' wide, ' + p(b) + ' high'; };
  const HINT = 'Drag a box to move it, drag its border to size it, or draw a new one on the frame. Keys: arrows move, Shift and arrows size, Delete removes.';

  function block(ask) {
    const el = h('div', 'ar'), frame = h('div', 'ar-film'), bar = h('div', 'hp-ask'), note = h('p', 'hp-note'); note.setAttribute('role', 'status');
    let s, pick, tell, boxes = [], drawn, at = -1, hand, saving = false, shape = SHAPE;   // at: the box in use; hand: the drag under way
    frame.setAttribute('role', 'group'); frame.setAttribute('aria-label', 'The picture with your areas'); el.append(bar, frame, note);
    const corners = () => s.words.filter(w => (s.texts || {})[w]), said = t => { note.textContent = t; };
    const words = () => at >= 0 && boxes[at] ? 'Area ' + (at + 1) + ' of ' + boxes.length + ': ' + place(boxes[at]) + '.' : HINT;
    const put = (e, b, i) => { ['left', 'top', 'width', 'height'].forEach((k, n) => { e.style[k] = b[n] / 10 + '%'; }); e.setAttribute('aria-label', 'Area ' + (i + 1) + ': ' + place(b)); };
    const box = i => document.getElementById('ar-' + i);
    async function save() {   // one write at a time; what changed meanwhile goes after it
      if (saving) return; saving = true; let bad = '';   // a refusal: the stored boxes come back
      try { for (let v; (v = text(boxes)) !== s.value;) { const r = await ask('settings.write', { key: s.key, value: v }); s.value = r.value; if (r.value !== v) throw 0; drawn = v; } }
      catch (e) { bad = 'Not saved; try again'; }
      saving = false; if (bad) { drawn = undefined; look(); said(bad); } tell();
    }
    const change = (list, i) => { boxes = list; at = i; redraw(el, fill); save(); };
    const add = b => { change([...boxes, b], boxes.length); box(at).focus(); };
    const drop = i => { if (!boxes[i]) return; change(boxes.filter((_, n) => n !== i), Math.min(i, boxes.length - 2)); (box(at) || bar.firstChild).focus(); };
    // where in the picture the pointer is, in the boxes' unit
    const spot = e => { const r = frame.getBoundingClientRect(); return [(e.clientX - r.left) / r.width * WHOLE, (e.clientY - r.top) / r.height * WHOLE]; };
    const sides = (e, i) => { const r = box(i).getBoundingClientRect(), x = Math.min(EDGE, r.width / 4), y = Math.min(EDGE, r.height / 4);
      return { l: e.clientX < r.left + x, r: e.clientX > r.right - x, t: e.clientY < r.top + y, b: e.clientY > r.bottom - y }; };
    const cursor = on => { const c = (on.t ? 'n' : on.b ? 's' : '') + (on.l ? 'w' : on.r ? 'e' : ''); return c ? c + '-resize' : 'move'; };
    function grab(e, i, on, fresh) { const b = boxes[i]; hand = { i, on, fresh, from: fresh ? [b[0] + b[2], b[1] + b[3]] : spot(e), was: b }; at = i; frame.setPointerCapture(e.pointerId); e.preventDefault(); box(i).focus({ preventScroll: true }); said(words()); }
    frame.onpointerdown = e => {
      if (e.button || hand) return;
      const b = e.target.closest('.ar-box'), i = b ? +b.dataset.at : -1;
      if (i >= 0) return grab(e, i, sides(e, i));
      if (boxes.length === MOST) return said('Four areas at most: remove one first.');
      const [x, y] = spot(e); boxes = [...boxes, [cut(x, 0, WHOLE - LEAST), cut(y, 0, WHOLE - LEAST), LEAST, LEAST]]; redraw(el, fill); grab(e, boxes.length - 1, { r: true, b: true }, true);
    };
    frame.onpointermove = e => {
      if (!hand) { const b = e.target.closest('.ar-box'); if (b) b.style.cursor = cursor(sides(e, +b.dataset.at)); return; }
      const [x, y] = spot(e), dx = x - hand.from[0], dy = y - hand.from[1], on = hand.on, any = SIDES.some(([, k]) => on[k]);
      boxes[hand.i] = any ? size(hand.was, on, dx, dy) : move(hand.was, dx, dy); put(box(hand.i), boxes[hand.i], hand.i); said(words());
    };
    frame.onpointerup = () => {
      if (!hand) return; const { i, fresh, was } = hand; hand = undefined;
      if (fresh && boxes[i].join() === was.join()) { at = -1; boxes = boxes.filter((_, n) => n !== i); }   // a click on the empty frame draws nothing
      redraw(el, fill); save();
    };
    frame.onpointercancel = () => { if (!hand) return; const { i, fresh, was } = hand; hand = undefined; if (fresh) { at = -1; boxes = boxes.filter((_, n) => n !== i); } else boxes[i] = was; redraw(el, fill); look(); };
    const keys = i => e => {
      const k = KEYS[e.key]; if (hand || !k && e.key !== 'Delete' && e.key !== 'Backspace') return;
      e.preventDefault(); if (!k) return drop(i);
      boxes[i] = e.shiftKey ? size(boxes[i], { r: true, b: true }, ...k) : move(boxes[i], ...k); at = i; put(box(i), boxes[i], i); said(words()); save();
    };
    function fill() {
      const full = boxes.length === MOST;
      bar.replaceChildren(...corners().map(c => {
        const b = read(c, s.texts)[0], there = boxes.some(x => x.join() === b.join()), x = btn('btn sm', Says.word(pick, c), there ? 'An area stands there already.' : full ? 'Four areas at most: remove one first.' : 'Puts an area into this corner of the picture. Drag it to fit.', () => add(b), there || full);
        x.id = 'ar-' + c; return x;
      }), Object.assign(btn('btn sm', 'Remove area', at < 0 ? 'Pick an area first.' : 'Takes the picked area out.', () => drop(at), at < 0), { id: 'ar-off' }));
      frame.replaceChildren(...boxes.map((b, i) => {
        const x = h('button', 'ar-box' + (i === at ? ' on' : ''), String(i + 1)); x.type = 'button'; x.id = 'ar-' + i; x.dataset.at = i; put(x, b, i); x.onkeydown = keys(i);
        x.onfocus = () => { if (at === i) return; at = i; frame.querySelectorAll('.ar-box').forEach(o => o.classList.toggle('on', o === x)); const off = document.getElementById('ar-off'); off.setAttribute('aria-disabled', 'false'); off.dataset.tip = 'Takes the picked area out.'; said(words()); }; return x;
      }));
      frame.style.aspectRatio = String(shape); said(words());
    }
    function look() {   // after any changed value: shown with My areas alone, drawn again where another program stored other boxes
      el.hidden = pick.value !== 'Mine';
      if (el.hidden || hand || saving || drawn === s.value) return;
      drawn = s.value; const got = read(s.value, s.texts); boxes = got || []; at = -1; redraw(el, fill);
      if (!got) said('The stored areas could not be read. A new area takes their place.');
    }
    return { el, look, read: async () => {}, own: (r, [row], byKey, changed) => { s = row; pick = byKey('Areas'); tell = changed; s.quiet = true; pick.says = v => { const n = (read(s.value, s.texts) || []).length; return v !== 'Mine' ? Says.word(pick, v) : n ? n + ' of your own' : 'none drawn yet'; }; },   // the one line about both rows
      film: x => { shape = x || SHAPE; frame.style.aspectRatio = String(shape); } };   // x: width / height of the film that plays; 0: none plays
  }
  const api = { block, read, text, move, size, place, MOST };
  if (typeof module !== 'undefined') module.exports = api; else window.Areas = api;
})();

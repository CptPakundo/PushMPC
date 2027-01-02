// What the viewer sees of us on the page: one line in the corner for a few seconds, and our button in the player's own bar. Both are gone without a trace at the end.
const SHOWN = 4000;   // ms a line stays (the players' status on "Brief at start")
const ICON = 'M4 5v14l8-7zM12 5v14l8-7z';
export class Line {
  /** says it in the top left corner of `box` (the player), which stays as the site made it */
  say(box, text) {
    clearTimeout(this.timer); if (!box || !text) return this.close(); const e = this.e ||= document.createElement('div');
    Object.assign(e.style, { position: 'absolute', left: '12px', top: '12px', zIndex: 60, maxWidth: 'calc(100% - 24px)', padding: '6px 10px', borderRadius: '6px', background: 'rgba(18,20,24,.82)', color: '#f2f4f7', font: '500 13px/1.35 system-ui, sans-serif', pointerEvents: 'none', textAlign: 'left' });
    e.setAttribute('role', 'status'); e.textContent = text; if (e.parentElement !== box) box.append(e); this.timer = setTimeout(() => this.close(), SHOWN);
  }
  close() { clearTimeout(this.timer); this.e?.remove(); this.e = null; }
}
export class Button {
  constructor(click) { this.click = click; }
  /** stands first in the site's bar; on: pressed or not; text: what it says under the pointer */
  put(bar, on, text) {
    if (!bar) return this.close();
    if (!this.e) {
      const b = this.e = document.createElement('button'), s = document.createElementNS('http://www.w3.org/2000/svg', 'svg'), p = document.createElementNS('http://www.w3.org/2000/svg', 'path'); b.type = 'button'; s.setAttribute('viewBox', '0 0 24 24'); p.setAttribute('d', ICON); p.setAttribute('fill', 'currentColor'); s.append(p); b.append(s);
      Object.assign(b.style, { appearance: 'none', background: 'none', border: 0, margin: 0, padding: 0, width: '40px', height: '100%', minHeight: '24px', color: 'inherit', cursor: 'pointer', display: 'inline-flex', alignItems: 'center', justifyContent: 'center', verticalAlign: 'top' }); Object.assign(s.style, { width: '22px', height: '22px', pointerEvents: 'none' });
      b.addEventListener('click', e => { e.stopPropagation(); this.click(); });
    }
    const b = this.e; b.style.opacity = on ? 1 : .55; b.setAttribute('aria-pressed', String(on)); b.setAttribute('aria-label', text); b.title = text; if (b.parentElement !== bar) bar.prepend(b);
  }
  close() { this.e?.remove(); this.e = null; }
}

// PushMPC companion app: the one tooltip component. Any element with data-tip gets an informative tooltip that shows on
// pointer hover AND on keyboard focus (checklist 6), hides on leave, blur or Escape. One #tip element per page,
// linked by aria-describedby while shown. Styles live in style.css (#tip).
(() => {
  const tip = document.createElement('div');
  tip.id = 'tip'; tip.setAttribute('role', 'tooltip'); tip.hidden = true;
  let owner = null;
  const said = el => el.querySelector('select,input') || el;   // what has the focus is what a screen reader describes
  const show = el => {
    owner = el; tip.textContent = el.dataset.tip; tip.hidden = false;
    said(el).setAttribute('aria-describedby', 'tip');
    const r = el.getBoundingClientRect(), w = tip.offsetWidth, h = tip.offsetHeight;
    const below = r.bottom + 8 + h <= innerHeight;
    tip.style.left = Math.max(4, Math.min(r.left, innerWidth - w - 4)) + 'px';
    tip.style.top = (below ? r.bottom + 8 : r.top - 8 - h) + 'px';
  };
  const hide = () => { if (owner) said(owner).removeAttribute('aria-describedby'); owner = null; tip.hidden = true; };
  const target = e => e.target.closest && e.target.closest('[data-tip]');
  const on = e => { const el = target(e); if (el && el !== owner) show(el); };
  const off = e => { const el = target(e); if (el === owner && !(e.relatedTarget && el.contains(e.relatedTarget))) hide(); };
  document.addEventListener('pointerover', on); document.addEventListener('focusin', on);
  document.addEventListener('pointerout', off); document.addEventListener('focusout', off);
  document.addEventListener('keydown', e => { if (e.key === 'Escape') hide(); });
  const init = () => { document.body.append(tip); const f = document.activeElement; if (f && f.dataset && f.dataset.tip) show(f); };
  document.readyState === 'loading' ? document.addEventListener('DOMContentLoaded', init) : init();
})();

// Companion app: the window's pages and the ways between them: a sidebar (a list walked with the arrow keys), in a narrow window one drop-down
// in its place (style.css shows one of the two), and a page under a page with its way back. Which page is open is remembered by the window alone.
// Nav.make([{id, label, line, el, open}]) -> {side, pick, panels, go(id), under(id, el)}. line = a rule above the name. open = called when the page is shown. go = opens a page and takes the focus along.
// under = puts el under the page id -> open(), which shows it in that page's place; Back returns the focus to where it was.
(() => {
  const { h, dd, label, btn } = typeof module !== 'undefined' ? require('./dom.js') : window.Dom;
  function make(pages) {
    const side = h('div', 'nav'), pick = h('div', 'pick'), at = id => all.find(p => p.id === id);
    side.setAttribute('role', 'tablist'); side.setAttribute('aria-orientation', 'vertical'); side.setAttribute('aria-label', 'Pages');
    const show = id => {
      all.forEach(p => { const on = p.id === id; p.name.setAttribute('aria-selected', String(on)); p.name.tabIndex = on ? 0 : -1; p.panel.hidden = !on; if (p.close) p.close(); });
      const open = at(id).open; if (open) open();
      field.set(names, id); window.scrollTo(0, 0);
    };
    const go = id => { show(id); (at(id).name.offsetParent === null ? field.sel : at(id).name).focus(); };   // null = the sidebar is not drawn
    const all = pages.map((p, i) => {
      const name = h('button', '', p.label), panel = h('div'), n = pages.length; name.type = 'button'; name.id = 't-' + p.id; panel.id = 'p-' + p.id;
      name.setAttribute('role', 'tab'); name.setAttribute('aria-controls', panel.id); panel.setAttribute('role', 'tabpanel'); panel.setAttribute('aria-labelledby', name.id);
      name.onclick = () => show(p.id);
      name.onkeydown = e => { const to = { ArrowDown: (i + 1) % n, ArrowUp: (i + n - 1) % n, Home: 0, End: n - 1 }[e.key]; if (to !== undefined) { e.preventDefault(); go(pages[to].id); } };
      if (p.line) { const l = h('hr'); l.setAttribute('role', 'none'); side.append(l); }
      side.append(name); panel.append(p.el);
      return { ...p, name, panel };
    });
    const names = pages.map(p => [p.id, p.label]), field = dd(names, pages[0].id, 'The page shown below.', show); field.sel.id = 'nav-page';
    pick.append(label('unseen', 'Page', field), field);
    function under(id, el) {
      const p = at(id), top = h('div', 'crumb'), box = h('div'); let from; box.hidden = true;
      const turn = on => { p.el.hidden = on; box.hidden = !on; };
      const back = btn('btn sm', 'Back to ' + p.label, 'Returns to the page this one was opened from. Changes are already saved.', () => { turn(false); const to = from && document.getElementById(from); if (to) to.focus(); });   // by its id: it may have been drawn anew
      back.id = 'b-' + id; top.append(back); box.append(top, el); p.panel.append(box); p.close = () => turn(false);
      return () => { from = document.activeElement && document.activeElement.id; turn(true); window.scrollTo(0, 0); back.focus(); };
    }
    show(pages[0].id);
    return { side, pick, panels: all.map(p => p.panel), go, under };
  }
  const api = { make };
  if (typeof module !== 'undefined') module.exports = api; else window.Nav = api;
})();

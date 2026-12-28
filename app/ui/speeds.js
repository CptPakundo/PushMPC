// Companion app: what Auto knows of the speed of this PC (app/host/speed_requests.h): how many methods were measured here, the list on demand, and the
// one button that measures again (component_requests.h kMeasureRun). The figures are read when the page is; the run is looked at only while it runs and this
// page is on the screen: no clock while the window is hidden or another page is open.
(() => {
  const { h, btn, held, redraw, cap } = typeof module !== 'undefined' ? require('./dom.js') : window.Dom;
  const LOOK = 2000;   // ms between two looks at the run
  const day = t => new Date(t).toLocaleDateString([], { dateStyle: 'medium' });
  const line = ({ known, rows }) => {
    const n = rows.filter(r => r.measured).length, all = rows.length, left = all - n, s = k => k + (k === 1 ? ' method' : ' methods');
    if (!n) return 'No speed is measured on this PC yet. Auto uses first estimates.';
    return 'Speeds measured on this PC: ' + (!known ? s(n) + '. Auto uses first estimates for the others.' : !left ? (all > 1 ? 'all ' : '') + s(all) + '.' : n + ' of ' + s(all) + '. ' + (left === 1 ? '1 is a first estimate.' : left + ' are first estimates.'));
  };
  // what a figure was taken at; a level that is no plain word or number is the engine's own and is left out
  const taken = r => [/^\d$/.test(r.level) ? 'Level ' + r.level : /^[a-z]+$/.test(r.level) ? cap(r.level) : '', r.times > 1 ? r.times + 'x' : '', r.in.join('x') + (r.in.join() === r.out.join() ? '' : ' to ' + r.out.join('x'))].filter(Boolean).join(', ');
  const facts = r => r.measured ? [r.ms.toFixed(1) + ' ms', day(r.at)] : ['about ' + r.ms.toFixed(1) + ' ms', 'first estimate'];
  const COLS = [['Method'], ['Time per film picture', 'How long the graphics card works on one picture of the film. With 4x that includes the three pictures added to it.'], ['Measured', 'A first estimate comes from other PCs. Auto counts with it until this PC has measured the method.']];
  // the run's last word (app/components/measure.h): rest: the next start may bring what is missing; lost: the parts it gave up, which only Measure again (or another version of them) asks anew
  const words = w => {
    if (w.running) return 'Your PC is being measured. It ends by itself, and at once when you open a video.';
    const l = w.last || {}, lost = l.lost || [], all = lost.length > 1 ? lost.slice(0, -1).join(', ') + ' and ' + lost[lost.length - 1] : lost[0];
    return (l.step === 'got' ? 'Your PC is measured.' : 'Not finished: ' + (l.step === 'keep' ? l.why : 'the measuring broke off') + '.' + (l.rest === false ? '' : ' What was measured stays; the rest comes when this app starts again, or with Measure again.'))
      + (all ? ' ' + all + ' could not be measured; Measure again tries ' + (lost.length > 1 ? 'them' : 'it') + ' once more.' : '');
  };
  function block(ask) {
    const el = h('div'), told = h('p', 'now-s'), list = h('div'), row = h('div', 'hp-ask sp-do'), run = h('p', 'hp-note'); run.setAttribute('role', 'status');
    let drawn, timer = 0, busy = false;
    const again = btn('btn', 'Measure again', 'Times what your PC can do, without a video, and takes the place of every figure in this list. Auto plans with it from the next video on. It stops when you open a video.', async () => {
      try { await ask('components.measure', { again: true }); } catch (e) { run.textContent = 'The measuring could not be started; try again.'; return; } await read(); });
    again.id = 'sp-again'; row.append(again, run); el.append(told, list, row);
    function fill(m) {
      const open = !!list.querySelector('details[open]'); told.textContent = line(m); if (!m.rows.length) return list.replaceChildren();
      const f = h('details', 'fold'), t = h('table', 'sp'), head = h('tr'); f.open = open;
      COLS.forEach(([x, tip]) => { const c = h('th', '', x, tip); c.scope = 'col'; if (tip) c.tabIndex = 0; head.append(c); }); t.append(head);
      m.rows.forEach(r => { const l = h('tr'), [ms, when] = facts(r), c = h('td', '', ms); c.append(h('small', '', taken(r))); l.append(h('td', '', r.label), c, h('td', '', when)); t.append(l); });
      f.append(h('summary', '', 'Show the speeds'), t); list.replaceChildren(f);
    }
    // the run: one look after another while it runs; the frame the browser waits for never comes in a hidden window
    async function look() {
      clearTimeout(timer); if (el.offsetParent === null) return;   // another page is open: open() looks again
      let w; try { w = (await ask('components.work')).runs.find(r => r.id === 'measure'); } catch (e) { return; }
      const was = busy; busy = !!w && w.running; again.setAttribute('aria-disabled', String(busy)); if (w) run.textContent = words(w);
      if (busy) timer = setTimeout(() => requestAnimationFrame(look), LOOK); if (busy || was) await figures();   // each one shows as it comes
    }
    async function figures() {
      let m; try { m = await ask('speeds.read'); } catch (e) { drawn = undefined; told.textContent = 'The speeds could not be read'; return; }
      const now = JSON.stringify(m); if (now !== drawn) { drawn = now; redraw(el, () => fill(m)); }
    }
    async function read() { await figures(); await look(); }
    return { el, read, open: read };
  }
  const api = { block, line, taken, words };
  if (typeof module !== 'undefined') module.exports = api; else window.Speeds = api;
})();

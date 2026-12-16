// Companion app: the Components page: every optional part of the app, grouped by what it does for the user. Which state a row is in and
// what may be done with it is the engine's answer (logic/components/operations.h ListJson); every word is the catalogue's
// (schema/components.json, in PmComponents). No part is known here: a new catalogue row appears by itself.
// Components.block(ask) -> {el, read} (app.js blocks). ask: components.list, components.run {op, id, withDependants} and components.work (the runs
// this window started: {op, id, running, done, last: the engine's last line}); work is asked again only while one runs. A row = name,
// version, state and the main operation; the others, the facts and what happened stand behind it. An operation that touches a player, costs
// something or takes other parts along says so first and waits for the answer. What is said of a part's version is the first of the words' versions whose
// is fits its row; the line above the parts (words' ops with all) is about every part. A state, part or operation the words lack keeps the engine's own words, without a button.
(() => {
  const node = typeof module !== 'undefined';
  const { h, btn, card, held, list, redraw, cap } = node ? require('./dom.js') : window.Dom;
  const LOOK = 1000;   // ms between two looks at a running operation
  const ALL = '*';     // component_requests.h kAllParts: the run that is about every part
  const fill = (t, v) => t.replace(/\{(\w+)\}/g, (_, k) => v[k]);
  const at = (o, path) => path.split('.').reduce((x, k) => x && x[k], o);
  const fits = (o, is) => Object.entries(is).every(([k, v]) => typeof v === 'boolean' ? !!at(o, k) === v : at(o, k) === v);
  const when = t => new Date(t).toLocaleString([], { dateStyle: 'medium', timeStyle: 'short' });
  // of(W, host) -> block: a page of such rows. W = its words (groups, states, ops, ends, texts); host = {list: the request of its rows, rows(answer),
  // about(row): {group, about, fits, before}, run(row, op): the request of an operation}. ops direct = it opens something and is no run. A row's
  // now = another word for its state, held = why its operations wait (players.js). all(answer) = the line above the rows: {on, looked, metered}, none = no line
  const of = (W, host) => {
  const T = W.texts;
  const size = n => n >= 1e9 ? (n / 1e9).toFixed(1) + ' GB' : Math.max(1, Math.round(n / 1e6)) + ' MB';
  const state = r => W.states[r.state] || { say: cap(r.note || r.why || r.state) };
  const about = r => { const x = host.about(r); return x === undefined ? { group: W.groups.find(g => g.other).id, about: '' } : x; };
  const group = r => about(r) && (state(r).group || about(r).group);   // '' = a part of the app itself: no row here
  const word = (r, op) => (state(r).ops || {})[op] || W.ops[op].say;
  // what is to be said of its version: {say, note, op, loads}; a word for a newer one that no rule knows is said as it is
  const version = r => {
    const rule = state(r).versions && (W.versions || []).find(v => fits(r, v.is)) || { is: {} }, x = { new: r.found && r.found.version || T.new };
    return r.found && state(r).versions && !rule.is['found.state'] ? { say: x.new + ': ' + r.found.state, note: r.found.why } : { ...rule, say: rule.say && fill(rule.say, x), note: [rule.note, r.found && rule.is['found.state'] && r.found.why && why(r, r.found.why, [r])].filter(Boolean).join(' ') };
  };
  const ops = r => [...new Set([version(r).op, ...r.ops, ...(state(r).versions ? Object.keys(W.ops).filter(o => W.ops[o].is && fits(r, W.ops[o].is)) : [])])].filter(o => W.ops[o]);
  // the engine's reason as a sentence: "<part> could not ..." keeps the part's name (its id becomes it), else the name goes where the row says it
  const why = (r, t, rows) => { for (const x of rows) for (const n of [x.id, x.name]) if (t.startsWith(n + ': ')) { t = t.slice(n.length + 2); t = t.startsWith('could not ') ? x.name + ' ' + t : x.id === r.id ? t : x.name + ': ' + t; }
    return t && t[0].toUpperCase() + t.slice(1) + (/\.$/.test(t) ? '' : '.'); };
  // how a run ended: a key of W.ends, '' = done
  const end = w => !w || w.running ? '' : w.gone ? 'stopped' : W.ops[w.op].newest && (!w.last || !('ok' in w.last) || w.last.state) ? (w.code === 1 && !w.last ? 'failed' : '') : !w.last || !('ok' in w.last) ? 'silent' : w.last.ok ? (w.last.why && !(w.last.fetched || []).length && !(w.last.removed || []).length ? 'nothing' : '') : W.ends[w.last.why] ? w.last.why : w.last.inUse ? 'inUse' : 'failed';
  const asks = (r, op) => [r.id === ALL ? r.before[W.ops[op].before] : (about(r).before || {})[W.ops[op].before], op === 'uninstall' && r.goes.length && fill(T.goes, { list: list(r.goes) }), op === 'install' && r.comes.length && fill(T.comes, { list: list(r.comes) })].filter(Boolean).join(' ');

  function block(ask) {
    const el = h('div'), body = h('div', 'parts'), said = h('p', 'unseen'), open = new Set(), folds = new Map(), runs = new Map();
    said.setAttribute('role', 'status'); el.append(body, said);
    let rows = [], all = null, drawn = '', asking = null, timer = 0;   // all: the line above the rows; asking: {id, op} waiting for the user's answer
    const far = w => w.total ? ', ' + fill(T.bytes, { n: size(w.loaded), of: size(w.total) }) : '';
    const doing = (w, r) => w.stopping ? T.stopping : W.ops[w.op].doing + (far(w) || (!w.done ? '' : w.id !== ALL ? (r.files ? ', ' + fill(T.files, { n: w.done, of: r.files }) : '') : r.id === ALL ? ', ' + fill(T.parts, { n: w.done }) : ''));
    const said1 = r => { const v = version(r); return v.say || state(r).say + (state(r).loads && r.size ? ', ' + size(r.size) : ''); };   // nobody says how large a maker's newer version is: no size
    const what = r => { const w = runs.get(r.id), e = end(w);
      const every = runs.get(ALL);
      return w && w.running ? doing(w, r) : every && every.running && every.at === r.id ? doing(every, r) : e === 'stopped' ? said1(r) : e && r.state !== 'failed' ? e === 'nothing' ? T.nothing : W.ops[w.op].failed : r.now || said1(r); };
    const names = ids => list(ids.map(x => (rows.find(r => r.id === x) || { name: x }).name)), some = (l, text) => l && l.length ? fill(text, { list: names(l) }) : '';
    const happened = r => { const w = runs.get(r.id), e = end(w), l = e && w.last || {};   // a run about every part says which were done, which not and which are in use (operations.h RunJson)
      if (e === 'stopped') return [W.ends.stopped, some(l.done, T.before)].filter(Boolean).join(' ');
      if (l.failed) return [some(l.failed, T.failed) && some(l.failed, T.failed) + ' ' + W.ends.failed, some(l.inUse, T.inUse) && some(l.inUse, T.inUse) + ' ' + W.ends.inUse].filter(Boolean).join(' ');
      return e === 'failed' || e === 'inUse' ? (w.last ? why(r, w.last.why, rows) + ' ' : '') + W.ends[e] : e ? W.ends[e] : r.state === 'failed' && !(w && w.running) ? why(r, r.note, rows) + ' ' + W.ends.failed : ''; };
    const need = r => r.state === 'failed' || !!end(runs.get(r.id));
    const go = (r, op) => { const t = asks(r, op); if (!t) return start(r, op); asking = { id: r.id, op }; open.add(r.id); draw(); focus(r, 'yes'); };
    const focus = (r, k) => { const x = document.getElementById('c-' + r.id + k); if (x) x.focus(); };
    async function start(r, op) {
      if (W.ops[op].direct) return ask(...host.run(r, op)).catch(e => { runs.set(r.id, { id: r.id, op, running: false, last: { ok: false, why: e.message } }); open.add(r.id); draw(); tell(r); });
      const w = { id: r.id, op, running: true, done: 0, last: null };
      asking = null; runs.set(r.id, w); draw(); focus(r, '');
      try { await ask(...host.run(r, op)); }
      catch (e) { Object.assign(w, { running: false, last: { ok: false, why: e.message, fetched: [], removed: [] } }); open.add(r.id); return draw(), tell(r); }
      look();
    }
    async function stop(id) { const w = runs.get(id); w.stopping = true; draw(); try { await ask('components.stop', { id }); } catch (e) { } look(); }
    const take = l => { for (const w of l) { const was = runs.get(w.id), same = was && was.op === w.op && was.stopping; runs.set(w.id, { ...w, ...(same ? w.running ? { stopping: true } : { gone: !(w.last && w.last.ok) } : {}) }); } };   // a run the user stopped says so, whatever its last line was
    const tell = r => { said.textContent = r.id === ALL ? document.getElementById('c-' + ALL).textContent : [r.name + ': ' + what(r) + '.', happened(r)].filter(Boolean).join(' '); };
    function look() { clearTimeout(timer); if ([...runs.values()].some(w => w.running)) timer = setTimeout(work, LOOK); }
    async function work() {   // the runs as they are now; one that ended = the list anew
      const was = [...runs.values()].filter(w => w.running).map(w => w.id);
      try { take((await ask('components.work')).runs); } catch (e) { }
      const ended = was.filter(id => !runs.get(id).running);
      if (ended.length) await parts(); else draw();
      ended.forEach(id => { const r = id === ALL ? all : rows.find(x => x.id === id); if (!r) return; if (need(r)) { open.add(id); draw(); } tell(r); });
      look();
    }
    async function parts() {
      try { const m = await ask(host.list), x = host.all && host.all(m); rows = host.rows(m).map(r => x ? { ...r, ...x } : r); all = x && bar(x); } catch (e) { if (!rows.length) body.replaceChildren(h('span', 'hp-note', T.unread)); return; }
      draw();
    }
    // every part in one row: what the line above says and asks
    const bar = x => { const back = rows.filter(r => r.taken), out = rows.filter(r => version(r).loads && version(r).op), gone = rows.filter(r => r.wanted && r.size && state(r).missing);
      return { ...x, id: ALL, name: '', state: 'installed', ops: [], goes: [], comes: [], note: '', out: out.length > 0, missing: gone.length > 0, size: gone.reduce((n, r) => n + r.size, 0),
        before: { tested: T.tested + (back.length ? ' ' + fill(T.back, { list: list(back.map(r => r.name)) }) : '') } }; };
    const stopper = (w, id) => { const b = btn('btn sm', T.stop, T.stopTip, () => stop(w.id), w.stopping); b.id = id + 'stop'; return b; };
    const tip = (r, op) => W.ops[op].tip + (W.ops[op].loads && r.size ? ' ' + fill(T.upTo, { size: size(r.size) }) : '');
    function question(r, id) {
      const op = asking.op, t = h('p', 'all tx', asks(r, op)), p = h('div', 'all hp-ask'), yes = btn('btn sm p', word(r, op), '', () => start(r, op)), no = btn('btn sm', T.cancel, '', () => { asking = null; draw(); focus(r, ''); });
      t.id = id + 'why'; yes.id = id + 'yes'; no.id = id + 'no'; yes.setAttribute('aria-describedby', t.id);
      p.onkeydown = e => { if (e.key === 'Escape') no.onclick(); };
      p.append(yes, no); return [t, p];
    }
    function line() {
      const w = runs.get(ALL), busy = !!w && w.running, id = 'c-' + ALL, el = h('div', 'every'), p = h('p', 'now-s'), n = rows.find(r => busy && r.id === w.at); p.id = id; p.tabIndex = -1;
      p.textContent = busy ? doing(w, all) + (n ? ': ' + n.name : '') : end(w) ? happened(all) : [w && w.last && w.last.ok && W.ops[w.op].done, !all.on ? T.off : all.looked ? fill(T.looked, { when: when(all.looked) }) : T.never, all.on && all.metered && T.metered].filter(Boolean).join(' ');
      el.append(p); if (asking && asking.id === ALL) { el.append(...question(all, id)); return el; }
      const b = h('div', 'hp-ask'), now = { ...all, idle: ![...runs.values()].some(x => x.running) }, act = o => { const a = btn('btn sm', W.ops[o].say + (W.ops[o].loads && all.size ? ', ' + size(all.size) : ''), W.ops[o].tip, () => go(all, o), busy); a.id = id + o; return a; };
      b.append(...Object.keys(W.ops).filter(o => W.ops[o].all && fits(now, W.ops[o].all)).map(act), ...(busy && w.stop ? [stopper(w, id)] : [])); el.append(b); return el;
    }
    function row(r) {
      const x = about(r), w = runs.get(r.id), busy = !!w && w.running, v = version(r), can = ops(r), is = open.has(r.id), id = 'c-' + r.id;
      const b = h('div', 'row part'), head = h('div', 'rh', undefined, is ? '' : x.about), calm = !busy && !need(r) && r.state !== 'update' && !v.op;
      b.setAttribute('role', 'listitem'); head.setAttribute('role', 'button'); head.tabIndex = 0; head.id = id; head.setAttribute('aria-expanded', String(is)); head.setAttribute('aria-controls', id + 'd');
      head.append(h('span', 'cv'), h('span', 'nm', r.name), h('span', 'ver', r.version), h('span', calm ? 'st t2' : 'st', what(r)));
      const flip = () => { is ? open.delete(r.id) : open.add(r.id); if (asking && asking.id === r.id) asking = null; draw(); };
      head.onclick = flip; head.onkeydown = e => { if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); flip(); } };
      const act = (op, k, cls) => { const a = btn('btn sm' + cls, word(r, op), r.held && !W.ops[op].direct ? r.held : tip(r, op), () => go(r, op), busy || (r.held && !W.ops[op].direct)); a.id = id + k; a.setAttribute('aria-label', word(r, op) + ' ' + r.name); return a; };
      b.append(head, busy && w.stop ? stopper(w, id) : can.length ? act(can[0], 'm', calm && r.state === 'installed' ? ' q' : '') : h('span'));
      if (!is) return b;
      const d = h('div', 'det'), line = (k, v) => v && d.append(h('span', '', k), h('span', 'tx', v)), wide = v => { const p = h('p', 'all', v); d.append(p); return p; }; d.id = id + 'd';
      if (asking && asking.id === r.id) {
        d.append(...question(r, id)); b.append(d); return b;
      }
      const n = happened(r); if (n) wide(n).classList.add('tx');
      if (v.note) wide(v.note).classList.add('tx');
      wide([x.about, r.state === 'unfit' && x.fits, state(r).note].filter(Boolean).join(' '));
      line(T.newer, r.newer); line(T.listed, r.taken && r.listed); line(T.size, r.size && can.length ? size(r.size) : ''); line(T.neededBy, list(r.neededBy));
      if (can.length > 1) { const p = h('div', 'all hp-ask'); can.slice(1).forEach(op => p.append(act(op, op, ''))); d.append(p); }
      b.append(d); return b;
    }
    function draw() {
      const now = JSON.stringify([rows, all, [...runs], [...open], asking]);
      if (now === drawn) return;
      if (held(body)) return void setTimeout(draw, LOOK / 10);   // a button being pressed keeps its place until it is let go
      drawn = now;
      redraw(body, () => {
        const cards = W.groups.map(g => {
          const l = rows.filter(r => group(r) === g.id); if (!l.length) return null;
          const c = card(g.label, g.fold), box = h('div'); box.setAttribute('role', 'list'); box.setAttribute('aria-label', g.label);
          if (g.fold) { c.open = folds.has(g.id) ? folds.get(g.id) : l.some(need) || l.length === rows.length; c.firstChild.onclick = () => folds.set(g.id, !c.open); }
          box.append(...l.map(row)); c.append(box); return c;
        }).filter(Boolean);
        body.replaceChildren(...(all ? [line()] : []), ...(cards.length ? cards : [h('span', 'hp-note', T.none)]));
      });
    }
    const read = async () => { try { take((await ask('components.work')).runs); } catch (e) { } await parts(); look(); };
    return { el, read };
  }
  return block;
  };
  const P = node ? require('./pm_components.js') : window.PmComponents;
  const block = of(P, { list: 'components.list', rows: m => m.rows, about: r => P.rows[r.row], all: m => m.newest && { on: m.newest.on, looked: m.newest.looked, metered: !!m.metered },
    run: (r, op) => P.ops[op].every ? ['components.provision', {}] : P.ops[op].newest ? ['components.newest', r.id === ALL ? { do: op } : { do: op, id: r.id }] : ['components.run', { op, id: r.id, withDependants: op === 'uninstall' && r.goes.length > 0 }] });
  const api = { block, of, fill };
  if (node) module.exports = api; else window.Components = api;
})();

'use strict';
// The user guide's tables of settings: every setting the app offers, in the app's own groups (schema/layout.json tabs: a page a heading, a card a table, a
// closed card a closed block), from its row in schema/settings.json: the name, the choices with the default in bold, what it does (the tip, then the guide's
// own words) and where it counts (the routes, as the app's tips say it). Nothing is named here: a new setting stands in the guide by itself.
// guide = a row's words for the guide alone: says (after the tip), name (a row whose block in the app names it), choices (a row whose words come from elsewhere),
// where (a row no route takes: the app does it). t.guideWays = how the guide calls each of t.ways.
const fail = (m) => { throw new Error(`guide's settings: ${m}`); };
const list = (a) => (a.length < 2 ? a.join('') : `${a.slice(0, -1).join(', ')} and ${a[a.length - 1]}`);

function choices(x) {
    if (x.guide?.choices) return x.guide.choices;
    if (x.list && x.words.length < 2) fail(`${x.field}: its words come from elsewhere (list ${x.list}), guide.choices says them`);
    const unit = x.unit || '', bold = (s, on) => (on ? `**${s}**` : s), order = x.pageItems || x.words.map(([w]) => w);
    const all = order.map((w) => bold(x.say?.[w] || w || fail(`${x.field}: a word without a name`), w === x.default));
    if (x.rng) { const [lo, hi] = x.rng.map(Number); all.push(`${lo}${unit.trim() === unit ? unit : ''} to ${hi}${unit}`); }
    return all.join(all.some((w) => w.includes(',')) ? '; ' : ', ') + (x.val.has(x.default) ? '' : ` (**${x.default}${unit}**)`);
}
// where a row counts: Windows = PushMPC's main engine, then the other ways to run (t.ways) that take the row, those with the same players together
function where(x, t, P, of) {
    if (x.guide?.where) return x.guide.where;
    const { notOn = [], but = [], notIn } = of(x), uniq = (l) => [...new Set(l)], name = (o) => t.hosts[o].name;
    const takes = (r, w) => (!r.state(x) || r.byOption.includes(x.field)) && (r.onlyOn[x.field] || w) === w, hosts = (l) => uniq(l.flatMap((r) => r.hosts)).map(name);
    const main = P.filter((r) => r.engine === 'pushcore'), all = hosts(main), has = hosts(main.filter((r) => takes(r)));
    if (!has.length) fail(`${x.field}: no route takes it: guide.where says who does`);
    const few = has.length * 2 < all.length, windows = `Windows${few ? `, only in ${list(has)}` : ''}`, not = (l) => (l.length && !few ? `, not in ${list(l)}` : ''), file = ` (\`${x.key}\`)`;   // file: its name in settings.ini, which Linux and a Mac read
    if (!notOn.length && !few) return `everywhere${not(notIn)}${file}`;
    const on = notOn.length ? t.ways.filter((w) => !notOn.includes(w)) : [], outputs = but.filter((b) => !main.some((r) => r.anyEngine.some((e) => e.as === b)));
    if (!on.length && !outputs.length) return windows + not(notIn.filter((n) => !hosts(P).includes(n) || all.includes(n)));
    const by = new Map();   // a player is named where others that run the same way do without the row
    for (const w of on) {
        const at = P.filter((r) => r.ways.includes(w)), who = hosts(at.filter((r) => takes(r, w))), say = who.length < hosts(at).length ? ` in ${list(who)}` : '';
        by.set(say, [...(by.get(say) || []), t.guideWays[w] || fail(`guideWays: ${w}`)]);
    }
    return `${windows}; also ${[...[...by].map(([say, l]) => list(l) + say), ...outputs].join('; ')}${not(notIn)}${file}`;
}

function md(t, R, P, tabs, of) {
    const cell = (s) => s.replace(/\|/g, '\\|'), out = [''];
    const line = (key) => {
        const x = R.find((r) => r.key === key), name = x.label || x.guide?.name || fail(`${x.field}: no name`), says = [x.tip, x.guide?.says, x.shut?.why].filter(Boolean).join(' ');
        if (!says) fail(`${x.field}: nothing says what it does`);
        for (const k of Object.keys(x.guide || {})) if (!['says', 'name', 'choices', 'where'].includes(k) || (k === 'name' && x.label)) fail(`${x.field}: guide.${k}`);
        return `| ${[name, choices(x), says, where(x, t, P, of)].map(cell).join(' | ')} |`;
    };
    for (const tab of tabs) {
        const cards = tab.cards.map((c) => ({ ...c, keys: c.rows.flatMap((r) => (typeof r === 'string' ? [r] : r.holds || [])) })).filter((c) => c.keys.length);
        if (!cards.length) continue;
        out.push(`### ${tab.label}`, '');
        let open = false;   // a table that the next card without a name of its own goes on
        for (const c of cards) {
            const rows = c.keys.map(line);
            if (open && !c.label) { out.splice(-1, 0, ...rows); continue; }
            if (c.fold) out.push(`<details><summary>${c.label}</summary>`, ''); else if (c.label) out.push(`**${c.label}**`, '');
            out.push('| Setting | Choices | What it does | Where it counts |', '|---|---|---|---|', ...rows, '');
            if (c.fold) out.push('</details>', '');
            open = !c.label;
        }
    }
    return out.join('\n');
}

module.exports = { md };

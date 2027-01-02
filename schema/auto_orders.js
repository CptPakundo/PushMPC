'use strict';
// Auto's orders per graphics card, for what cannot ask the policy engine: Setup's plan (Windows: pm_gpu.ps1, Linux: a block of setup.sh) and the
// user guide's table. The orders are the policy data's (schema/auto/types.json and the default preset), walked as logic/auto/policy.h order() walks
// them; a card's facts are schema/gpu.json's, the words needs.json's and settings.json's. No order, and no card, is named in this file.
const fs = require('fs'), path = require('path');

const list = (v) => [].concat(v ?? []), fail = (m) => { throw new Error(`auto orders: ${m}`); };
const TESTED = '*';   // Setup's mark behind a method the card gets only once it has passed its test there (MEANS); the guide's: †
const MEANS = `${TESTED} once it has passed its test on this card`;

// the provider ids of `type` in Auto's order under the facts: a layer's first row whose "when" holds (a fact not given fails), its entries whose
// "when" holds; a provider's entries come from the first layer whose row names it
function order(layers, type, facts) {
    const meets = (w) => Object.entries(w || {}).every(([k, v]) => k in facts && list(v).some((x) => String(x) === String(facts[k])));
    const id = (e) => e.provider ?? e, rows = layers.map((l) => list(l.orders).find((r) => r.type === type && meets(r.when)));
    return rows.flatMap((r, i) => (r ? r.order.filter((e) => meets(e.when) && rows.findIndex((x) => x && x.order.some((o) => id(o) === id(e))) === i).map(id) : []));
}

function load(root, valueOf) {   // valueOf: gen.js needsData's, a provider -> its enum value ("FgMethod::Vfg"), null without one
    const text = (rel) => fs.readFileSync(path.join(root, rel), 'utf8'), json = (rel) => JSON.parse(text(rel));
    const T = json('schema/auto/types.json'), needs = json('schema/auto/needs.json'), gpu = json('schema/gpu.json');
    const layers = [json(`schema/auto/policy/${T.defaultPolicy}.json`), T], settings = json('schema/settings.json').settings;
    // the enum values' own rows: caps.h kFgFacts (index = value), methods.h kUpRows; settings.h has the enums
    const most = +/^#define PUSHCORE_MAX_MULTIPLIER (\d+)/m.exec(text('engine/include/pushmpc/pushcore_abi.h'))[1], dmlMost = +/kDmlVfgMax = (\d+)/.exec(text('logic/auto/caps.h'))[1];
    const num = (e) => Object.fromEntries([...(new RegExp(`enum class ${e} \\{([^}]*)\\}`).exec(text('logic/settings/settings.h')) || fail(`no enum ${e}`))[1].matchAll(/(\w+) = (-?\d+)/g)].map((m) => [m[1], +m[2]]));
    const value = { FgMethod: num('FgMethod'), Upscaler: num('Upscaler') }, caps = {};
    const rowsFg = [.../kFgFacts\[\] = \{([\s\S]*?)\};/.exec(text('logic/auto/caps.h'))[1].matchAll(/\{ (kCap\w+), (\d+)/g)], fg = rowsFg.map((m) => m[1]);
    for (const [n, v] of Object.entries(value.FgMethod)) if (v > 0) caps[`FgMethod::${n}`] = fg[v];
    for (const m of text('logic/auto/methods.h').matchAll(/\{ Upscaler::(\w+),[^}]*?\b(kCap(?!Count)\w+)/g)) caps[`Upscaler::${m[1]}`] = m[2];
    const fact = (c, k) => (k.startsWith('!') ? c.fact[k.slice(1)] === false : !!c.fact[k]);
    const typeOf = (t) => T.types.find((x) => x.id === t), provider = (t, p) => valueOf(typeOf(t), needs.types[t], typeOf(t).impls.find((m) => m.provider === p));
    // one way a card comes by a method: it starts with it (caps), or a port, an unlock or an optional part can bring it there (needs.json brings, gpu.json adds)
    const has = (c, t, p, core = true) => { const v = provider(t, p); if (!v) return 'starts'; const cap = caps[v] || fail(`${v} has no capability row`);
        if (!core && cap === 'kCapVfg') return { native: 'starts', port: 'brought' }[(gpu.archs.find((a) => a.family === c.id && !a.card) || {}).vfg] || '';   // NVIDIA's engine outside the Windows core: gpu.json archs
        return c.caps.includes(cap) ? 'starts' : c.adds.includes(cap) || list(needs.brings[cap]).some((k) => k === '' || fact(c, k)) ? 'brought' : ''; };
    // a method's words: needs.json names (a card fact's own first), else the settings page's; page: the page's words first
    const word = (c, t, p, page) => { const n = needs.types[t].names?.[p] || {}, own = Object.keys(n).find((k) => k !== 'default' && fact(c, k)), v = provider(t, p);
        const r = settings.find((x) => x.capType === t), w = v && r.words.find(([, x]) => +x === value[v.split('::')[0]][v.split('::')[1]]), say = w && (r.say?.[w[0]] || w[0]);
        return own ? n[own] : (page ? say || n.default : n.default || say) || fail(`${t}: ${p} has no words`); };
    // the cards: each family, each chip and each adapter row that differs in what Auto starts with
    const family = (id) => gpu.families.find((f) => f.id === id) || fail(`no family ${id}`);
    const card = (f, own, key) => ({ ...key, id: f.id, guide: own.guide, fact: { ...f, ...own, family: f.name }, caps: f.caps, adds: [...list(f.adds), ...list(own.adds)] });
    const cards = [...gpu.families.slice(1).map((f) => card(f, f, { name: f.name })),
        ...gpu.chips.map((c) => card(family(gpu.vendors[c.vendor]), c, { name: c.name })),
        ...gpu.adapters.filter((a) => 'weak' in a).map((a) => card(family(gpu.vendors[a.vendor]), a, { vendor: a.vendor, keys: a.keys }))];
    // what Auto tries on a card with a film, before anything is measured there: [method, starts | brought] in order
    const facts = (c, core) => ({ core, family: c.id, animation: false, battery: false, xess: !!c.fact.xess,
        vfgAvailable: !!has(c, 'fg.method', 'nvidia.vfg', core) });
    const tries = (c, t, core = true) => order(layers, t, facts(c, core)).map((p) => [p, has(c, t, p, core)]).filter(([, h]) => h);
    const say = (c, t, l, page, mark = TESTED) => l.map(([p, h]) => word(c, t, p, page) + (h === 'brought' ? mark : '')).join(', ');
    // the most frames a method makes of one of the video's: its kFgFacts row (0: the core's own ceiling), less where a card runs NVIDIA's model through DirectML
    const reach = (c, p) => { const v = provider('fg.method', p), m = rowsFg[value.FgMethod[v.split('::')[1]]], [, cap, max] = m || fail(`${v} has no row`); return +max || (cap === 'kCapVfg' && !c.fact.nativeVfg ? dmlMost : most); };
    return { cards, tries, say, reach, gpu };
}

// Setup's line for one card: what runs on it, the best picture first
const line = (A, c, t, page, mark) => A.say(c, t, A.tries(c, t), page, mark);

function ps(A, esc) {   // pm_gpu.ps1: the rows and their one lookup (an adapter's own row, its chip's, its family's)
    const row = (c) => `fg = ${esc(line(A, c, 'fg.method'))}; sr = ${esc(`${line(A, c, 'upscale.method')} (${MEANS})`)}`;
    return ['# what Auto tries on each card, best first, from the policy data (schema/auto/types.json "orders"): fg frame generation, sr upscaling',
        '$PmAutoOrders = @{', ...A.cards.filter((c) => c.name).map((c) => `    ${esc(c.name)} = @{ ${row(c)} }`), '}',
        '$PmAutoAdapters = @(', ...A.cards.filter((c) => c.keys).map((c) => `    @{ Vendor = ${c.vendor}; Keys = @(${c.keys.map(esc).join(', ')}); ${row(c)} }`), ')',
        'function Get-AutoOrders($g) {',
        '    $v = [int]$g.Vendor; $n = "$($g.Name)".ToUpperInvariant()',
        '    foreach ($r in $PmAutoAdapters) { if ($r.Vendor -eq $v -and @($r.Keys | Where-Object { $n.Contains($_) }).Count) { return $r } }',
        '    $chip = Get-GpuChip $g; return $PmAutoOrders[$(if ($chip) { $chip.Name } else { Get-GpuFamily $g })]', '}'];
}

function sh(A, sq) {   // setup.sh's block: the family rule, and what makes frames with NVIDIA's engine there (the orders without PushMPC's Windows core)
    const G = A.gpu, hex = (v) => v.replace(/^0x/, '').toLowerCase(), name = (id) => G.families.find((f) => f.id === id).name;
    const engine = A.cards.filter((c) => c.name && c.caps.includes('kCapRtxVsr')).map((c) => [c.name, A.say(c, 'fg.method', A.tries(c, 'fg.method', false).filter(([p]) => p !== 'push.portable'))]);
    const out = [...new Set(engine.map(([, w]) => w))].map((w) => `        ${engine.filter((x) => x[1] === w).map(([n]) => sq(n)).join('|')}) echo ${sq(w.includes(TESTED) ? `${w} (${MEANS})` : w)} ;;`);
    return ['gpu_family() {   # of $gpu_vendor and $gpu_name', "    n=$(printf '%s' \"$gpu_name\" | tr 'a-z' 'A-Z')", '    case $gpu_vendor in',
        `        ''|${G.software.map(hex).join('|')}) echo none; return ;;`,
        ...[...new Set(G.names.map((r) => r.vendor))].map((v) => `        ${hex(v)}) case $n in\n${G.names.filter((r) => r.vendor === v).map((r) => `            ${r.keys.map((k) => `*"${k}"*`).join('|')}) echo ${sq(name(r.family))}; return ;;`).join('\n')}\n        esac ;;`),
        `        ${hex(G.rx.vendor)}) case $(printf '%s' "$n" | sed -n 's/.*RX *\\([0-9]*\\).*/\\1/p') in`,
        ...Object.entries(G.rx.first).map(([d, f]) => `            ${d}${'[0-9]'.repeat(G.rx.digits - 1)}) echo ${sq(name(f))}; return ;;`), '        esac ;;', '    esac', '    case $gpu_vendor in',
        ...Object.entries(G.vendors).map(([v, f]) => `        ${hex(v)}) echo ${sq(name(f))} ;;`), `        *) echo ${sq(name(G.other))} ;;`, '    esac', '}',
        'nvidia_fg() {   # of a family: what NVIDIA\'s engine makes frames with, as Auto picks it; nothing: that engine is not for this card', '    case $1 in', ...out, '    esac', '}'].join('\n');
}

function md(A) {   // the guide's table: neighbours with the same cells share a row
    const rows = [];
    const at = (c) => A.gpu.families.findIndex((f) => f.id === c.id) * 2 + (c.name === c.fact.family ? 1 : 0);   // a chip's or an adapter's row before its family's
    for (const c of A.cards.filter((x) => x.guide).sort((a, b) => at(a) - at(b))) {
        const cell = (t) => line(A, c, t, true, '†');
        const r = [cell('fg.method'), cell('upscale.method'), c.caps.includes('kCapNr') ? 'yes' : '–'], last = rows[rows.length - 1];
        if (last && String(last.r) === String(r)) last.names.push(c.guide); else rows.push({ names: [c.guide], r });
    }
    const far = new Map();   // how far each goes, the farthest first
    for (const c of A.cards.filter((x) => x.guide)) for (const way of A.tries(c, 'fg.method')) far.set(A.say(c, 'fg.method', [way], true, ''), A.reach(c, way[0]));
    const steps = [...new Set(far.values())].sort((a, b) => b - a).map((n) => `${[...far].filter(([, x]) => x === n).map(([w]) => w).join(', ')}: ${n}x`);
    return ['', '| Graphics card | Smoother motion | Sharper picture | Neural Rendering (if you turn it on) |', '|---|---|---|---|', ...rows.map((x) => `| ${[x.names.join(', '), ...x.r].join(' | ')} |`), '', `The most each one makes: ${steps.join('; ')}.`, ''].join('\n');
}

module.exports = { load, ps, sh, md };

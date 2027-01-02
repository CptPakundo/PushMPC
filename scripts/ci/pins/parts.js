#!/usr/bin/env node
// The files of other makers that a user's Setup and updater fetch, against their pins (pins.yml, verify). What there is to fetch says the catalogue
// (schema/components.json through schema/gen.js) and the pin data generated from it (scripts/pins.json): no list of parts stands here or in the workflow.
//   parts.js install <component engine's program> <empty folder> --os <os>[,<os>] --arch <arch> [--own yes] [--pins <file>]
//       Setup's own way: the engine installs every part of these systems and this processor, in the catalogue's order, into one install folder, so that
//       what several parts need is fetched once. Then every file the pins name is looked for on the disk: its size, its SHA-256; a copy is its original.
//       --own yes: only the parts with files of this processor's own, and what they need; the others' are the same files on every processor.
//       Windows: a part that lies in a .7z archive once more where tar.exe reads none: by 7-Zip's pinned extractor
//   parts.js addresses <folder> [--pins <file>] [--most <MB>]
//       Every address the engine may take another one for: a whole archive (it takes only the members it needs where the server lets it) and a file's other
//       places. A dead one is no fault a user sees while another serves, so nothing else names it. --most: nothing larger (a run by hand; it says what it left)
// Every part, file and address that is wrong is named; exit 0 = all are right, and there was something to check.
'use strict';
const fs = require('fs'), path = require('path'), crypto = require('crypto'), { spawnSync } = require('child_process');
const root = path.join(__dirname, '../../..'), catalogue = () => require(path.join(root, 'schema/gen.js')).loadComponents();

// the parts with pinned files of their own on this system and processor, in the catalogue's order: [id, key in pins.json]
const partsOf = (c, pins, os, arch) => c.components.filter((r) => r.source !== 'release' && 'part' in r.source).filter((r) => { const on = r.applies || {}; return (on.os || [c.catalogue.os[0]]).includes(os) && (on.arch || c.catalogue.arch).includes(arch); })
    .map((r) => [r.id, `${r.id}@${arch}` in pins ? `${r.id}@${arch}` : r.id]);
// the addresses install proves nothing of: [url, SHA-256, size or 0]
const addressesOf = (pins) => {
    const all = new Map(), add = (url, sha256, size) => all.set(url, [url, sha256, size || (all.get(url) || [])[2] || 0]);
    for (const row of Object.values(pins).filter((p) => p && p.files)) for (const f of row.files) {
        if (f.from) { if (f.archive) add(f.url, f.archive); else add(row.url, row.sha256, row.size); } else if (f.url && f.also) add(f.url, f.sha256, f.size);
        for (const a of f.also || []) add(a.url, a.from ? a.sha256 : f.sha256, a.from ? 0 : f.size);
    }
    return [...all.values()];
};
module.exports = { partsOf, addressesOf };
if (require.main !== module) return;

const sha = (file) => { const h = crypto.createHash('sha256'), fd = fs.openSync(file), b = Buffer.alloc(1 << 22); for (let n; (n = fs.readSync(fd, b)) > 0;) h.update(b.subarray(0, n)); fs.closeSync(fd); return h.digest('hex').toUpperCase(); };
const MB = (n) => `${(n / 1e6).toFixed(1)} MB`, [verb, ...rest] = process.argv.slice(2), plain = [], opt = { pins: path.join(root, 'scripts/pins.json') };
for (let i = 0; i < rest.length; i++) if (rest[i].startsWith('--')) opt[rest[i].slice(2)] = rest[++i]; else plain.push(rest[i]);
const pins = JSON.parse(fs.readFileSync(opt.pins, 'utf8')), bad = [], total = { what: 0, files: 0, bytes: 0 };
const wrong = (what, why) => { bad.push(what); console.log(`::error::${what}: ${why}`); };

// "" or what is wrong with the files of this part in the install folder
function look(dir, row) {
    let bytes = 0;
    for (const f of row.files) {
        const at = path.join(dir, f.rel), from = f.copy && path.join(dir, f.copy);
        if (!fs.existsSync(at) || (from && !fs.existsSync(from))) return { why: `${f.rel} did not come` };
        const size = fs.statSync(at).size, want = from ? [fs.statSync(from).size, sha(from)] : [f.size, f.sha256.toUpperCase()], is = [size, sha(at)];
        if (is.join() !== want.join()) return { why: `${f.rel} is ${is.join(' bytes, ')}; pinned: ${want.join(' bytes, ')}` };
        bytes += size;
    }
    return row.files.length ? { why: '', bytes } : { why: 'its pins name no file' };
}
// Setup's call of the engine: on Windows the updater's --components, which knows its system and processor itself
function install(program, dir, systems, arch, only, env = {}) {
    if (fs.existsSync(dir) && fs.readdirSync(dir).length) throw new Error(`${dir} is not empty: what lies there would count as fetched`);
    const c = catalogue(), windows = systems.includes(c.catalogue.os[0]);
    for (const os of systems) for (const [id, key] of partsOf(c, pins, os, arch).filter(([, k]) => !only || only.includes(k))) {
        const what = `${id} (${os}, ${arch})`, began = Date.now();
        if (!pins[key]) { wrong(what, 'the pins have no row for it'); continue; }
        const r = spawnSync(program, [...(windows ? ['--components'] : []), 'run', '--op', 'install', '--id', id, '--install-dir', dir, '--pins', opt.pins, ...(windows ? [] : ['--os', os, '--arch', arch, '--json'])],
            { encoding: 'utf8', windowsHide: true, maxBuffer: 1 << 28, env: { ...process.env, ...env } });   // it waits for the end, also of a program with windows
        const said = `${r.stdout || ''}${r.stderr || ''}`.split(/\r?\n/).filter((l) => l && !l.startsWith('{"step"')).pop() || '';
        if (r.status !== 0) { wrong(what, `the engine did not install it (${r.error ? r.error.message : `exit ${r.status}`}): ${said}`); continue; }
        const { why, bytes } = look(dir, pins[key]);
        if (why) { wrong(what, why); continue; }
        total.what++; total.files += pins[key].files.length; total.bytes += bytes;
        console.log(`ok  ${what}: ${pins[key].files.length} files, ${MB(bytes)}, ${((Date.now() - began) / 1000).toFixed(0)} s`);
    }
}
function addresses(dir, most) {
    fs.mkdirSync(dir, { recursive: true });
    const to = path.join(dir, 'one'), curl = (...a) => spawnSync('curl', ['-fsSL', '--proto', '=https', ...a], { encoding: 'utf8', windowsHide: true });
    for (const [url, want, size] of addressesOf(pins)) {
        if (most) { const n = Number((curl('-I', url).stdout.match(/^content-length: *(\d+)/gim) || ['']).pop().replace(/\D/g, '')); if (n > most * 1e6) { console.log(`not loaded, ${MB(n)}: ${url}`); continue; } }
        const r = curl('--retry', '3', '-o', to, url), got = r.status === 0 && fs.existsSync(to) ? fs.statSync(to).size : 0;
        if (r.status !== 0) wrong(url, `it did not come (curl ${r.status}): ${(r.stderr || '').trim()}`);
        else if (sha(to) !== want.toUpperCase() || (size && got !== Number(size))) wrong(url, `${got} bytes, ${sha(to)}; pinned: ${size ? `${size} bytes, ` : ''}${want.toUpperCase()}`);
        else { total.what++; total.files++; total.bytes += got; console.log(`ok  ${url}: ${MB(got)}`); }
        fs.rmSync(to, { force: true });
    }
}
if (verb === 'install' && plain.length === 2 && opt.os && opt.arch) {
    const systems = opt.os.split(','), packed = Object.keys(pins).filter((k) => (pins[k].files || []).some((f) => /\.7z$/.test(f.from ? f.url || pins[k].url : '')));
    install(plain[0], plain[1], systems, opt.arch, opt.own && Object.keys(pins).filter((k) => k.endsWith(`@${opt.arch}`)));
    if (!opt.own && packed.length && systems.includes('windows')) { console.log("once more, by 7-Zip's pinned extractor"); install(plain[0], `${plain[1]}-7zr`, systems, opt.arch, packed, { PUSHMPC_RIFE_UNPACK: '7zr' }); }
} else if (verb === 'addresses' && plain.length === 1) addresses(plain[0], Number(opt.most || 0));
else { console.error('usage: parts.js install <program> <empty folder> --os <os>[,<os>] --arch <arch> [--own yes] [--pins <file>] | addresses <folder> [--pins <file>] [--most <MB>]'); process.exit(64); }
console.log(`${verb === 'install' ? 'parts' : 'addresses'} that are as pinned: ${total.what}; files: ${total.files}; ${MB(total.bytes)}; wrong: ${bad.length}${bad.length ? ` (${bad.join('; ')})` : ''}`);
if (!total.what && !bad.length) console.log('::error::nothing was checked');
process.exitCode = bad.length || !total.what ? 1 : 0;

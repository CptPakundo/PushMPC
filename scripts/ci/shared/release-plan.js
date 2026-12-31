#!/usr/bin/env node
// What this release builds: compares this commit with the last release (schema/parts.js plan) and fetches what did not change.
//   node scripts/ci/shared/release-plan.js <out> [<folder of a release>]
//   node scripts/ci/shared/release-plan.js settle <out> <the engine's modules> <parts.json>
//   node scripts/ci/shared/release-plan.js which
// The last release = the newest published one of this repository (a folder stands in for it in tests). Its list must carry the release key's
// signature, and every package taken from it the SHA-256 that list names: anything else ends with an error. <out> gets release.json, its
// signature, parts.json (what the last parts were made from), keep.json (the addresses of the unchanged parts' packages) and those packages;
// "pushmpc-install.ps1 stage" and "package" read it as PUSHMPC_LAST_RELEASE. No release yet, or one without parts.json: every part is built.
// settle, after the build (its parts.json: schema/parts.js record): the inputs only said which parts of the engine to build. One whose finished files equal
// those of its last package, fetched here for that, goes into keep.json as well. Whatever cannot be judged is a new part.
// which: the one answer to "which release is this, and does it go out": tag (the pushed vX.Y.Z or vX.Y.Z-beta.N, or RELEASE_TAG; empty: none), version (the
// tag's, else packaging/version.txt with -ci.<run>), prerelease, publishes (a tag, and DRY_RUN is not true). A tag of another form or version is an error.
// Job outputs: skip = " job job " (release.yml's jobs no changed part needs; empty = all run), engine = the engine's parts job core builds, each alone,
// as core.yml takes them (a JSON list; empty = the whole core, because more of what that job makes changed), tools = toolchain-pin.json's versions
'use strict';
const fs = require('fs'), os = require('os'), path = require('path'), crypto = require('crypto');
const { execFileSync } = require('child_process');
const parts = require('../../../schema/parts'), root = path.resolve(__dirname, '../../..');
const [LIST, SIG] = ['Json', 'Sig'].map((n) => JSON.stringify(JSON.parse(fs.readFileSync(path.join(root, 'schema/names.json'), 'utf8'))).match(new RegExp(`"kAssetRelease${n}","value":"([^"]+)`))[1]);
if (process.argv[2] === 'which') { which(process.env); return; }
const settling = process.argv[2] === 'settle', [out, from, record] = process.argv.slice(settling ? 3 : 2);
if (!out || (settling && !record)) throw new Error('release-plan.js <out> [<folder of a release>] | settle <out> <modules> <parts.json>');
const at = (n) => path.join(out, n), rd = (n) => JSON.parse(fs.readFileSync(at(n), 'utf8').replace(/^﻿/, ''));
const M = parts.load(), alone = require('../../../schema/engine_parts').list();   // the engine's parts, each buildable alone
const whole = (e) => { if (crypto.createHash('sha256').update(fs.readFileSync(at(e.url))).digest('hex') !== e.sha256.toLowerCase()) throw new Error(`${e.url} is not the package the last signed list names`); return at(e.url); };
if (settling) { settle(from, JSON.parse(fs.readFileSync(record, 'utf8')).parts); return; }

function which(env) {
    const own = fs.readFileSync(path.join(root, 'packaging/version.txt'), 'utf8').trim(), pushed = env.GITHUB_EVENT_NAME === 'push' && /^refs\/tags\/(v.*)$/.exec(env.GITHUB_REF || '');
    const tag = env.RELEASE_TAG || (pushed ? pushed[1] : ''), form = /^v((\d+\.\d+\.\d+)(-beta\.\d+)?)$/.exec(tag);
    if (tag && !form) throw new Error(`a release's tag looks like v${own} or v${own}-beta.3, not ${tag}`);
    if (tag && form[2] !== own) throw new Error(`the tag ${tag} is not packaging/version.txt's ${own}`);
    const version = tag ? form[1] : `${own}-ci.${env.GITHUB_RUN_NUMBER}`;
    require('../../../schema/ci').print({ tag, version, prerelease: version.includes('-'), publishes: !!tag && env.DRY_RUN !== 'true' });
}

function settle(modules, now) {
    if (!fs.existsSync(at(LIST))) { console.log('no last release: every part is new'); return; }
    const list = rd(LIST), was = rd('parts.json').parts, keep = rd('keep.json'), own = (p) => p.lines.filter((l) => /^(row|tool package) /.test(l)).join('\n');
    for (const [k, row] of Object.entries(M.parts).filter(([, r]) => alone.includes(r.id))) {
        const e = parts.entryOf(list, row); if (!e || keep.includes(e.url)) continue;
        const old = fs.mkdtempSync(path.join(os.tmpdir(), 'pm-part-'));
        let why;
        try {
            execFileSync(path.join(process.env.SystemRoot, 'System32/tar.exe'), ['-xf', whole(e), '-C', old]);
            if (parts.sha(was[k].lines) !== e.inputs) throw new Error('its record is not the one the list was signed with');
            why = own(was[k]) !== own(now[k]) ? 'what it says about itself or how it is packed changed' : parts.differs(old, path.join(modules, row.id), ['manifest.txt']).join(', ');   // its manifest is made by the stage, after this
        } catch (x) { why = `it cannot be compared: ${x.message.split('\n')[0]}`; }
        finally { fs.rmSync(old, { recursive: true, force: true }); }
        if (!why) keep.push(e.url);
        console.log(why ? `${k}: new, ${why}` : `${k}: its finished files are the last release's, ${e.url} stays`);
    }
    fs.writeFileSync(at('keep.json'), JSON.stringify(keep) + '\n');
}

fs.mkdirSync(out, { recursive: true });
const gh = (...a) => execFileSync('gh', [...a, '--repo', process.env.GITHUB_REPOSITORY], { encoding: 'utf8', stdio: ['ignore', 'pipe', 'inherit'] });

const last = from || (JSON.parse(gh('release', 'list', '--exclude-drafts', '--limit', '1', '--json', 'tagName'))[0] || {}).tagName;
const has = new Set(!last ? [] : from ? fs.readdirSync(from) : JSON.parse(gh('release', 'view', last, '--json', 'assets')).assets.map((a) => a.name));
const get = (n) => {
    if (n !== path.basename(n) || !has.has(n)) throw new Error(`${last}: the last release has no file ${n}`);
    if (from) fs.copyFileSync(path.join(from, n), at(n)); else gh('release', 'download', last, '--pattern', n, '--dir', out, '--clobber');
    return at(n);
};
// release.json.sig: base64 RSA-SHA256, PKCS#1 v1.5, over the list's bytes; the keys are RSAKeyValues, two at most, as the updater takes them
function signed(list, sig) {
    return fs.readFileSync(path.join(root, 'app/updater/release-key.xml'), 'utf8').match(/<RSAKeyValue>[^]*?<\/RSAKeyValue>/g).slice(0, 2).some((xml) => {
        const field = (n) => Buffer.from(xml.match(new RegExp(`<${n}>([^<]+)</${n}>`))[1], 'base64').toString('base64url');
        const key = crypto.createPublicKey({ key: { kty: 'RSA', n: field('Modulus'), e: field('Exponent') }, format: 'jwk' });
        return crypto.verify('sha256', fs.readFileSync(list), key, Buffer.from(fs.readFileSync(sig, 'utf8').trim(), 'base64'));
    });
}

const usable = has.has(LIST) && has.has('parts.json');
if (usable && !signed(get(LIST), get(SIG))) throw new Error(`${last}: the last release's list is not signed with the release key`);
if (usable) get('parts.json'); else console.error(last ? `${last} says not what its parts were made from: every part is built` : 'no release yet: every part is built');
const p = parts.plan(usable ? rd(LIST) : null, usable ? rd('parts.json') : null, parts.treeOf(), M);
for (const b of p.bad) console.error(`parts: ${b}`);
const entries = (want) => (usable ? [...new Set(Object.keys(p.build).filter(want).map((k) => parts.entryOf(rd(LIST), M.parts[k])).filter(Boolean))] : []);
const keep = entries((k) => !p.build[k]);
for (const e of [...keep, ...entries((k) => p.build[k] && alone.includes(M.parts[k].id))]) { get(e.url); whole(e); }
fs.writeFileSync(at('keep.json'), JSON.stringify(keep.map((e) => e.url)) + '\n');
console.error([...p.why, ...keep.map((e) => `${e.name}: unchanged, ${e.url} stays`)].join('\n'));
const cores = Object.keys(p.build).filter((k) => p.build[k] && M.parts[k].jobs.includes('core')).map((k) => M.parts[k].id);
const said = { ...p.build, skip: p.idle.length ? ` ${p.idle.join(' ')} ` : '', engine: cores.length && cores.every((id) => alone.includes(id)) ? JSON.stringify(cores) : '', tools: JSON.stringify(Object.fromEntries(Object.entries(M.tools).map(([n, t]) => [n, t.version]))) };
require('../../../schema/ci').print(said);
process.exitCode = p.bad.length ? 1 : 0;

#!/usr/bin/env node
// What this release builds: compares this commit with the last release (schema/parts.js plan) and fetches what did not change.
//   node scripts/ci/shared/release-plan.js <out> [<folder of a release>]
// The last release = the newest published one of this repository (a folder stands in for it in tests). Its list must carry the release key's
// signature, and every package taken from it the SHA-256 that list names: anything else ends with an error. <out> gets release.json, its
// signature, parts.json (what the last parts were made from), keep.json (the addresses of the unchanged parts' packages) and those packages;
// "pushmpc-install.ps1 stage" and "package" read it as PUSHMPC_LAST_RELEASE. No release yet, or one without parts.json: every part is built.
// Job outputs: skip = " job job " (release.yml's jobs no changed part needs; empty = all run), engine = the engine's parts job core builds, each alone,
// as core.yml takes them (a JSON list; empty = the whole core, because more of what that job makes changed), tools = toolchain-pin.json's versions
'use strict';
const fs = require('fs'), path = require('path'), crypto = require('crypto');
const { execFileSync } = require('child_process');
const parts = require('../../../schema/parts'), root = path.resolve(__dirname, '../../..');
const [LIST, SIG] = ['Json', 'Sig'].map((n) => JSON.stringify(JSON.parse(fs.readFileSync(path.join(root, 'schema/names.json'), 'utf8'))).match(new RegExp(`"kAssetRelease${n}","value":"([^"]+)`))[1]);
const [out, from] = process.argv.slice(2);
if (!out) throw new Error('release-plan.js <out> [<folder of a release>]');
fs.mkdirSync(out, { recursive: true });
const at = (n) => path.join(out, n), rd = (n) => JSON.parse(fs.readFileSync(at(n), 'utf8').replace(/^﻿/, ''));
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

const M = parts.load(), usable = has.has(LIST) && has.has('parts.json');
if (usable && !signed(get(LIST), get(SIG))) throw new Error(`${last}: the last release's list is not signed with the release key`);
if (usable) get('parts.json'); else console.error(last ? `${last} says not what its parts were made from: every part is built` : 'no release yet: every part is built');
const p = parts.plan(usable ? rd(LIST) : null, usable ? rd('parts.json') : null, parts.treeOf(), M);
for (const b of p.bad) console.error(`parts: ${b}`);
const keep = [...new Set(Object.keys(p.build).filter((k) => !p.build[k]).map((k) => parts.entryOf(rd(LIST), M.parts[k])))];
for (const e of keep) {
    const is = crypto.createHash('sha256').update(fs.readFileSync(get(e.url))).digest('hex');
    if (is !== e.sha256.toLowerCase()) throw new Error(`${last}: ${e.url} is not the package the last signed list names`);
}
fs.writeFileSync(at('keep.json'), JSON.stringify(keep.map((e) => e.url)) + '\n');
console.error([...p.why, ...keep.map((e) => `${e.name}: unchanged, ${e.url} stays`)].join('\n'));
const cores = Object.keys(p.build).filter((k) => p.build[k] && M.parts[k].jobs.includes('core')).map((k) => M.parts[k].id), alone = require('../../../schema/engine_parts').list();
const said = { ...p.build, skip: p.idle.length ? ` ${p.idle.join(' ')} ` : '', engine: cores.length && cores.every((id) => alone.includes(id)) ? JSON.stringify(cores) : '', tools: JSON.stringify(Object.fromEntries(Object.entries(M.tools).map(([n, t]) => [n, t.version]))) };
require('../../../schema/ci').print(said);
process.exitCode = p.bad.length ? 1 : 0;

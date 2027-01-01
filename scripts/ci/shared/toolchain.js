#!/usr/bin/env node
// The compilers a job builds a part with, as scripts/toolchain-pin.json says: node scripts/ci/shared/toolchain.js <tool>...
// (the action .github/actions/toolchain). A Visual C++ toolset is chosen: outputs toolset and sdk (for its command prompt), env
// CMAKE_GENERATOR and CMAKE_GENERATOR_TOOLSET (CMake's Visual Studio builds; CMake reads the second only beside the first, -G Ninja neither). cmake: its package (url, sha256) is fetched, env PUSHMPC_CMAKE (scripts/build-env.cmd) and PATH. A build image: env PM_IMAGE. Any other compiler is the runner image's own (env chooses it where the image has several):
// what it says (ask) must hold the pinned version (says), else the job ends here, and the version is raised in that file on purpose
'use strict';
const fs = require('fs'), path = require('path'), { execSync, execFileSync } = require('child_process');
const { tools } = JSON.parse(fs.readFileSync(path.join(__dirname, '../../toolchain-pin.json'), 'utf8'));
const put = (file, l) => { console.log(l); if (process.env[file]) fs.appendFileSync(process.env[file], l + '\n'); };
for (const name of process.argv.slice(2)) {
    const t = tools[name];
    if (!t) throw new Error(`toolchain-pin.json has no tool ${name}`);
    if (name.startsWith('msvc')) { put('GITHUB_OUTPUT', `toolset=${t.version}`); put('GITHUB_OUTPUT', `sdk=${tools.windowsSdk.version}`); put('GITHUB_ENV', `CMAKE_GENERATOR=${t.generator}`); put('GITHUB_ENV', `CMAKE_GENERATOR_TOOLSET=version=${t.version}`); }
    else if (t.url) {
        const to = path.join(process.env.RUNNER_TEMP, name), zip = path.join(to, 'package.zip'), bin = path.join(to, 'cmake/data/bin');
        fs.mkdirSync(to, { recursive: true });
        execFileSync('curl', ['-fsSL', '--retry', '3', '-o', zip, t.url], { stdio: 'inherit' });
        if (require('crypto').createHash('sha256').update(fs.readFileSync(zip)).digest('hex') !== t.sha256) throw new Error(`${t.url}: not the pinned file`);
        execFileSync(path.join(process.env.SystemRoot, 'System32/tar.exe'), ['-xf', zip, '-C', to]);
        put('GITHUB_ENV', `PUSHMPC_CMAKE=${bin}`); put('GITHUB_PATH', bin);
        console.log(execFileSync(path.join(bin, 'cmake.exe'), ['--version'], { encoding: 'utf8' }).split('\n')[0]);
    }
    else if (t.version.includes('@sha256:')) put('GITHUB_ENV', `PM_IMAGE=${t.version}`);
    else {
        for (const [k, v] of Object.entries(t.env || {})) { process.env[k] = v; put('GITHUB_ENV', `${k}=${v}`); }
        const is = execSync(t.ask, { encoding: 'utf8' }).trim();
        if (!is.includes(t.says)) { console.log(`::error title=Compiler::${name}: this runner says "${is.split('\n')[0]}", scripts/toolchain-pin.json says ${t.says}. Raise it there: the parts made with it are then built again`); process.exit(1); }
        console.log(`${name}: ${is.split('\n')[0]}`);
    }
}

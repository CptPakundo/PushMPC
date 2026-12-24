#!/usr/bin/env python3
"""The parts of a download for Linux or macOS, from the one table (schema/components.json: the script rows with a folder).

  parts.py <folder being packed> <linux|macos> <x86_64|aarch64|any> <version> [<out folder> [<the last release>]]

Moves what the packers laid at the top of the folder into each part's own folder (vlc/ -> parts/vlc/; the files a row ships: links stay
where they were) and gives it a manifest.txt. With <out folder>: one archive per part, and parts-<os>-<arch>.json, the entries of these
parts for the signed list (scripts/pm_install.ps1 package takes them from the downloads folder). <the last release>: the folder
scripts/ci/shared/release-plan.js made. A part that did not change since then (keep.json) is that release's, whatever was built here: its files,
its archive and its entry, so an update takes only what changed and a job that makes only such parts need not run.
"""
import hashlib, io, json, os, shutil, sys, tarfile

ARCH = {'x86_64': 'x64', 'aarch64': 'arm64', 'arm64': 'arm64', 'x64': 'x64'}   # any: both, no arch in the entry
MANIFEST = 'manifest.txt'


def sha(data):
    return hashlib.sha256(data).hexdigest().upper()


def read(path):
    with open(path, 'rb') as f:
        return f.read()


def below(folder):
    return sorted(os.path.relpath(os.path.join(d, f), folder).replace(os.sep, '/') for d, _, fs in os.walk(folder) for f in fs if f != MANIFEST)


def link(top, row, to):
    """the files a row ships stay in reach where they were"""
    for name in row.get('ship', []):
        at = os.path.join(top, name)
        if os.path.lexists(at):
            os.remove(at)
        if os.path.isfile(os.path.join(to, name)):
            try:
                os.symlink(os.path.relpath(os.path.join(to, name), top), at)   # in the system's own words: Windows makes a link with "/" in it and never finds its file
            except OSError:   # a Windows PC without the right to make links (tests)
                shutil.copy2(os.path.join(to, name), at)


def keep(entry, row, last, top, out):
    """an unchanged part, whole, out of the last release's archive"""
    archive, to = os.path.join(last, entry['url']), os.path.join(top, *row['folder'].split('/'))
    if sha(read(archive)) != entry['sha256'].upper():
        sys.exit(f"parts.py: {archive} is not the package the last signed list names")
    shutil.rmtree(to, ignore_errors=True)
    os.makedirs(to)
    with tarfile.open(archive) as t:
        t.extractall(to)
    if sha(read(os.path.join(to, MANIFEST))) != entry['manifestSha256'].upper():
        sys.exit(f"parts.py: {row['id']}: its last package is not whole")
    link(top, row, to)
    os.makedirs(out, exist_ok=True)
    shutil.copyfile(archive, os.path.join(out, entry['url']))
    print(f"parts.py: {row['id']}: unchanged, its package of {entry['version']} stays")


def settle(top, row):
    """the row's folder, filled from the top of the download; None = this download has no such part"""
    to = os.path.join(top, *row['folder'].split('/'))
    loose = os.path.join(top, to.rsplit(os.sep, 1)[1] if os.sep in to else to)
    if 'ship' in row:
        for name in row['ship']:
            at = os.path.join(top, name)
            if not os.path.isfile(at) or os.path.islink(at):
                continue
            os.makedirs(to, exist_ok=True)
            os.replace(at, os.path.join(to, name))
        link(top, row, to)
    elif os.path.isdir(loose) and not os.path.exists(to):
        os.makedirs(os.path.dirname(to), exist_ok=True)
        os.rename(loose, to)
    return to if os.path.isdir(to) and below(to) else None


def main(top, system, arch, version, out=None, last=None):
    top = os.path.normpath(top)
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    table = json.loads(read(os.path.join(root, 'schema/components.json')))['components']
    rows = [r for r in table if isinstance(r.get('source'), dict) and 'script' in r['source'] and 'folder' in r and system in r['applies']['os']]
    names = json.loads(read(os.path.join(root, 'schema/names.json')))['groups']['app']
    signed = last and os.path.join(last, next(n['value'] for n in names if n['id'] == 'kAssetReleaseJson'))
    known = json.loads(read(signed))['components'] if signed and os.path.isfile(signed) else []   # none: the first release
    urls = json.loads(read(os.path.join(last, 'keep.json'))) if known else []
    kept = [e for e in known if e['url'] in urls and e.get('os') == [system]]
    entries = []
    for row in rows:
        at = settle(top, row)
        old = next((e for e in kept if e['name'] == row['id'] and e.get('arch') == (None if arch == 'any' else [ARCH[arch]])), None)
        if old and out:
            keep(old, row, last, top, out)
            entries.append(old)
            continue
        if not at:
            print(f"parts.py: {row['id']}: not in this download")
            continue
        files = [f"file {sha(read(os.path.join(at, f)))} {os.path.getsize(os.path.join(at, f))} {f}" for f in below(at)]
        entry = {'name': row['id'], 'version': version, 'kind': 'built', 'folder': row['folder'], 'install': 'required' if row['provision'] == 'required' else 'if-present',
                 'requires': [q for q in row['requires'] if any(r['id'] == q for r in rows)], 'check': 'setup', 'os': [system]}
        if arch != 'any':
            entry['arch'] = [ARCH[arch]]
        if row['provision'] != 'required':
            entry['optional'] = True
        said = {k: v for k, v in entry.items() if k not in ('name', 'version')}
        text = '\n'.join([f"component={row['id']}", f"contract={json.dumps(said, separators=(',', ':'))}", f'version={version}'] + files) + '\n'
        with open(os.path.join(at, MANIFEST), 'wb') as f:
            f.write(text.encode())
        if not out:
            continue
        name = f"pushmpc-{row['id']}-{system}-{arch}-{version}.tar.gz"
        os.makedirs(out, exist_ok=True)
        clean = lambda t: (setattr(t, 'uid', 0), setattr(t, 'gid', 0), setattr(t, 'uname', ''), setattr(t, 'gname', ''), setattr(t, 'mtime', int(os.environ.get('SOURCE_DATE_EPOCH', 0))), t)[-1]
        with tarfile.open(os.path.join(out, name), 'w:gz', format=tarfile.GNU_FORMAT) as t:
            for f in below(at) + [MANIFEST]:
                t.add(os.path.join(at, f), f, filter=clean)
        entry.update({'manifestSha256': sha(text.encode()), 'url': name, 'sha256': sha(read(os.path.join(out, name)))})   # inputs: the package step's, from parts.json
        entries.append(entry)
    if out:
        with open(os.path.join(out, f'parts-{system}-{arch}.json'), 'w', encoding='utf-8', newline='\n') as f:
            json.dump({'parts': entries}, f, indent=1)
    return 0


if __name__ == '__main__':
    if not 5 <= len(sys.argv) <= 7:
        sys.exit(__doc__)
    sys.exit(main(*sys.argv[1:]))

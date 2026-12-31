#!/usr/bin/env python3
"""update-packages.py: points the packages of other package managers at a release's files: Homebrew's formula, the AUR's PKGBUILD, Scoop's manifest, winget's.

  update-packages.py release <root of the repository> --tag vX.Y.Z --files <folder with the release's files>
  update-packages.py formula <formula> --version V --src FILE --src-url URL --pmml FILE --pmml-url URL [--plex FILE --plex-url URL]

release: all four (the files of a pre-release carry the version alone, only its address the whole tag), each address and SHA-256 from the files themselves. In the repository their hashes are zeros (the AUR's SKIP) until a release fills them in; the versions
and addresses beside them are packaging/version.txt's (tests/release_test.js: this script changes nothing but the hashes). formula: Homebrew's alone, at any files
(CI's local ones): url / version / sha256 (the source tarball), the pmml-graphs resource and the plex-mac resource (the Mac bundle: Plex, IINA, VLC, Kodi). Without
--plex, or when that file does not exist, that block is left out (the formula then installs without it). Exit 1 with the reason when a file does not look as
expected (nothing is written then).
"""
import argparse
import hashlib
import json
import os
import re
import sys

# the Mac-only archive lives in the formula's one on_macos block (brew audit allows one, before the resources),
# between its own marker comments: "    # >>> plex-mac" ... "    # <<< plex-mac"
def part_re(name):
    return r'    # >>> ' + name + r'\n(?:.*\n)*?    # <<< ' + name + r'\n'


def res_re(name):
    return r'(    resource "' + name + r'" do\n      url )".*"(\n      sha256 )".*"'


def part_block(name, url, sha):
    return (f'    # >>> {name}\n    resource "{name}" do\n      url "{url}"\n      sha256 "{sha}"\n    end\n'
            f'    # <<< {name}\n')


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def put(path, pairs):
    """each (pattern with one group before and one after, value, how often) in a file, or nothing"""
    text = open(path, encoding='utf-8').read()
    for pattern, value, times in pairs:
        text, n = re.subn(pattern, lambda m: m[1] + value + m[2], text, flags=re.M)
        if n != times:
            sys.exit(f'update-packages: {path}: {pattern} stands there {n} times, not {times}')
    return path, text


def release(a):
    version, names = a.tag.lstrip('v').split('-')[0], json.load(open(os.path.join(a.root, 'schema/names.json'), encoding='utf-8'))['groups']
    name = {n['id']: n['value'] for g in names.values() for n in g}
    base, at = f"{name['kRepoUrl']}/releases/download/{a.tag}", lambda *p: os.path.join(a.root, *p)
    file = lambda n: os.path.join(a.files, n)
    src, pmml, plex, zip_, setup = (f'pushmpc-{version}-src.tar.gz', f'pmml-graphs-{version}.tar.gz', f'pushmpc-plex-mac-{version}.tar.gz', f"{name['kProductName']}-{version}.zip", name['kSetupBuildExe'])
    for f in (src, pmml, zip_, setup):   # the Mac bundle: a trial may lack it, a release not (whole.py)
        if not os.path.isfile(file(f)):
            sys.exit(f'update-packages: {file(f)} is missing')
    winget = at('packaging/winget', os.listdir(at('packaging/winget'))[0])
    done = [put(at('packaging/aur/PKGBUILD'), [(r'^(pkgver=).*()$', version, 1), (r"^(sha256sums=\(')[^']*(')", sha256(file(src)), 1)])]
    scoop = os.listdir(at('packaging/scoop'))[0]
    done.append(put(at('packaging/scoop', scoop), [(r'^(    "version": ")[^"]*(",)$', version, 1), (r'^(            "url": ")[^"]*(",)$', f'{base}/{zip_}', 1), (r'^(            "hash": ")[^"]*(")$', sha256(file(zip_)), 1)]))
    for n in sorted(f for f in os.listdir(winget) if f.endswith('.yaml')):
        text = open(os.path.join(winget, n), encoding='utf-8').read()
        pairs = [(r'^(PackageVersion: ).*()$', version, 1)]
        if 'InstallerUrl' in text:
            pairs += [(r'^(    InstallerUrl: ).*()$', f'{base}/{setup}', 1), (r'^(    InstallerSha256: ).*()$', sha256(file(setup)).upper(), 1)]
        if 'ReleaseNotesUrl' in text:
            pairs += [(r'^(ReleaseNotesUrl: .*/release-notes-).*(\.md)$', version, 1)]
        done.append(put(os.path.join(winget, n), pairs))
    formula(argparse.Namespace(formula=at('Formula/pushmpc.rb'), version=version, src=file(src), src_url=f'{base}/{src}', pmml=file(pmml), pmml_url=f'{base}/{pmml}', plex=file(plex), plex_url=f'{base}/{plex}'))
    for path, text in done:   # the formula wrote itself last, or nothing is written
        open(path, 'w', encoding='utf-8', newline='\n').write(text)
        print(f'update-packages: {path} -> {version}')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(required=True)
    r = sub.add_parser('release')
    r.set_defaults(run=release)
    r.add_argument('root')
    r.add_argument('--tag', required=True)
    r.add_argument('--files', required=True)
    f = sub.add_parser('formula')
    f.set_defaults(run=formula)
    f.add_argument('formula')
    for n in ('--version', '--src', '--src-url', '--pmml', '--pmml-url'):
        f.add_argument(n, required=True)
    f.add_argument('--plex', default='')
    f.add_argument('--plex-url', default='')
    a = ap.parse_args()
    a.run(a)


def formula(a):
    for f in (a.src, a.pmml):
        if not os.path.isfile(f):
            sys.exit(f'update-packages: {f} is missing')
    text = open(a.formula, encoding='utf-8').read()

    def sub1(pattern, repl, s, what):
        out, n = re.subn(pattern, repl, s, count=1, flags=re.M)
        if n != 1:
            sys.exit(f'update-packages: {what} not found in {a.formula}')
        return out

    # the formula's own source (the first url / version / sha256 lines, at two spaces)
    text = sub1(r'^  url ".*"$', f'  url "{a.src_url}"', text, 'url')
    text = sub1(r'^  version ".*"$', f'  version "{a.version}"', text, 'version')
    text = sub1(r'^  sha256 ".*"$', f'  sha256 "{sha256(a.src)}"', text, 'sha256')
    # pmml's graphs
    text = sub1(r'(  resource "pmml-graphs" do\n    url )".*"(\n    sha256 )".*"',
                lambda m: f'{m.group(1)}"{a.pmml_url}"{m.group(2)}"{sha256(a.pmml)}"', text, 'resource "pmml-graphs"')
    # the Mac bundle: replaced in its part, added at the end of the on_macos block (after the molten-vk line), or left out
    name = 'plex-mac'
    part = re.search(part_re(name), text)
    if a.plex and os.path.isfile(a.plex):
        sha = sha256(a.plex)
        if part:
            text = sub1(res_re(name), lambda m: f'{m.group(1)}"{a.plex_url}"{m.group(2)}"{sha}"', text, f'resource "{name}"')
        else:
            text = sub1(r'(^    depends_on "molten-vk"\n)', lambda m: m.group(1) + part_block(name, a.plex_url, sha), text,
                        'depends_on "molten-vk" in the on_macos block')
        print(f'update-packages: {name} ->', a.plex_url)
    else:
        if part:
            text = re.sub(part_re(name), '', text, count=1)
        print(f'update-packages: no {name} archive: the {name} resource is left out')
    open(a.formula, 'w', encoding='utf-8', newline='\n').write(text)
    print(f'update-packages: {a.formula} -> {a.version} ({a.src_url})')


if __name__ == '__main__':
    main()

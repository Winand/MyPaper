"""Create release assets locally. Only --publish contacts GitHub."""
import argparse
import hashlib
import re
import shutil
import subprocess
import zipfile
from package_firmware import ROOT, make_package

REPO = 'mzhBIT/MyPaperS31'
OUT = ROOT / 'firmware-release' / 'dist'


def run(*args):
    return subprocess.check_output(args, cwd=ROOT, text=True, encoding='utf8').strip()


def check(tag):
    if run('git', 'status', '--porcelain', '--untracked-files=normal', '--', '.',
           ':(exclude).vscode/', ':(exclude)Assets/', ':(exclude)docs/'):
        raise SystemExit('Commit pending source, scripts and release files before publishing.')
    head = run('git', 'rev-parse', 'HEAD')
    if run('git', 'branch', '--show-current') != 'master':
        raise SystemExit('Publish from master.')
    if not shutil.which('gh'):
        raise SystemExit('Install GitHub CLI and run gh auth login first.')
    run('gh', 'auth', 'status', '--hostname', 'github.com')
    if run('gh', 'api', f'repos/{REPO}/commits/master', '--jq', '.sha') != head:
        raise SystemExit('Push master and make sure local HEAD matches GitHub.')
    if run('gh', 'api', f'repos/{REPO}/git/matching-refs/tags/{tag}', '--jq', '.[].ref').splitlines().count('refs/tags/'+tag):
        raise SystemExit('This release tag already exists. Choose a new version.')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--check', action='store_true')
    parser.add_argument('--publish', action='store_true')
    args = parser.parse_args()
    version = (ROOT/'version.txt').read_text('ascii').strip()
    if not re.fullmatch(r'[0-9]+[.][0-9]+[.][0-9]+(?:-(?:alpha|beta|rc)[.][1-9][0-9]*)?', version):
        raise SystemExit('Invalid version.txt')
    tag = 'v'+version
    if args.publish:
        check(tag)
    if args.check:
        return
    head = run('git', 'rev-parse', 'HEAD')
    dest = OUT/tag
    offline = dest/'MyPaperS31-offline.zip'
    sd = dest/'MyPaperS31-sdcard.zip'
    manifest = make_package(ROOT/'build-s31', ROOT/'build-s31-emulator', dest/'MyPaperS31', offline)
    if manifest['system']['version'] != version+'+'+head[:8]:
        raise SystemExit('Revision mismatch. Reconfigure and rebuild both images.')
    # Only distribute tracked starter resources. Never copy personal SD card contents.
    files = run('git', 'ls-files', '-z', '--', 'sdcard').rstrip('\0').split('\0')
    with zipfile.ZipFile(sd, 'w', zipfile.ZIP_DEFLATED) as z:
        for folder in ['books', 'images', 'maps', 'music', 'roms']:
            z.writestr(folder+'/', b'')
        for name in files:
            path = ROOT/name
            if path.is_symlink() or not path.is_file():
                raise ValueError(name)
            z.write(path, path.relative_to(ROOT/'sdcard').as_posix())
    assets = [offline, sd]
    for name in ['MyPaperS31.bin', 'MyPaperEmulatorS31.bin']:
        assets.append(dest/name)
        shutil.copyfile(dest/'MyPaperS31'/'firmware'/name, dest/name)
    for archive in (offline, sd):
        with zipfile.ZipFile(archive) as z:
            if z.testzip():
                raise ValueError('Damaged archive')
    sums = dest/'SHA256SUMS.txt'
    sums.write_bytes(''.join(f'{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.name}\n' for p in assets).encode())
    assets.append(sums)
    notes = (ROOT/'docs/RELEASE_NOTES.md').read_text('utf8')
    notes = notes.replace('releases/latest/download/', f'releases/download/{tag}/')
    notes = re.sub(r'(?m)^\[guide\]: .*$', f'[guide]: https://github.com/{REPO}/blob/{head}/tools/web-flasher/USER_GUIDE.md', notes)
    body = dest/'release.md'
    body.write_text(notes, encoding='utf8')
    print('Release assets:', dest)
    if args.publish:
        check(tag)
        if run('git', 'rev-parse', 'HEAD') != head:
            raise SystemExit('HEAD changed')
        run('gh', 'release', 'create', tag, '--repo', REPO, '--target', head,
            '--title', 'MyPaperS31 '+tag, '--notes-file', str(body),
            *(['--prerelease'] if '-' in version else []), *map(str, assets))
        print(f'https://github.com/{REPO}/releases/tag/{tag}')


if __name__ == '__main__':
    main()

import argparse
import hashlib
import json
import pathlib
import shutil
import subprocess
import sys
import urllib.error
import urllib.parse
import urllib.request

REPOSITORY = 'BattleCat-Team/BattleCat-Assets'
ROOT = pathlib.Path(__file__).resolve().parents[2]
CLIENT = ROOT / 'output' / 'client'
OUTPUT = ROOT / 'output' / 'release'
MANIFEST = 'client-manifest.json'
FORBIDDEN = ('.pem', '.key', '.pfx', '.p12', '.env', '.pdb', '.crt', '.cer', '.der')
PROTECTED = ('xdefiant.exe', 'xdefiant_be.exe', 'version.txt')


def api(path, token=None, data=None, method=None, content_type='application/json'):
    headers = {'Accept': 'application/vnd.github+json', 'User-Agent': 'BattleCatRelease'}
    if token:
        headers['Authorization'] = f'Bearer {token}'
    if data is not None:
        headers['Content-Type'] = content_type
    url = path if path.startswith('https://') else f'https://api.github.com/{path}'
    request = urllib.request.Request(url, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(request, timeout=600) as response:
            return json.load(response)
    except urllib.error.HTTPError as error:
        sys.exit(f'GitHub refused {method or "GET"} {url.split("?")[0]}: {error.code} {error.read().decode(errors="replace")[:300]}')


def published():
    newest = (0, None)
    for release in api(f'repos/{REPOSITORY}/releases?per_page=100'):
        tag = release['tag_name']
        number = tag.removeprefix('client-')
        if tag.startswith('client-') and number.isdigit() and not number.startswith('0') and not release['draft']:
            newest = max(newest, (int(number), release), key=lambda item: item[0])
    version, release = newest
    if not release:
        return 0, {}
    asset = next((asset for asset in release['assets'] if asset['name'] == MANIFEST), None)
    if not asset:
        return version, {}
    with urllib.request.urlopen(urllib.request.Request(asset['browser_download_url'], headers={'User-Agent': 'BattleCatRelease'})) as response:
        return version, {entry['path']: entry['sha256'] for entry in json.load(response)['files']}


def token():
    answer = subprocess.run(['git', 'credential', 'fill'], input='protocol=https\nhost=github.com\n\n', capture_output=True, text=True, check=True)
    for line in answer.stdout.splitlines():
        if line.startswith('password='):
            return line.removeprefix('password=')
    sys.exit('git has no GitHub sign-in stored.')


def main():
    parser = argparse.ArgumentParser(description='Publish output/client as the next client release of BattleCat-Assets.')
    parser.add_argument('--publish', action='store_true', help='create the release on GitHub')
    parser.add_argument('--notes', default='', help='release notes shown on GitHub')
    arguments = parser.parse_args()

    if not (CLIENT / 'BattleCatLauncher.exe').is_file():
        sys.exit(f'{CLIENT} has no client package. Run Build.bat first.')
    files = sorted(path for path in CLIENT.rglob('*') if path.is_file())
    entries, names = [], set()
    for path in files:
        relative = path.relative_to(CLIENT).as_posix()
        if path.suffix.lower() in FORBIDDEN or path.name.lower() in PROTECTED:
            sys.exit(f'{relative} must not be published.')
        asset = relative.replace('/', '.')
        if asset.lower() in names or asset == MANIFEST:
            sys.exit(f'{relative} would share the asset name {asset}.')
        names.add(asset.lower())
        data = path.read_bytes()
        entries.append({'path': relative, 'size': len(data), 'sha256': hashlib.sha256(data).hexdigest(), 'asset': asset})

    previous, old = published()
    changed = [entry['path'] for entry in entries if old.get(entry['path']) != entry['sha256']]
    if previous and not changed:
        sys.exit(f'Nothing changed since client-{previous}.')
    version = previous + 1
    tag = f'client-{version}'
    release = OUTPUT / tag
    shutil.rmtree(release, ignore_errors=True)
    release.mkdir(parents=True)
    for path, entry in zip(files, entries):
        shutil.copyfile(path, release / entry['asset'])
    manifest = {'version': version, 'files': entries}
    (release / MANIFEST).write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
    print(f'{tag}: {len(entries)} files, changed since client-{previous}: {", ".join(changed)}' if previous else f'{tag}: {len(entries)} files')
    print(f'Prepared in {release}')
    if not arguments.publish:
        print('Run again with --publish to create the release.')
        return

    secret = token()
    created = api(f'repos/{REPOSITORY}/releases', secret, json.dumps({'tag_name': tag, 'name': tag, 'body': arguments.notes,
                                                                       'draft': True}).encode())
    upload = created['upload_url'].split('{')[0]
    for name in [entry['asset'] for entry in entries] + [MANIFEST]:
        print(f'Uploading {name}...')
        api(f'{upload}?name={urllib.parse.quote(name)}', secret, (release / name).read_bytes(), 'POST', 'application/octet-stream')
    api(f'repos/{REPOSITORY}/releases/{created["id"]}', secret, json.dumps({'draft': False}).encode(), 'PATCH')
    print(f'Published https://github.com/{REPOSITORY}/releases/tag/{tag}')


if __name__ == '__main__':
    main()

"""Verify Windows distributions and attach assets to an explicitly published GitHub Release."""
from contextlib import contextmanager
from pathlib import Path
import argparse
import hashlib
import json
import os
import re
import tempfile
import zipfile
import urllib.error
import urllib.parse
import urllib.request

from release_version import artifact_id, from_tag, version_number, windows_zip_name

DLL_NAME = 'app-multiwindow-capture.dll'


def stream_digest(stream):
    value = hashlib.sha256()
    for block in iter(lambda: stream.read(1024 * 1024), b''):
        value.update(block)
    return value.hexdigest()


def digest(path):
    with path.open('rb') as stream:
        return stream_digest(stream)


def check_build_results(checks, runtime_status):
    for name in ('configure', 'compile', 'ctest', 'packagingTests', 'ciReleaseTests', 'staticAudit'):
        if checks.get(name) != 'passed':
            raise ValueError('Build check did not pass: ' + name)
    if int(checks.get('ctestCount', 0)) < 1 or runtime_status != 'not-run':
        raise ValueError('Invalid build-only validation boundary')


def parse_sums(text):
    actual = {}
    for line in text.splitlines():
        value, name = line.split('  ', 1)
        if name in actual:
            raise ValueError('Duplicate checksum entry')
        actual[name] = value
    return actual


def installer_build(installer, dll_sha):
    dll = 'app-multiwindow-capture/' + DLL_NAME
    info = 'app-multiwindow-capture/data/build-info.json'
    with zipfile.ZipFile(installer) as archive:
        members = archive.namelist()
        if members.count(dll) != 1 or members.count(info) != 1:
            raise ValueError('Expected one plugin DLL and one build record in the install ZIP')
        with archive.open(dll) as stream:
            if stream_digest(stream) != dll_sha:
                raise ValueError('Standalone DLL differs from the DLL in the install ZIP')
        if archive.getinfo(info).file_size > 1024 * 1024:
            raise ValueError('Installer build record exceeds the metadata limit')
        return json.loads(archive.read(info).decode('utf-8-sig'))


def verify_release(directory, sha, version):
    dll = directory / DLL_NAME
    sums = directory / 'SHA256SUMS.txt'
    installers = list(directory.glob('app-multiwindow-capture-*-win64.zip'))
    if len(installers) != 1 or not dll.is_file():
        raise ValueError('Expected a clean stable distribution with one installer and a standalone DLL')
    installer = installers[0]
    files = [installer, dll, sums]
    if set(directory.iterdir()) != set(files) or any(p.is_symlink() or not p.is_file() for p in files):
        raise ValueError('Expected exactly the install ZIP, standalone DLL and SHA256SUMS.txt')
    dll_sha = digest(dll)
    build = installer_build(installer, dll_sha)
    if (build['commit'] != sha or build['worktreeState'] != 'clean' or build['releaseChannel'] != 'stable'
            or build['buildId'] != version or build['pluginVersion'] != version):
        raise ValueError('CI distribution must identify this clean stable commit and version')
    if installer.name != windows_zip_name(version, dll_sha):
        raise ValueError('Installer filename differs from its compiled version or DLL')
    if parse_sums(sums.read_text(encoding='utf-8')) != {installer.name: digest(installer), dll.name: dll_sha}:
        raise ValueError('SHA256SUMS differs from the release binaries')
    return {'kind': 'release', 'build': build, 'pluginSha256': dll_sha}, files


def verify(directory, sha, version=None):
    if not re.fullmatch(r'[0-9a-f]{40}(?:[0-9a-f]{24})?', sha):
        raise ValueError('Expected a full commit hash')
    directory = Path(directory).resolve()
    if version is not None:
        return verify_release(directory, sha, version_number(version))
    manifest = json.loads((directory / 'release.json').read_text(encoding='utf-8'))
    build = manifest['build']
    if (build['commit'] != sha or build['worktreeState'] != 'clean' or build['releaseChannel'] != 'development'
            or build['buildId'] != 'dev-' + sha[:12] or manifest['kind'] != 'development-build'):
        raise ValueError('CI distribution must identify this clean development commit')
    check_build_results(manifest['validation']['buildChecks'], manifest['validation']['runtime']['status'])
    if not re.fullmatch(r'[0-9a-f]{64}', manifest['pluginSha256']):
        raise ValueError('Invalid product checksum')
    artifact = artifact_id(build['buildId'], manifest['pluginSha256'])
    expected_names = {f'app-multiwindow-capture-{artifact}-{kind}.zip'
                      for kind in ('win64', 'source', 'validation')}
    entries = manifest['files']
    if len(entries) != len(expected_names) or {entry['file'] for entry in entries} != expected_names:
        raise ValueError('Expected exactly the development distribution archives')
    sums = {}
    for entry in entries:
        path = directory / entry['file']
        if path.is_symlink() or not path.is_file() or path.stat().st_size != entry['bytes'] or digest(path) != entry['sha256']:
            raise ValueError('Distribution file mismatch: ' + entry['file'])
        sums[entry['file']] = entry['sha256']
    sums['release.json'] = digest(directory / 'release.json')
    actual = parse_sums((directory / 'SHA256SUMS.txt').read_text(encoding='utf-8'))
    if actual != sums:
        raise ValueError('SHA256SUMS differs from the validated distribution')
    names = sorted(expected_names) + ['release.json', 'SHA256SUMS.txt', 'DISTRIBUTION.txt']
    for name in names:
        if (directory / name).is_symlink() or not (directory / name).is_file():
            raise ValueError('Missing regular distribution file: ' + name)
    return manifest, [directory / name for name in names]


def verify_checks(manifest, checks_path):
    checks = json.loads(checks_path.read_text(encoding='utf-8-sig'))
    if (checks['pluginSha256'] != manifest['pluginSha256'] or
            any(checks[k] != manifest['build'][k] for k in ('buildId', 'pluginVersion', 'releaseChannel', 'sourceSha256'))):
        raise ValueError('CI check record belongs to a different build')
    check_build_results(checks['validation'], checks['validation'].get('runtimeTests'))


def published_event(environment, event, repository):
    if not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9_.-]*/[A-Za-z0-9][A-Za-z0-9_.-]*', repository):
        raise ValueError('Invalid GitHub repository')
    release = event.get('release', {})
    tag, release_id = release.get('tag_name'), release.get('id')
    if (environment.get('GITHUB_ACTIONS') != 'true' or environment.get('GITHUB_EVENT_NAME') != 'release'
            or environment.get('GITHUB_SERVER_URL') != 'https://github.com'
            or environment.get('GITHUB_REPOSITORY') != repository or event.get('repository', {}).get('full_name') != repository
            or event.get('action') != 'published' or release.get('draft') is not False
            or not isinstance(tag, str) or environment.get('GITHUB_REF') != 'refs/tags/' + tag
            or type(release_id) is not int or release_id < 1):
        raise ValueError('Asset publication requires the published Release event for this repository')
    return tag, release_id


class GitHub:
    def __init__(self, repository, token):
        if not token:
            raise ValueError('Release job token missing')
        self.repository, self.token = repository, token

    def request(self, method, path, data=None, upload=False, download=None):
        host = 'https://uploads.github.com' if upload else 'https://api.github.com'
        headers = {'User-Agent': 'AMWC-CI',
                   'Accept': 'application/vnd.github+json', 'X-GitHub-Api-Version': '2022-11-28'}
        if upload:
            headers['Content-Type'] = 'application/octet-stream'
            body = data
        else:
            headers['Content-Type'] = 'application/json'
            body = json.dumps(data).encode() if data is not None else None
        if download:
            headers['Accept'] = 'application/octet-stream'
        request = urllib.request.Request(host + '/repos/' + self.repository + path,
                                         data=body, headers=headers, method=method)
        # Asset downloads can redirect to a signed URL on another host.
        request.add_unredirected_header('Authorization', 'Bearer ' + self.token)
        try:
            with urllib.request.urlopen(request, timeout=120) as response:
                if download is not None:
                    stream, expected_size = download
                    for block in iter(lambda: response.read(1024 * 1024), b''):
                        if stream.tell() + len(block) > expected_size:
                            raise ValueError('Downloaded asset exceeds its listed size')
                        stream.write(block)
                    return
                raw = response.read()
                return json.loads(raw) if raw else None
        except urllib.error.HTTPError as error:
            # Do not print request headers or the token.
            raise RuntimeError(f'GitHub {method} {path}: HTTP {error.code}') from None


def check_tag_target(github, tag, sha, event_sha):
    obj = github.request('GET', '/git/ref/tags/' + urllib.parse.quote(tag, safe=''))['object']
    chain = set()
    while obj['type'] == 'tag' and obj['sha'] not in chain:
        chain.add(obj['sha'])
        obj = github.request('GET', '/git/tags/' + obj['sha'])['object']
    if obj['type'] != 'commit' or obj['sha'] != sha or event_sha not in chain | {sha}:
        raise ValueError('Release tag no longer identifies the triggering commit')


def release_assets(github, release_id):
    assets = {}
    page = 1
    while True:
        batch = github.request('GET', f'/releases/{release_id}/assets?per_page=100&page={page}')
        for asset in batch:
            if asset['name'] in assets:
                raise ValueError('Duplicate Release asset: ' + asset['name'])
            assets[asset['name']] = asset
        if len(batch) < 100:
            return assets
        page += 1


def asset_matches(asset, expected):
    return asset.get('state') == 'uploaded' and (asset.get('size'), asset.get('digest')) == expected


@contextmanager
def open_release_asset(github, asset):
    with tempfile.SpooledTemporaryFile(max_size=1024 * 1024) as stream:
        github.request('GET', '/releases/assets/' + str(int(asset['id'])), download=(stream, asset['size']))
        size = stream.tell()
        stream.seek(0)
        if not asset_matches(asset, (size, 'sha256:' + stream_digest(stream))):
            raise ValueError('Downloaded Release asset differs from its listed digest: ' + asset['name'])
        stream.seek(0)
        yield stream


def completed_rebuild(github, assets, manifest):
    # A fresh Windows build can differ byte-for-byte. Verify the original binaries and their embedded provenance.
    slot = assets['SHA256SUMS.txt']
    if slot['size'] > 1024 * 1024:
        raise ValueError('Release checksum list exceeds the metadata limit')
    with open_release_asset(github, slot) as stream:
        sums = parse_sums(stream.read().decode('utf-8'))
    dll_sha = sums.get(DLL_NAME, '')
    if not re.fullmatch(r'[0-9a-f]{64}', dll_sha):
        raise ValueError('Published checksum list lacks a valid DLL digest')
    name = windows_zip_name(manifest['build']['buildId'], dll_sha)
    if (set(sums) != {DLL_NAME, name} or
            any(assets.get(n, {}).get('state') != 'uploaded' or assets[n].get('digest') != 'sha256:' + h
                for n, h in sums.items())):
        raise ValueError('Published package incomplete or mismatched; retry the original build artifact')
    with open_release_asset(github, assets[name]) as stream:
        previous = installer_build(stream, dll_sha)
    keys = ('commit', 'buildId', 'pluginVersion', 'releaseChannel', 'worktreeState', 'sourceSha256')
    if any(previous[k] != manifest['build'][k] for k in keys):
        raise ValueError('Published installer belongs to another build')
    return name


def upload_version_files(github, release, manifest, files, check_target):
    release_id = int(release['id'])
    assets = release_assets(github, release_id)
    expected = {f.name: (f.stat().st_size, 'sha256:' + digest(f)) for f in files}
    packaged = {n for n in assets if n.startswith('app-multiwindow-capture-')
                and n.endswith('-win64.zip')}
    slot = assets.get('SHA256SUMS.txt')
    if slot and slot.get('state') == 'uploaded' and not asset_matches(slot, expected['SHA256SUMS.txt']):
        if {completed_rebuild(github, assets, manifest)} != packaged:
            raise ValueError('Release contains conflicting project archives')
        return False
    if packaged - expected.keys():
        raise ValueError('Conflicting archive from another build; retry the original build artifact')
    missing = []
    for file in files:
        asset = assets.get(file.name)
        if asset and asset_matches(asset, expected[file.name]):
            continue
        if asset and not (asset.get('state') == 'starter' and asset.get('size') == 0):
            raise ValueError('Release asset already exists with different content: ' + file.name)
        missing.append(file)
    if missing and release.get('immutable'):
        raise ValueError('GitHub cannot add missing assets to this immutable published Release; the compiled files are in the Actions artifact')
    # Publish the checksums last so a retry can distinguish a complete release from a partial upload.
    for file in sorted(missing, key=lambda p: (p.name == 'SHA256SUMS.txt', p.name == DLL_NAME)):
        check_target()
        if file.name in assets:  # GitHub documents an empty starter after an unsuccessful upload.
            github.request('DELETE', '/releases/assets/' + str(int(assets[file.name]['id'])))
        github.request('POST', f'/releases/{release_id}/assets?name=' + urllib.parse.quote(file.name, safe=''),
                       file.read_bytes(), upload=True)
    if missing:
        actual = release_assets(github, release_id)
        if not all(asset_matches(actual.get(n, {}), value) for n, value in expected.items()):
            raise ValueError('Uploaded Release assets do not match the distribution')
    return bool(missing)


def attach(manifest, files, sha, github, tag, release_id, event_sha):
    if from_tag(tag) != manifest['build']['pluginVersion']:
        raise ValueError('Built version differs from the Release tag')
    def check_target():
        check_tag_target(github, tag, sha, event_sha)
        release = github.request('GET', '/releases/' + str(release_id))
        if release['id'] != release_id or release['tag_name'] != tag or release['draft']:
            raise ValueError('Published Release ID, tag or state changed')
        return release

    release = check_target()
    changed = upload_version_files(github, release, manifest, files, check_target)
    current = check_target()
    return {'status': 'assets-uploaded' if changed else 'already-published', 'url': current['html_url'], 'tag': tag}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('operation', choices=('verify', 'publish'))
    parser.add_argument('--directory', required=True, type=Path)
    parser.add_argument('--sha', required=True)
    parser.add_argument('--repository', default='')
    parser.add_argument('--version', help='Expected Release version for offline verification')
    parser.add_argument('--checks', type=Path, help='Windows build check record for this distribution')
    parser.add_argument('--sums-sha256', help='Checksum list digest verified by the Windows build job')
    args = parser.parse_args()
    if args.operation == 'publish':
        event = json.loads(Path(os.environ['GITHUB_EVENT_PATH']).read_text(encoding='utf-8'))
        tag, release_id = published_event(os.environ, event, args.repository)
        manifest, files = verify(args.directory, args.sha, from_tag(tag))
        if digest(Path(args.directory) / 'SHA256SUMS.txt') != args.sums_sha256:
            raise ValueError('Release differs from the artifact verified by the Windows build job')
        github = GitHub(args.repository, os.environ.get('GH_TOKEN', ''))
        result = attach(manifest, files, args.sha, github, tag, release_id, os.environ['GITHUB_SHA'])
    else:
        manifest, files = verify(args.directory, args.sha, args.version)
        if args.checks:
            verify_checks(manifest, args.checks)
        result = {'status': 'verified', 'commit': args.sha, 'files': [p.name for p in files]}
    print(json.dumps(result, ensure_ascii=False))
    if os.environ.get('GITHUB_STEP_SUMMARY'):
        with Path(os.environ['GITHUB_STEP_SUMMARY']).open('a', encoding='utf-8') as stream:
            stream.write('\nCI package: ' + result['status'] + '\n')
            if 'url' in result:
                stream.write('\n[GitHub Release](' + result['url'] + ')\n')


if __name__ == '__main__':
    main()

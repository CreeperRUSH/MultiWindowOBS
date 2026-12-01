"""Resolve the official Windows x64 OBS test host and verify that it matches the pinned build SDK."""
from pathlib import Path
import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
import urllib.request
import zipfile

ROOT = Path(__file__).resolve().parents[1]


def latest_stable_tag(repository):
    url = repository.rstrip('/') + '/releases/'
    request = urllib.request.Request(url + 'latest', method='HEAD', headers={'User-Agent': 'MultiWindowOBS-tests'})
    try:
        with urllib.request.urlopen(request, timeout=12) as response:
            release_url = response.geturl()
    except OSError:
        # The public website and the releases API have independent availability and rate limits.
        slug = repository.removeprefix('https://github.com/')
        api = urllib.request.Request(f'https://api.github.com/repos/{slug}/releases/latest',
                                     headers={'User-Agent': 'MultiWindowOBS-tests', 'Accept': 'application/vnd.github+json'})
        with urllib.request.urlopen(api, timeout=12) as response:
            release = json.load(response)
        if release['draft'] or release['prerelease']:
            raise ValueError('Expected a published stable OBS release')
        release_url = release['html_url']
    match = re.fullmatch(re.escape(url + 'tag/') + r'([0-9]+\.[0-9]+\.[0-9]+)', release_url)
    if not match:
        raise ValueError('Unexpected official stable release URL: ' + release_url)
    return match.group(1)


def product_version(directory):
    dll = directory / 'bin/64bit/obs.dll'
    if not dll.is_file():
        raise FileNotFoundError(dll)
    shell = Path(os.environ['SystemRoot']) / 'System32/WindowsPowerShell/v1.0/powershell.exe'
    return subprocess.check_output(
        [str(shell), '-NoProfile', '-NonInteractive', '-Command',
         '[Diagnostics.FileVersionInfo]::GetVersionInfo($env:AMWC_OBS_VERSION_FILE).ProductVersion'],
        env=dict(os.environ, AMWC_OBS_VERSION_FILE=str(dll)), encoding='ascii', timeout=20,
        creationflags=subprocess.CREATE_NO_WINDOW).strip()


def check_version(directory, expected):
    actual = product_version(directory)
    if actual not in (expected, expected + '.0'):
        raise ValueError(f'Expected OBS {expected} at {directory}, found {actual}')
    return actual


def select_runtime(directory=None, *, require_latest=False):
    if directory is not None:
        directory = Path(directory).resolve()
        if not require_latest:
            return directory, product_version(directory)
    obs = json.loads((ROOT / 'dependency-lock.json').read_text(encoding='utf-8-sig'))['obs']
    repository = obs['repository'].rstrip('/')
    tag = latest_stable_tag(repository)
    if tag != obs['tag']:
        raise ValueError(f"Latest OBS is {tag}; update the pinned SDK {obs['tag']} before running acceptance")
    if directory is not None:
        return directory, check_version(directory, tag)
    cache = ROOT / '.deps/obs-runtimes'
    directory = cache / tag
    if not directory.exists():
        cache.mkdir(parents=True, exist_ok=True)
        # Publish only a fully extracted, verified runtime. Concurrent runs may fetch the same release.
        with tempfile.TemporaryDirectory(dir=cache, prefix='.restore-') as temporary:
            staging = Path(temporary)
            archive = staging / f'OBS-Studio-{tag}-Windows-x64.zip'
            url = f'{repository}/releases/download/{tag}/{archive.name}'
            expected = obs['windowsArchiveSha256']
            if not re.fullmatch(r'[0-9a-fA-F]{64}', expected):
                raise ValueError('Missing official SHA-256 for ' + archive.name)
            checksum = hashlib.sha256()
            with urllib.request.urlopen(url, timeout=120) as response, archive.open('xb') as output:
                while block := response.read(1024 * 1024):
                    checksum.update(block)
                    output.write(block)
            if checksum.hexdigest() != expected.lower():
                raise ValueError('Official OBS archive checksum mismatch: ' + archive.name)
            unpacked = staging / 'runtime'
            with zipfile.ZipFile(archive) as bundle:
                bundle.extractall(unpacked)
            check_version(unpacked, tag)
            try:
                unpacked.rename(directory)
            except FileExistsError:
                pass
    return directory, check_version(directory, tag)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--runtime', type=Path, help='Verify an existing runtime against the current official stable release')
    parser.add_argument('--json', action='store_true', help='Print the resolved path as a JSON string')
    args = parser.parse_args()
    try:
        directory, _ = select_runtime(args.runtime, require_latest=True)
    except (OSError, ValueError, KeyError, subprocess.SubprocessError, zipfile.BadZipFile) as error:
        sys.exit(f'OBS test runtime: {error}')
    print(json.dumps(str(directory)) if args.json else directory)

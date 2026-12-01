"""Create a checked distribution; never builds, records, installs into OBS or commits.
Used by package.ps1. A build-only package explicitly has no runtime acceptance.
"""
from pathlib import Path, PurePosixPath
import argparse
import hashlib
import json
import re
import tempfile
import zipfile

from release_version import artifact_id, version_number, windows_zip_name

LICENSE_INDEX = 'docs/licenses/index.json'


def digest(path):
    if isinstance(path, bytes):
        return hashlib.sha256(path).hexdigest()
    with path.open('rb') as stream:
        result = hashlib.sha256()
        for block in iter(lambda: stream.read(1024 * 1024), b''):
            result.update(block)
    return result.hexdigest()


def read_json(path):
    return json.loads(path.read_text(encoding='utf-8-sig'))


def inside(root, path):
    resolved = path.resolve()
    if not resolved.is_relative_to(root.resolve()) or resolved == root.resolve():
        raise ValueError('Path must stay inside ' + str(root) + ': ' + str(path))
    return resolved


def project_file(root, relative):
    path = inside(root, root / relative)
    if not path.is_file():
        raise ValueError('Missing project file: ' + str(relative))
    return path


def sources(root, groups=('required', 'include', 'installData')):
    # project_file resolves Windows 8.3 names; relative archive paths need the same base.
    root = root.resolve()
    layout = read_json(project_file(root, 'cmake/source-layout.json'))
    paths = set()
    for group in groups:
        if group == 'required':
            paths.update(project_file(root, name) for name in layout[group])
            continue
        for pattern in layout[group]:
            for path in root.glob(pattern):
                if path.is_file() and not path.name.startswith('.') and '.local.' not in path.name.lower():
                    inside(root, path)
                    paths.add(path)
    return sorted(((p, p.relative_to(root).as_posix()) for p in paths), key=lambda item: item[1])


def notice_files(root, licenses):
    names = [item['file'] for item in licenses]
    if not names:
        names = [name for _, name in sources(root)
                 if name.startswith('docs/licenses/') and name.endswith('.txt')]
    for name in dict.fromkeys(['docs/THIRD-PARTY.md', 'LICENSE', *names]):
        path = inside(root, root / name)
        if path.is_file():
            yield path, name


def source_digest(entries):
    content = ''.join(name + ':' + digest(path) + '\n' for path, name in entries)
    return hashlib.sha256(content.encode('utf-8')).hexdigest()


def verified_evidence(root, report):
    root = root.resolve()
    entries = []
    for item in report['evidenceFiles']:
        path = project_file(root, item['path'])
        if digest(path) != item['sha256'].lower():
            raise ValueError('Evidence changed: ' + item['path'])
        entries.append((path, path.relative_to(root).as_posix()))
    return entries


def obs_reference(lock):
    obs = lock['obs']
    repository = obs['repository'].rstrip('/')
    return {'name': 'OBS Studio', 'repository': repository,
            'versionReference': 'dependency-lock.json#/obs',
            'tag': obs['tag'], 'commit': obs['commit'],
            'gitRepository': repository + '.git', 'gitReference': 'refs/tags/' + obs['tag'],
            'sourceTreeUrl': repository + '/tree/' + obs['tag'],
            'releaseUrl': repository + '/releases/tag/' + obs['tag'],
            'commitUrl': repository + '/commit/' + obs['commit'],
            'sourceArchive': {
                'url': repository + '/releases/download/' + obs['tag'] + '/OBS-Studio-' + obs['tag'] + '-Sources.tar.gz',
                'sha256': obs['sourceArchiveSha256']},
            'licenseUrl': repository + '/blob/' + obs['commit'] + '/COPYING',
            'localAdaptation': [],
            'distribution': 'Reference only; full upstream source is not included in this ZIP.'}


def obs_reference_text(reference):
    return (
        '# OBS 上游源码仓库\n\n'
        f"- [OBS 官方仓库]({reference['repository']})\n"
        f"- [本项目使用的发布标签 {reference['tag']}]({reference['sourceTreeUrl']})\n"
        f"- [该版本官方发布页]({reference['releaseUrl']})\n"
        f"- [上游许可证原文]({reference['licenseUrl']})\n\n"
        '直接取得该版本的仓库及其子模块：\n\n```text\n'
        f"git clone --branch {reference['tag']} --depth 1 --recurse-submodules {reference['gitRepository']} obs-studio\n"
        '```\n\n'
        '版本依据是上述官方仓库的发布标签。可用下列只读查询核对标签对象和实际提交：\n\n```text\n'
        f'git ls-remote {reference["gitRepository"]} "{reference["gitReference"]}" "{reference["gitReference"]}^{{}}"\n'
        '```\n\n'
        f"辅助追溯：[清单记录的提交]({reference['commitUrl']})。\n"
        '所有版本参数来自本包的 [dependency-lock.json](dependency-lock.json)，不是在本文件单独维护。\n\n'
        '本包保留本项目完整源码和构建脚本；音频使用宿主内置来源，没有 OBS 采集实现副本；上游仓库按上述链接取得。\n'
        '引用用于定位源码，正式分发的对应源码提供方式由分发者单独安排，见 [第三方说明](docs/THIRD-PARTY.md)。\n'
    ).encode('utf-8')


def validate_build_identity(plugin, build, release_channel=None, release_version=None):
    version = plugin.get('version')
    channel = plugin.get('releaseChannel')
    if not isinstance(version, str) or not re.fullmatch(r'(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)', version):
        raise ValueError('plugin.version must be major.minor.patch without leading zeros or suffixes')
    if channel not in ('development', 'stable'):
        raise ValueError('plugin.releaseChannel must be development or stable')
    if release_channel is not None:
        if release_channel not in ('development', 'stable'):
            raise ValueError('Requested release channel must be development or stable')
        channel = release_channel
    if release_version is not None:
        if channel != 'stable':
            raise ValueError('A release version override requires the stable packaging channel')
        version = version_number(release_version)
    if build.get('pluginVersion') != version or build.get('releaseChannel') != channel:
        raise ValueError('Build version/channel differs from requested release settings; rebuild first')
    commit, state = build.get('commit'), build.get('worktreeState')
    if not isinstance(commit, str) or (commit and not re.fullmatch(r'(?:[0-9a-f]{40}|[0-9a-f]{64})', commit)):
        raise ValueError('Invalid Git commit identity')
    if state not in ('clean', 'dirty', 'unknown'):
        raise ValueError('Invalid Git worktree state')
    if channel == 'stable':
        expected = version
    elif not commit:
        expected = 'dev-unversioned'
    else:
        expected = 'dev-' + commit[:12] + ('' if state == 'clean' else '-' + state)
    if build.get('buildId') != expected:
        raise ValueError('Build identifier does not match version/channel and Git metadata')


def prepare(root, stage, checks_path, review_path=None, release_channel=None, release_version=None):
    root = root.resolve()
    stage = inside(root, inside(root / 'build' / 'stage', stage))
    lock = read_json(root / 'dependency-lock.json')
    build_path = root / 'build/windows/generated/build-info.json'
    build = read_json(build_path)
    validate_build_identity(lock['plugin'], build, release_channel, release_version)
    if build['dependencyManifestSha256'] != digest(root / 'dependency-lock.json'):
        raise ValueError('Dependency manifest changed after build; rebuild first')
    source = sources(root)
    if source_digest(source) != build['sourceSha256']:
        raise ValueError('Sources changed after build; rebuild first')
    dll = root / 'build/windows/Release/app-multiwindow-capture.dll'
    dll_sha = digest(dll)
    checks_path = project_file(root, str(checks_path))
    checks = read_json(checks_path)
    for key, value in [('buildId', build['buildId']), ('pluginVersion', build['pluginVersion']),
                       ('releaseChannel', build['releaseChannel']), ('sourceSha256', build['sourceSha256']),
                       ('pluginSha256', dll_sha)]:
        if checks.get(key) != value:
            raise ValueError('Build checks do not identify this build: ' + key)
    for step in ['configure', 'compile', 'ctest', 'packagingTests']:
        if checks['validation'].get(step) != 'passed':
            raise ValueError('Required build check not passed: ' + step)
    validation = verified_evidence(root, checks)
    data_files = {name: path for path, name in sources(root, groups=('installData',))}
    data_files['build-info.json'] = build_path
    app = stage / 'app-multiwindow-capture'
    installed_dll = app / 'app-multiwindow-capture.dll'
    if not installed_dll.is_file():
        raise ValueError('Missing staged DLL: ' + installed_dll.relative_to(stage).as_posix())
    if digest(installed_dll) != dll_sha:
        raise ValueError('Staged DLL differs from the current build')
    for relative in ('docs/usage.md', 'build-info.json'):
        if not (app / 'data' / relative).is_file():
            raise ValueError('Missing staged distribution material: ' + relative)
    for path in stage.rglob('*'):
        if not path.is_file():
            continue
        inside(stage, path)
        if path == installed_dll:
            continue
        if not path.is_relative_to(app / 'data'):
            raise ValueError('Unexpected staged file: ' + str(path))
        relative = path.relative_to(app / 'data').as_posix()
        if relative not in data_files:
            raise ValueError('Unexpected staged file: ' + relative)
        original = data_files[relative]
        if digest(path) != digest(original):
            raise ValueError('Staged data differs from current sources: ' + relative)
        if path.suffix.lower() in ['.dll', '.exe']:
            raise ValueError('Do not redistribute OBS, SDK or helper binaries in the install package')

    runtime = {'status': 'not-run', 'reason': 'This entry point runs build and packaging checks only.'}
    if review_path:
        review_path = project_file(root, str(review_path))
        review = read_json(review_path)
        if review['buildId'] != build['buildId'] or review['pluginSha256'].lower() != dll_sha:
            raise ValueError('Runtime evidence belongs to a different DLL/build')
        if review.get('sourceSha256', build['sourceSha256']) != build['sourceSha256']:
            raise ValueError('Runtime evidence refers to an older source snapshot')
        validation += verified_evidence(root, review)
        validation.append((review_path, 'runtime-evidence.json'))
        runtime = {'status': 'provided', 'validation': review['validation'],
                   'knownLimits': review['knownLimits'], 'reportSha256': digest(review_path)}
    artifact = artifact_id(build['buildId'], dll_sha)
    packages = {
        windows_zip_name(build['buildId'], dll_sha):
            [(p, p.relative_to(stage).as_posix()) for p in stage.rglob('*') if p.is_file()],
    }
    manifest = {'build': build, 'artifactId': artifact,
                'kind': 'release' if build['releaseChannel'] == 'stable' else 'development-build',
                'pluginSha256': dll_sha, 'validation': {'buildChecks': checks['validation'], 'runtime': runtime},
                'files': []}
    if build['releaseChannel'] == 'development':
        validation.append((checks_path, 'build-checks.json'))

        # Carry the maintained notices as ordinary distribution attachments.
        # License interpretation/completeness is a separate review, not a package gate.
        index = inside(root, root / LICENSE_INDEX)
        licenses = []
        if index.is_file():
            licenses = read_json(index)
            for entry in licenses:
                entry['source'] = entry['source'].format_map(lock['thirdPartyHeaders'])
            validation.append((index, LICENSE_INDEX))
        validation.extend(notice_files(root, licenses))
        validation += [(root / 'dependency-lock.json', 'dependency-lock.json'), (build_path, 'build-info.json')]
        build_dir = root / 'build/windows'
        targets = project_file(root, build_dir / 'generated/validation-files-Release.txt')
        binaries = targets.read_text(encoding='utf-8').splitlines()
        if not binaries:
            raise ValueError('No development test binaries in this build')
        for name in binaries:
            if not re.fullmatch(r'Release/[\w.-]+\.exe|[\w-]+-stub/Release/[\w.-]+\.dll', name):
                raise ValueError('Unexpected development test binary path: ' + name)
            program = inside(build_dir, build_dir / name)
            if not program.is_file():
                raise ValueError('Missing development test program: ' + name)
            relative = PurePosixPath(name)
            member = relative.parent.parent / relative.name
            validation.append((program, 'native-tests/' + member.as_posix()))

        # References come from the same version lock as SDK preparation. Packaging
        # neither reads nor redistributes the local upstream checkout/archive.
        reference = obs_reference(lock)
        reference_name = 'OBS-SOURCE.md'
        reference_bytes = obs_reference_text(reference)
        source += [(reference_bytes, reference_name), (build_path, 'build-info.json')]
        packages[f'app-multiwindow-capture-{artifact}-source.zip'] = source
        packages[f'app-multiwindow-capture-{artifact}-validation.zip'] = validation
        manifest['upstreamSources'] = {'mode': 'reference', 'referenceFile': reference_name, 'obs': reference}
        manifest['licenses'] = licenses
    return manifest, packages


def publish(root, manifest, packages, output, check_only=False):
    output = inside(root, inside(root / 'dist', output))
    if output.exists():
        raise ValueError('Output already exists; previous distributions are never overwritten')
    if check_only:
        return {'buildId': manifest['build']['buildId'], 'pluginSha256': manifest['pluginSha256'],
                'packages': {name: len(entries) for name, entries in packages.items()}, 'written': False}
    # Only a complete set appears in dist. Failures keep their temporary files
    # under build for diagnosis; no recursive cleanup/move of existing work.
    temp_parent = inside(root, root / 'build/package-staging')
    temp_parent.mkdir(parents=True, exist_ok=True)
    temporary = inside(temp_parent, Path(tempfile.mkdtemp(prefix='package-', dir=temp_parent)))
    for name, entries in packages.items():
        if Path(name).name != name:
            raise ValueError('Invalid archive filename')
        target = temporary / name
        with zipfile.ZipFile(target, 'x', zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
            seen = {}
            for path, relative in sorted(entries, key=lambda item: item[1]):
                member = PurePosixPath(relative)
                if not relative or member.is_absolute() or '..' in member.parts or '\\' in relative or ':' in relative:
                    raise ValueError('Unsafe archive member: ' + relative)
                if not isinstance(path, bytes):
                    inside(root, path)
                key = relative.casefold()
                if key in seen:
                    if digest(path) != digest(seen[key]):
                        raise ValueError('Conflicting archive member: ' + relative)
                    continue
                seen[key] = path
                if isinstance(path, bytes):
                    archive.writestr(relative, path)
                else:
                    archive.write(path, relative)
        with zipfile.ZipFile(target) as archive:
            if archive.testzip() is not None:
                raise ValueError('ZIP CRC failure: ' + name)
        manifest['files'].append({'file': name, 'bytes': target.stat().st_size, 'sha256': digest(target)})
    if manifest['kind'] == 'release':
        # Deliver precisely the binary installed by the ZIP as a direct Release asset.
        name = 'app-multiwindow-capture.dll'
        zip_name = next(n for n in packages if n.endswith('-win64.zip'))
        with zipfile.ZipFile(temporary / zip_name) as archive:
            binary = archive.read('app-multiwindow-capture/' + name)
        if digest(binary) != manifest['pluginSha256']:
            raise ValueError('Install archive DLL differs from the release build')
        (temporary / name).write_bytes(binary)
        manifest['files'].append({'file': name, 'bytes': len(binary), 'sha256': digest(binary)})
    sums = ''.join(item['sha256'] + '  ' + item['file'] + '\n' for item in manifest['files'])
    if manifest['kind'] == 'development-build':
        (temporary / 'release.json').write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
        sums += digest(temporary / 'release.json') + '  release.json\n'
        (temporary / 'DISTRIBUTION.txt').write_text(
            'The win64 ZIP installs the plugin. For a standalone DLL, keep this notice and the corresponding source available.\n'
            'Distribute the install, source and validation packages together at the same download location.\n'
            'The source ZIP includes the project, build scripts and OBS-SOURCE.md with upstream references.\n'
            'The distributor is responsible for providing the applicable complete corresponding source.\n'
            'Consult release.json for the build and runtime checks performed.\n', encoding='utf-8')
    (temporary / 'SHA256SUMS.txt').write_text(sums, encoding='utf-8')
    output.parent.mkdir(parents=True, exist_ok=True)
    # Both resolved paths are confined to this project; Windows rename refuses
    # an existing destination. Nothing in a previous release is changed.
    inside(root / 'build/package-staging', temporary)
    inside(root / 'dist', output)
    temporary.rename(output)
    return {'outputDirectory': str(output), 'manifest': manifest, 'written': True}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--stage', type=Path, required=True)
    parser.add_argument('--checks', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--evidence', type=Path, help='Optional reviewed runtime evidence for this exact build')
    parser.add_argument('--check-only', action='store_true')
    parser.add_argument('--release-channel', choices=['development', 'stable'], default='development')
    parser.add_argument('--release-version', help='Version selected for this Release build')
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    manifest, packages = prepare(root, args.stage.resolve(), args.checks.resolve(),
                                 args.evidence.resolve() if args.evidence else None, args.release_channel, args.release_version)
    result = publish(root, manifest, packages, args.output.resolve(), args.check_only)
    if result['written']:
        result = {'outputDirectory': result['outputDirectory'], 'buildId': manifest['build']['buildId'],
                  'pluginVersion': manifest['build']['pluginVersion'], 'releaseChannel': manifest['build']['releaseChannel'],
                  'pluginSha256': manifest['pluginSha256'], 'files': manifest['files'],
                  'runtime': manifest['validation']['runtime']}
    print(json.dumps(result, ensure_ascii=False, indent=2))


if __name__ == '__main__':
    main()

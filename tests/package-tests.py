"""Packaging safety checks with tiny synthetic files, never a real OBS runtime."""
from pathlib import Path
import importlib.util
import json
import tempfile
import sys
import unittest
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
spec = importlib.util.spec_from_file_location('amwc_package', Path(__file__).resolve().parents[1] / 'tools/package-release.py')
pack = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pack)


class PackagingTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='amwc-package-test-')
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name) / '工程 with spaces'
        self.root.mkdir()
        self.stage = self.root / 'build/stage/unit'
        self.output = self.root / 'dist/unit'
        self.checks_path = self.root / 'validation/runs/unit/checks.json'
        layout = 'cmake/source-layout.json'
        contents = (Path(__file__).resolve().parents[1] / layout).read_bytes()
        for name in json.loads(contents)['required']:
            self.write(name, contents if name == layout else 'fixture ' + name)
        self.write('docs/usage.md', 'Synthetic usage guide')
        self.write('docs/building.md', 'Developer build instructions')
        self.write('docs/THIRD-PARTY.md', 'Synthetic third-party inventory')
        self.write('docs/licenses/test-MIT.txt', 'Synthetic license text')
        self.write('src/plugin.cpp', '// Synthetic source, not compiled')
        self.write('validation/runs/unit/ctest.log', 'Synthetic test evidence')
        self.dll = self.write('build/windows/Release/app-multiwindow-capture.dll', b'synthetic DLL')
        self.native_files = ['Release/amwc-rules-tests.exe', 'Release/amwc-audio-concurrency.exe',
                             'failure-stub/Release/libobs-winrt.dll', 'missing-api-stub/Release/libobs-winrt.dll',
                             'lifecycle-stub/Release/amwc-lifecycle-test-plugin.dll']
        for name in self.native_files:
            self.write('build/windows/' + name, name)
        self.target_file = self.write('build/windows/generated/validation-files-Release.txt',
                                      '\n'.join(self.native_files) + '\n')
        self.write('build/windows/Release/stale.exe', 'not a target')
        self.archive_name = 'OBS-Studio-fixture-Sources.tar.gz'
        self.archive = self.write('.deps/obs/' + self.archive_name, b'synthetic upstream archive')
        self.lock = {'plugin': {'version': '1.2.3', 'releaseChannel': 'development'},
                     'obs': {'repository': 'https://github.com/obsproject/obs-studio', 'tag': 'fixture', 'commit': '1' * 40, 'sourceArchiveSha256': pack.digest(self.archive)},
                     'thirdPartyHeaders': {'cppwinrtVersion': 'fixture-tag'}}
        self.write_json(pack.LICENSE_INDEX, [
            {'file': 'LICENSE', 'spdx': 'GPL-2.0-or-later', 'source': 'Project license'},
            {'file': 'docs/licenses/test-MIT.txt', 'spdx': 'MIT',
             'source': 'https://example.invalid/{cppwinrtVersion}/LICENSE'}])
        self.save_lock()
        self.refresh_build()
        self.stage_files()

    def write(self, name, value):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(value if isinstance(value, bytes) else value.encode('utf-8'))
        return path

    def write_json(self, name, value):
        return self.write(name, json.dumps(value, ensure_ascii=False, indent=2) + '\n')

    def save_lock(self):
        self.write_json('dependency-lock.json', self.lock)

    def refresh_build(self, release_channel=None):
        version, channel = self.lock['plugin']['version'], self.lock['plugin']['releaseChannel']
        if release_channel is not None:
            channel = release_channel
        self.build = {'buildId': version if channel == 'stable' else 'dev-unversioned',
                      'pluginVersion': version, 'releaseChannel': channel, 'commit': '', 'worktreeState': 'unknown',
                      'sourceSha256': pack.source_digest(pack.sources(self.root)),
                      'dependencyManifestSha256': pack.digest(self.root / 'dependency-lock.json')}
        self.write_json('build/windows/generated/build-info.json', self.build)
        self.checks = {**self.build, 'pluginSha256': pack.digest(self.dll),
                       'validation': {key: 'passed' for key in ['configure', 'compile', 'ctest', 'packagingTests']},
                       'evidenceFiles': [{'path': 'validation/runs/unit/ctest.log',
                                          'sha256': pack.digest(self.root / 'validation/runs/unit/ctest.log')}]}
        self.write_json(self.checks_path, self.checks)

    def stage_files(self):
        base = self.stage / 'app-multiwindow-capture'
        self.write(base / 'app-multiwindow-capture.dll', self.dll.read_bytes())
        for name in ['docs/usage.md', 'LICENSE', 'docs/THIRD-PARTY.md',
                     'docs/licenses/test-MIT.txt', pack.LICENSE_INDEX]:
            if (self.root / name).is_file():
                self.write(base / 'data' / name, (self.root / name).read_bytes())
        self.write(base / 'data/build-info.json', (self.root / 'build/windows/generated/build-info.json').read_bytes())

    def prepare(self, review=None, release_channel=None):
        return pack.prepare(self.root, self.stage, self.checks_path, review, release_channel)

    def make_review(self):
        review = {'buildId': self.build['buildId'], 'sourceSha256': self.build['sourceSha256'],
                  'pluginSha256': pack.digest(self.dll), 'validation': {'example': 'not-run'},
                  'knownLimits': ['Synthetic fixture only'], 'evidenceFiles': self.checks['evidenceFiles']}
        path = self.write_json('validation/runs/unit/runtime.json', review)
        return path, review

    def test_source_and_evidence_paths_are_independent_of_root_spelling(self):
        # This alias also exercises canonicalization on volumes without Windows 8.3 names.
        alias = self.root / 'tools' / '..'
        sources = pack.sources(alias)
        self.assertEqual(sources, pack.sources(self.root.resolve()))
        self.assertEqual(pack.source_digest(sources), self.build['sourceSha256'])
        self.assertEqual([name for _, name in pack.verified_evidence(alias, self.checks)],
                         ['validation/runs/unit/ctest.log'])

    def test_complete_distribution_and_checksums(self):
        manifest, packages = self.prepare()
        result = pack.publish(self.root, manifest, packages, self.output)
        self.assertTrue(result['written'])
        release = pack.read_json(self.output / 'release.json')
        self.assertEqual(release['validation']['runtime']['status'], 'not-run')
        self.assertEqual(len(release['files']), 3)
        self.assertEqual(release['licenses'][1]['source'], 'https://example.invalid/fixture-tag/LICENSE')
        for item in release['files']:
            archive_path = self.output / item['file']
            self.assertEqual(pack.digest(archive_path), item['sha256'])
            with zipfile.ZipFile(archive_path) as archive:
                self.assertIsNone(archive.testzip())
                prefix = 'app-multiwindow-capture/data/' if item['file'].endswith('-win64.zip') else ''
                self.assertIn(prefix + 'build-info.json', archive.namelist())
                self.assertEqual(archive.read(prefix + pack.LICENSE_INDEX), (self.root / pack.LICENSE_INDEX).read_bytes())
                if item['file'].endswith('-win64.zip'):
                    plugin_dll = 'app-multiwindow-capture/app-multiwindow-capture.dll'
                    self.assertEqual([n for n in archive.namelist() if n.lower().endswith('.dll')], [plugin_dll])
                    self.assertEqual(archive.read(plugin_dll), self.dll.read_bytes())
                if item['file'].endswith('-source.zip'):
                    self.assertFalse(any(n.startswith('.deps/') for n in archive.namelist()))
                    reference = archive.read('OBS-SOURCE.md').decode('utf-8')
                    self.assertIn('](https://github.com/obsproject/obs-studio)', reference)
                    self.assertIn('](https://github.com/obsproject/obs-studio/tree/fixture)', reference)
                    self.assertIn('git clone --branch fixture --depth 1 --recurse-submodules', reference)
                    self.assertIn('git ls-remote https://github.com/obsproject/obs-studio.git "refs/tags/fixture"', reference)
                    self.assertIn('\n\n', reference)
                    self.assertEqual(release['upstreamSources']['obs']['commit'], self.lock['obs']['commit'])
                    self.assertIn('docs/building.md', archive.namelist())
                    self.assertIn('docs/usage.md', archive.namelist())
                    self.assertIn('tools/package.cmd', archive.namelist())
                    self.assertNotIn('package.cmd', archive.namelist())
                    self.assertEqual(archive.namelist().count('tools/package.cmd'), 1)
                if item['file'].endswith('-validation.zip'):
                    self.assertIn('build-checks.json', archive.namelist())
                    expected = {'native-tests/' + name.replace('Release/', '') for name in self.native_files}
                    self.assertEqual({n for n in archive.namelist() if n.startswith('native-tests/')}, expected)
                    for name in self.native_files:
                        self.assertEqual(archive.read('native-tests/' + name.replace('Release/', '')), name.encode())
        for line in (self.output / 'SHA256SUMS.txt').read_text().splitlines():
            checksum, name = line.split('  ', 1)
            self.assertEqual(checksum, pack.digest(self.output / name))

    def test_stable_release_without_git_retains_metadata(self):
        self.lock['plugin']['releaseChannel'] = 'stable'
        self.save_lock()
        self.refresh_build()
        self.stage_files()
        manifest, packages = self.prepare()
        self.assertEqual(manifest['kind'], 'release')
        self.assertEqual(manifest['build']['buildId'], '1.2.3')
        self.assertEqual(manifest['build']['commit'], '')
        self.assertEqual(manifest['build']['worktreeState'], 'unknown')
        self.assertEqual(manifest['build']['sourceSha256'], self.build['sourceSha256'])
        installer = pack.windows_zip_name('1.2.3', pack.digest(self.dll))
        self.assertEqual(set(packages), {installer})
        pack.publish(self.root, manifest, packages, self.output)
        self.assertEqual({p.name for p in self.output.iterdir()}, {installer, 'app-multiwindow-capture.dll', 'SHA256SUMS.txt'})
        sums = (self.output / 'SHA256SUMS.txt').read_text().splitlines()
        self.assertCountEqual(sums, [pack.digest(self.output / n) + '  ' + n for n in (installer, 'app-multiwindow-capture.dll')])
        with zipfile.ZipFile(next(self.output.glob('*-win64.zip'))) as archive:
            packaged_dll = archive.read('app-multiwindow-capture/app-multiwindow-capture.dll')
            self.assertEqual((self.output / 'app-multiwindow-capture.dll').read_bytes(), packaged_dll)
            info = json.loads(archive.read('app-multiwindow-capture/data/build-info.json'))
            self.assertEqual(info['releaseChannel'], 'stable')
            self.assertEqual(info['pluginVersion'], '1.2.3')

    def test_release_carries_notice_texts_without_optional_catalog(self):
        (self.root / pack.LICENSE_INDEX).unlink()
        (self.stage / 'app-multiwindow-capture/data' / pack.LICENSE_INDEX).unlink()
        self.refresh_build('stable')
        self.stage_files()
        manifest, packages = self.prepare(release_channel='stable')
        pack.publish(self.root, manifest, packages, self.output)
        with zipfile.ZipFile(next(self.output.glob('*-win64.zip'))) as archive:
            self.assertEqual(archive.read('app-multiwindow-capture/data/docs/licenses/test-MIT.txt'), b'Synthetic license text')
            self.assertIn('app-multiwindow-capture/data/LICENSE', archive.namelist())

    def test_stable_packaging_does_not_require_validation_archive_inputs(self):
        self.target_file.unlink()
        (self.root / 'build/windows' / self.native_files[0]).unlink()
        self.refresh_build('stable')
        self.stage_files()
        _, packages = self.prepare(release_channel='stable')
        self.assertEqual(list(packages), [pack.windows_zip_name('1.2.3', pack.digest(self.dll))])

    def test_requested_channel_overrides_manifest_without_editing_it(self):
        for selected, manifest_channel in [('stable', 'development'), ('development', 'stable')]:
            with self.subTest(selected=selected, manifest=manifest_channel):
                self.lock['plugin']['releaseChannel'] = manifest_channel
                self.save_lock()
                before = (self.root / 'dependency-lock.json').read_bytes()
                self.refresh_build(selected)
                self.stage_files()
                manifest, _ = self.prepare(release_channel=selected)
                self.assertEqual(manifest['build']['releaseChannel'], selected)
                self.assertEqual(manifest['kind'], 'release' if selected == 'stable' else 'development-build')
                self.assertEqual((self.root / 'dependency-lock.json').read_bytes(), before)
                with self.assertRaisesRegex(ValueError, 'version/channel differs'):
                    self.prepare(release_channel=manifest_channel)

    def test_release_tag_overrides_default_version_without_changing_source(self):
        default = self.lock['plugin']['version']
        before = (self.root / 'dependency-lock.json').read_bytes()
        self.refresh_build('stable')
        version = '2.4.0-rc.1+build.7'
        self.build.update(buildId=version, pluginVersion=version)
        self.checks.update(buildId=version, pluginVersion=version)
        self.write_json('build/windows/generated/build-info.json', self.build)
        self.write_json(self.checks_path, self.checks)
        self.stage_files()
        manifest, archives = pack.prepare(self.root, self.stage, self.checks_path, release_channel='stable', release_version=version)
        self.assertEqual(manifest['build']['pluginVersion'], version)
        self.assertTrue(all(name.startswith('app-multiwindow-capture-2.4.0-rc.1_build.7-') for name in archives))
        self.assertEqual((self.root / 'dependency-lock.json').read_bytes(), before)
        with self.assertRaisesRegex(ValueError, 'version/channel differs'):
            pack.prepare(self.root, self.stage, self.checks_path, release_channel='stable', release_version=default)
        with self.assertRaisesRegex(ValueError, 'requires the stable'):
            pack.prepare(self.root, self.stage, self.checks_path, release_channel='development', release_version=version)

    def test_version_channel_and_identity_are_checked(self):
        cases = [
            ('pluginVersion', '9.9.9', 'version/channel differs'),
            ('releaseChannel', 'stable', 'version/channel differs'),
            ('buildId', '1.2.3', 'Build identifier'),
            ('commit', 'not-a-hash', 'Invalid Git commit'),
            ('worktreeState', 'invalid', 'Invalid Git worktree'),
        ]
        for field, value, error in cases:
            with self.subTest(field=field):
                changed = dict(self.build, **{field: value})
                with self.assertRaisesRegex(ValueError, error):
                    pack.validate_build_identity(self.lock['plugin'], changed)

    def test_invalid_release_metadata_rejected(self):
        for version in ['', '1.2', 'v1.2.3', '01.2.3', '1.2.3-rc.1', '../1.2.3', 123]:
            with self.subTest(version=version):
                with self.assertRaisesRegex(ValueError, 'plugin.version'):
                    pack.validate_build_identity({'version': version, 'releaseChannel': 'stable'}, self.build)
        with self.assertRaisesRegex(ValueError, 'plugin.releaseChannel'):
            pack.validate_build_identity({'version': '1.2.3', 'releaseChannel': 'typo'}, self.build)

    def test_development_and_stable_git_states(self):
        for commit in ['', 'a' * 40, 'b' * 64]:
            for state in ['clean', 'dirty', 'unknown']:
                for channel in ['development', 'stable']:
                    with self.subTest(commit=commit, state=state, channel=channel):
                        identifier = '1.2.3' if channel == 'stable' else (
                            'dev-' + commit[:12] + ('' if state == 'clean' else '-' + state) if commit else 'dev-unversioned')
                        build = dict(self.build, buildId=identifier, releaseChannel=channel,
                                     commit=commit, worktreeState=state)
                        pack.validate_build_identity({'version': '1.2.3', 'releaseChannel': channel}, build)
        manifest, _ = self.prepare()
        self.assertEqual(manifest['kind'], 'development-build')

    def test_local_experiments_and_reports_stay_out_of_sources(self):
        local_files = {
            'local/experiments/probe.cpp': '// one-off experiment',
            'local/experiments/README.md': 'One-off instructions',
            'validation/reports/result.md': 'Machine-specific result',
            'validation/runs/unreviewed/result.json': '{}',
            'diagnostics/windows.jsonl': '{}',
            'tools/trace.etl': 'private diagnostic',
            'tools/session.local.ps1': 'local override',
            'tools/.env.py': 'private setting',
            'src/frame.obj': 'compiler output',
            'tests/samples.mkv': 'local recording',
            'docs/incident.md': 'unlisted field notes',
            'docs/analysis/session.md': 'unlisted report',
            'docs/licenses/draft.LOCAL.txt': 'local draft',
        }
        for name, content in local_files.items():
            self.write(name, content)
        # No rebuild: local notes must not change the maintained source identity.
        self.assertEqual(pack.source_digest(pack.sources(self.root)), self.build['sourceSha256'])
        _, packages = self.prepare()
        for entries in packages.values():
            self.assertTrue(set(local_files).isdisjoint(name for _, name in entries))
        validation = next(entries for name, entries in packages.items() if name.endswith('-validation.zip'))
        self.assertIn('validation/runs/unit/ctest.log', [name for _, name in validation])

    def test_local_notes_in_install_stage_are_rejected(self):
        note = self.write('docs/incident.md', 'private notes')
        self.write(self.stage / 'app-multiwindow-capture/data/docs/incident.md', note.read_bytes())
        with self.assertRaisesRegex(ValueError, 'Unexpected staged file'):
            self.prepare()

    def test_installer_contents_for_both_channels(self):
        expected = {
            'app-multiwindow-capture.dll', 'data/build-info.json', 'data/docs/usage.md', 'data/LICENSE',
            'data/docs/THIRD-PARTY.md', 'data/' + pack.LICENSE_INDEX, 'data/docs/licenses/test-MIT.txt',
        }
        for channel in ('stable', 'development'):
            with self.subTest(channel=channel):
                self.refresh_build(channel)
                self.stage_files()
                _, packages = self.prepare(release_channel=channel)
                installer, = (entries for name, entries in packages.items() if name.endswith('-win64.zip'))
                self.assertEqual({name for _, name in installer}, {'app-multiwindow-capture/' + p for p in expected})

    def test_repository_only_files_in_stage_are_rejected(self):
        for name in ('README.md', 'dependency-lock.json', 'docs/building.md'):
            with self.subTest(name=name):
                path = self.write(self.stage / 'app-multiwindow-capture/data' / name, (self.root / name).read_bytes())
                with self.assertRaisesRegex(ValueError, 'Unexpected staged file'):
                    self.prepare()
                path.unlink()

    def test_installer_requires_the_usage_guide(self):
        (self.stage / 'app-multiwindow-capture/data/docs/usage.md').unlink()
        with self.assertRaisesRegex(ValueError, 'Missing staged distribution material'):
            self.prepare()

    def test_check_only_writes_nothing(self):
        manifest, packages = self.prepare()
        result = pack.publish(self.root, manifest, packages, self.output, check_only=True)
        self.assertFalse(result['written'])
        self.assertFalse(self.output.exists())
        self.assertFalse((self.root / 'build/package-staging').exists())

    def test_required_source_file_cannot_be_omitted(self):
        (self.root / 'tools/package.cmd').unlink()
        with self.assertRaisesRegex(ValueError, 'Missing project file'):
            self.prepare()

    def test_stale_source_rejected(self):
        self.write('src/plugin.cpp', '// changed after build')
        with self.assertRaisesRegex(ValueError, 'Sources changed'):
            self.prepare()

    def test_changed_dependency_manifest_rejected(self):
        self.lock['extra'] = 'changed'
        self.save_lock()
        with self.assertRaisesRegex(ValueError, 'Dependency manifest changed'):
            self.prepare()

    def test_failed_or_missing_build_checks_rejected(self):
        for key in ['configure', 'compile', 'ctest', 'packagingTests']:
            with self.subTest(key=key):
                self.checks['validation'][key] = 'failed'
                self.write_json(self.checks_path, self.checks)
                with self.assertRaisesRegex(ValueError, 'Required build check not passed'):
                    self.prepare()
                self.checks['validation'][key] = 'passed'

    def test_checks_must_identify_exact_build(self):
        for key in ['buildId', 'pluginVersion', 'releaseChannel', 'sourceSha256', 'pluginSha256']:
            with self.subTest(key=key):
                value = self.checks[key]
                self.checks[key] = 'wrong'
                self.write_json(self.checks_path, self.checks)
                with self.assertRaisesRegex(ValueError, 'Build checks do not identify this build'):
                    self.prepare()
                self.checks[key] = value

    def test_changed_evidence_rejected(self):
        self.write('validation/runs/unit/ctest.log', 'tampered')
        with self.assertRaisesRegex(ValueError, 'Evidence changed'):
            self.prepare()

    def test_reference_does_not_require_local_upstream_archive(self):
        self.archive.unlink()
        manifest, packages = self.prepare()
        self.assertEqual(manifest['upstreamSources']['mode'], 'reference')
        result = pack.publish(self.root, manifest, packages, self.output)
        self.assertTrue(result['written'])
        with zipfile.ZipFile(next(self.output.glob('*-source.zip'))) as archive:
            self.assertIn('OBS-SOURCE.md', archive.namelist())
            self.assertFalse(any(n.startswith('.deps/') for n in archive.namelist()))

    def test_generated_reference_cannot_shadow_a_different_member(self):
        manifest, packages = self.prepare()
        source_entries = next(entries for name, entries in packages.items() if name.endswith('-source.zip'))
        source_entries.append((b'wrong reference', 'obs-source.md'))
        with self.assertRaisesRegex(ValueError, 'Conflicting archive member'):
            pack.publish(self.root, manifest, packages, self.output)
        self.assertFalse(self.output.exists())

    def test_workflow_is_distributed_and_fingerprinted(self):
        self.write('.github/workflows/ci.yml', 'name: test workflow\n')
        self.refresh_build()
        self.stage_files()
        _, packages = self.prepare()
        source = next(entries for name, entries in packages.items() if name.endswith('-source.zip'))
        self.assertIn('.github/workflows/ci.yml', [name for _, name in source])
        self.write('.github/workflows/ci.yml', 'name: changed workflow\n')
        with self.assertRaisesRegex(ValueError, 'Sources changed'):
            self.prepare()

    def test_staged_dll_must_match(self):
        self.write(self.stage / 'app-multiwindow-capture/app-multiwindow-capture.dll', b'old DLL')
        with self.assertRaisesRegex(ValueError, 'Staged DLL differs'):
            self.prepare()

    def test_legacy_plugin_layout_rejected(self):
        base = self.stage / 'app-multiwindow-capture'
        self.write(base / 'bin/64bit/app-multiwindow-capture.dll', self.dll.read_bytes())
        with self.assertRaisesRegex(ValueError, 'Unexpected staged file'):
            self.prepare()
        (base / 'app-multiwindow-capture.dll').unlink()
        with self.assertRaisesRegex(ValueError, 'Missing staged DLL'):
            self.prepare()

    def test_staged_documents_must_match(self):
        self.write(self.stage / 'app-multiwindow-capture/data/docs/usage.md', 'old user guide')
        with self.assertRaisesRegex(ValueError, 'Staged data differs'):
            self.prepare()

    def test_extra_runtime_dll_rejected(self):
        self.write(self.stage / 'app-multiwindow-capture/obs.dll', b'unexpected')
        with self.assertRaisesRegex(ValueError, 'Unexpected staged file'):
            self.prepare()

    def test_validation_inventory_confined_to_test_binaries(self):
        for name in ['', 'Release/app-multiwindow-capture.dll', '../elsewhere.exe', 'Release/../stray.exe']:
            with self.subTest(name=name):
                self.target_file.write_text(name, encoding='utf-8')
                with self.assertRaisesRegex(ValueError, 'No development test binaries|Unexpected development test binary'):
                    self.prepare()

    def test_required_native_test_program_missing(self):
        (self.root / 'build/windows' / self.native_files[0]).unlink()
        with self.assertRaisesRegex(ValueError, 'Missing development test program'):
            self.prepare()

    def test_runtime_review_is_explicit_not_automatically_passed(self):
        review, _ = self.make_review()
        manifest, _ = self.prepare(review)
        self.assertEqual(manifest['validation']['runtime']['status'], 'provided')
        self.assertEqual(manifest['validation']['runtime']['validation']['example'], 'not-run')

    def test_runtime_review_identity_must_match(self):
        for key in ['buildId', 'pluginSha256', 'sourceSha256']:
            with self.subTest(key=key):
                path, review = self.make_review()
                review[key] = 'wrong'
                self.write_json(path, review)
                with self.assertRaises(ValueError):
                    self.prepare(path)

    def test_paths_outside_project_rejected(self):
        for outside in [self.root.parent / 'outside.log', self.root / '../outside.log']:
            with self.subTest(path=outside):
                with self.assertRaisesRegex(ValueError, 'Path must stay inside'):
                    pack.project_file(self.root, str(outside))
        with self.assertRaises(ValueError):
            pack.prepare(self.root, self.root / 'wrong-stage', self.checks_path)

    def test_outside_output_rejected(self):
        manifest, packages = self.prepare()
        with self.assertRaisesRegex(ValueError, 'Path must stay inside'):
            pack.publish(self.root, manifest, packages, self.root.parent / 'outside')

    def test_existing_distribution_preserved(self):
        self.output.mkdir(parents=True)
        sentinel = self.write(self.output / 'keep.txt', 'previous release')
        manifest, packages = self.prepare()
        for check_only in [True, False]:
            with self.assertRaisesRegex(ValueError, 'Output already exists'):
                pack.publish(self.root, manifest, packages, self.output, check_only)
        self.assertEqual(sentinel.read_text(), 'previous release')

    def test_conflicting_members_leave_no_published_directory(self):
        manifest, packages = self.prepare()
        entries = next(iter(packages.values()))
        entries += [(self.dll, 'DUPLICATE'), (self.archive, 'duplicate')]
        with self.assertRaisesRegex(ValueError, 'Conflicting archive member'):
            pack.publish(self.root, manifest, packages, self.output)
        self.assertFalse(self.output.exists())

    def test_unsafe_archive_member_rejected(self):
        for name in ['../escape', '/absolute', 'C:/absolute', 'dir\\escape']:
            with self.subTest(name=name):
                manifest, packages = self.prepare()
                next(iter(packages.values())).append((self.dll, name))
                with self.assertRaisesRegex(ValueError, 'Unsafe archive member'):
                    pack.publish(self.root, manifest, packages, self.output)
                self.assertFalse(self.output.exists())


if __name__ == '__main__':
    unittest.main(testRunner=unittest.TextTestRunner(stream=sys.stdout, verbosity=2))

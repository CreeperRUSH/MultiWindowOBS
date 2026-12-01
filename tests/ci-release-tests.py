"""Offline CI publication tests. No token, network, Git writes or real release."""
from pathlib import Path
import copy
import hashlib
import urllib.parse
import importlib.util
import json
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
spec = importlib.util.spec_from_file_location('ci_release', Path(__file__).resolve().parents[1] / 'tools/ci-release.py')
ci = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ci)
SHA = 'a' * 40
REPO = 'example/amwc'


class FakeGitHub:
    def __init__(self, tag='v2.4.0-rc.1'):
        self.calls, self.assets, self.data = [], {}, {}
        self.release = dict(id=3, tag_name=tag, draft=False, prerelease=True,
                            body='Maintainer notes', name='My release', html_url='https://github.com/example/amwc/releases/3')
        self.ref = {'type': 'commit', 'sha': SHA}
        self.tags = {}
        self.fail_name = None

    def add(self, name, content, state='uploaded'):
        identifier = max(self.data, default=0) + 1
        self.data[identifier] = content
        self.assets[name] = dict(id=identifier, name=name, size=len(content), state=state,
                                 digest='sha256:' + hashlib.sha256(content).hexdigest())
        return self.assets[name]

    def request(self, method, path, data=None, **options):
        self.calls.append((method, path))
        if method == 'GET':
            if path == '/git/ref/tags/' + urllib.parse.quote(self.release['tag_name'], safe=''):
                return {'object': self.ref.copy()}
            if path.startswith('/git/tags/'):
                return {'object': self.tags[path.split('/')[-1]]}
            if path == '/releases/3':
                return self.release.copy()
            if path.startswith('/releases/3/assets?per_page=100&page='):
                start = (int(path.rsplit('=', 1)[1]) - 1) * 100
                return copy.deepcopy(list(self.assets.values())[start:start+100])
            if options.get('download') and path.startswith('/releases/assets/'):
                stream, _ = options['download']
                stream.write(self.data[int(path.rsplit('/', 1)[1])])
                return
        if method == 'POST' and options.get('upload') and path.startswith('/releases/3/assets?name='):
            name = urllib.parse.unquote(path.split('name=')[1])
            if self.fail_name == name:
                raise RuntimeError('interrupted upload')
            assert name not in self.assets
            return self.add(name, data)
        if method == 'DELETE' and path.startswith('/releases/assets/'):
            identifier = int(path.rsplit('/', 1)[1])
            name = next(n for n, a in self.assets.items() if a['id'] == identifier)
            assert self.assets[name]['state'] == 'starter' and self.assets[name]['size'] == 0
            del self.assets[name]
            return None
        raise AssertionError((method, path))


class ReleaseTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix='amwc-ci-')
        self.addCleanup(temp.cleanup)
        self.directory = Path(temp.name)
        self.manifest = {'build': {'commit': SHA, 'worktreeState': 'clean', 'releaseChannel': 'development',
                                  'buildId': 'dev-' + SHA[:12]},
                         'kind': 'development-build', 'pluginSha256': 'b' * 64,
                         'validation': {'buildChecks': dict.fromkeys(('configure','compile','ctest','packagingTests','ciReleaseTests','staticAudit'), 'passed'),
                                        'runtime': {'status': 'not-run'}}, 'files': []}
        self.manifest['validation']['buildChecks']['ctestCount'] = 7
        for kind in ('win64','source','validation'):
            p = self.directory / ('app-multiwindow-capture-dev-' + SHA[:12] + '-' + 'b' * 12 + '-' + kind + '.zip')
            p.write_bytes(b'synthetic archive ' + kind.encode())
            self.manifest['files'].append(dict(file=p.name, bytes=p.stat().st_size, sha256=ci.digest(p)))
        (self.directory / 'DISTRIBUTION.txt').write_text('synthetic distribution', encoding='utf-8')
        self.save()

    def save(self):
        p = self.directory / 'release.json'
        p.write_text(json.dumps(self.manifest), encoding='utf-8')
        sums = ''.join(x['sha256'] + '  ' + x['file'] + '\n' for x in self.manifest['files'])
        (self.directory / 'SHA256SUMS.txt').write_text(sums + ci.digest(p) + '  release.json\n', encoding='utf-8')

    def test_complete_distribution(self):
        manifest, files = ci.verify(self.directory, SHA)
        self.assertEqual(manifest, self.manifest)
        self.assertEqual(len(files), 6)

    def test_wrong_commit_dirty_or_stable_is_rejected(self):
        for key, value in [('commit', 'c' * 40), ('worktreeState', 'dirty'), ('releaseChannel', 'stable'), ('buildId', 'dev-unversioned')]:
            with self.subTest(key=key):
                old = self.manifest['build'][key]
                self.manifest['build'][key] = value
                self.save()
                with self.assertRaisesRegex(ValueError, 'clean development'):
                    ci.verify(self.directory, SHA)
                self.manifest['build'][key] = old

    def test_release_verification_rejects_development_package_from_same_commit(self):
        with self.assertRaisesRegex(ValueError, 'clean stable'):
            ci.verify(self.directory, SHA, '2.4.0')

    def test_failed_or_absent_check_rejected(self):
        checks = self.manifest['validation']['buildChecks']
        for key in list(checks):
            with self.subTest(key=key):
                old = checks.pop(key)
                self.save()
                with self.assertRaises((ValueError, KeyError)):
                    ci.verify(self.directory, SHA)
                checks[key] = old

    def test_corrupt_file_and_checksum_list_rejected(self):
        p = self.directory / self.manifest['files'][0]['file']
        p.write_bytes(b'corrupt')
        with self.assertRaisesRegex(ValueError, 'mismatch'):
            ci.verify(self.directory, SHA)
        self.manifest['files'][0].update(bytes=p.stat().st_size,sha256=ci.digest(p))
        self.save()
        with (self.directory / 'SHA256SUMS.txt').open('a') as stream:
            stream.write('0' * 64 + '  extra.dll\n')
        with self.assertRaisesRegex(ValueError, 'SHA256SUMS'):
            ci.verify(self.directory, SHA)

    def test_missing_source_or_path_escape_rejected(self):
        for name in ['../escape.zip', 'C:/escape.zip', 'different.zip']:
            self.manifest['files'][1]['file'] = name
            self.save()
            with self.assertRaisesRegex(ValueError, 'exactly'):
                ci.verify(self.directory, SHA)

    def test_cannot_claim_real_runtime_pass(self):
        self.manifest['validation']['runtime']['status'] = 'passed'
        self.save()
        with self.assertRaisesRegex(ValueError, 'build-only'):
            ci.verify(self.directory, SHA)

    def prepare_version(self, version='2.4.0-rc.1', binary=b'fixture release binary', source_sha='f'*64):
        temp = tempfile.TemporaryDirectory(prefix='amwc-release-')
        self.addCleanup(temp.cleanup)
        self.directory = Path(temp.name)
        build = dict(commit=SHA, worktreeState='clean', releaseChannel='stable', pluginVersion=version,
                     buildId=version, sourceSha256=source_sha)
        dll = self.directory / ci.DLL_NAME
        dll.write_bytes(binary)
        installer = self.directory / ci.windows_zip_name(version, ci.digest(dll))
        with zipfile.ZipFile(installer, 'w') as archive:
            archive.writestr('app-multiwindow-capture/' + dll.name, binary)
            archive.writestr('app-multiwindow-capture/data/build-info.json', json.dumps(build))
        sums = ''.join(ci.digest(p) + '  ' + p.name + '\n' for p in (installer, dll))
        (self.directory / 'SHA256SUMS.txt').write_text(sums, encoding='utf-8')
        return ci.verify(self.directory, SHA, version)

    def test_only_published_event_can_upload(self):
        tag = 'v2.4.0'
        env = dict(GITHUB_ACTIONS='true', GITHUB_EVENT_NAME='release', GITHUB_REF='refs/tags/'+tag,
                   GITHUB_REPOSITORY=REPO, GITHUB_SERVER_URL='https://github.com')
        event = dict(action='published', repository={'full_name': REPO}, release=dict(id=3, tag_name=tag, draft=False))
        self.assertEqual(ci.published_event(env, event, REPO), (tag, 3))
        for key, value in [('GITHUB_EVENT_NAME','push'), ('GITHUB_EVENT_NAME','pull_request'),
                           ('GITHUB_EVENT_NAME','workflow_dispatch'), ('GITHUB_REF','refs/heads/main'),
                           ('GITHUB_REPOSITORY','other/fork'), ('GITHUB_ACTIONS','false')]:
            with self.subTest(key=key, value=value), self.assertRaises(ValueError):
                ci.published_event(dict(env, **{key:value}), event, REPO)
        for bad in [dict(event, action='edited'), dict(event, release=dict(event['release'], draft=True)),
                    dict(event, repository={'full_name':'other/fork'}), dict(event, release=dict(event['release'], id=-1))]:
            with self.assertRaises(ValueError):
                ci.published_event(env, bad, REPO)

    def test_tag_selects_exact_version(self):
        for tag, expected in [('v1.2.3','1.2.3'), ('1.2.3','1.2.3'), ('v2.4.0-rc.1','2.4.0-rc.1'),
                              ('v1.2.3-0+build.7','1.2.3-0+build.7')]:
            self.assertEqual(ci.from_tag(tag), expected)
        for tag in ['main','v1.2','v01.2.3','v1.2.3-01','v2.4.0\n','v1.2.3+bad/name','v1.2.3-rc..2']:
            with self.subTest(tag=tag), self.assertRaises(ValueError):
                ci.from_tag(tag)
        self.prepare_version()
        with self.assertRaisesRegex(ValueError, 'clean stable'):
            ci.verify(self.directory, SHA, '2.4.0')

    def test_publish_requires_the_checksum_list_verified_by_windows(self):
        api = FakeGitHub()
        event_path = self.directory / 'event.json'
        tag = api.release['tag_name']
        event_path.write_text(json.dumps(dict(action='published', repository={'full_name': REPO}, release=api.release)))
        env = dict(GITHUB_ACTIONS='true', GITHUB_EVENT_NAME='release', GITHUB_SERVER_URL='https://github.com',
                   GITHUB_REPOSITORY=REPO, GITHUB_REF='refs/tags/' + tag, GITHUB_SHA=SHA,
                   GITHUB_EVENT_PATH=str(event_path))
        _, files = self.prepare_version()
        args = ['ci-release', 'publish', '--sha', SHA, '--directory', str(self.directory),
                '--repository', REPO, '--sums-sha256']
        with patch.dict(ci.os.environ, env, clear=True), patch.object(ci, 'GitHub', return_value=api), patch('builtins.print'):
            with patch.object(sys, 'argv', args + ['0' * 64]), self.assertRaisesRegex(ValueError, 'Windows build job'):
                ci.main()
            self.assertEqual(api.calls, [])
            with patch.object(sys, 'argv', args + [ci.digest(self.directory / 'SHA256SUMS.txt')]):
                ci.main()
            self.assertEqual(set(api.assets), {path.name for path in files})

    def test_release_upload_and_rerun(self):
        manifest, files = self.prepare_version()
        api = FakeGitHub()
        unrelated = api.add('manual.pdf', b'user asset')
        metadata = api.release.copy()
        result = ci.attach(manifest, files, SHA, api, metadata['tag_name'], 3, SHA)
        self.assertEqual(result['status'], 'assets-uploaded')
        posts = [path for method,path in api.calls if method=='POST']
        self.assertTrue(posts[0].endswith('-win64.zip'))
        self.assertTrue(posts[-1].endswith('SHA256SUMS.txt'))
        self.assertEqual(len(posts), 3)
        self.assertEqual(set(api.assets), {'manual.pdf', *(p.name for p in files)})
        self.assertIn('app-multiwindow-capture.dll', api.assets)
        self.assertEqual(api.release, metadata)
        self.assertEqual(api.assets['manual.pdf'], unrelated)
        api.calls.clear()
        self.assertEqual(ci.attach(manifest, files, SHA, api, metadata['tag_name'], 3, SHA)['status'], 'already-published')
        self.assertTrue(all(method=='GET' for method,_ in api.calls))

    def test_completed_release_survives_different_rebuild(self):
        manifest, files = self.prepare_version()
        api = FakeGitHub()
        tag = api.release['tag_name']
        ci.attach(manifest, files, SHA, api, tag, 3, SHA)
        original = next(p.name for p in files if p.name.endswith('-win64.zip'))
        manifest, files = self.prepare_version(binary=b'same sources, different build')
        api.calls.clear()
        self.assertEqual(ci.attach(manifest, files, SHA, api, tag, 3, SHA)['status'], 'already-published')
        self.assertTrue(all(method=='GET' for method,_ in api.calls))
        api.assets[original]['digest'] = 'sha256:' + '0'*64
        with self.assertRaisesRegex(ValueError, 'incomplete or mismatched'):
            ci.attach(manifest, files, SHA, api, tag, 3, SHA)

    def test_resume_partial_upload_with_same_artifact(self):
        manifest, files = self.prepare_version()
        api = FakeGitHub()
        tag = api.release['tag_name']
        api.fail_name = ci.DLL_NAME
        with self.assertRaisesRegex(RuntimeError, 'interrupted'):
            ci.attach(manifest, files, SHA, api, tag, 3, SHA)
        self.assertNotIn('SHA256SUMS.txt', api.assets)
        self.assertTrue(any(n.endswith('-win64.zip') for n in api.assets))
        old = copy.deepcopy(api.assets)
        api.add(api.fail_name, b'', 'starter')
        api.fail_name = None
        ci.attach(manifest, files, SHA, api, tag, 3, SHA)
        self.assertEqual({key:api.assets[key] for key in old}, old)
        self.assertEqual(len(api.assets), 3)

    def test_conflicting_or_immutable_asset_fails_before_writes(self):
        manifest, files = self.prepare_version()
        name = next(f.name for f in files if f.name.endswith('-win64.zip'))
        for issue in ('collision','immutable','other-build'):
            api = FakeGitHub()
            if issue == 'collision': api.add(name, b'X' * (self.directory / name).stat().st_size)
            if issue == 'immutable': api.release['immutable'] = True
            if issue == 'other-build': api.add(name.replace(manifest['pluginSha256'][:12],'d'*12),b'old')
            with self.subTest(issue=issue), self.assertRaises(ValueError):
                ci.attach(manifest, files, SHA, api, api.release['tag_name'], 3, SHA)
            self.assertTrue(all(m == 'GET' for m,_ in api.calls))

    def test_rebuild_cannot_adopt_a_previous_installer_with_other_sources(self):
        original, files = self.prepare_version()
        api = FakeGitHub()
        tag = api.release['tag_name']
        ci.attach(original, files, SHA, api, tag, 3, SHA)
        other, files = self.prepare_version(binary=b'another build', source_sha='0'*64)
        api.calls.clear()
        with self.assertRaisesRegex(ValueError, 'another build'):
            ci.attach(other, files, SHA, api, tag, 3, SHA)
        self.assertTrue(all(method == 'GET' for method, _ in api.calls))

    def test_release_directory_rejects_internal_artifacts_and_incorrect_sums(self):
        self.prepare_version()
        for name in ('release.json', 'DISTRIBUTION.txt', 'extra-source.zip', 'extra-validation.zip'):
            with self.subTest(name=name):
                extra = self.directory / name
                extra.write_bytes(b'extra')
                with self.assertRaisesRegex(ValueError, 'Expected exactly'):
                    ci.verify(self.directory, SHA, '2.4.0-rc.1')
                extra.unlink()
        (self.directory / 'SHA256SUMS.txt').write_text('0'*64 + '  obsolete.zip\n')
        with self.assertRaisesRegex(ValueError, 'SHA256SUMS'):
            ci.verify(self.directory, SHA, '2.4.0-rc.1')

    def test_release_checks_are_validated_outside_distribution(self):
        manifest, _ = self.prepare_version()
        checks = dict(manifest['build'], pluginSha256=manifest['pluginSha256'],
                      validation=dict(self.manifest['validation']['buildChecks'], runtimeTests='not-run'))
        with tempfile.TemporaryDirectory() as work:
            path = Path(work) / 'build-checks.json'
            path.write_text(json.dumps(checks))
            ci.verify_checks(manifest, path)
            checks['validation']['staticAudit'] = 'failed'
            path.write_text(json.dumps(checks))
            with self.assertRaisesRegex(ValueError, 'Build check'):
                ci.verify_checks(manifest, path)
            checks['pluginSha256'] = '0'*64
            path.write_text(json.dumps(checks))
            with self.assertRaisesRegex(ValueError, 'different build'):
                ci.verify_checks(manifest, path)

    def test_annotated_and_moved_tags(self):
        manifest, files = self.prepare_version()
        api = FakeGitHub()
        tag = api.release['tag_name']
        api.ref = {'type':'tag', 'sha':'e'*40}
        api.tags['e'*40] = {'type':'commit', 'sha':SHA}
        ci.attach(manifest, files, SHA, api, tag, 3, 'e'*40)
        api.calls.clear()
        api.tags['e'*40]['sha'] = 'f'*40
        with self.assertRaisesRegex(ValueError, 'triggering commit'):
            ci.attach(manifest, files, SHA, api, tag, 3, SHA)
        self.assertTrue(all(m=='GET' for m,_ in api.calls))

    def test_standalone_binary_must_match_installer(self):
        self.prepare_version()
        dll = self.directory / 'app-multiwindow-capture.dll'
        dll.write_bytes(b'another binary')
        with self.assertRaisesRegex(ValueError, 'Standalone DLL'):
            ci.verify(self.directory, SHA, '2.4.0-rc.1')

    def test_tag_move_after_installer_stops_remaining_uploads(self):
        manifest, files = self.prepare_version()
        api = FakeGitHub()
        original = api.request
        def moving(method, path, data=None, **opts):
            reply = original(method, path, data, **opts)
            if opts.get('upload'):
                api.ref['sha'] = 'e'*40
            return reply
        api.request = moving
        with self.assertRaisesRegex(ValueError, 'triggering commit'):
            ci.attach(manifest, files, SHA, api, api.release['tag_name'], 3, SHA)
        self.assertEqual(len(api.assets), 1)
        self.assertTrue(next(iter(api.assets)).endswith('-win64.zip'))

    def test_other_release_and_paginated_assets(self):
        manifest, files = self.prepare_version()
        api = FakeGitHub()
        for i in range(101): api.add('notes-'+str(i),b'notes')
        tag = api.release['tag_name']
        ci.attach(manifest, files, SHA, api, tag, 3, SHA)
        self.assertIn(('GET','/releases/3/assets?per_page=100&page=2'),api.calls)
        api.release['id'] = 4
        api.calls.clear()
        with self.assertRaisesRegex(ValueError, 'ID, tag or state'):
            ci.attach(manifest, files, SHA, api, tag, 3, SHA)
        self.assertTrue(all(m=='GET' for m,_ in api.calls))


if __name__ == '__main__':
    unittest.main(testRunner=unittest.TextTestRunner(stream=sys.stdout,verbosity=2))

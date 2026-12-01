"""Offline coverage of the test host and SDK selection used in acceptance."""
import hashlib
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import obs_test_runtime as runtime


class RuntimeTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.tag = '10.0.1'
        self.cache = self.root / '.deps/obs-runtimes' / self.tag
        output = io.BytesIO()
        with zipfile.ZipFile(output, 'w') as archive:
            archive.writestr('bin/64bit/obs.dll', self.tag)
        self.zip = output.getvalue()
        self.repository = 'https://github.com/obsproject/obs-studio'
        self.release_url = self.repository + '/releases/tag/' + self.tag
        checksum = hashlib.sha256(self.zip).hexdigest()
        (self.root / 'dependency-lock.json').write_text(json.dumps(dict(obs=dict(
            tag=self.tag, repository=self.repository, windowsArchiveSha256=checksum))))
        self.url = self.enter_patch(runtime.urllib.request, 'urlopen', side_effect=self.download)
        self.enter_patch(runtime, 'ROOT', self.root)
        self.enter_patch(runtime, 'product_version', side_effect=lambda path: (path / 'bin/64bit/obs.dll').read_text())

    def enter_patch(self, obj, name, *args, **kwargs):
        mock = patch.object(obj, name, *args, **kwargs)
        self.addCleanup(mock.stop)
        return mock.start()

    def download(self, request, timeout):
        if isinstance(request, runtime.urllib.request.Request):
            self.assertEqual(request.full_url, self.repository + '/releases/latest')
            self.assertEqual(request.get_method(), 'HEAD')
            response = io.BytesIO()
            response.geturl = lambda: self.release_url
            return response
        self.assertEqual(request, f'{self.repository}/releases/download/{self.tag}/OBS-Studio-{self.tag}-Windows-x64.zip')
        return io.BytesIO(self.zip)

    def test_restores_verified_runtime_and_reuses_versioned_cache(self):
        self.assertEqual(runtime.select_runtime(), (self.cache, self.tag))
        self.assertEqual(runtime.select_runtime(), (self.cache, self.tag))
        self.assertEqual(self.url.call_count, 3)

    def test_mismatched_sdk_is_reported_before_downloading(self):
        self.release_url = self.repository + '/releases/tag/10.0.2'
        with self.assertRaisesRegex(ValueError, 'update the pinned SDK'):
            runtime.select_runtime()
        self.assertEqual(self.url.call_count, 1)

    def test_corrupt_download_leaves_no_published_runtime(self):
        self.zip = self.zip[:-5]
        with self.assertRaisesRegex(ValueError, 'checksum mismatch'):
            runtime.select_runtime()
        self.assertEqual(list(self.cache.parent.iterdir()), [])

    def test_ci_checks_explicit_host_and_offline_comparison_keeps_actual_version(self):
        dll = self.root / 'bin/64bit/obs.dll'
        dll.parent.mkdir(parents=True)
        dll.write_text('9.9.9')
        # Exercise an alternate spelling even on volumes without Windows short names.
        host = self.root / 'bin' / '..'
        directory, version = runtime.select_runtime(host)
        self.assertTrue(directory.samefile(self.root))
        self.assertEqual(version, '9.9.9')
        self.url.assert_not_called()
        with self.assertRaisesRegex(ValueError, 'found 9.9.9'):
            runtime.select_runtime(host, require_latest=True)

    def test_rejects_preview_versions_and_redirects_outside_the_repository(self):
        for url in (self.release_url + '-rc1', self.repository + '/releases', 'https://example.invalid/releases/tag/10.0.1'):
            self.release_url = url
            with self.subTest(url=url), self.assertRaisesRegex(ValueError, 'stable release URL'):
                runtime.select_runtime()

    def test_falls_back_to_official_api_when_release_website_is_unreachable(self):
        def temporarily_offline(request, timeout):
            if request.full_url.endswith('obs-studio/releases/latest') and request.host == 'api.github.com':
                return io.BytesIO(json.dumps(dict(draft=False, prerelease=False, html_url=self.release_url)).encode())
            raise OSError('connection reset')

        self.url.side_effect = temporarily_offline
        self.assertEqual(runtime.latest_stable_tag(self.repository), self.tag)

    def test_cached_host_dll_must_still_match(self):
        runtime.select_runtime()
        (self.cache / 'bin/64bit/obs.dll').write_text('9.0.0')
        with self.assertRaisesRegex(ValueError, 'found 9.0.0'):
            runtime.select_runtime()


if __name__ == '__main__':
    unittest.main(verbosity=2)

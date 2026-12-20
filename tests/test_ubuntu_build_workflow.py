"""Exercise the real publishing function with fake Debian build tools, no apt."""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / 'packaging/ubuntu/build-in-container.sh'


class UbuntuBuildWorkflowTest(unittest.TestCase):
    def publish(self, root, name, version):
        build, out = root / 'build', root / 'out'
        build.mkdir(exist_ok=True)
        out.mkdir(exist_ok=True)
        (build / 'tree').mkdir(exist_ok=True)
        (build / f'{name}_{version}_amd64.deb').write_bytes(b'binary')
        (build / f'{name}_{version}.dsc').write_bytes(b'source metadata')
        function = re.search(r'^build_tree\(\) \{\n.*?^\}', SCRIPT.read_text(), re.M | re.S)
        self.assertIsNotNone(function)
        command = r'''
set -euo pipefail
apt-get() { :; }
dpkg-buildpackage() { :; }
dpkg-parsechangelog() {
    case "${@: -1}" in
        Source) printf '%s\n' "$NAME" ;;
        Version) printf '%s\n' "$VERSION" ;;
        *) return 1 ;;
    esac
}
dpkg-deb() {
    case "$3" in
        Package) printf '%s\n' "$NAME" ;;
        Version) printf '%s\n' "$VERSION" ;;
        *) return 1 ;;
    esac
}
dpkg() { printf 'amd64\n'; }
reindex() { :; }
build=$BUILD
out=$OUT
'''
        command += function.group() + '\nbuild_tree "$build/tree"\n'
        return subprocess.run(['bash', '-c', command], text=True, capture_output=True,
                              env=dict(os.environ, BUILD=str(build), OUT=str(out),
                                       NAME=name, VERSION=version))

    def test_native_release_preserves_historical_shared_orig(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / 'out').mkdir()
            original = root / 'out/intide_0.1.0.orig.tar.gz'
            original.write_bytes(b'historical source')
            result = self.publish(root, 'intide', '0.1.0+intide31')
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(original.read_bytes(), b'historical source')
            self.assertTrue((root / 'out/intide_0.1.0+intide31_amd64.deb').is_file())

    def test_conflicting_backport_orig_rejected_before_publication(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / 'build').mkdir()
            (root / 'out').mkdir()
            filename = 'labwc-intide_0.20.2.orig.tar.xz'
            (root / 'build' / filename).write_bytes(b'new source')
            original = root / 'out' / filename
            original.write_bytes(b'published source')
            result = self.publish(root, 'labwc-intide', '0.20.2-28~intide26.04.1')
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('refusing to replace published source archive', result.stderr)
            self.assertEqual(original.read_bytes(), b'published source')
            self.assertEqual(list((root / 'out').iterdir()), [original])

    def test_identical_backport_orig_can_be_reused(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for target in ('build', 'out'):
                (root / target).mkdir()
                (root / target / 'swayidle_1.9.1.orig.tar.xz').write_bytes(b'pinned source')
            result = self.publish(root, 'swayidle', '1.9.1-0intide1~26.04.1')
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual((root / 'out/swayidle_1.9.1.orig.tar.xz').read_bytes(), b'pinned source')

    def test_labwc_recipe_shell_syntax(self):
        rules = ROOT / 'packaging/ubuntu/labwc/debian/rules'
        for target in ('override_dh_auto_configure', 'override_dh_auto_test',
                       'override_dh_auto_install', 'override_dh_missing'):
            with self.subTest(target=target):
                recipe = subprocess.run(['make', '--no-print-directory', '-f', str(rules),
                                         '-n', target], text=True, capture_output=True)
                self.assertEqual(recipe.returncode, 0, recipe.stderr)
                syntax = subprocess.run(['sh', '-n'], input=recipe.stdout,
                                        text=True, capture_output=True)
                self.assertEqual(syntax.returncode, 0, syntax.stderr)

    def test_swayidle_help_checks_exit_status_and_output(self):
        rules = ROOT / 'packaging/ubuntu/swayidle/debian/rules'
        recipe = subprocess.run(['make', '--no-print-directory', '-f', str(rules),
                                 '-n', 'override_dh_auto_test'],
                                text=True, capture_output=True, check=True).stdout
        for code, message, succeeds in ((255, 'Usage: swayidle [OPTIONS]', True),
                                        (139, 'Usage: swayidle [OPTIONS]', False),
                                        (255, 'broken executable', False)):
            with self.subTest(code=code, message=message), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                (root / 'bin').mkdir()
                (root / 'obj-test').mkdir()
                helper = root / 'bin/dh_auto_test'
                helper.write_text('#!/bin/sh\nexit 0\n')
                helper.chmod(0o755)
                binary = root / 'obj-test/swayidle'
                binary.write_text(f'#!/bin/sh\necho "{message}"\nexit {code}\n')
                binary.chmod(0o755)
                result = subprocess.run(['sh', '-c', recipe], cwd=root, text=True,
                                        capture_output=True,
                                        env=dict(os.environ, PATH=str(root / 'bin') + ':' + os.environ['PATH']))
                self.assertEqual(result.returncode == 0, succeeds, result.stderr)

    def test_intide_native_format_and_version_agree(self):
        debian = ROOT / 'packaging/ubuntu/intide/debian'
        self.assertEqual((debian / 'source/format').read_text().strip(), '3.0 (native)')
        version = re.search(r'^intide \(([^)]+)\)', (debian / 'changelog').read_text()).group(1)
        self.assertNotIn('-', version)
        self.assertIn('+intide', version)


if __name__ == '__main__':
    unittest.main()

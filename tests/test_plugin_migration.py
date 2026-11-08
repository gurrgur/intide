"""Migration checks use temporary homes only; never touch session artifacts."""
import contextlib
import importlib.machinery
import importlib.util
import io
import json
import os
from pathlib import Path
import struct
import sysconfig
import _struct
import tempfile
import unittest
from unittest.mock import patch


loader = importlib.machinery.SourceFileLoader('plugin_migration', str(Path(__file__).resolve().parents[1] / 'bin/wfde-migrate-plugins'))
spec = importlib.util.spec_from_loader(loader.name, loader)
migration = importlib.util.module_from_spec(spec)
loader.exec_module(migration)


def host_shared_object():
    # Use installed, known-working code without executing any plugin constructors.
    candidates = [Path(sysconfig.get_config_var('LIBDIR') or '') /
                  (sysconfig.get_config_var('LDLIBRARY') or '')]
    if getattr(_struct, '__file__', None):
        candidates.append(Path(_struct.__file__))
    for path in candidates:
        if path.is_file():
            data = path.read_bytes()
            if data[:4] == b'\x7fELF':
                return data
    raise RuntimeError('Tests need an installed ELF libpython or _struct extension')


SHARED_OBJECT = host_shared_object()


def elf_layout(data):
    endian = '<' if data[5] == 1 else '>'
    wide = data[4] == 2
    phoff = struct.unpack_from(endian + ('Q' if wide else 'I'), data, 32 if wide else 28)[0]
    phsize, phnum = struct.unpack_from(endian + 'HH', data, 54 if wide else 42)
    return endian, wide, phoff, phsize, phnum


class MigrationTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.home = self.root / 'home'
        self.data = self.home / 'data'
        self.state = self.home / 'state'
        self.config = self.home / 'config/wfde'
        self.plugins = self.root / 'system/plugins'
        self.metadata = self.root / 'system/metadata'
        self.local = self.data / 'wayfire'
        env = {'HOME': str(self.home), 'XDG_DATA_HOME': str(self.data),
               'XDG_STATE_HOME': str(self.state), 'XDG_CONFIG_HOME': str(self.home / 'config')}
        self.addCleanup(patch.stopall)
        patch.dict(os.environ, env).start()
        patch.object(migration.shutil, 'which', return_value=None).start()
        self.output = io.StringIO()
        redirect = contextlib.redirect_stdout(self.output)
        redirect.__enter__()
        self.addCleanup(redirect.__exit__, None, None, None)
        self.originals = {}
        for plugin in migration.PLUGIN_IDS:
            for relative, content, system in (
                (Path('plugins') / f'lib{plugin}.so', SHARED_OBJECT, self.plugins / f'lib{plugin}.so'),
                (Path('metadata') / f'{plugin}.xml', f'<wayfire><plugin name="{plugin}"/></wayfire>'.encode(), self.metadata / f'{plugin}.xml')):
                system.parent.mkdir(parents=True, exist_ok=True)
                system.write_bytes(content)
                path = self.local / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b'old:' + content)
                self.originals[path] = path.read_bytes()
        self.config.mkdir(parents=True)
        for name in ('wayfire.ini', 'shell.json'):
            (self.config / name).write_text('keep config ' + name)
        self.unrelated = self.local / 'plugins/libother.so'
        self.unrelated.write_bytes(b'keep unrelated')

    def run_migration(self, apply=True):
        return migration.migrate(apply, self.plugins, self.metadata)

    def assert_originals(self):
        for path, content in self.originals.items():
            self.assertEqual(path.read_bytes(), content)

    def test_dry_run_changes_nothing(self):
        self.assertIsNone(self.run_migration(False))
        self.assert_originals()
        self.assertFalse(self.state.exists())
        self.assertIn('Dry run', self.output.getvalue())

    def test_apply_moves_only_twelve_and_copies_configs(self):
        backup = self.run_migration()
        self.assertEqual(len(list((backup / 'moved').rglob('*.*'))), 12)
        for path, data in self.originals.items():
            self.assertFalse(path.exists())
            relative = path.relative_to(self.local)
            self.assertEqual((backup / 'moved' / relative).read_bytes(), data)
            self.assertEqual((backup / 'copies' / relative).read_bytes(), data)
        for name in ('wayfire.ini', 'shell.json'):
            self.assertEqual((backup / 'configs' / name).read_bytes(), (self.config / name).read_bytes())
        self.assertEqual(self.unrelated.read_bytes(), b'keep unrelated')
        self.assertTrue(self.local.is_dir())
        self.assertEqual(json.loads((backup / 'manifest.json').read_text())['status'], 'complete')
        self.assertIn('filesystem verification only', self.output.getvalue())

    def test_incomplete_system_refuses_before_backup(self):
        (self.metadata / 'windeco.xml').unlink()
        with self.assertRaises(FileNotFoundError):
            self.run_migration()
        self.assert_originals()
        self.assertFalse(self.state.exists())

    def test_invalid_replacements_refuse(self):
        cases = [(self.plugins / 'libalttab.so', b'not ELF'),
                 (self.metadata / 'alttab.xml', b'<wayfire><plugin name="wrong"/></wayfire>'),
                 (self.metadata / 'alttab.xml', b'<broken')]
        for path, invalid in cases:
            original = path.read_bytes()
            with self.subTest(path=path, invalid=invalid):
                path.write_bytes(invalid)
                with self.assertRaises((ValueError, migration.ET.ParseError)):
                    self.run_migration()
                self.assert_originals()
                self.assertFalse(self.state.exists())
            path.write_bytes(original)

    def test_malformed_elf_refuses_before_any_local_move(self):
        endian, wide, phoff, phsize, phnum = elf_layout(SHARED_OBJECT)
        word = 'Q' if wide else 'I'
        headers = [phoff + i * phsize for i in range(phnum)]
        loads = [p for p in headers if struct.unpack_from(endian + 'I', SHARED_OBJECT, p)[0] == 1]
        dynamic = next(p for p in headers if struct.unpack_from(endian + 'I', SHARED_OBJECT, p)[0] == 2)
        offset_field, address_field = (8, 16) if wide else (4, 8)
        size_field, memory_field = (32, 40) if wide else (16, 20)
        dynamic_offset = struct.unpack_from(endian + word, SHARED_OBJECT, dynamic + offset_field)[0]
        dynamic_size = struct.unpack_from(endian + word, SHARED_OBJECT, dynamic + size_field)[0]
        last_load_end = max(struct.unpack_from(endian + word, SHARED_OBJECT, p + offset_field)[0]
                            + struct.unpack_from(endian + word, SHARED_OBJECT, p + size_field)[0]
                            for p in loads)

        def changed(position, fmt, value):
            data = bytearray(SHARED_OBJECT)
            struct.pack_into(endian + fmt, data, position, value)
            return data

        no_execute = bytearray(SHARED_OBJECT)
        for p in loads:
            position = p + (4 if wide else 24)
            permissions = struct.unpack_from(endian + 'I', no_execute, position)[0]
            struct.pack_into(endian + 'I', no_execute, position, permissions & ~1)
        no_termination = bytearray(SHARED_OBJECT)
        for p in range(dynamic_offset, dynamic_offset + dynamic_size, 16 if wide else 8):
            struct.pack_into(endian + word, no_termination, p, 1)
        missing_linking = bytearray(SHARED_OBJECT)
        missing_linking[dynamic_offset:dynamic_offset + dynamic_size] = bytes(dynamic_size)
        cases = {
            '64-byte header': SHARED_OBJECT[:64],
            'wrong machine': changed(18, 'H', 0),
            'wrong class': changed(4, 'B', 1 if wide else 2),
            'wrong endianness': changed(5, 'B', 2 if endian == '<' else 1),
            'truncated program table': SHARED_OBJECT[:phoff + phsize * phnum - 1],
            'wrong program entry size': changed(54 if wide else 42, 'H', 1),
            'zero program count': changed(56 if wide else 44, 'H', 0),
            'truncated segment': SHARED_OBJECT[:last_load_end - 1],
            'segment beyond file': changed(loads[0] + size_field, word, len(SHARED_OBJECT) + 1),
            'file larger than memory': changed(loads[0] + memory_field, word, 0),
            'bad alignment': changed(loads[0] + (48 if wide else 28), word, 3),
            'no executable load': no_execute,
            'dynamic outside load': changed(dynamic + address_field, word, (1 << (64 if wide else 32)) - 1),
            'bad dynamic size': changed(dynamic + size_field, word, 1),
            'unterminated dynamic': no_termination,
            'missing linking entries': missing_linking,
        }
        path = self.plugins / 'libalttab.so'
        for name, data in cases.items():
            with self.subTest(name=name):
                path.write_bytes(data)
                with patch.object(migration.os, 'replace') as move:
                    with self.assertRaisesRegex(ValueError, 'Invalid ELF'):
                        self.run_migration()
                    move.assert_not_called()
                self.assert_originals()
                self.assertFalse(self.state.exists())
        path.write_bytes(SHARED_OBJECT)

    def test_system_symlink_to_userlocal_or_backup_refuses(self):
        path = self.plugins / 'libalttab.so'
        path.unlink()
        target = self.data / 'replacement.so'
        target.write_bytes(SHARED_OBJECT)
        path.symlink_to(target)
        with self.assertRaisesRegex(ValueError, 'user-local/backup'):
            self.run_migration()
        self.assert_originals()

    def test_local_symlink_refuses(self):
        path = next(iter(self.originals))
        path.unlink()
        path.symlink_to(self.unrelated)
        with self.assertRaisesRegex(ValueError, 'symlinked'):
            self.run_migration()
        self.assertEqual(self.unrelated.read_bytes(), b'keep unrelated')

    def test_pacman_requires_exact_wfde_for_every_file(self):
        with patch.object(migration.shutil, 'which', return_value='/usr/bin/pacman'), \
                patch.object(migration.subprocess, 'run') as run:
            run.return_value.returncode = 0
            run.return_value.stdout = 'wfde\n'
            self.run_migration(False)
            self.assertEqual(run.call_count, 12)
            for call in run.call_args_list:
                self.assertEqual(call.args[0][:2], ['/usr/bin/pacman', '-Qqo'])
            for owner, status in [('another-package\n', 0), ('wfde\nother\n', 0), ('wfde\n', 1)]:
                run.return_value.stdout = owner
                run.return_value.returncode = status
                with self.assertRaisesRegex(ValueError, 'not owned exactly'):
                    self.run_migration()
            self.assert_originals()
            self.assertFalse(self.state.exists())

    def test_move_failure_rolls_back_previous_moves(self):
        replace = migration.os.replace
        count = 0
        def fail_second(*args, **kwargs):
            nonlocal count
            count += 1
            if count == 2:
                raise OSError('injected move failure')
            return replace(*args, **kwargs)
        with patch.object(migration.os, 'replace', side_effect=fail_second):
            with self.assertRaisesRegex(RuntimeError, 'moved files restored.*Recovery backup:'):
                self.run_migration()
        self.assert_originals()
        self.assertEqual(len(list(self.state.rglob('copies/*/*'))), 12)

    def test_backup_failure_never_removes_originals(self):
        with patch.object(migration.Path, 'write_bytes', side_effect=OSError('disk full')):
            with self.assertRaisesRegex(RuntimeError, 'disk full'):
                self.run_migration()
        self.assert_originals()

    def test_raced_file_is_restored_without_overwriting_new_file(self):
        replace = migration.os.replace
        raced = next(iter(self.originals))
        def race(source, destination):
            replace(source, destination)
            Path(destination).write_bytes(b'changed concurrently')
            Path(source).write_bytes(b'new concurrent file')
        with patch.object(migration.os, 'replace', side_effect=race):
            with self.assertRaisesRegex(RuntimeError, 'rollback incomplete'):
                self.run_migration()
        self.assertEqual(raced.read_bytes(), b'new concurrent file')
        self.assertEqual(next(self.state.rglob('moved/plugins/libalttab.so')).read_bytes(), b'changed concurrently')
        self.assertEqual(next(self.state.rglob('copies/plugins/libalttab.so')).read_bytes(), self.originals[raced])

    def test_changed_file_before_move_is_not_removed(self):
        verify = migration.verify_system
        calls = 0
        raced = next(iter(self.originals))
        def change_after_backup(*args):
            nonlocal calls
            calls += 1
            result = verify(*args)
            if calls == 2:
                raced.write_bytes(b'new content')
            return result
        with patch.object(migration, 'verify_system', side_effect=change_after_backup):
            with self.assertRaisesRegex(RuntimeError, 'changed; refusing removal'):
                self.run_migration()
        self.assertEqual(raced.read_bytes(), b'new content')

    def test_interrupt_restores_moved_files(self):
        replace = migration.os.replace
        count = 0
        def interrupt_second(*args, **kwargs):
            nonlocal count
            count += 1
            if count == 2:
                raise KeyboardInterrupt()
            return replace(*args, **kwargs)
        with patch.object(migration.os, 'replace', side_effect=interrupt_second):
            with self.assertRaisesRegex(RuntimeError, 'moved files restored'):
                self.run_migration()
        self.assert_originals()

    def test_system_file_in_backup_refuses(self):
        target = self.state / 'wfde/plugin-migration/previous/libalttab.so'
        target.parent.mkdir(parents=True)
        target.write_bytes(SHARED_OBJECT)
        path = self.plugins / 'libalttab.so'
        path.unlink()
        path.symlink_to(target)
        with self.assertRaisesRegex(ValueError, 'user-local/backup'):
            self.run_migration()
        self.assert_originals()

    def test_cli_reports_refusal(self):
        (self.plugins / 'libalttab.so').unlink()
        errors = io.StringIO()
        with contextlib.redirect_stderr(errors):
            result = migration.main(['--apply', '--system-plugin-dir', str(self.plugins),
                                     '--system-metadata-dir', str(self.metadata)])
        self.assertEqual(result, 1)
        self.assertIn('wfde-migrate-plugins:', errors.getvalue())
        self.assert_originals()

    def test_relative_xdg_paths_use_standard_fallback(self):
        with patch.dict(os.environ, {'XDG_DATA_HOME': 'relative'}):
            self.assertEqual(migration.xdg_dir('XDG_DATA_HOME', '.local/share'), self.home / '.local/share')


if __name__ == '__main__':
    unittest.main()

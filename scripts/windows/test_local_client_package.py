"""Test the packaging boundary with synthetic media in a private D: temp folder."""
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
import zipfile

import package_local_client as pkg


@unittest.skipUnless(os.name == 'nt', 'Requires Windows access control')
class LocalPackagingTests(unittest.TestCase):
    def setUp(self):
        temp = pkg.ROOT / 'output/codex-temp'
        self.assertEqual(temp.resolve(), temp)
        self.assertEqual(temp.drive.upper(), 'D:')
        fixture = self.enterContext(tempfile.TemporaryDirectory(prefix='bundle test ', dir=temp))
        self.root = Path(fixture).resolve()
        self.assertEqual(self.root.parent, temp)
        self.release = self.root / 'output/releases/sample'
        self.deployed = self.root / 'output/next/Release'
        self.tls = self.root / 'output/services/account/tls'
        db = self.root / 'output/services/postgresql'
        self.enterContext(patch.object(pkg, 'ROOT', self.root))
        self.enterContext(patch.object(pkg, 'DEPLOYED', self.deployed))
        self.enterContext(patch.object(pkg.pg, 'BASE', db))
        self.probe = self.root / 'luma_account_connection_probe.exe'
        self.probe.write_bytes(b'fixture probe')
        for directory in (self.release, self.tls, self.deployed, db):
            directory.mkdir(parents=True)
        (self.tls / 'ca.pem').write_bytes(b'fixture public certificate')
        (self.deployed / 'lumalive-auth-ca.pem').write_bytes((self.tls / 'ca.pem').read_bytes())
        (self.deployed / 'luma_auth_server.exe').write_bytes(b'fixture server')
        # These markers must not be copied even if adjacent to shipped files.
        for path in (self.tls / 'server.key', db / 'credentials.dpapi', self.release / 'profile.txt',
                     self.release / 'ai-service/runtime/unlisted.dll', self.deployed / 'service.log'):
            path.parent.mkdir(exist_ok=True, parents=True)
            path.write_bytes(b'private fixture marker')
        files = {}
        for name in ['luma_studio.exe', 'ai-service/manifest.json', *('ai-service/' + f for f in pkg.AI_FILES)]:
            src = self.release / name
            src.write_bytes(b'public fixture')
            files[name] = dict(sha256=pkg._sha256(src), size_bytes=src.stat().st_size)
        (self.release / 'manifest.json').write_text(json.dumps(dict(files=files)), 'utf-8')
        record = {'exe_sha256': files['luma_studio.exe']['sha256']}
        (self.release / 'build-verification.json').write_text(json.dumps(record), 'utf-8')
        self.archive = db / pkg.pg.ARCHIVE
        with zipfile.ZipFile(self.archive, 'x') as archive:
            for name in ('libssl-3-x64.dll', 'libcrypto-3-x64.dll'):
                archive.writestr('pgsql/bin/' + name, b'fixture runtime')
                (self.deployed / name).write_bytes(b'fixture runtime')
            archive.writestr('pgsql/share/extension/test.sql', b'fixture vendor SQL')
            archive.writestr('pgsql/data/PG_VERSION', b'private fixture marker')
        self.enterContext(patch.object(pkg.pg, 'SHA256', pkg._sha256(self.archive)))

    def test_private_inputs_excluded_and_both_entry_points_verified(self):
        folder = pkg.package(self.release, self.probe)
        files = json.loads((folder / 'manifest.json').read_text('utf-8'))['files']
        self.assertEqual(set(files), {p.relative_to(folder).as_posix() for p in folder.rglob('*')
                                     if p.is_file() and p != folder / 'manifest.json'})
        for name, info in files.items():
            self.assertEqual(info['sha256'], pkg._sha256(folder / name))
            self.assertNotIn(b'private fixture marker', (folder / name).read_bytes())
        self.assertIn('postgresql/share/extension/test.sql', files)
        for local, english in (('一键启动.cmd', 'Start-LumaLive.cmd'), ('检查登录连接.cmd', 'Check-LumaLive.cmd')):
            content = (folder / local).read_bytes()
            self.assertEqual(content, (folder / english).read_bytes())
            self.assertNotIn(b'\n', content.replace(b'\r\n', b''))
        self.assertIn(b'--check', (folder / 'Check-LumaLive.cmd').read_bytes())
        with self.assertRaises(FileExistsError):
            pkg.write_launchers(folder)

    def test_modified_python_runtime_rejected(self):
        (self.release / 'ai-service/runtime/python.exe').write_bytes(b'changed')
        with self.assertRaisesRegex(ValueError, 'Release content'):
            pkg.package(self.release, self.probe)

    def test_mismatched_server_trust_rejected(self):
        (self.tls / 'ca.pem').write_bytes(b'wrong certificate')
        with self.assertRaisesRegex(ValueError, 'trust file'):
            pkg.package(self.release, self.probe)

    def test_reject_unverified_postgres_archive(self):
        with self.archive.open('ab') as out:
            out.write(b'changed')
        with self.assertRaisesRegex(RuntimeError, 'SHA-256'):
            pkg.package(self.release, self.probe)


if __name__ == '__main__':
    unittest.main()

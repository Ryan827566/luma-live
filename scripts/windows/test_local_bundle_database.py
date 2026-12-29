"""Offline tests. All deployment paths, credentials, sockets and commands are fakes."""
import json
from pathlib import Path
import unittest
from unittest.mock import Mock, patch

from local_bundle_database import ensure_existing


class ExistingDatabaseTests(unittest.TestCase):
    def setUp(self):
        pg = self.pg = Mock(spec_set=['BASE', 'DATA', 'MARKER', 'SECRET_FILE', 'RUNTIME', 'PORT',
                                     'DATABASE', 'APPLICATION', 'current_sid', 'read_credentials',
                                     'environment', 'run', 'check_identity', 'query'])
        pg.BASE = Path('D:/fake/managed/postgresql')
        pg.DATA = pg.BASE / 'data'
        pg.MARKER = pg.BASE / 'managed-cluster.json'
        pg.SECRET_FILE = pg.BASE / 'credentials.dpapi'
        pg.RUNTIME = Path('D:/fake/bundle/pgsql')
        pg.PORT = 15432
        pg.DATABASE = pg.APPLICATION = 'luma_auth'
        pg.current_sid.return_value = 'fake-owner'
        pg.read_credentials.return_value = {'admin_password': object(), 'app_password': object()}
        pg.run.return_value.returncode = 0
        pg.query.side_effect = ['luma_auth', 'luma_auth|luma_auth|127.0.0.1|15432']
        self.marker = dict(owner_sid='fake-owner', data=str(pg.DATA), port=15432,
                           major=17, cluster_id='a' * 32)
        self.version = '17'
        self.enterContext(patch.object(Path, 'resolve', lambda path: path))
        self.files = self.enterContext(patch.object(Path, 'is_file', return_value=True))
        self.enterContext(patch.object(Path, 'read_text',
                                       lambda path, **kw: json.dumps(self.marker)
                                       if path == pg.MARKER else self.version))
        self.socket = self.enterContext(patch('local_bundle_database.socket.socket'))

    def test_reuse_only(self):
        pg = self.pg
        ensure_existing(pg)
        pg.run.assert_called_once_with([pg.RUNTIME / 'bin/pg_ctl.exe', '-D', pg.DATA, 'status'],
                                       env=pg.environment.return_value, check=False)
        self.socket.assert_not_called()
        pg.check_identity.assert_called_once_with(pg.read_credentials.return_value)
        self.assertEqual(pg.query.call_count, 2)
        for call in pg.query.call_args_list:
            self.assertTrue(call.args[0].startswith('SELECT '))
            self.assertEqual(call.args[0].count(';'), 1)

    def test_start_only_on_stopped_status(self):
        pg = self.pg
        pg.run.return_value.returncode = 3
        ensure_existing(pg)
        self.socket.return_value.__enter__.return_value.bind.assert_called_once_with(('127.0.0.1', 15432))
        self.assertEqual([call.args[0][-1] for call in pg.run.call_args_list], ['status', 'start'])
        command = pg.run.call_args.args[0]
        self.assertEqual(command[:3], [pg.RUNTIME / 'bin/pg_ctl.exe', '-D', pg.DATA])
        self.assertIn('-p 15432 -h 127.0.0.1', command)
        pg.check_identity.assert_called_once()

    def test_invalid_deployment_fails_before_credential_access(self):
        for key, wrong in [('owner_sid', 'other'), ('data', 'other'), ('major', 16),
                           ('port', 5432), ('cluster_id', '')]:
            with self.subTest(key=key), patch.dict(self.marker, {key: wrong}):
                with self.assertRaises(RuntimeError):
                    ensure_existing(self.pg)
        self.version = '16'
        with self.assertRaises(RuntimeError):
            ensure_existing(self.pg)
        self.files.return_value = False
        with self.assertRaises(RuntimeError):
            ensure_existing(self.pg)
        self.pg.read_credentials.assert_not_called()
        self.pg.run.assert_not_called()

    def test_ambiguous_status_or_busy_port_never_starts(self):
        pg = self.pg
        self.socket.return_value.__enter__.return_value.bind.side_effect = OSError()
        for status in (1, 4, 3):
            pg.run.return_value.returncode = status
            with self.assertRaises(RuntimeError):
                ensure_existing(pg)
        self.assertEqual([call.args[0][-1] for call in pg.run.call_args_list], ['status'] * 3)
        pg.check_identity.assert_not_called()
        pg.query.assert_not_called()

    def test_rejects_wrong_cluster_role_or_endpoint_without_repair(self):
        pg = self.pg
        pg.check_identity.side_effect = RuntimeError('identity mismatch')
        with self.assertRaises(RuntimeError):
            ensure_existing(pg)
        pg.query.assert_not_called()
        pg.check_identity.side_effect = None
        for results in ([''], ['other-owner'], ['luma_auth', 'wrong-endpoint']):
            pg.query.side_effect = results
            with self.assertRaises(RuntimeError):
                ensure_existing(pg)
        self.assertTrue(all(call.args[0][-1] == 'status' for call in pg.run.call_args_list))


if __name__ == '__main__':
    unittest.main()

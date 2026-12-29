"""Offline local launcher checks. No deployment files, services, network or GUI."""
from contextlib import nullcontext
import json
import os
from pathlib import Path
import runpy
import ssl
import subprocess
import sys
import unittest
from unittest.mock import Mock, call, patch

import run_local_client as launcher


class LocalLauncherTests(unittest.TestCase):
    def setUp(self):
        self.bundle = Path('D:/fixture/bundle')
        self.pg = Mock(spec_set=['ROOT', 'running'])
        self.pg.ROOT = Path('D:/fixture/workspace')
        self.pg.running.return_value = True
        self.service = Mock(spec_set=['operation_lock', 'require_no_certificate_transaction',
                                      'CERTS', 'SERVER', 'PROVIDERS', 'ready', 'port_occupied',
                                      '_start', 'run_worker'])
        self.service.operation_lock.side_effect = nullcontext
        self.service.CERTS = Path('D:/fixture/certs')
        self.service.SERVER = self.bundle / 'server/luma_auth_server.exe'
        self.service.PROVIDERS.is_file.return_value = True
        self.service.ready.return_value = True
        self.service.port_occupied.return_value = False
        self.digests = {
            self.bundle / 'lumalive-auth-ca.pem': b'anchor',
            self.service.CERTS / 'ca.pem': b'anchor',
            self.service.SERVER: b'binary',
            self.pg.ROOT / 'output/next/Release/luma_auth_server.exe': b'binary',
        }
        self.enterContext(patch.object(launcher, 'BUNDLE', self.bundle))
        self.enterContext(patch.object(launcher, 'pg', self.pg))
        self.enterContext(patch.object(launcher, 'deployment', return_value=self.service))
        self.digest = self.enterContext(patch.object(launcher, 'digest', side_effect=self.digests.__getitem__))
        self.database = self.enterContext(patch.object(launcher.database, 'ensure_existing'))
        self.tls = self.enterContext(patch.object(launcher.ssl, 'SSLContext'))
        self.run = self.enterContext(patch.object(launcher.subprocess, 'run'))
        self.run.return_value.returncode = 0
        self.enterContext(patch.object(Path, 'mkdir'))
        self.enterContext(patch.object(Path, 'is_file', return_value=True))
        self.installed = self.pg.ROOT / 'output/next/Release/luma_auth_server.exe'
        self.exists = self.enterContext(patch.object(Path, 'exists', return_value=True))
        manifest = json.dumps({'server_sha256': b'binary'.hex()})
        self.enterContext(patch.object(Path, 'read_text',
                                       lambda path, *a, **kw: manifest if path.name == 'deployment.json'
                                       else launcher.ENDPOINT))
        self.enterContext(patch.object(Path, 'resolve', lambda path: path))
        self.console = self.enterContext(patch('builtins.print'))
        self.enterContext(patch.dict(os.environ, {
            'LOCALAPPDATA': 'D:/fixture/private',
            'USERNAME': 'private-canary',
            'TEMP': os.environ['TEMP'],
            'TMP': os.environ['TMP'],
            'LUMALIVE_AUTH_ENV': 'test',
            'LUMALIVE_AUTH_TLS_CA_FILE': 'wrong-ca',
            'LUMALIVE_AUTH_TLS_KEY_FILE': 'server-only',
            'LUMALIVE_EMAIL_PROVIDER': 'unused',
            'LUMALIVE_SMS_PROVIDER': 'unused',
            'LUMALIVE_ACCOUNT_SETTINGS_PATH': 'wrong-endpoint',
        }, clear=True))

    def launch(self, *args):
        with patch.object(sys, 'argv', ['run_local_client.py', *args]):
            return launcher.main()

    def assert_no_start(self):
        self.service._start.assert_not_called()
        self.database.assert_not_called()

    def assert_diagnostic(self, code, *args, status=1):
        self.console.reset_mock()
        with patch.object(sys, 'argv', ['run_local_client.py', *args]):
            self.assertEqual(launcher.cli(), status)
        errors = [item.args for item in self.console.call_args_list if item.kwargs.get('file') is sys.stderr]
        self.assertEqual(errors, [(f'[LL-{code}] {launcher.MESSAGES[code]}',)])
        output = '\n'.join(' '.join(map(str, item.args)) for item in self.console.call_args_list)
        self.assertTrue(output.isascii())
        for private in ('private-canary', 'fixture', 'server-only', 'wrong-ca', 'Traceback',
                        'RuntimeError', 'CalledProcessError', 'TimeoutExpired', 'FileNotFoundError'):
            self.assertNotIn(private, output)

    def test_missing_helper_fails_without_an_import_traceback(self):
        with patch.dict(sys.modules, {'local_bundle_database': None}), \
             patch.object(sys, 'path', sys.path.copy()), patch.object(sys, 'argv', ['private-canary']), \
             self.assertRaises(SystemExit) as result:
            runpy.run_path(launcher.__file__, run_name='__main__')
        self.assertEqual(result.exception.code, 1)
        self.console.assert_called_once_with(f'[LL-101] {launcher.MESSAGES[101]}', file=sys.stderr, flush=True)
        self.run.assert_not_called()

    def test_deployment_profile_lock_and_certificate_diagnostics(self):
        private = 'private-canary'
        for code, source, method in [
            (101, launcher, 'deployment'), (102, Path, 'mkdir'),
            (103, self.service, 'operation_lock'), (104, self.service, 'require_no_certificate_transaction'),
            (105, launcher, 'digest'),
        ]:
            with self.subTest(code=code), patch.object(source, method, side_effect=FileNotFoundError(private)):
                self.assert_diagnostic(code)
        self.digests[self.service.CERTS / 'ca.pem'] = b'wrong'
        self.assert_diagnostic(106)
        self.run.assert_not_called()
        self.assert_no_start()

    def test_unready_or_occupied_diagnostics(self):
        self.service.ready.return_value = False
        self.service.port_occupied.return_value = True
        self.assert_diagnostic(107, '--check')
        self.service.port_occupied.assert_not_called()
        self.assert_diagnostic(108)
        self.run.assert_not_called()
        self.assert_no_start()

    def test_deployment_preflight_diagnostics(self):
        self.service.ready.return_value = False
        with patch.object(Path, 'read_text', return_value='private-canary'):
            self.assert_diagnostic(101)
        self.digests[self.installed] = b'changed'
        self.assert_diagnostic(109)
        self.digests[self.installed] = b'binary'
        self.service.PROVIDERS.is_file.return_value = False
        self.assert_diagnostic(110)
        self.service.PROVIDERS.is_file.return_value = True
        self.tls.return_value.load_cert_chain.side_effect = ssl.SSLError('private-canary')
        self.assert_diagnostic(111)
        self.assert_no_start()
        self.run.assert_not_called()

    def test_database_account_and_worker_diagnostics(self):
        self.service.ready.return_value = False
        self.database.side_effect = RuntimeError('private-canary')
        self.assert_diagnostic(112)
        self.service._start.assert_not_called()
        self.database.side_effect = None
        self.service._start.side_effect = RuntimeError('private-canary')
        self.assert_diagnostic(113)
        self.service._start.side_effect = None
        self.assert_diagnostic(113)  # No exception, but the service never became ready.
        self.service.run_worker.side_effect = RuntimeError('private-canary')
        self.assert_diagnostic(113, '_run-owned', '--launch-job', 'private-canary')
        self.service.run_worker.assert_called_once_with('private-canary')
        self.run.assert_not_called()

    def test_probe_diagnostics_and_untrusted_child_output(self):
        private = 'private-canary'
        cases = [(FileNotFoundError(private), 201),
                 (subprocess.TimeoutExpired([private], 25, output=private, stderr=private), 208)]
        for exit_code in (2, 3, 4, 5, 6, 7, 99, -1):
            cases.append((subprocess.CalledProcessError(exit_code, [private], output=private, stderr=private),
                          200 + exit_code if 2 <= exit_code <= 7 else 207))
        for error, code in cases:
            with self.subTest(code=code):
                self.run.reset_mock()
                self.run.side_effect = error
                self.assert_diagnostic(code)
                self.run.assert_called_once()
                self.assertEqual(self.run.call_args.kwargs['stdout'], subprocess.DEVNULL)
                self.assertEqual(self.run.call_args.kwargs['stderr'], subprocess.DEVNULL)
        self.assert_no_start()

    def test_client_diagnostics_preserve_exit_status(self):
        self.run.side_effect = [Mock(returncode=0), FileNotFoundError('private-canary')]
        self.assert_diagnostic(301)
        self.run.side_effect = [Mock(returncode=0), Mock(returncode=17)]
        self.assert_diagnostic(302, status=17)
        self.assert_no_start()

    def test_usage_and_unexpected_errors_do_not_echo_private_input(self):
        self.assert_diagnostic(900, '--private-canary', status=2)
        with patch.object(launcher, 'main', side_effect=RuntimeError('private-canary')):
            self.assert_diagnostic(999)
        self.assert_no_start()
        self.run.assert_not_called()

    def test_check_success_reports_pass_and_no_diagnostics(self):
        with patch.object(sys, 'argv', ['run_local_client.py', '--check']):
            self.assertEqual(launcher.cli(), 0)
        self.assertFalse(any(c.kwargs.get('file') is sys.stderr for c in self.console.call_args_list))
        self.assertTrue(any(c.args[0].startswith('PASS:') for c in self.console.call_args_list))
        self.run.assert_called_once()
        self.assert_no_start()

    def test_ready_reuses_existing_services(self):
        self.assertEqual(launcher.ensure_services(self.service, False), 'reused')
        self.service.operation_lock.assert_called_once_with()
        self.service.require_no_certificate_transaction.assert_called_once_with()
        self.pg.running.assert_called_once_with()
        self.service.port_occupied.assert_not_called()
        self.tls.assert_not_called()
        self.assert_no_start()

    def test_pending_transaction_blocks_all_other_checks(self):
        self.service.require_no_certificate_transaction.side_effect = RuntimeError('pending')
        with self.assertRaisesRegex(RuntimeError, 'pending'):
            self.launch()
        self.digest.assert_not_called()
        self.service.ready.assert_not_called()
        self.run.assert_not_called()
        self.assert_no_start()

    def test_trust_mismatch_even_when_ready(self):
        self.digests[self.bundle / 'lumalive-auth-ca.pem'] = b'wrong'
        with self.assertRaisesRegex(RuntimeError, 'Trust anchor'):
            self.launch()
        self.service.ready.assert_not_called()
        self.run.assert_not_called()
        self.assert_no_start()

    def test_unexpected_listener_blocks_cold_start(self):
        self.service.ready.return_value = False
        self.service.port_occupied.return_value = True
        with self.assertRaisesRegex(RuntimeError, 'listener'):
            self.launch()
        self.run.assert_not_called()
        self.assert_no_start()

    def test_check_and_reuse_only_never_start_missing_services(self):
        for args, reuse in [(('--check',), '0'), ((), '1')]:
            for auth, db in [(False, True), (True, False), (False, False)]:
                with self.subTest(args=args, reuse=reuse, auth=auth, db=db):
                    os.environ['LUMA_LOCAL_REUSE_ONLY'] = reuse
                    self.service.ready.return_value = auth
                    self.pg.running.return_value = db
                    with self.assertRaisesRegex(RuntimeError, 'not already running'):
                        self.launch(*args)
                    self.service.port_occupied.assert_not_called()
                    self.run.assert_not_called()
                    self.assert_no_start()

    def test_bad_server_settings_or_tls_pair_block_before_database(self):
        self.service.ready.return_value = False
        for invalid in ('binary', 'settings', 'pair'):
            with self.subTest(invalid=invalid):
                self.digests[self.service.SERVER] = b'wrong' if invalid == 'binary' else b'binary'
                self.service.PROVIDERS.is_file.return_value = invalid != 'settings'
                if invalid == 'pair':
                    self.tls.return_value.load_cert_chain.side_effect = ssl.SSLError('invalid pair')
                with self.assertRaises(ssl.SSLError if invalid == 'pair' else RuntimeError):
                    self.launch()
                self.run.assert_not_called()
                self.assert_no_start()

    def test_missing_build_tree_uses_manifest_and_bundled_server(self):
        self.exists.return_value = False
        self.service.ready.return_value = False
        self.service._start.side_effect = lambda **kwargs: setattr(self.service.ready, 'return_value', True)
        self.assertEqual(launcher.ensure_services(self.service, False), 'started')
        self.service._start.assert_called_once()
        self.assertNotIn(call(self.installed), self.digest.call_args_list)

    def test_installed_server_disagrees_with_manifest(self):
        self.digests[self.installed] = b'different build'
        self.service.ready.return_value = False
        with self.assertRaisesRegex(RuntimeError, 'server has changed'):
            self.launch()
        self.run.assert_not_called()
        self.assert_no_start()

    def test_cold_start_validates_before_launch_and_rechecks(self):
        self.service.ready.return_value = False
        def start(**kwargs):
            self.database.assert_called_once_with(self.pg)
            self.tls.return_value.load_cert_chain.assert_called_once()
            self.service.ready.return_value = True
        self.service._start.side_effect = start
        self.assertEqual(launcher.ensure_services(self.service, False), 'started')
        self.tls.assert_called_once_with(ssl.PROTOCOL_TLS_SERVER)
        self.assertEqual(self.tls.return_value.load_cert_chain.call_args.args,
                         (self.service.CERTS / 'server.pem', self.service.CERTS / 'server.key'))
        self.service._start.assert_called_once_with(prepare_service=False,
                                                    worker_command=launcher.worker_command)
        self.assertEqual(launcher.worker_command('owned-job'),
                         [sys.executable, '-B', str(Path(launcher.__file__).resolve()),
                          '_run-owned', '--launch-job', 'owned-job'])
        self.pg.running.assert_called_once_with()

    def test_database_rejection_blocks_auth_server_and_gui(self):
        self.service.ready.return_value = False
        self.database.side_effect = RuntimeError('cluster refused')
        with self.assertRaisesRegex(RuntimeError, 'cluster refused'):
            self.launch()
        self.service._start.assert_not_called()
        self.run.assert_not_called()

    def test_failed_readiness_after_start_blocks_client(self):
        self.service.ready.return_value = False
        with self.assertRaisesRegex(RuntimeError, 'readiness'):
            self.launch()
        self.service._start.assert_called_once()
        self.run.assert_not_called()

    def test_worker_dispatch_does_not_launch_client(self):
        self.assertEqual(self.launch('_run-owned', '--launch-job', 'owned-job'), 0)
        self.service.run_worker.assert_called_once_with('owned-job')
        self.run.assert_not_called()
        self.assert_no_start()

    def test_check_runs_only_production_client_probe(self):
        self.assertEqual(self.launch('--check'), 0)
        self.run.assert_called_once()
        probe = self.run.call_args
        self.assertEqual(probe.args, ([str(self.bundle / 'luma_account_connection_probe.exe')],))
        self.assertTrue(probe.kwargs['check'])
        self.assertEqual(probe.kwargs['timeout'], 25)
        self.assertEqual(probe.kwargs['cwd'], self.bundle)
        env = probe.kwargs['env']
        self.assertEqual(env['LUMALIVE_AUTH_ENV'], 'production')
        self.assertEqual(env['LUMALIVE_AUTH_TLS_LIBRARY_DIR'], str(self.bundle))
        self.assertEqual(env['LUMALIVE_AUTH_TLS_CA_FILE'], str(self.bundle / 'lumalive-auth-ca.pem'))
        self.assertEqual(env['LUMALIVE_ACCOUNT_SETTINGS_PATH'],
                         str(self.bundle / 'profile/account-connection.conf'))
        for name in ['LUMALIVE_AUTH_TLS_KEY_FILE', 'LUMALIVE_EMAIL_PROVIDER', 'LUMALIVE_SMS_PROVIDER']:
            self.assertNotIn(name, env)
        self.assert_no_start()

    def test_smoke_reuses_private_profile_and_waits_for_studio(self):
        os.environ['LUMA_LOCAL_REUSE_ONLY'] = '1'
        self.run.side_effect = [Mock(returncode=0), Mock(returncode=17)]
        self.assertEqual(self.launch(), 17)
        env = self.run.call_args_list[0].kwargs['env']
        self.assertEqual(env['LUMALIVE_ACCOUNT_SETTINGS_PATH'],
                         str(Path('D:/fixture/private/account-connection.conf')))
        self.assertEqual(self.run.call_args_list, [
            call([str(self.bundle / 'luma_account_connection_probe.exe')],
                 env=env, cwd=self.bundle, timeout=25, check=True,
                 stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL),
            call([str(self.bundle / 'luma_studio.exe')], env=env, cwd=self.bundle,
                 stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)])
        self.assert_no_start()

    def test_probe_error_never_opens_studio(self):
        self.run.side_effect = subprocess.CalledProcessError(3, 'probe')
        with self.assertRaises(subprocess.CalledProcessError):
            self.launch()
        self.run.assert_called_once()
        self.assert_no_start()


if __name__ == '__main__':
    unittest.main()

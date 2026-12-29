"""One-click local edition. Start only the already provisioned deployment."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import ssl
import subprocess
import sys

HERE = Path(__file__).resolve().parent
BUNDLE = HERE.parents[1]
sys.path.insert(0, str(HERE))  # also works with the embedded python314._pth
import bootstrap_local_postgres as pg
import local_bundle_database as database

ENDPOINT = 'LumaLiveAccountConnection 1\nhost=127.0.0.1\nport=9100\n'


def deployment():
    # Only data and private material stay outside the bundle. Derive the
    # original controller's mutex names from that same canonical data path.
    root = Path(json.loads((BUNDLE / 'deployment.json').read_text('utf-8'))['workspace'])
    if not root.is_absolute() or root.resolve().drive.upper() != 'D:' or BUNDLE.drive.upper() != 'D:':
        raise RuntimeError('Unexpected deployment drive')
    pg.ROOT = root.resolve()
    pg.BASE = pg.ROOT / 'output/services/postgresql'
    pg.RUNTIME = BUNDLE / 'postgresql'
    pg.DATA = pg.BASE / 'data'
    pg.MARKER = pg.BASE / 'managed-cluster.json'
    pg.SECRET_FILE = pg.BASE / 'credentials.dpapi'
    import manage_account_service as service
    if service.ROOT != pg.ROOT or service.BASE != pg.ROOT / 'output/services/account':
        raise RuntimeError('Invalid deployment mapping')
    service.BIN = BUNDLE / 'server'
    service.SERVER = service.BIN / 'luma_auth_server.exe'
    return service


def worker_command(job):
    # Reapply the same data/program mapping inside the supervised worker.
    return [sys.executable, '-B', str(Path(__file__).resolve()), '_run-owned', '--launch-job', job]


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').digest()


def ensure_services(service, reuse_only):
    with service.operation_lock():
        service.require_no_certificate_transaction()
        if digest(BUNDLE / 'lumalive-auth-ca.pem') != digest(service.CERTS / 'ca.pem'):
            raise RuntimeError('Trust anchor mismatch')
        if service.ready() and pg.running():
            return 'reused'
        if reuse_only:
            raise RuntimeError('Services are not already running')
        if not service.ready() and service.port_occupied():
            raise RuntimeError('Unexpected listener')
        # Never initialize a new data set or rotate the existing certificate.
        expected = json.loads((BUNDLE / 'deployment.json').read_text('utf-8'))['server_sha256']
        installed = pg.ROOT / 'output/next/Release/luma_auth_server.exe'
        if digest(service.SERVER).hex() != expected or (installed.exists() and digest(installed).hex() != expected):
            raise RuntimeError('Installed authentication server has changed')
        if not service.PROVIDERS.is_file():
            raise RuntimeError('Missing deployment settings')
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(service.CERTS / 'server.pem', service.CERTS / 'server.key', password=lambda: '')
        database.ensure_existing(pg)
        if not service.ready():
            service._start(prepare_service=False, worker_command=worker_command)
        if not service.ready() or not pg.running():
            raise RuntimeError('Failed readiness check')
        return 'started'


def client_environment(profile):
    settings = profile / 'account-connection.conf'
    if not settings.is_file() or settings.read_text('utf-8') != ENDPOINT:
        import tempfile
        with tempfile.NamedTemporaryFile('w', dir=profile, encoding='utf-8', delete=False) as out:
            out.write(ENDPOINT)
        os.replace(out.name, settings)
    return dict(os.environ, LUMALIVE_AUTH_ENV='production',
                LUMALIVE_AUTH_TLS_CA_FILE=str(BUNDLE / 'lumalive-auth-ca.pem'),
                LUMALIVE_AUTH_TLS_LIBRARY_DIR=str(BUNDLE),
                LUMALIVE_ACCOUNT_SETTINGS_PATH=str(settings))


def main():
    for key in list(os.environ):
        if key.upper().startswith(('LUMALIVE_AUTH_', 'LUMALIVE_EMAIL_', 'LUMALIVE_SMS_')):
            del os.environ[key]
    service = deployment()
    if len(sys.argv) == 4 and sys.argv[1:3] == ['_run-owned', '--launch-job']:
        service.run_worker(sys.argv[3])  # validates the parent permit and Job
        return 0
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--check', action='store_true', help='Readiness only; never start services or the GUI')
    args = parser.parse_args()
    reuse_only = args.check or os.environ.get('LUMA_LOCAL_REUSE_ONLY') == '1'
    profile = BUNDLE / 'profile'
    if os.environ.get('LUMA_LOCAL_REUSE_ONLY') == '1':
        # A smoke test uses the temporary Windows profile supplied by its Job.
        profile = Path(os.environ['LOCALAPPDATA'])
    if not profile.is_absolute() or profile.resolve().drive.upper() != 'D:':
        raise RuntimeError('Expected a local D drive profile')
    profile.mkdir(parents=True, exist_ok=True)
    print('[1/3] Checking local PostgreSQL and account service...', flush=True)
    action = ensure_services(service, reuse_only)
    print(f'[2/3] Services {action}. Checking client TLS to 127.0.0.1:9100...', flush=True)
    env = client_environment(profile)
    subprocess.run([str(BUNDLE / 'luma_account_connection_probe.exe')],
                   env=env, cwd=BUNDLE, timeout=25, check=True)
    if args.check:
        print('[3/3] Connection OK. No password or login attempted.', flush=True)
        return 0
    print('[3/3] Opening LumaLive. Keep this window open while using the client.', flush=True)
    return subprocess.run([str(BUNDLE / 'luma_studio.exe')], env=env, cwd=BUNDLE).returncode


if __name__ == '__main__':
    try:
        sys.exit(main())
    except Exception as error:
        # Never print the deployment environment or credential-bearing exceptions.
        print(f'Startup failed ({type(error).__name__}). See README.md and the private service logs.',
              file=sys.stderr)
        sys.exit(1)

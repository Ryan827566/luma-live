"""One-click local edition. Start only the already provisioned deployment."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

HERE = Path(__file__).resolve().parent
BUNDLE = HERE.parents[1]
sys.path.insert(0, str(HERE))  # also works with the embedded python314._pth
try:
    import ssl
    import bootstrap_local_postgres as pg
    import local_bundle_database as database
except Exception:
    # A damaged bundle can fail during import, before cli() handles exceptions.
    # Defer that failure to the deployment check to avoid printing a traceback.
    pg = database = None

ENDPOINT = 'LumaLiveAccountConnection 1\nhost=127.0.0.1\nport=9100\n'


# These are the only diagnostics sent to the console. Never interpolate a
# subprocess command, exception, path, profile, credential or child output.
MESSAGES = {
    101: 'Deployment cannot be verified. Use the original local bundle and its D drive workspace.',
    102: 'Profile unavailable. Check free space and write access for the original Windows user.',
    103: 'Service lock unavailable. Wait for other maintenance to finish and retry.',
    104: 'Certificate recovery is pending. Ask the deployment owner to complete recovery before retrying.',
    105: 'Trust certificate missing or unreadable. Have the owner verify both original CA files.',
    106: 'Trust certificates differ. Use the bundle issued for this local deployment.',
    107: 'Services are not ready. Open the normal launcher first, then repeat the check.',
    108: 'Port 9100 is occupied or reserved. Have the owner identify the conflict before retrying.',
    109: 'Account server missing or changed. Use a bundle matching the installed server version.',
    110: 'Service settings unavailable. Ask the owner to verify the original deployment configuration.',
    111: 'Server TLS files unavailable or invalid. Have the owner verify the certificate and key pair.',
    112: 'Database check or startup failed. Verify the original Windows user, port 15432 and private database log.',
    113: 'Account service unavailable. Have the owner review the private service and supervisor logs.',
    201: 'Connection probe cannot start. Check the original bundle for missing or blocked files.',
    202: 'Client TLS configuration invalid. Verify the bundled CA and TLS libraries.',
    203: 'TLS handshake failed. Check the system clock and have the owner verify the server certificate.',
    204: 'Connection failed. Verify the local account service is listening on port 9100.',
    205: 'Client connection state check failed. Retry once, then verify the client bundle.',
    206: 'TLS ping failed. Verify that the local account service matches the client version.',
    207: 'Connection probe failed. Retry once, then have the owner verify the bundle and private logs.',
    208: 'Connection probe timed out after 25 seconds. Check local service health before retrying.',
    301: 'Client cannot start. Check the original bundle for missing or blocked client files.',
    302: 'Client exited with an error. Reopen once, then have the owner verify the client installation.',
    900: 'Invalid options. Use the normal launcher or its connection check.',
    999: 'Unexpected startup failure. Give this code to the deployment owner for private log review.',
}


class LaunchProgress:
    # Keep a fixed failure code per invocation without changing worker exceptions.
    code = 999


class LauncherParser(argparse.ArgumentParser):
    def error(self, message):
        # argparse normally echoes the supplied arguments, which may be private.
        raise ValueError('Invalid launch options')


def deployment():
    if pg is None or database is None:
        raise RuntimeError('Deployment modules unavailable')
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


def ensure_services(service, reuse_only, progress=None):
    progress = progress or LaunchProgress()

    def ready():
        progress.code = 113
        if not service.ready():
            return False
        progress.code = 112
        return pg.running()

    progress.code = 103
    with service.operation_lock():
        progress.code = 104
        service.require_no_certificate_transaction()
        progress.code = 105
        if digest(BUNDLE / 'lumalive-auth-ca.pem') != digest(service.CERTS / 'ca.pem'):
            progress.code = 106
            raise RuntimeError('Trust anchor mismatch')
        if ready():
            return 'reused'
        if reuse_only:
            progress.code = 107
            raise RuntimeError('Services are not already running')
        progress.code = 113
        if not service.ready() and service.port_occupied():
            progress.code = 108
            raise RuntimeError('Unexpected listener')
        # Never initialize a new data set or rotate the existing certificate.
        progress.code = 101
        expected = json.loads((BUNDLE / 'deployment.json').read_text('utf-8'))['server_sha256']
        installed = pg.ROOT / 'output/next/Release/luma_auth_server.exe'
        progress.code = 109
        if digest(service.SERVER).hex() != expected or (installed.exists() and digest(installed).hex() != expected):
            raise RuntimeError('Installed authentication server has changed')
        progress.code = 110
        if not service.PROVIDERS.is_file():
            raise RuntimeError('Missing deployment settings')
        progress.code = 111
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(service.CERTS / 'server.pem', service.CERTS / 'server.key', password=lambda: '')
        progress.code = 112
        database.ensure_existing(pg)
        progress.code = 113
        if not service.ready():
            service._start(prepare_service=False, worker_command=worker_command)
        if not ready():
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


def main(progress=None):
    progress = progress or LaunchProgress()
    for key in list(os.environ):
        if key.upper().startswith(('LUMALIVE_AUTH_', 'LUMALIVE_EMAIL_', 'LUMALIVE_SMS_')):
            del os.environ[key]
    if len(sys.argv) == 4 and sys.argv[1:3] == ['_run-owned', '--launch-job']:
        progress.code = 101
        service = deployment()
        progress.code = 113
        service.run_worker(sys.argv[3])  # validates the parent permit and Job
        return 0
    progress.code = 900
    parser = LauncherParser(prog='LumaLive', description=__doc__, allow_abbrev=False)
    parser.add_argument('--check', action='store_true', help='Readiness only; never start services or the GUI')
    args = parser.parse_args()
    progress.code = 101
    service = deployment()
    reuse_only = args.check or os.environ.get('LUMA_LOCAL_REUSE_ONLY') == '1'
    progress.code = 102
    profile = BUNDLE / 'profile'
    if os.environ.get('LUMA_LOCAL_REUSE_ONLY') == '1':
        # A smoke test uses the temporary Windows profile supplied by its Job.
        profile = Path(os.environ['LOCALAPPDATA'])
    if not profile.is_absolute() or profile.resolve().drive.upper() != 'D:':
        raise RuntimeError('Expected a local D drive profile')
    profile.mkdir(parents=True, exist_ok=True)
    print('[1/3] Checking local PostgreSQL and account service...', flush=True)
    action = ensure_services(service, reuse_only, progress)
    print(f'[2/3] Services {action}. Checking client TLS to 127.0.0.1:9100...', flush=True)
    progress.code = 102
    env = client_environment(profile)
    progress.code = 201
    try:
        subprocess.run([str(BUNDLE / 'luma_account_connection_probe.exe')],
                       env=env, cwd=BUNDLE, timeout=25, check=True,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    except subprocess.TimeoutExpired:
        progress.code = 208
        raise
    except subprocess.CalledProcessError as error:
        # Mirror LocalAccountConnectionProbe.cpp; unknown exit codes stay generic.
        progress.code = {2: 202, 3: 203, 4: 204, 5: 205, 6: 206}.get(error.returncode, 207)
        raise
    print('PASS: account client TLS connect, stop and TLS ping/pong', flush=True)
    if args.check:
        print('[3/3] Connection OK. No password or login attempted.', flush=True)
        return 0
    print('[3/3] Opening LumaLive. Keep this window open while using the client.', flush=True)
    progress.code = 301
    return subprocess.run([str(BUNDLE / 'luma_studio.exe')], env=env, cwd=BUNDLE,
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode


def cli():
    progress = LaunchProgress()
    try:
        result = main(progress)
    except Exception:
        result = 2 if progress.code == 900 else 1
    else:
        if result == 0:
            return 0
        progress.code = 302  # Preserve the client's actual exit status.
    print(f'[LL-{progress.code}] {MESSAGES[progress.code]}', file=sys.stderr, flush=True)
    return result


if __name__ == '__main__':
    sys.exit(cli())

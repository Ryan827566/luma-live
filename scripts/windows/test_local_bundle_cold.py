"""Windows integration check: isolated cold start with bundled binaries, never real profiles."""
import hashlib
import json
import os
from pathlib import Path
import secrets
import shutil
import socket
import ssl
import subprocess
import threading
import sys
import tempfile
import time
import uuid

ROOT = Path(__file__).resolve().parents[2]
WORK = ROOT / 'output/codex-temp'
PERMIT = b'isolated-bundle-fixture\n'


def require(condition, label):
    if not condition:
        raise RuntimeError(label)


def setup_certificate(service):
    # Short-lived, fixture-only certificate. No Windows trust-store changes.
    openssl = Path(os.environ['ProgramFiles']) / 'Git/usr/bin/openssl.exe'
    require(openssl.is_file(), 'Git OpenSSL required for this test')
    tls = service.CERTS
    tls.mkdir()
    service.pg.run([openssl, 'req', '-x509', '-newkey', 'rsa:2048', '-nodes',
                    '-days', '1', '-subj', '/CN=LumaLive-Local-Fixture',
                    '-addext', 'subjectAltName=IP:127.0.0.1',
                    '-keyout', tls / 'server.key', '-out', tls / 'server.pem'])
    shutil.copyfile(tls / 'server.pem', tls / 'ca.pem')
    shutil.copyfile(tls / 'ca.pem', service.BIN.parent / 'lumalive-auth-ca.pem')
    disabled = {channel: {'mode': 'disabled'} for channel in ('email', 'sms')}
    service.PROVIDERS.write_bytes(service.pg.dpapi(json.dumps(disabled).encode()))


def check_fixture_login(service):
    # Use only the test CA we just generated and an ephemeral high port.
    sys.path.append(str(Path(__file__).resolve().parent))
    import test_account_reliability as protocol
    require(service.PORT > 20000 and service.ROOT.parent == WORK.resolve(), 'Unsafe account endpoint')
    context = ssl.create_default_context(cafile=str(service.CERTS / 'ca.pem'))
    connections = protocol.Connections()
    seen, lock = set(), threading.Lock()
    try:
        client = protocol.Client(service.PORT, context, connections)
        user = protocol.register(client, 0)
        client.close()
        for use_username in (False, True):
            client = protocol.Client(service.PORT, context, connections)
            protocol.authenticated_cycle(client, user, seen, lock, use_username=use_username)
            client.close()
    finally:
        connections.close_all()
    print('PASS: fixture registration, email and username login, session validation and logout', flush=True)


def actor(case):
    require(sys.stdin.buffer.readline(64) == PERMIT, 'Missing Job permit')
    require(case.parent == WORK.resolve() and case.name.startswith('local-cold-'), 'Invalid fixture')
    sys.path.insert(0, str(case / 'scripts/windows'))
    import run_local_client as app
    service = app.deployment()
    pg = service.pg
    require(app.BUNDLE == case and service.ROOT == case and pg.ROOT == case, 'Wrong deployment')
    require(pg.DATA == case / 'output/services/postgresql/data' and not pg.DATA.exists()
            and service.BASE == case / 'output/services/account' and not service.BASE.exists()
            and pg.PORT != service.PORT and min(pg.PORT, service.PORT) > 20000, 'Unsafe fixture paths or ports')
    print('Fixture ports:', pg.PORT, service.PORT, flush=True)
    service.private_directory()
    setup_certificate(service)
    credentials = pg.initialize(pg.private_directory())
    stop = [pg.RUNTIME / 'bin/pg_ctl.exe', '-D', pg.DATA, '-m', 'fast', '-w', '-t', '30', 'stop']
    pg.start(credentials)  # provision only this newly created, empty test database
    pg.run(stop, env=pg.environment())
    require(not pg.running() and not service.port_occupied(), 'Expected stopped fixture')
    print('Fixture provisioned. Testing cold start.', flush=True)
    try:
        require(app.ensure_services(service, False) == 'started', 'Startup failed')
        require(service.ready() and pg.running(), 'Readiness failed')
        check_fixture_login(service)
        state = service.STATE.read_bytes()
        require(app.ensure_services(service, False) == 'reused', 'Reuse failed')
        require(service.STATE.read_bytes() == state, 'Supervisor changed on reuse')
    finally:
        try:
            service.stop()
        finally:
            if pg.running():
                pg.run(stop, env=pg.environment())
    require(not pg.running() and not service.port_occupied(), 'Fixture did not exit')
    print('PASS: isolated database cold start, supervised TLS, ping/pong, reuse and stop', flush=True)


def stage(bundle, case):
    with socket.socket() as a, socket.socket() as b:
        for sock in (a, b):
            for _ in range(20):
                try:
                    sock.bind(('127.0.0.1', 30000 + secrets.randbelow(30000)))
                    break
                except OSError:
                    continue
            else:
                raise RuntimeError('No available loopback fixture port')
        postgres, tls = a.getsockname()[1], b.getsockname()[1]
    require(min(postgres, tls) > 20000, 'Expected high ephemeral ports')
    # Port literals are the only changes to the staged application sources.
    ports = {'bootstrap_local_postgres.py': ('PORT = 15432', f'PORT = {postgres}'),
             'local_bundle_database.py': ('pg.PORT != 15432', f'pg.PORT != {postgres}'),
             'manage_account_service.py': ('PORT=9100', f'PORT={tls}')}
    scripts = case / 'scripts/windows'
    scripts.mkdir(parents=True)
    for name in [*ports, 'run_local_client.py']:
        content = (bundle / 'scripts/windows' / name).read_text('utf-8')
        if name in ports:
            old, new = ports[name]
            require(content.count(old) == 1, 'Unexpected port declaration')
            content = content.replace(old, new)
        (scripts / name).write_text(content, encoding='utf-8')
    (case / 'server').mkdir()
    server = case / 'server/luma_auth_server.exe'
    shutil.copyfile(bundle / 'server' / server.name, server)
    shutil.copytree(bundle / 'postgresql', case / 'postgresql')
    (case / 'deployment.json').write_text(json.dumps({
        'workspace': str(case), 'server_sha256': hashlib.sha256(server.read_bytes()).hexdigest()
    }), encoding='utf-8')


def controller(bundle):
    import manage_account_service as owner
    require(bundle.parent == ROOT / 'output/local-bundles', 'Expected an owner-only local edition')
    require(WORK.resolve() == WORK and WORK.drive.upper() == 'D:', 'Use a non-linked D: temp directory')
    start = time.monotonic()
    with tempfile.TemporaryDirectory(dir=WORK, prefix='local-cold-') as temp:
        case = Path(temp).resolve()
        require(case.parent == WORK and case.name.startswith('local-cold-'), 'Unexpected test path')
        owner.pg.run(['icacls', case, '/inheritance:r', '/grant:r',
                      f'*{owner.pg.current_sid()}:(OI)(CI)F', '*S-1-5-18:(OI)(CI)F'])
        stage(bundle, case)
        env = {k: v for k, v in os.environ.items() if not k.upper().startswith(('LUMALIVE_', 'PG'))}
        for key in ('TMP', 'TEMP', 'USERPROFILE', 'HOME', 'APPDATA', 'LOCALAPPDATA'):
            env[key] = str(case)
        env['RANDFILE'] = str(case / 'rng')
        process = subprocess.Popen([str(bundle / 'ai-service/runtime/python.exe'), '-B',
                                    str(Path(__file__).resolve()), '--actor', str(case)],
                                   cwd=case, env=env, stdin=subprocess.PIPE,
                                   creationflags=subprocess.CREATE_NO_WINDOW)
        job = owner.child_job(process, 'Local\\LumaLive.LocalCold.' + uuid.uuid4().hex)
        try:
            process.communicate(PERMIT, timeout=180)
            require(process.returncode == 0, 'Cold start validation failed')
        finally:
            try:
                owner.terminate_startup(job, process, timeout=10)
            finally:
                owner.kernel.CloseHandle(job)
        require(case.resolve() == case and case.parent == WORK, 'Unsafe cleanup path')
    require(not case.exists(), 'Fixture cleanup failed')
    print(f'PASS: test Job empty and fixture removed, {time.monotonic() - start:.3f} s')


if __name__ == '__main__':
    if len(sys.argv) == 3 and sys.argv[1] == '--actor':
        actor(Path(sys.argv[2]).resolve())
    elif len(sys.argv) == 2:
        controller(Path(sys.argv[1]).resolve())
    else:
        sys.exit('Usage: test_local_bundle_cold.py <local-bundle>')

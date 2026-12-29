"""Reuse the existing managed PostgreSQL cluster. The caller holds operation_lock."""
import json
import re
import socket


def _validate_cluster(pg):
    base = pg.BASE.resolve()
    for path, name in ((pg.DATA, 'data'), (pg.MARKER, 'managed-cluster.json'),
                       (pg.SECRET_FILE, 'credentials.dpapi')):
        if path.resolve() != base / name:
            raise RuntimeError('Unexpected managed PostgreSQL path')
    version = pg.DATA / 'PG_VERSION'
    if not all(path.is_file() for path in (pg.MARKER, pg.SECRET_FILE, version)):
        raise RuntimeError('Existing managed PostgreSQL deployment is incomplete')
    marker = json.loads(pg.MARKER.read_text(encoding='utf-8'))
    if (not isinstance(marker, dict) or marker.get('major') != 17
            or pg.PORT != 15432 or marker.get('port') != pg.PORT
            or marker.get('data') != str(pg.DATA.resolve())
            or not isinstance(marker.get('cluster_id'), str)
            or not re.fullmatch(r'[0-9a-f]{32}', marker['cluster_id'])
            or marker.get('owner_sid') != pg.current_sid()
            or version.read_text(encoding='ascii').strip() != '17'):
        raise RuntimeError('Managed PostgreSQL identity, owner or version mismatch')
    if not all((pg.RUNTIME / 'bin' / name).is_file()
               for name in ('postgres.exe', 'pg_ctl.exe', 'psql.exe', 'libpq.dll')):
        raise RuntimeError('Bundled PostgreSQL runtime is incomplete')


def _ensure_running(pg):
    control = [pg.RUNTIME / 'bin/pg_ctl.exe', '-D', pg.DATA]
    result = pg.run([*control, 'status'], env=pg.environment(), check=False)
    if result.returncode == 0:
        return
    # Only pg_ctl's documented "not running" result permits a start.
    if result.returncode != 3:
        raise RuntimeError('Unable to determine managed PostgreSQL status')
    try:
        with socket.socket() as probe:
            probe.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
            probe.bind(('127.0.0.1', pg.PORT))
    except OSError as error:
        raise RuntimeError('Managed PostgreSQL port is unavailable') from error
    log = getattr(pg, 'BUNDLE_LOG', pg.BASE / 'postgresql.log')
    pg.run([*control, '-l', log, '-o', f'-p {pg.PORT} -h 127.0.0.1',
            '-w', '-t', '30', 'start'], env=pg.environment(), timeout=40)


def ensure_existing(pg):
    """Validate or start the preconfigured cluster without provisioning or repair."""
    _validate_cluster(pg)
    credentials = pg.read_credentials()
    _ensure_running(pg)
    pg.check_identity(credentials)
    # Require the original login to own the database with no elevated privileges.
    owner = pg.query(
        "SELECT r.rolname FROM pg_catalog.pg_database d "
        "JOIN pg_catalog.pg_roles r ON r.oid = d.datdba "
        "WHERE d.datname = 'luma_auth' AND d.datallowconn AND r.rolcanlogin "
        "AND NOT (r.rolsuper OR r.rolcreatedb OR r.rolcreaterole OR r.rolreplication OR r.rolbypassrls) "
        "AND NOT EXISTS (SELECT 1 FROM pg_catalog.pg_auth_members m WHERE m.member = r.oid) "
        "AND current_setting('server_version_num')::int / 10000 = 17;",
        credentials['admin_password'])
    if owner != pg.APPLICATION or pg.APPLICATION != 'luma_auth' or pg.DATABASE != 'luma_auth':
        raise RuntimeError('Existing PostgreSQL application database or role is invalid')
    actual = pg.query('SELECT current_database(),current_user,inet_server_addr(),inet_server_port();',
                      credentials['app_password'], user=pg.APPLICATION, database=pg.DATABASE)
    if actual != f'{pg.DATABASE}|{pg.APPLICATION}|127.0.0.1|{pg.PORT}':
        raise RuntimeError('Application connection did not reach the managed database')

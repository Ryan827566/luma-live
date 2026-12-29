"""Assemble an owner-only local edition. Never package cluster data or private keys."""
import argparse
from datetime import datetime
import json
import os
from pathlib import Path
import shutil
import zipfile

import bootstrap_local_postgres as pg
from package_client_release import AI_FILES, BEIJING, _plain_path, _sha256, _source_file

SCRIPTS = Path(__file__).resolve().parent
ROOT = SCRIPTS.parents[1]
DEPLOYED = ROOT / 'output/next/Release'
PROGRAMS = ('bootstrap_local_postgres.py', 'manage_account_service.py',
            'local_bundle_database.py', 'run_local_client.py')


def copy_file(source, dest):
    source = _source_file(source)
    dest.parent.mkdir(parents=True, exist_ok=True)
    with source.open('rb') as inp, dest.open('xb') as out:
        shutil.copyfileobj(inp, out)


def extract_postgres(dest):
    # Pinned local vendor media only. Never recursively copy a live installation.
    archive = _source_file(pg.BASE / pg.ARCHIVE)
    pg.verify_archive(archive)
    with zipfile.ZipFile(archive) as vendor:
        for entry in vendor.infolist():
            parts = Path(entry.filename).parts
            if entry.is_dir() or len(parts) < 2 or parts[0] != 'pgsql':
                continue
            if parts[1] not in {'bin', 'lib', 'share', 'COPYRIGHT', 'LICENSE'}:
                continue
            path = dest.joinpath(*parts[1:])
            if not path.resolve().is_relative_to(dest.resolve()) or (entry.external_attr >> 16) & 0o170000 == 0o120000:
                raise ValueError('Unexpected archive entry')
            path.parent.mkdir(parents=True, exist_ok=True)
            with vendor.open(entry) as inp, path.open('xb') as out:
                shutil.copyfileobj(inp, out)


def write_launchers(dest):
    # Both language variants have exactly the same options and exit behavior.
    for source, names in (
            ('Start-LumaLive-Local.cmd', ('Start-LumaLive.cmd', '一键启动.cmd')),
            ('Check-LumaLive-Local.cmd', ('Check-LumaLive.cmd', '检查登录连接.cmd'))):
        script = _source_file(SCRIPTS / source).read_text(encoding='ascii')
        for name in names:
            with (dest / name).open('x', encoding='ascii', newline='\r\n') as out:
                out.write(script)


def package(release, probe):
    if os.name != 'nt' or ROOT.drive.upper() != 'D:':
        raise OSError('A local Windows D: workspace is required')
    release = _plain_path(release)
    probe = _source_file(probe)
    if release.parent != ROOT / 'output/releases' or probe.name != 'luma_account_connection_probe.exe':
        raise ValueError('Use a dated client release and the compiled local probe')
    manifest = json.loads(_source_file(release / 'manifest.json').read_text('utf-8'))
    verified = json.loads(_source_file(release / 'build-verification.json').read_text('utf-8'))
    if verified['exe_sha256'].lower() != _sha256(release / 'luma_studio.exe'):
        raise ValueError('This executable does not match its recorded build')
    timestamp = datetime.now(BEIJING)
    dest = _plain_path(ROOT / 'output/local-bundles' / timestamp.strftime('%Y-%m-%d_%H-%M-%S'))
    dest.mkdir(parents=True, exist_ok=False)
    pg.run(['icacls', dest, '/inheritance:r', '/grant:r',
            f'*{pg.current_sid()}:(OI)(CI)F', '*S-1-5-18:(OI)(CI)F'])
    # Copy an explicit allowlist. Ignore any extra profiles, logs or keys.
    payload = ['luma_studio.exe', 'ai-service/manifest.json'] + ['ai-service/' + x for x in AI_FILES]
    for key in payload:
        copy_file(release / key, dest / key)
        if (_sha256(dest / key) != manifest['files'][key]['sha256'] or
                (dest / key).stat().st_size != manifest['files'][key]['size_bytes']):
            raise ValueError('Release content has changed: ' + key)
    extract_postgres(dest / 'postgresql')
    for name in ('libssl-3-x64.dll', 'libcrypto-3-x64.dll'):
        expected = dest / 'postgresql/bin' / name
        if _sha256(expected) != _sha256(_source_file(DEPLOYED / name)):
            raise ValueError('The installed TLS runtime differs from the local vendor media')
        copy_file(expected, dest / name)
    ca = _source_file(ROOT / 'output/services/account/tls/ca.pem')
    if b'PRIVATE KEY' in ca.read_bytes() or _sha256(ca) != _sha256(_source_file(DEPLOYED / 'lumalive-auth-ca.pem')):
        raise ValueError('Unexpected local trust file')
    copy_file(ca, dest / 'lumalive-auth-ca.pem')
    copy_file(DEPLOYED / 'luma_auth_server.exe', dest / 'server/luma_auth_server.exe')
    copy_file(probe, dest / probe.name)
    for program in PROGRAMS:
        copy_file(SCRIPTS / program, dest / 'scripts/windows' / program)
    (dest / 'deployment.json').write_text(json.dumps({
        'workspace': str(ROOT), 'server_sha256': _sha256(dest / 'server/luma_auth_server.exe')
    }, indent=2), encoding='utf-8')
    copy_file(SCRIPTS / 'local_client_readme.md', dest / 'README.md')
    write_launchers(dest)
    records = {f.relative_to(dest).as_posix(): {'size_bytes': f.stat().st_size, 'sha256': _sha256(f)}
               for f in sorted(dest.rglob('*')) if f.is_file()}
    (dest / 'manifest.json').write_text(json.dumps({
        'kind': 'local-only', 'packaged_at': timestamp.isoformat(), 'client_release': release.name,
        'postgresql_version': pg.VERSION, 'files': records,
    }, ensure_ascii=False, indent=2), encoding='utf-8')
    return dest


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--release', type=Path, required=True)
    parser.add_argument('--probe', type=Path, required=True)
    args = parser.parse_args()
    print(package(args.release, args.probe))

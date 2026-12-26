"""Start two real Studio clients against disposable, loopback-only account and signaling services."""
import argparse
import ctypes
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import re
import secrets
import socket
import subprocess
import sys
import time
import uuid

import contact_pair_ui as pair
import manage_account_service as jobs
import test_account_lookup_ui as ui
from run_account_lookup_ui import hashes, remove_profile

SCRIPT = Path(__file__).resolve()
ROOT = SCRIPT.parents[2]
BIN = ROOT / 'output/rtc-config-20261029/Release'
WORK = ROOT / 'output/codex-work/contact-pair'
PERMIT = b'LumaLive owned contact pair\n'
PREFIX = 'Local\\LumaLive.ContactPair.'
DEMO_SECONDS = 900


def private_env(profile):
    profile.mkdir()
    for part in ('Local', 'Roaming', 'Cache', 'Temp'):
        (profile / part).mkdir()
    env = {k: v for k, v in os.environ.items()
           if not k.upper().startswith(('LUMALIVE_', 'OPENAI_', 'ANTHROPIC_', 'PG', 'PYTHONPATH'))}
    env.update(LUMALIVE_AUTH_ENV='test', LUMALIVE_AUTH_BIND_ADDRESS='127.0.0.1',
               LUMALIVE_UI_LANGUAGE='en-US', PYTHONDONTWRITEBYTECODE='1',
               LOCALAPPDATA=str(profile / 'Local'), APPDATA=str(profile / 'Roaming'),
               XDG_CACHE_HOME=str(profile / 'Cache'), TEMP=str(profile / 'Temp'), TMP=str(profile / 'Temp'))
    return env


def studio(client, profile, port, stun_port):
    env = private_env(profile)
    config = profile / 'account-connection.conf'
    config.write_text(f'LumaLiveAccountConnection 1\nhost=127.0.0.1\nport={port}\n', encoding='utf-8')
    env.update(LUMALIVE_ACCOUNT_SETTINGS_PATH=str(config),
               LUMALIVE_STUN_SERVER=f'stun:127.0.0.1:{stun_port}')
    startup = subprocess.STARTUPINFO()
    startup.dwFlags = subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = ui.SW_HIDE
    return subprocess.Popen([str(client), '--account'], cwd=client.parent, env=env, startupinfo=startup,
                            stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def check_worker(job):
    if not job.startswith(PREFIX) or sys.stdin.buffer.readline(64) != PERMIT:
        return False
    handle = jobs.kernel.OpenJobObjectW(4, False, job)
    if not handle:
        return False
    try:
        member = jobs.w.BOOL()
        return jobs.kernel.IsProcessInJob(jobs.kernel.GetCurrentProcess(), handle,
                                          ctypes.byref(member)) and member.value
    finally:
        jobs.kernel.CloseHandle(handle)


def worker(args, fixture, work, profile):
    if not check_worker(args.worker):
        return 2
    record = {'status': 'running', 'steps': [], 'owned_job': True}

    def save():
        (work / 'driver.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8')

    def stage(name):
        record['steps'].append(name)
        save()

    server = windows = None
    clients = []
    # Override the public default STUN address. Host ICE candidates suffice on one machine.
    local = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        stage('start_private_services')
        local.bind(('127.0.0.1', 0))
        server = subprocess.Popen([str(fixture)], cwd=fixture.parent, stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True,
                                  creationflags=subprocess.CREATE_NO_WINDOW)
        password = 'Aa9' + secrets.token_hex(18)
        server.stdin.write(password + '\n')
        server.stdin.flush()
        ready = re.fullmatch(r'READY ([0-9]{1,5}) ([0-9]{1,5})', ui.readline(server.stdout, 25).strip())
        if not ready or server.poll() is not None:
            raise RuntimeError('Fixture startup failed')
        auth, signal = map(int, ready.groups())
        if auth == signal or not 0 < auth <= 65535 or not 0 < signal <= 65535:
            raise ValueError('Bad local endpoints')
        stage('start_separate_clients')
        for side in ['first', 'second']:
            clients.append(studio(args.client, profile / side, auth, local.getsockname()[1]))
        windows = pair.prepare(*clients, password, signal, stage)
        del password
        if args.verify:
            pair.exercise(*clients, windows, stage)
        else:
            print('Alice and Bob are ready. Choose Join room on both clients, then Start call and Accept.\n'
                  'Use only these test accounts. No camera or microphone is started automatically.\n'
                  'Close either client to end both. The trial ends after 15 minutes.', flush=True)
            deadline = time.monotonic() + DEMO_SECONDS
            while time.monotonic() < deadline and all(c.poll() is None for c in clients):
                if server.poll() is not None:
                    raise RuntimeError('Local service exited early')
                time.sleep(.2)
        stage('closing_pair')
        for process, handle in zip(clients, windows):
            ui.CLIENT_PID = process.pid
            if process.poll() is None and ui.owned(handle):
                ui.u.PostMessageW(handle, 0x10, 0, 0)  # WM_CLOSE on our own window
        record['client_exit_codes'] = [c.wait(timeout=10) for c in clients]
        server.stdin.write('STOP\n')
        server.stdin.close()
        record['fixture_exit_code'] = server.wait(timeout=10)
        if record['client_exit_codes'] != [0, 0] or record['fixture_exit_code'] != 0:
            raise RuntimeError('Unclean exit')
        record['status'] = 'passed' if args.verify else 'trial_closed'
    except Exception as error:
        record.update(status='failed', error_type=type(error).__name__)
        tb = error.__traceback__
        while tb:
            if tb.tb_frame.f_code.co_filename in (str(SCRIPT), pair.__file__):
                record['location'] = f'{Path(tb.tb_frame.f_code.co_filename).name}:{tb.tb_lineno}'
            tb = tb.tb_next
    finally:
        for process in [*clients, server]:
            if process is not None and process.poll() is None:
                process.terminate()
                process.wait(timeout=5)
        local.close()
        save()
    return int(record['status'] == 'failed')


def run(args, fixture):
    work = WORK / uuid.uuid4().hex
    if work.resolve().drive.lower() != 'd:' or work.resolve() != work:
        raise RuntimeError('Requires a local D drive workspace')
    work.mkdir(parents=True)
    print('Evidence:', work, flush=True)
    profile = work / 'private'
    inputs = [args.client, fixture, SCRIPT, Path(pair.__file__), Path(ui.__file__), Path(jobs.__file__),
              ROOT / 'LumaLive/client/ui/studio-preview/tests/ContactPairFixture.cpp',
              ROOT / 'LumaLive/client/ui/studio-preview/src/StudioPreview.cpp']
    start = time.monotonic()
    summary = dict(started_utc=datetime.now(timezone.utc).isoformat(), status='failed',
                   mode='verify' if args.verify else 'trial', job_empty=False, private_profile_removed=False)
    code = 1
    try:
        summary['sha256_before'] = hashes(inputs)
        env = private_env(profile)
        name = PREFIX + uuid.uuid4().hex
        command = [sys.executable, '-B', str(SCRIPT), '--client', str(args.client), '--worker', name, work.name]
        if args.verify:
            command.append('--verify')
        with subprocess.Popen(command, env=env, cwd=ROOT, stdin=subprocess.PIPE) as proc:
            job = jobs.child_job(proc, name)
            try:
                proc.communicate(PERMIT, timeout=180 if args.verify else DEMO_SECONDS + 180)
                summary['exit_code'] = proc.returncode
            finally:
                try:
                    jobs.terminate_startup(job, proc, timeout=10)
                    summary['job_empty'] = True
                finally:
                    jobs.kernel.CloseHandle(job)
        result = json.loads((work / 'driver.json').read_text(encoding='utf-8'))
        summary['sha256_after'] = hashes(inputs)
        expected = 'passed' if args.verify else 'trial_closed'
        required = 'pair_left_room' if args.verify else 'pair_prepared'
        if (proc.returncode or result['status'] != expected or required not in result['steps']
                or summary['sha256_before'] != summary['sha256_after']):
            raise RuntimeError('Trial failed')
        code = 0
    except (Exception, KeyboardInterrupt) as error:
        summary['error_type'] = type(error).__name__
    finally:
        try:
            remove_profile(profile, work)
            summary['private_profile_removed'] = True
        except Exception:
            code = 1
        if not code:
            summary['status'] = expected
        summary['elapsed_seconds'] = round(time.monotonic() - start, 3)
        (work / 'summary.json').write_text(json.dumps(summary, indent=2) + '\n', encoding='utf-8')
        print(summary['status'], flush=True)
    return code


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--client', type=Path, default=BIN / 'luma_studio.exe')
    parser.add_argument('--verify', action='store_true', help='Exercise calls automatically with capture off.')
    parser.add_argument('--worker', nargs=2, help=argparse.SUPPRESS)
    args = parser.parse_args()
    if not __debug__ or sys.version_info < (3, 12):
        parser.error('Use Python 3.12 or later with assertions enabled.')
    fixture = BIN / 'luma_contact_pair_fixture.exe'
    args.client = args.client.resolve()
    if args.client.name.lower() != 'luma_studio.exe' or not args.client.is_relative_to(ROOT / 'output'):
        parser.error('Use the Studio executable under this project output directory.')
    if args.worker:
        args.worker, tag = args.worker
        if not re.fullmatch('[a-f0-9]{32}', tag):
            return 2
        work = WORK / tag
        return worker(args, fixture, work, work / 'private')
    return run(args, fixture)


if __name__ == '__main__':
    sys.exit(main())

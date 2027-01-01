"""Open three synthetic contact pages in a private, time-limited Studio session."""
import argparse
import ctypes
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import re
import socket
import subprocess
import sys
import time
import uuid

import contact_pair_ui as controls
import manage_account_service as jobs
import run_contact_pair as owned
import test_account_lookup_ui as ui
import test_friend_requests_ui as friends
from run_account_lookup_ui import hashes, remove_profile

SCRIPT = Path(__file__).resolve()
ROOT = SCRIPT.parents[2]
WORK = ROOT / 'output/codex-work/contact-pages'
PREFIX = owned.PREFIX + 'Pages.'
REFRESH, NEXT, PREVIOUS, REMOVE = 2160, 2161, 2184, 2182
ROUTE = [(REFRESH, 1), (NEXT, 2), (NEXT, 3), (PREVIOUS, 2), (PREVIOUS, 1)]


def show_pages(client, user_id, endpoint, args, record):
    zh = args.language == 'zh-CN'
    view = controls._Client(client, None)  # All handles and messages are scoped to this process.
    ui.wait(lambda: view.enabled(REFRESH) and view.read(REFRESH) == ('登录' if zh else 'Sign in'))
    ui.put(view.control(controls.USERNAME), friends.PAGER[0])
    ui.put(view.control(controls.PASSWORD), friends.PASSWORD)
    ui.message(view.panel, controls.WM_COMMAND, REFRESH, view.control(REFRESH))
    ui.wait(lambda: view.enabled(REFRESH) and view.read(controls.PROFILE) == ('个人资料' if zh else 'Profile'))
    ui.u.ShowWindow(view.window, ui.SW_SHOWNOACTIVATE)
    if args.verify:
        assert ui.u.SetWindowPos(view.window, ui.HWND_BOTTOM, 0, 0, 0, 0,
                                 ui.SWP_NOMOVE | ui.SWP_NOSIZE | ui.SWP_NOACTIVATE)
    ui.wait(lambda: view.visible(controls.ACCOUNT) and view.read(controls.ACCOUNT) == friends.PAGER[2])
    ui.put(view.control(controls.HOST), endpoint)
    assert view.read(controls.HOST) == endpoint
    view.click(controls.ACCOUNT, friends.PAGER[2])
    ui.wait(lambda: view.visible(controls.DETAIL))
    assert user_id in view.read(controls.DETAIL).splitlines()
    view.select(controls.SECTION, 3)
    assert not view.enabled(PREVIOUS) and not view.enabled(NEXT)
    labels = {REFRESH: ('刷新联系人', 'Refresh contacts'), NEXT: ('下一页', 'Next page'),
              PREVIOUS: ('上一页', 'Previous page')}
    notices = {REFRESH: ('已刷新联系人。', 'Contacts refreshed.'), NEXT: ('已加载下一页。', 'Next page loaded.'),
               PREVIOUS: ('已加载上一页。', 'Previous page loaded.')}
    ids = [i for i in range(202) if i != 150]
    field = '用户 ID' if zh else 'User ID'
    combo = view.control(controls.CONTACTS)
    for step, (button, page) in enumerate(ROUTE if args.verify else ROUTE[:1]):
        if step:
            view.select(controls.CONTACTS, 0)
            assert view.enabled(REMOVE) and view.read(controls.CONTACTS) == f'Page User {first:03}  (page-peer-{first:03})'
        view.click(button, labels[button][0 if zh else 1])
        notice = notices[button][0 if zh else 1] + (f'第 {page} 页。' if zh else f' Page {page}.')
        ui.wait(lambda: view.enabled(REFRESH) and view.read(controls.NOTICE) == notice)
        rows = ids[(page - 1) * 100:page * 100]
        first = rows[0]
        assert view.read(controls.DETAIL) == '\r\n\r\n'.join(
            f'Page User {i:03}\r\n{field}\r\npage-peer-{i:03}' for i in rows)
        assert ui.message(combo, controls.CB_GETCOUNT) == len(rows)
        assert ctypes.c_int(ui.message(combo, controls.CB_GETCURSEL)).value == -1
        assert not view.enabled(REMOVE) and not view.enabled(controls.INVITE)
        assert all(view.visible(i) and view.read(i) == label[0 if zh else 1] for i, label in labels.items())
        assert view.enabled(PREVIOUS) == (page > 1) and view.enabled(NEXT) == (page < 3)
        record['pages'].append(page)
        record['rows'].append(len(rows))
    return view.window


def worker(args, fixture, work):
    profile = work / 'private'
    if (not args.worker.startswith(PREFIX) or not owned.check_worker(args.worker)
            or Path(os.environ['TEMP']).resolve() != profile / 'Temp'):
        return 2
    record = dict(status='failed', owned_job=True, pages=[], rows=[])
    server = client = None
    try:
        with socket.socket() as reserve:
            reserve.bind(('127.0.0.1', 0))
            port = reserve.getsockname()[1]
        server = subprocess.Popen([str(fixture), str(port)], cwd=fixture.parent,
                                  env=dict(os.environ, LUMALIVE_TEST_PAGING='1', LUMALIVE_TEST_PREVIOUS_PAGE='1'),
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                  text=True, creationflags=subprocess.CREATE_NO_WINDOW)
        assert ui.readline(server.stdout) == str(port) and server.poll() is None
        user_id = ui.register(port, *friends.PAGER)
        server.stdin.write('seed-previous-pages\n')
        server.stdin.flush()
        assert ui.readline(server.stdout) == 'OK'
        config = profile / 'account-connection.conf'
        config.write_text(f'LumaLiveAccountConnection 1\nhost=127.0.0.1\nport={port}\n', encoding='utf-8')
        # Reserve unused private endpoints instead of inheriting configured signaling, AI or STUN.
        with socket.socket() as local, socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as stun:
            for sock in (local, stun):
                sock.bind(('127.0.0.1', 0))
            unused = local.getsockname()[1]
            env = dict(os.environ, LUMALIVE_ACCOUNT_SETTINGS_PATH=str(config), LUMALIVE_AI_GATEWAY_PORT=str(unused),
                       LUMALIVE_STUN_SERVER=f'stun:127.0.0.1:{stun.getsockname()[1]}')
            startup = subprocess.STARTUPINFO()
            startup.dwFlags, startup.wShowWindow = subprocess.STARTF_USESHOWWINDOW, ui.SW_HIDE
            client = subprocess.Popen([str(args.client), '--account'], cwd=args.client.parent, env=env,
                                      startupinfo=startup, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                                      stderr=subprocess.DEVNULL)
            window = show_pages(client, user_id, f'127.0.0.1:{unused}', args, record)
            if not args.verify:
                print('已打开 201 位模拟联系人。点击“下一页”和“上一页”体验。请勿输入真实资料，15 分钟后自动退出。'
                      if args.language == 'zh-CN' else
                      '201 test contacts. Try Next page and Previous page. Do not enter real data. Ends in 15 minutes.',
                      flush=True)
                deadline = time.monotonic() + owned.DEMO_SECONDS
                while client.poll() is None and time.monotonic() < deadline:
                    assert server.poll() is None
                    time.sleep(.25)
            elif client.poll() is not None:
                raise RuntimeError('Studio closed before verification finished')
            if client.poll() is None:
                assert ui.owned(window) and ui.u.PostMessageW(window, 0x10, 0, 0)
            record['client_exit_code'] = client.wait(timeout=10)
        server.stdin.close()
        record['fixture_exit_code'] = server.wait(timeout=10)
        assert record['client_exit_code'] == record['fixture_exit_code'] == 0
        record['status'] = 'passed' if args.verify else 'trial_closed'
    except Exception as error:
        record['error_type'] = type(error).__name__
        tb = error.__traceback__
        while tb:
            if tb.tb_frame.f_code.co_filename == str(SCRIPT):
                record['line'] = tb.tb_lineno
            tb = tb.tb_next
    finally:
        for process in (client, server):
            if process is not None and process.poll() is None:
                process.terminate()
                process.wait(timeout=5)
        (work / 'driver.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8')
    return int(record['status'] == 'failed')


def run(args, fixture):
    work = WORK / uuid.uuid4().hex
    assert work.resolve() == work and work.drive.lower() == 'd:'
    work.mkdir(parents=True)
    profile = work / 'private'
    source = ROOT / 'LumaLive/client/ui/studio-preview'
    inputs = [args.client, fixture, SCRIPT, source / 'src/AccountPanel.cpp', source / 'tests/AccountUiFixture.cpp',
              SCRIPT.with_name('run_account_lookup_ui.py'), *(Path(m.__file__) for m in (ui, friends, jobs, controls, owned))]
    start = time.monotonic()
    timeout = 120 if args.verify else owned.DEMO_SECONDS + 120
    summary = dict(status='failed', started_utc=datetime.now(timezone.utc).isoformat(), language=args.language,
                   verify=args.verify, timeout_seconds=timeout, job_empty=False, private_profile_removed=False)
    print(work, flush=True)
    try:
        summary['sha256_before'] = hashes(inputs)
        env = owned.private_env(profile)
        env.update(LUMALIVE_UI_LANGUAGE=args.language, USERPROFILE=str(profile), HOME=str(profile),
                   HOMEDRIVE=profile.drive, HOMEPATH=str(profile)[2:], PYTHONNOUSERSITE='1')
        name = PREFIX + uuid.uuid4().hex
        command = [sys.executable, '-B', str(SCRIPT), '--client', str(args.client),
                   '--language', args.language, '--worker', name, work.name]
        if args.verify:
            command.append('--verify')
        with subprocess.Popen(command, cwd=ROOT, env=env, stdin=subprocess.PIPE, stderr=subprocess.DEVNULL) as proc:
            job = jobs.child_job(proc, name)
            try:
                proc.communicate(owned.PERMIT, timeout=timeout)
                summary['worker_exit_code'] = proc.returncode
            finally:
                try:
                    jobs.terminate_startup(job, proc, timeout=10)
                    summary['job_empty'] = True
                finally:
                    jobs.kernel.CloseHandle(job)
        summary['sha256_after'] = hashes(inputs)
        result = json.loads((work / 'driver.json').read_text(encoding='utf-8'))
        expected = 'passed' if args.verify else 'trial_closed'
        assert result['owned_job'] and proc.returncode == 0 and result['status'] == expected
        assert result['client_exit_code'] == result['fixture_exit_code'] == 0
        assert result['pages'] == ([1, 2, 3, 2, 1] if args.verify else [1])
        assert result['rows'] == ([100, 100, 1, 100, 100] if args.verify else [100])
        assert summary['sha256_before'] == summary['sha256_after']
        summary.update(status=expected, pages=result['pages'], rows=result['rows'])
    except (Exception, KeyboardInterrupt) as error:
        summary['error_type'] = type(error).__name__
    finally:
        try:
            remove_profile(profile, work)
            summary['private_profile_removed'] = True
        except Exception as error:
            summary.update(status='failed', cleanup_error=type(error).__name__)
        summary['elapsed_seconds'] = round(time.monotonic() - start, 3)
        (work / 'summary.json').write_text(json.dumps(summary, indent=2) + '\n', encoding='utf-8')
        print(summary['status'], flush=True)
    return int(summary['status'] == 'failed')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--client', type=Path, default=owned.BIN / 'luma_studio.exe')
    parser.add_argument('--language', choices=('zh-CN', 'en-US'), default='zh-CN')
    parser.add_argument('--verify', action='store_true')
    parser.add_argument('--worker', nargs=2, help=argparse.SUPPRESS)
    args = parser.parse_args()
    if not __debug__ or sys.version_info < (3, 12):
        parser.error('Use Python 3.12 or later with assertions enabled.')
    args.client = args.client.resolve()
    fixture = args.client.with_name('luma_account_ui_fixture.exe')
    if (ROOT.drive.lower() != 'd:' or not args.client.is_relative_to(ROOT / 'output')
            or args.client.name.lower() != 'luma_studio.exe' or fixture.resolve() != fixture):
        parser.error('Use a Studio build and fixture under the project output directory on D.')
    if args.worker:
        args.worker, tag = args.worker
        if not re.fullmatch('[a-f0-9]{32}', tag):
            return 2
        return worker(args, fixture, WORK / tag)
    return run(args, fixture)


if __name__ == '__main__':
    raise SystemExit(main())

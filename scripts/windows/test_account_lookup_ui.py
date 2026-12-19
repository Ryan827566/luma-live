"""Bounded real account lookup UI against an isolated in-memory fixture; run inside an owned Job."""
import argparse
import ctypes as c
from ctypes import wintypes as w
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import queue
import shutil
import socket
import subprocess
import threading
import time
import uuid

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_WORK = ROOT / 'output/codex-work/user-lookup-ui'
SW_HIDE, SW_SHOWNOACTIVATE = 0, 4
HWND_BOTTOM, SWP_NOSIZE, SWP_NOMOVE, SWP_NOZORDER, SWP_NOACTIVATE = 1, 1, 2, 4, 16
CLIENT_PID = None
# Reuse the same observed control IDs and Win32 messaging approach as test_account_ui.py.
# That script executes at import time, so its UI helpers are reproduced narrowly here.
u = c.WinDLL('user32', use_last_error=True)
k = c.WinDLL('kernel32', use_last_error=True)
cb = c.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
u.EnumWindows.argtypes = [cb, w.LPARAM]
u.GetWindowThreadProcessId.argtypes = [w.HWND, c.POINTER(w.DWORD)]
u.GetDlgItem.argtypes = [w.HWND, c.c_int]; u.GetDlgItem.restype = w.HWND
u.FindWindowExW.argtypes = [w.HWND, w.HWND, w.LPCWSTR, w.LPCWSTR]; u.FindWindowExW.restype = w.HWND
u.SendMessageTimeoutW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM, w.UINT, w.UINT, c.POINTER(c.c_size_t)]
u.SendMessageTimeoutW.restype = c.c_ssize_t
u.IsWindowEnabled.argtypes = [w.HWND]; u.IsWindowEnabled.restype = w.BOOL
u.IsWindowVisible.argtypes = [w.HWND]; u.IsWindowVisible.restype = w.BOOL
u.ShowWindow.argtypes = [w.HWND, c.c_int]
u.GetWindowRect.argtypes = [w.HWND, c.POINTER(w.RECT)]
u.GetWindowRect.restype = w.BOOL
u.SetWindowPos.argtypes = [w.HWND, w.HWND, c.c_int, c.c_int, c.c_int, c.c_int, w.UINT]
u.SetWindowPos.restype = w.BOOL
u.PostMessageW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM]
k.GetCurrentProcess.restype = w.HANDLE
k.IsProcessInJob.argtypes = [w.HANDLE, w.HANDLE, c.POINTER(w.BOOL)]
k.IsProcessInJob.restype = w.BOOL


def owned(handle):
    pid = w.DWORD()
    return bool(handle and u.GetWindowThreadProcessId(handle, c.byref(pid)) and pid.value == CLIENT_PID)


def message(handle, code, wp=0, lp=0):
    if not handle:
        raise AssertionError('Owned UI control missing before message dispatch')
    if not owned(handle):
        raise AssertionError('Client does not own UI control')
    result = c.c_size_t()
    c.set_last_error(0)
    if not u.SendMessageTimeoutW(handle, code, wp, lp, 0x2, 3000, c.byref(result)):
        raise OSError(c.get_last_error(), 'Owned UI message denied or timed out')
    return result.value


def text(handle):
    buf = c.create_unicode_buffer(8192)
    message(handle, 0xD, len(buf), c.cast(buf, c.c_void_p).value)
    return buf.value


def put(handle, value):
    buf = c.create_unicode_buffer(value)
    if not message(handle, 0xC, 0, c.cast(buf, c.c_void_p).value):
        raise AssertionError('Owned edit rejected input')


def wait(check, timeout=15):
    until = time.monotonic() + timeout
    while time.monotonic() < until:
        value = check()
        if value:
            return value
        time.sleep(.05)
    raise AssertionError('Owned UI condition timed out; no WindowStation or clipboard workaround attempted')


def readline(stream, timeout=10):
    result = queue.Queue()
    threading.Thread(target=lambda: result.put(stream.readline()), daemon=True).start()
    try:
        line = result.get(timeout=timeout)
    except queue.Empty:
        raise AssertionError('Isolated fixture response timed out') from None
    assert line, 'Isolated fixture exited before readiness'
    return line.strip()


def register(port, username, email, display):
    with socket.create_connection(('127.0.0.1', port), timeout=5) as stream:
        stream.settimeout(5)
        def exchange(kind, fields):
            stream.sendall((str(kind) + '|' + '|'.join(fields) + '\n').encode())
            response = bytearray()
            while not response.endswith(b'\n'):
                byte = stream.recv(1)
                assert byte and len(response) < 65536, 'Fixture registration frame invalid'
                response.extend(byte)
            fields = response.decode().rstrip('\r\n').split('|')
            return int(fields[0]), fields[1:]
        kind, fields = exchange(1, [username, email, display])
        assert kind == 2 and len(fields) == 3, 'Fixture registration challenge failed'
        proof = hashlib.pbkdf2_hmac('sha256', b'lookup UI fixture password', bytes.fromhex(fields[0]), int(fields[2])).hex()
        kind, fields = exchange(3, [proof])
        assert kind == 4 and len(fields) == 4 and fields[0], 'Fixture registration failed'
        return fields[0]


def main():
    global CLIENT_PID
    if not __debug__:
        raise RuntimeError('Lookup UI checks require Python assertions')
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('binary', type=Path)
    parser.add_argument('--evidence-dir', type=Path)
    args = parser.parse_args()
    binary = args.binary.resolve()
    fixture = binary.parent / 'luma_account_ui_fixture.exe'
    WORK = args.evidence_dir.resolve() if args.evidence_dir else DEFAULT_WORK / ('ui-run-' + uuid.uuid4().hex)
    REPORT = WORK / 'ui-driver.json'
    assert WORK.drive.lower() == 'd:', 'Evidence must stay on D'
    assert not REPORT.exists(), 'Preserve prior UI evidence; report already exists'
    WORK.mkdir(parents=True, exist_ok=True)
    member = w.BOOL()
    assert k.IsProcessInJob(k.GetCurrentProcess(), None, c.byref(member)) and member.value, 'Root owned Job wrapper required'
    profile = WORK / ('ui-private-' + uuid.uuid4().hex)
    profile.mkdir(exist_ok=False)
    for name in ('Local', 'Roaming', 'Cache', 'Temp'):
        (profile / name).mkdir()
    env = {key: value for key, value in os.environ.items() if not key.upper().startswith('LUMALIVE_')}
    env.update(PYTHONDONTWRITEBYTECODE='1', LOCALAPPDATA=str(profile / 'Local'), APPDATA=str(profile / 'Roaming'),
               TEMP=str(profile / 'Temp'), TMP=str(profile / 'Temp'),
               XDG_CACHE_HOME=str(profile / 'Cache'), LUMALIVE_AUTH_BIND_ADDRESS='127.0.0.1',
               LUMALIVE_AUTH_ENV='test', LUMALIVE_AUTH_TLS_CA_FILE='', LUMALIVE_AUTH_TLS_CERT_FILE='',
               LUMALIVE_AUTH_TLS_KEY_FILE='', LUMALIVE_UI_LANGUAGE='en-US')
    src = ROOT / 'LumaLive/client/ui/studio-preview/src'
    inputs = [binary, fixture, Path(__file__).resolve(), src / 'AccountPanel.cpp', src / 'StudioPreview.cpp']
    hashes = lambda: {str(p): hashlib.sha256(p.read_bytes()).hexdigest() for p in inputs}
    record = {'status': 'running', 'started_utc': datetime.now(timezone.utc).isoformat(), 'checks': [], 'report_path': str(REPORT),
              'scope': 'Actual Win32 client with real isolated in-memory AuthService fixture; no production service, TLS or external delivery',
              'sha256_before': hashes(), 'private_profile': str(profile), 'in_root_owned_job': True}
    def save():
        REPORT.write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8')
    def stage(name):
        record['stage'] = name
        record.setdefault('stages', []).append({'name': name, 'seconds': round(time.monotonic() - started, 3)})
        save()
    def passed(name):
        record['checks'].append({'name': name, 'status': 'passed'}); save()
        print('lookup_ui case=' + name + ' status=PASS', flush=True)
    server = process = window = panel = None
    log = (WORK / 'ui-studio.log').open('xb')
    server_log = (WORK / 'ui-fixture.stderr.log').open('xb')
    started = time.monotonic()
    save()
    print('lookup_ui evidence=' + str(REPORT), flush=True)
    try:
        stage('starting_fixture')
        with socket.socket() as reservation:
            reservation.bind(('127.0.0.1', 0))
            selected_port = reservation.getsockname()[1]
        server = subprocess.Popen([str(fixture), str(selected_port)], cwd=ROOT, env=env, stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=server_log, text=True, creationflags=subprocess.CREATE_NO_WINDOW)
        port = int(readline(server.stdout)); assert port == selected_port and 0 < port < 65536
        record['random_port'] = port
        actor_id = register(port, 'lookup.ui.actor', 'actor.lookup@example.invalid', 'Lookup Actor Private')
        target_id = register(port, 'lookup.ui.target', 'target.lookup@example.invalid', 'Lookup Target Public')
        assert actor_id != target_id
        passed('real_fixture_two_accounts')
        settings = profile / 'account-connection.conf'
        settings.write_text(f'LumaLiveAccountConnection 1\nhost=127.0.0.1\nport={port}\n', encoding='utf-8')
        env['LUMALIVE_ACCOUNT_SETTINGS_PATH'] = str(settings)
        stage('starting_client')
        startup = subprocess.STARTUPINFO(); startup.dwFlags = subprocess.STARTF_USESHOWWINDOW; startup.wShowWindow = SW_HIDE
        process = subprocess.Popen([str(binary), '--account'], cwd=ROOT, env=env, stdout=log, stderr=log, startupinfo=startup)
        CLIENT_PID = process.pid
        def find():
            assert process.poll() is None, 'Owned client exited before account UI appeared'
            found = []
            @cb
            def visit(handle, _):
                if owned(handle) and u.GetDlgItem(handle, 129): found.append(handle)
                return True
            u.EnumWindows(visit, 0)
            return found[0] if found else None
        stage('finding_owned_window')
        window = wait(find)
        stage('finding_account_panel')
        panel = wait(lambda: u.FindWindowExW(window, None, 'LumaAccountPage', None))
        assert owned(window) and owned(panel)
        control = lambda ident: u.GetDlgItem(panel, ident)
        click = lambda ident: message(panel, 0x111, ident, 0)
        def select(index):
            message(control(2165), 0x14E, index)
            message(panel, 0x111, (1 << 16) | 2165)
        def done(expected):
            wait(lambda: u.IsWindowEnabled(control(2160)) and expected in text(control(2163)))
        def clear():
            assert target_id not in text(control(2164)) and 'Lookup Target Public' not in text(control(2164)), 'Old target leaked in detail'
        def window_size():
            rect = w.RECT()
            assert owned(window) and u.GetWindowRect(window, c.byref(rect)), 'Cannot measure owned workspace'
            return rect.right - rect.left, rect.bottom - rect.top
        def resize_lookup(case, query, notice):
            stage(case)
            original = window_size()
            before = tuple(text(control(i)) for i in (2120, 2163, 2164))
            assert before[0] == query and notice in before[1] and before[2], 'Lookup state missing before resize'
            samples = record.setdefault('resizes', {})[case] = []
            def resize(phase, size):
                assert owned(window) and u.SetWindowPos(window, None, 0, 0, *size,
                    SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE), 'Owned workspace resize failed'
                actual = window_size()
                # Keep the synthetic account data in memory. Only persist sizes and comparisons.
                sample = {'phase': phase, 'size': actual,
                          'visible': all(u.IsWindowVisible(control(i)) for i in (2120, 2163, 2164)),
                          'input_preserved': text(control(2120)) == before[0],
                          'notice_preserved': text(control(2163)) == before[1],
                          'detail_preserved': text(control(2164)) == before[2]}
                samples.append(sample)
                save()
                return actual
            width, height = original
            try:
                small = resize('smaller', (width - 96, height - 48))
                large = resize('larger', (width + 96, height + 48))
            finally:
                restored = resize('restored', original)
            # Windows may clamp the height to the monitor's work area.
            assert small[0] < original[0] < large[0] and restored == original, 'Workspace resize or restore not exercised'
            for sample in samples:
                for key in ('input_preserved', 'notice_preserved', 'detail_preserved', 'visible'):
                    assert sample[key], f"Lookup resize failed at {sample['phase']} ({key})"
            passed(case)
        stage('waiting_account_controls')
        wait(lambda: all(control(ident) for ident in (2100, 2120, 2121, 2160, 2161, 2163, 2164, 2165)))
        wait(lambda: u.IsWindowEnabled(control(2160)) and text(control(2160)) == 'Sign in')
        stage('submitting_sign_in')
        put(control(2120), 'lookup.ui.actor'); put(control(2121), 'lookup UI fixture password'); click(2160)
        stage('waiting_sign_in_reply')
        done('signed in')
        stage('waiting_profile_tab')
        wait(lambda: text(control(2100)) == 'Profile')
        # The panel completes login before Studio's next SyncAccount timer tick.
        # The client rejects Account commands until the workspace is ready.
        stage('showing_owned_workspace')
        assert owned(window)
        record['root_visible_before_show'] = bool(u.IsWindowVisible(window))
        u.ShowWindow(window, SW_SHOWNOACTIVATE)
        assert owned(window) and u.SetWindowPos(window, HWND_BOTTOM, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE), 'Could not place owned client behind other windows'
        wait(lambda: u.IsWindowVisible(window))
        stage('waiting_workspace_ready')
        wait(lambda: u.IsWindowVisible(u.GetDlgItem(window, 117)) and u.IsWindowVisible(u.GetDlgItem(window, 129)))
        stage('opening_account_panel')
        message(window, 0x111, 129)
        wait(lambda: u.IsWindowVisible(panel) and u.IsWindowVisible(control(2100)))
        assert 'User ID\r\n' + actor_id + '\r\n' in text(control(2164)), 'Unexpected signed-in profile'
        passed('actor_signed_in')
        stage('opening_lookup')
        click(2100); select(1)
        assert text(control(2160)) == 'Find user' and u.IsWindowVisible(control(2120))
        clear(); passed('find_user_entry')
        def lookup():
            put(control(2120), target_id); click(2160); done('User found')
            assert u.IsWindowVisible(control(2164)), 'Found result is not visible'
            detail = text(control(2164))
            assert target_id in detail and 'Lookup Target Public' in detail and 'No contact has been added' in detail
            for private in ('actor.lookup@example.invalid', 'target.lookup@example.invalid', 'Lookup Actor Private', actor_id):
                assert private not in detail, 'Search result exposed unrelated private profile'
        stage('looking_up_public_result'); lookup(); passed('lookup_public_result_only')
        resize_lookup('resize_preserves_public_result', target_id, 'User found')
        stage('editing_target')
        put(control(2120), 'missing-user-lookup-id'); clear(); passed('edit_clears_previous')
        stage('querying_missing_target')
        click(2160); done('User not found'); clear(); passed('missing_clears_previous')
        resize_lookup('resize_preserves_missing_notice', 'missing-user-lookup-id', 'User not found')
        stage('querying_invalid_target')
        lookup(); put(control(2120), ' ' + target_id); click(2160); done('visible ASCII'); clear()
        passed('invalid_id_clears_previous')
        stage('switching_section')
        lookup(); select(0); select(1); clear(); passed('switch_section_clears_previous')
        stage('hiding_panel')
        lookup()
        assert owned(panel) and u.IsWindowVisible(panel)
        u.ShowWindow(panel, SW_HIDE)
        wait(lambda: not u.IsWindowVisible(panel))
        clear()
        assert owned(panel)
        u.ShowWindow(panel, SW_SHOWNOACTIVATE)
        wait(lambda: u.IsWindowVisible(panel))
        clear(); passed('hide_clears_previous')
        stage('leaving_account_page')
        lookup()
        message(window, 0x111, 117)
        wait(lambda: not u.IsWindowVisible(panel))
        clear()
        message(window, 0x111, 129)
        wait(lambda: u.IsWindowVisible(panel))
        clear(); passed('navigation_clears_previous')
        stage('signing_out')
        lookup(); select(0); click(2161); done('signed out')
        stage('waiting_signed_out_entrance')
        wait(lambda: not u.IsWindowVisible(u.GetDlgItem(window, 117)) and u.IsWindowVisible(control(2120)))
        assert text(control(2100)) == 'Sign in'; clear()
        assert not u.IsWindowVisible(control(2164)), 'Signed-out UI still exposes detail'
        passed('sign_out_clears_previous')
        record['sha256_after'] = hashes()
        assert record['sha256_before'] == record['sha256_after'], 'UI inputs changed during run'
        record['status'] = 'passed'
    except BaseException as error:
        # Never persist raw fields, account identifiers, status text or fixture frames.
        record.update(status='failed', error_type=type(error).__name__,
                      error=str(error) if isinstance(error, AssertionError) else type(error).__name__)
        if isinstance(error, OSError):
            record['os_error'] = getattr(error, 'winerror', None) or error.errno
        if process and process.poll() is None and owned(window) and owned(panel):
            record['ui_state'] = {
                'root_visible': bool(u.IsWindowVisible(window)),
                'workspace_visible': bool(u.IsWindowVisible(u.GetDlgItem(window, 117))),
                'panel_visible': bool(u.IsWindowVisible(panel)),
                'primary_enabled': bool(u.IsWindowEnabled(u.GetDlgItem(panel, 2160))),
                'status_visible': bool(u.IsWindowVisible(u.GetDlgItem(panel, 2163))),
            }
        if isinstance(error, OSError) and (getattr(error, 'winerror', None) or error.errno) == 5:
            record['limitation'] = 'Windows permission denied; no WindowStation or clipboard workaround attempted'
    finally:
        if process is not None:
            if process.poll() is None and owned(window): u.PostMessageW(window, 0x10, 0, 0)
            try: process.wait(timeout=6)
            except subprocess.TimeoutExpired: process.terminate(); process.wait(timeout=6)
        if server is not None:
            if server.stdin: server.stdin.close()
            try: server.wait(timeout=6)
            except subprocess.TimeoutExpired: server.terminate(); server.wait(timeout=6)
            if server.stdout: server.stdout.close()
        log.close(); server_log.close()
        assert profile.resolve().parent == WORK.resolve() and profile.drive.lower() == 'd:', 'Profile cleanup escaped workspace'
        shutil.rmtree(profile)
        record.update(private_profile_removed=not profile.exists(), own_children_exited=all(p is None or p.poll() is not None for p in (process, server)),
                      elapsed_seconds=round(time.monotonic() - started, 3))
        save()
    print(json.dumps({key: record.get(key) for key in ('status', 'report_path', 'elapsed_seconds', 'private_profile_removed', 'own_children_exited', 'error')}), flush=True)
    return 0 if record['status'] == 'passed' else 1


if __name__ == '__main__':
    raise SystemExit(main())

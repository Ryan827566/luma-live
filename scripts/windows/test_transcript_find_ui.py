"""Verify the two real Studio transcript views with synthetic text and a private login."""
import argparse
import ctypes as c
from ctypes import wintypes as w
from datetime import datetime, timezone
import json
import os
from pathlib import Path
from select import select
import socket
import subprocess
import sys
import time
import uuid

import manage_account_service as jobs
import run_contact_pair as owned
from run_account_lookup_ui import hashes, remove_profile
import test_account_lookup_ui as ui
from workspace_auth_fixture import WorkspaceAuthFixture

SCRIPT = Path(__file__).resolve()
ROOT = SCRIPT.parents[2]
TIMEOUT = 110
PREFIX = owned.PREFIX + 'Transcript.'
u = ui.u
u.GetWindowLongW.argtypes = [w.HWND, c.c_int]
u.GetWindowLongW.restype = w.LONG
u.GetNextDlgTabItem.argtypes = [w.HWND, w.HWND, w.BOOL]
u.GetNextDlgTabItem.restype = w.HWND
u.GetClientRect.argtypes = [w.HWND, c.POINTER(w.RECT)]
u.GetClientRect.restype = w.BOOL
WM_COMMAND, WM_KEYDOWN = 0x111, 0x100
EM_GETSEL, EM_SETSEL, EM_FIRST, EM_POSFROMCHAR = 0xB0, 0xB1, 0xCE, 0xD6
TEXT, SESSION, HISTORY, SAVE_NOTICE = 4, 11, 12, 15
QUERY, PREVIOUS, NEXT, LATEST, FEEDBACK = range(51, 56)


def studio_window(process):
    assert process.poll() is None
    found = []

    @ui.cb
    def visit(hwnd, _):
        if ui.owned(hwnd) and u.GetDlgItem(hwnd, 127):
            found.append(hwnd)
        return True

    u.EnumWindows(visit, 0)
    assert len(found) <= 1
    return found[0] if found else None


def visible_panel(root):
    panel = None
    while panel := u.FindWindowExW(root, panel, 'LumaSessionAi', None):
        assert ui.owned(panel)
        if u.IsWindowVisible(panel):
            return panel


def rect(control):
    r = w.RECT()
    assert ui.owned(control) and u.GetWindowRect(control, c.byref(r))
    assert r.right > r.left and r.bottom > r.top
    return r


def exercise(root, panel, context, stage, zh):
    prefix = '匹配 ' if zh else 'Match '
    miss = '未找到匹配项' if zh else 'No matches'
    captions = '启用字幕' if zh else 'Start captions'

    def control(i):
        h = u.GetDlgItem(panel, i)
        assert ui.owned(h)
        return h

    def read(i):
        return ui.text(control(i))

    def click(i):
        h = control(i)
        assert u.IsWindowVisible(h) and u.IsWindowEnabled(h)
        ui.message(h, 0xF5)  # BM_CLICK

    def check_layout():
        order = (8, QUERY, PREVIOUS, NEXT, LATEST, TEXT, 14)
        for before, after in zip(order, order[1:]):
            assert u.GetNextDlgTabItem(panel, control(before), False) == control(after)
            assert u.GetNextDlgTabItem(panel, control(after), True) == control(before)
        bounds = rect(panel)
        controls = [rect(control(i)) for i in (FEEDBACK, QUERY, PREVIOUS, NEXT, LATEST, TEXT)]
        for i, r in enumerate(controls):
            assert bounds.left <= r.left < r.right <= bounds.right
            assert bounds.top <= r.top < r.bottom <= bounds.bottom
            for s in controls[:i]:
                assert r.right <= s.left or s.right <= r.left or r.bottom <= s.top or s.bottom <= r.top

    def units(text):
        return len(text.encode('utf-16-le')) // 2

    def selection():
        # The synthetic fixture fits in the two unsigned 16-bit EM_GETSEL fields.
        value = ui.message(edit, EM_GETSEL)
        return value & 65535, value >> 16 & 65535

    def selected(index):
        start = hits[index]
        assert selection() == (start, start + units(needle))
        assert read(FEEDBACK) == f'{prefix}{index + 1} / {len(hits)}'
        point = ui.message(edit, EM_POSFROMCHAR, start)
        bounds = w.RECT()
        assert u.GetClientRect(edit, c.byref(bounds))
        assert 0 <= c.c_short(point >> 16).value < bounds.bottom

    stage(context + '_controls')
    edit, entry = control(TEXT), control(QUERY)
    assert u.GetWindowLongW(edit, -16) & 0x0904 == 0x0904  # read-only, multiline, selection stays visible
    assert all(u.IsWindowVisible(control(i)) for i in (TEXT, QUERY, PREVIOUS, NEXT, LATEST, FEEDBACK))
    buttons = ['上一处', '下一处', '回到最新'] if zh else ['Previous', 'Next', 'Latest']
    assert [read(i) for i in (PREVIOUS, NEXT, LATEST)] == buttons
    assert not read(QUERY) and read(2) == captions
    heading = read(FEEDBACK)
    assert heading in (('会话记录', '会话记录与生成结果') if zh else
                       ('Transcript', 'Transcript and generated results'))
    check_layout()

    stage(context + '_synthetic_transcript')
    needle = 'echo中文'
    lines = [f'{context} {i:03}' for i in range(120)]
    for i, value in zip((1, 59, 114), ('Echo中文', 'ECHO中文', needle)):
        lines[i] += ' \U0001f310 ' + value
    data = '\r\n'.join(lines)
    hits = [units(data[:data.index(value)]) for value in ('Echo中文', 'ECHO中文', needle)]
    assert units(data) < 8192
    ui.put(edit, data)
    assert read(TEXT) == data
    ui.message(edit, EM_SETSEL, 0, 0)
    ui.put(entry, needle)
    stage(context + '_next_previous_wrap')
    for button, index in ((NEXT, 0), (NEXT, 1), (NEXT, 2), (NEXT, 0), (PREVIOUS, 2), (PREVIOUS, 1)):
        click(button)
        selected(index)

    stage(context + '_queued_enter')
    assert u.PostMessageW(entry, WM_KEYDOWN, 13, 1)
    ui.wait(lambda: selection()[0] == hits[2], timeout=4)
    selected(2)
    ui.message(entry, WM_KEYDOWN, 13, 1 << 30)  # repeated key
    selected(2)
    ui.message(entry, 0x10D)  # WM_IME_STARTCOMPOSITION
    try:
        ui.message(entry, WM_KEYDOWN, 13, 1)
        selected(2)
    finally:
        ui.message(entry, 0x10E)

    stage(context + '_miss_preserves_view')
    before = (selection(), ui.message(edit, EM_FIRST), read(SAVE_NOTICE))
    ui.put(entry, 'absent-query')
    assert read(FEEDBACK) == heading
    click(NEXT)
    assert read(FEEDBACK) == miss
    assert (selection(), ui.message(edit, EM_FIRST), read(SAVE_NOTICE)) == before
    stage(context + '_latest')
    click(LATEST)
    assert selection() == (units(data), units(data))
    assert ui.message(edit, EM_FIRST) > 0 and read(FEEDBACK) == heading
    assert read(TEXT) == data and read(2) == captions

    stage(context + '_reset_after_hit')
    ui.put(entry, needle)
    click(NEXT)
    selected(0)
    ui.message(edit, EM_SETSEL, 5, 9)
    assert selection() == (5, 9) and read(FEEDBACK) == heading
    click(NEXT)
    selected(0)
    click(LATEST)
    assert selection() == (units(data), units(data)) and read(FEEDBACK) == heading
    click(NEXT)
    selected(0)

    stage(context + '_text_replacement')
    ui.put(edit, 'aaaaa')
    assert read(FEEDBACK) == heading and read(QUERY) == needle
    click(NEXT)
    assert read(FEEDBACK) == miss
    ui.put(edit, 'aaaaaa')
    assert read(FEEDBACK) == heading and read(QUERY) == needle
    ui.put(entry, 'aa')
    ui.message(edit, EM_SETSEL, 0, 0)
    for button, index in ((NEXT, 0), (PREVIOUS, 2), (NEXT, 0), (NEXT, 1)):
        click(button)
        assert selection() == (2 * index, 2 * index + 2)
        assert read(FEEDBACK) == f'{prefix}{index + 1} / 3'

    stage(context + '_resize')
    ui.put(edit, data)
    ui.put(entry, needle)
    ui.message(edit, EM_SETSEL, 0, 0)
    click(NEXT)
    selected(0)
    current = rect(root)
    # A layout pass in the same workspace must keep the active search.
    assert u.SetWindowPos(root, None, 0, 0, current.right - current.left + 16, current.bottom - current.top,
                          ui.SWP_NOMOVE | ui.SWP_NOZORDER | ui.SWP_NOACTIVATE)
    assert read(QUERY) == needle and read(TEXT) == data
    selected(0)
    check_layout()
    stage(context + '_compact_counts')
    # Constrain only this test-owned child. The Studio window has a larger minimum.
    original, title = rect(panel), rect(control(FEEDBACK))
    compact_width = round(640 * (title.bottom - title.top) / 34)
    flags = ui.SWP_NOMOVE | ui.SWP_NOZORDER | ui.SWP_NOACTIVATE
    assert u.SetWindowPos(panel, None, 0, 0, compact_width, original.bottom - original.top, flags)
    selected(0)
    check_layout()
    ui.put(edit, '\r\n'.join(['x' * 50] * 2000))
    ui.put(entry, 'x')
    ui.message(edit, EM_SETSEL, 0, 0)
    click(PREVIOUS)
    assert read(FEEDBACK) == '100000 / 100000'
    check_layout()
    assert u.SetWindowPos(panel, None, 0, 0, original.right - original.left, original.bottom - original.top, flags)
    assert read(FEEDBACK) == f'{prefix}100000 / 100000'
    check_layout()
    ui.put(edit, data)
    ui.put(entry, needle)
    ui.message(edit, EM_SETSEL, 0, 0)
    click(NEXT)
    selected(0)
    stage(context + '_history_clears_query')
    click(HISTORY)
    assert all(not u.IsWindowVisible(control(i)) for i in (TEXT, QUERY, PREVIOUS, NEXT, LATEST, FEEDBACK))
    assert not read(QUERY) and not read(47) and read(FEEDBACK) == heading
    click(SESSION)
    assert not read(QUERY) and read(TEXT) == data and read(FEEDBACK) == heading
    assert selection() == (hits[0], hits[0] + units(needle))
    stage(context + '_history_clears_undo')
    # A deleted term must not be recoverable on returning to the session.
    ui.put(entry, needle)
    ui.message(entry, EM_SETSEL, 0, -1)
    ui.message(entry, 0x102, 8, 1)  # WM_CHAR / Backspace on this test edit only
    assert not read(QUERY) and ui.message(entry, 0xC6)  # EM_CANUNDO
    click(HISTORY)
    click(SESSION)
    assert not read(QUERY) and not ui.message(entry, 0xC6)
    ui.put(entry, needle)
    click(NEXT)
    selected(1)
    return data, heading


def driver(binary, work, job):
    if not job.startswith(PREFIX) or not owned.check_worker(job):
        return 2
    profile = Path(os.environ['TEMP']).resolve().parent
    assert profile == work / 'private'
    zh = os.environ['LUMALIVE_UI_LANGUAGE'] == 'zh-CN'
    report = dict(status='running', steps=[], in_owned_job=True, language=os.environ['LUMALIVE_UI_LANGUAGE'])

    def save():
        (work / 'driver.json').write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')

    def stage(name):
        report['steps'].append(name)
        save()

    fixture = process = None
    try:
        stage('isolated_login')
        with socket.socket() as probe:
            probe.bind(('127.0.0.1', 0))
            probe.listen(1)
            config = profile / 'account.conf'
            fixture = WorkspaceAuthFixture(binary, config)
            env = dict(os.environ, LUMALIVE_ACCOUNT_SETTINGS_PATH=str(config),
                       LUMALIVE_AI_GATEWAY_PORT=str(probe.getsockname()[1]))
            startup = subprocess.STARTUPINFO()
            startup.dwFlags = subprocess.STARTF_USESHOWWINDOW
            startup.wShowWindow = ui.SW_HIDE
            process = subprocess.Popen([str(binary), '--account'], cwd=ROOT, env=env, startupinfo=startup,
                                       stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            ui.CLIENT_PID = process.pid
            root = ui.wait(lambda: studio_window(process))
            fixture.login(root)
            assert ui.owned(root)
            u.ShowWindow(root, ui.SW_SHOWNOACTIVATE)
            assert u.SetWindowPos(root, ui.HWND_BOTTOM, 0, 0, 0, 0,
                                  ui.SWP_NOMOVE | ui.SWP_NOSIZE | ui.SWP_NOACTIVATE)
            ui.message(root, WM_COMMAND, 127)
            call = ui.wait(lambda: visible_panel(root))
            original, call_heading = exercise(root, call, 'call', stage, zh)
            stage('switch_to_meeting')
            ui.message(root, WM_COMMAND, 126)
            assert not u.IsWindowVisible(call) and not ui.text(u.GetDlgItem(call, QUERY))
            assert ui.text(u.GetDlgItem(call, FEEDBACK)) == call_heading
            ui.message(root, WM_COMMAND, 127)
            meeting = ui.wait(lambda: visible_panel(root))
            assert meeting != call and ui.text(u.GetDlgItem(meeting, TEXT)) != original
            _, meeting_heading = exercise(root, meeting, 'meeting', stage, zh)
            stage('switch_back_to_call')
            ui.message(root, WM_COMMAND, 117)
            assert not u.IsWindowVisible(meeting) and not ui.text(u.GetDlgItem(meeting, QUERY))
            assert ui.text(u.GetDlgItem(meeting, FEEDBACK)) == meeting_heading
            ui.message(root, WM_COMMAND, 127)
            assert visible_panel(root) == call and ui.text(u.GetDlgItem(call, TEXT)) == original
            assert not ui.text(u.GetDlgItem(call, QUERY)) and ui.text(u.GetDlgItem(call, FEEDBACK)) == call_heading
            stage('close_without_capture')
            ui.message(root, WM_COMMAND, 117)
            inactive = (['开启摄像头', '开启麦克风', '共享主屏幕'] if zh else
                        ['Start camera', 'Start microphone', 'Share screen'])
            assert [ui.text(u.GetDlgItem(root, i)) for i in (101, 102, 124)] == inactive
            assert ui.owned(root) and u.PostMessageW(root, 0x10, 0, 0)
            assert process.wait(timeout=10) == 0
            assert not select([probe], [], [], .2)[0]
            fixture.close()
            assert fixture.process.returncode == 0
            report['status'] = 'passed'
    except Exception as error:
        report.update(status='failed', error_type=type(error).__name__)
        tb = error.__traceback__
        while tb:
            if Path(tb.tb_frame.f_code.co_filename).resolve() == SCRIPT:
                report['line'] = tb.tb_lineno
            tb = tb.tb_next
    finally:
        if process is not None and process.poll() is None:
            process.terminate()
            process.wait(timeout=5)
        if fixture:
            fixture.close()
        report['children_exited'] = ((process is None or process.poll() is not None) and
                                     (fixture is None or fixture.process.poll() is not None))
        save()
    return int(report['status'] != 'passed')


def run(binary, work, language):
    work.mkdir(parents=True, exist_ok=False)
    source = ROOT / 'LumaLive/client/ui/studio-preview'
    inputs = [SCRIPT, binary, binary.with_name('luma_account_ui_fixture.exe'),
              SCRIPT.with_name('workspace_auth_fixture.py'), SCRIPT.with_name('run_account_lookup_ui.py'),
              Path(ui.__file__), Path(owned.__file__), Path(jobs.__file__),
              source / 'include/TranscriptView.hpp', source / 'include/AiPanel.hpp',
              source / 'src/StudioPreview.cpp', source / 'src/MeetingPreview.cpp']
    start = time.monotonic()
    result = dict(status='failed', started_utc=datetime.now(timezone.utc).isoformat(), language=language,
                  timeout_seconds=TIMEOUT, job_empty=False, private_profile_removed=False)
    profile = work / 'private'
    try:
        result['sha256_before'] = hashes(inputs)
        env = owned.private_env(profile)
        env['LUMALIVE_UI_LANGUAGE'] = language
        name = PREFIX + uuid.uuid4().hex
        cmd = [sys.executable, '-B', str(SCRIPT), str(binary), '--evidence-dir', str(work), '--worker', name]
        with subprocess.Popen(cmd, cwd=ROOT, env=env, stdin=subprocess.PIPE, stdout=subprocess.DEVNULL,
                              stderr=subprocess.DEVNULL, creationflags=subprocess.CREATE_NO_WINDOW) as child:
            job = jobs.child_job(child, name)
            try:
                child.communicate(owned.PERMIT, timeout=TIMEOUT)
                result['exit_code'] = child.returncode
            finally:
                try:
                    jobs.terminate_startup(job, child, timeout=10)
                    result['job_empty'] = True
                finally:
                    jobs.kernel.CloseHandle(job)
        result['sha256_after'] = hashes(inputs)
        report = json.loads((work / 'driver.json').read_text(encoding='utf-8'))
        assert result['sha256_before'] == result['sha256_after']
        assert result['exit_code'] == 0 and report['status'] == 'passed'
        assert report['language'] == language
        assert report['children_exited'] and report['in_owned_job']
        result.update(status='passed', steps=len(report['steps']))
    except Exception as error:
        result['error_type'] = type(error).__name__
    finally:
        try:
            remove_profile(profile, work)
            result['private_profile_removed'] = True
        except Exception as error:
            result.update(status='failed', cleanup_error=type(error).__name__)
        result['elapsed_seconds'] = round(time.monotonic() - start, 3)
        (work / 'summary.json').write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
    print(result['status'], work)
    return int(result['status'] != 'passed')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('binary', type=Path)
    parser.add_argument('--evidence-dir', type=Path, required=True, help='New folder on D')
    parser.add_argument('--language', choices=('en-US', 'zh-CN'), default='en-US')
    parser.add_argument('--worker', help=argparse.SUPPRESS)
    args = parser.parse_args()
    binary, work = args.binary.resolve(), args.evidence_dir.resolve()
    if not __debug__ or sys.version_info < (3, 12):
        parser.error('Use Python 3.12 or later with assertions enabled')
    if any(p.drive.lower() != 'd:' for p in (binary, work, ROOT)) or binary.name.lower() != 'luma_studio.exe':
        parser.error('Project, luma_studio.exe and evidence must reside on D')
    if args.worker:
        return driver(binary, work, args.worker)
    return run(binary, work, args.language)


if __name__ == '__main__':
    raise SystemExit(main())

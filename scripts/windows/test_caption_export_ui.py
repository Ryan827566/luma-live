"""Check WebVTT via the real offline launcher and empty Studio call/meeting sessions."""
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
import test_transcript_find_ui as transcript
from workspace_auth_fixture import WorkspaceAuthFixture

SCRIPT = Path(__file__).resolve()
ROOT = SCRIPT.parents[2]
BIN = ROOT / 'output/rtc-config-20261029/Release'
STUDIO = BIN / 'luma_studio.exe'
SAMPLE = BIN / 'luma_transcript_panel_tests.exe'
LAUNCHER = SCRIPT.with_name('Try-Caption-Export.cmd')
SAMPLE_COMMAND = SCRIPT.with_name('Try-Transcript-Find.cmd')
PREFIX = owned.PREFIX + 'CaptionExport.'
TIMEOUT = 110
OPEN, FOLDER, EXPORT, CANCEL, NOTICE = range(56, 61)
WM_COMMAND = 0x111
u, k = ui.u, jobs.kernel
k.OpenProcess.argtypes = [w.DWORD, w.BOOL, w.DWORD]
k.OpenProcess.restype = w.HANDLE
k.QueryFullProcessImageNameW.argtypes = [w.HANDLE, w.DWORD, w.LPWSTR, c.POINTER(w.DWORD)]
k.QueryFullProcessImageNameW.restype = w.BOOL


def sample_window(job, launcher):
    """Validate the grandchild's image and job before touching its controls."""
    assert launcher.poll() is None
    hwnd = None
    while hwnd := u.FindWindowExW(None, hwnd, 'LumaTranscriptHost', None):
        pid = w.DWORD()
        if not u.GetWindowThreadProcessId(hwnd, c.byref(pid)):
            continue
        handle = k.OpenProcess(0x1000, False, pid.value)
        if not handle:
            continue
        try:
            member = w.BOOL()
            if not k.IsProcessInJob(handle, job, c.byref(member)) or not member.value:
                continue
            path, count = c.create_unicode_buffer(32768), w.DWORD(32768)
            assert k.QueryFullProcessImageNameW(handle, 0, path, c.byref(count))
            assert Path(path.value).resolve() == SAMPLE
            ui.CLIENT_PID = pid.value
            if ui.owned(hwnd) and u.IsWindowVisible(hwnd):
                return hwnd
        finally:
            k.CloseHandle(handle)


def check_vtt(path):
    # A fixed independent oracle for the three synthetic 48 kHz blocks.
    contents = path.read_bytes().decode('utf-8', errors='strict')
    expected = [
        'WEBVTT',
        '00:00:00.000 --> 00:00:05.000\r\n[小林] 发布计划 &lt;A&gt; &amp; B\r\nLaunch plan',
        '00:00:05.000 --> 00:00:10.000\r\n[小林] 检查双向字幕\r\nCheck both directions',
        '00:00:10.000 --> 00:00:15.000\r\n[小林] 明天见\r\nSee you tomorrow',
    ]
    assert contents == '\r\n\r\n'.join(expected) + '\r\n\r\n'


class CaptionPanel:
    def __init__(self, root):
        self.panel = ui.wait(lambda: transcript.visible_panel(root))

    def control(self, i):
        handle = u.GetDlgItem(self.panel, i)
        assert ui.owned(handle)
        return handle

    def visible(self, i):
        return bool(u.IsWindowVisible(self.control(i)))

    def click(self, i):
        h = self.control(i)
        assert self.visible(i) and u.IsWindowEnabled(h)
        ui.message(h, 0xF5)  # BM_CLICK

    def notice(self):
        assert self.visible(NOTICE)
        return ui.text(self.control(NOTICE))

    def choose(self, path):
        assert path.drive.lower() == 'd:' and path.resolve() == path
        target = self.control(FOLDER)
        assert self.visible(FOLDER) and u.IsWindowEnabled(target)
        ui.put(target, str(path))
        assert ui.text(target) == str(path)

    def open_form(self):
        assert ui.text(self.control(OPEN)) == 'Export VTT'
        self.click(OPEN)
        ui.wait(lambda: self.visible(FOLDER))
        assert all(self.visible(i) for i in (EXPORT, CANCEL, NOTICE))
        assert [ui.text(self.control(i)) for i in (EXPORT, CANCEL)] == ['Export', 'Cancel']
        hint = self.notice().lower()
        assert '.vtt' in hint and 'plain text' in hint and 'call' in hint
        assert u.GetWindowLongW(self.control(NOTICE), -16) & 0x0800  # ES_READONLY
        order = (4, FOLDER, EXPORT, CANCEL, NOTICE)
        for a, b in zip(order, order[1:]):
            assert u.GetNextDlgTabItem(self.panel, self.control(a), False) == self.control(b)
            assert u.GetNextDlgTabItem(self.panel, self.control(b), True) == self.control(a)

    def export(self, folder):
        self.choose(folder)
        self.click(EXPORT)
        ui.wait(lambda: self.visible(OPEN) and not self.visible(FOLDER))
        lines = self.notice().splitlines()
        assert len(lines) == 2 and lines[0] == 'Captions exported.'
        saved = Path(lines[1])
        assert saved.parent == folder / 'call' and saved.suffix.lower() == '.vtt'
        assert saved.resolve() == saved and saved.is_file()
        check_vtt(saved)
        return saved


def sample(job, work, profile, report, stage):
    stage('launch_sample_cmd')
    command = [str(Path(os.environ['SystemRoot']) / 'System32/cmd.exe'), '/d', '/c',
               str(LAUNCHER.relative_to(ROOT))]
    launcher = subprocess.Popen(command, cwd=ROOT, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                                stderr=subprocess.DEVNULL, creationflags=subprocess.CREATE_NO_WINDOW)
    window = ui.wait(lambda: sample_window(job, launcher))
    panel = CaptionPanel(window)
    assert not u.IsWindowEnabled(panel.control(2)) and not u.IsWindowEnabled(panel.control(12))
    stage('plain_text_notice_and_cancel')
    panel.open_form()
    cancelled = work / 'cancelled'
    panel.choose(cancelled)
    panel.click(CANCEL)
    ui.wait(lambda: panel.visible(OPEN) and not panel.visible(FOLDER))
    assert not cancelled.exists()

    stage('blocked_folder_preserves_file')
    blocked = profile / 'blocked'
    blocked.write_bytes(b'keep')
    panel.open_form()
    panel.choose(blocked / 'nested')
    panel.click(EXPORT)
    ui.wait(lambda: panel.visible(FOLDER) and u.IsWindowEnabled(panel.control(EXPORT))
            and 'Export failed' in panel.notice())
    assert str(blocked) not in panel.notice() and blocked.read_bytes() == b'keep'

    stage('retry_bilingual_vtt')
    folder = work / '字幕 export'
    first = panel.export(folder)
    before = first.stat()
    stage('second_export_does_not_replace_first')
    panel.open_form()
    second = panel.export(folder)
    after = first.stat()
    assert first != second and not first.samefile(second)
    assert before.st_ino == after.st_ino and before.st_mtime_ns == after.st_mtime_ns
    assert first.read_bytes() == second.read_bytes()
    assert set((folder / 'call').iterdir()) == {first, second}
    report['outputs'] = hashes([first, second])
    stage('close_sample')
    assert ui.owned(window) and u.PostMessageW(window, 0x10, 0, 0)
    assert launcher.wait(timeout=10) == 0
    assert not cancelled.exists() and blocked.read_bytes() == b'keep'


def empty_studio(profile, stage):
    stage('private_studio_login')
    config = profile / 'account.conf'
    fixture = WorkspaceAuthFixture(STUDIO, config)
    try:
        startup = subprocess.STARTUPINFO()
        startup.dwFlags = subprocess.STARTF_USESHOWWINDOW
        startup.wShowWindow = ui.SW_HIDE
        process = subprocess.Popen([str(STUDIO), '--account'], cwd=ROOT, startupinfo=startup,
                                   env=dict(os.environ, LUMALIVE_ACCOUNT_SETTINGS_PATH=str(config)),
                                   stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        ui.CLIENT_PID = process.pid
        root = ui.wait(lambda: transcript.studio_window(process))
        fixture.login(root)
        assert ui.owned(root)
        u.ShowWindow(root, ui.SW_SHOWNOACTIVATE)
        assert u.SetWindowPos(root, ui.HWND_BOTTOM, 0, 0, 0, 0,
                              ui.SWP_NOMOVE | ui.SWP_NOSIZE | ui.SWP_NOACTIVATE)
        seen = set()
        for name, nav in (('call', 117), ('meeting', 126)):
            stage('empty_' + name)
            ui.message(root, WM_COMMAND, nav)
            ui.message(root, WM_COMMAND, 127)
            panel = CaptionPanel(root)
            assert panel.panel not in seen
            seen.add(panel.panel)
            assert ui.text(panel.control(2)) == 'Start captions'
            panel.click(OPEN)
            ui.wait(lambda: panel.visible(NOTICE))
            assert panel.notice() == 'No captions to export.'
            assert panel.visible(OPEN) and not any(panel.visible(i) for i in (FOLDER, EXPORT, CANCEL))
            assert ui.text(panel.control(2)) == 'Start captions'
        stage('close_studio')
        ui.message(root, WM_COMMAND, 117)
        assert [ui.text(u.GetDlgItem(root, i)) for i in (101, 102, 124)] == [
            'Start camera', 'Start microphone', 'Share screen']
        assert ui.owned(root) and u.PostMessageW(root, 0x10, 0, 0)
        assert process.wait(timeout=10) == 0
    finally:
        fixture.close()
    assert fixture.process.returncode == 0


def driver(work, job_name):
    if not job_name.startswith(PREFIX) or not owned.check_worker(job_name):
        return 2
    profile = Path(os.environ['TEMP']).resolve().parent
    assert profile == work / 'private'
    job = k.OpenJobObjectW(4, False, job_name)
    assert job
    report = dict(status='running', steps=[], in_owned_job=True)

    def save():
        (work / 'driver.json').write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')

    def stage(name):
        report['steps'].append(name)
        save()

    try:
        with socket.socket() as probe:
            probe.bind(('127.0.0.1', 0))
            probe.listen(1)
            os.environ['LUMALIVE_AI_GATEWAY_PORT'] = str(probe.getsockname()[1])
            sample(job, work, profile, report, stage)
            empty_studio(profile, stage)
            stage('no_extra_outputs_or_gateway_connections')
            assert not select([probe], [], [], .2)[0]
            assert hashes(list(work.rglob('*.vtt'))) == report['outputs']
            report['status'] = 'passed'
    except Exception as error:
        report.update(status='failed', error_type=type(error).__name__)
        tb = error.__traceback__
        while tb:
            if Path(tb.tb_frame.f_code.co_filename).resolve() == SCRIPT:
                report['line'] = tb.tb_lineno
            tb = tb.tb_next
    finally:
        k.CloseHandle(job)
        save()
    return int(report['status'] != 'passed')


def run(work):
    work.mkdir(parents=True, exist_ok=False)
    source = ROOT / 'LumaLive/client/ui/studio-preview'
    inputs = [SCRIPT, LAUNCHER, SAMPLE_COMMAND, SAMPLE, STUDIO, BIN / 'luma_account_ui_fixture.exe',
              SCRIPT.with_name('workspace_auth_fixture.py'), SCRIPT.with_name('run_account_lookup_ui.py'),
              Path(ui.__file__), Path(owned.__file__), Path(jobs.__file__), Path(transcript.__file__),
              source / 'tests/TranscriptPanelTests.cpp', source / 'include/AiPanel.hpp',
              source / 'include/SessionAi.hpp', source / 'include/CaptionFile.hpp',
              source / 'include/CaptionExport.hpp', source / 'include/SessionArchive.hpp',
              source / 'src/StudioPreview.cpp', source / 'src/MeetingPreview.cpp']
    start = time.monotonic()
    result = dict(status='failed', started_utc=datetime.now(timezone.utc).isoformat(),
                  timeout_seconds=TIMEOUT, job_empty=False, private_profile_removed=False)
    profile = work / 'private'
    try:
        result['sha256_before'] = hashes(inputs)
        env = owned.private_env(profile)
        name = PREFIX + uuid.uuid4().hex
        cmd = [sys.executable, '-B', str(SCRIPT), '--evidence-dir', str(work), '--worker', name]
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
                    k.CloseHandle(job)
        result['sha256_after'] = hashes(inputs)
        report = json.loads((work / 'driver.json').read_text(encoding='utf-8'))
        assert result['sha256_before'] == result['sha256_after']
        assert result['exit_code'] == 0 and report['status'] == 'passed' and report['in_owned_job']
        assert len(report['outputs']) == 2 and hashes(list(work.rglob('*.vtt'))) == report['outputs']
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
    parser.add_argument('--evidence-dir', type=Path, required=True, help='New folder under project output')
    parser.add_argument('--worker', help=argparse.SUPPRESS)
    args = parser.parse_args()
    work = args.evidence_dir.resolve()
    if not __debug__ or sys.version_info < (3, 12):
        parser.error('Use Python 3.12 or later with assertions enabled')
    if ROOT.drive.lower() != 'd:' or not work.is_relative_to(ROOT / 'output'):
        parser.error('Use the project output directory on D')
    if args.worker:
        return driver(work, args.worker)
    return run(work)


if __name__ == '__main__':
    raise SystemExit(main())

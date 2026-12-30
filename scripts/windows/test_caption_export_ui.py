"""Check WebVTT and SubRip via both offline launchers and empty Studio sessions."""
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
LAUNCHERS = {'call': SCRIPT.with_name('Try-Caption-Export.cmd'),
             'meeting': SCRIPT.with_name('Try-Meeting-Captions.cmd')}
SAMPLE_COMMAND = SCRIPT.with_name('Try-Transcript-Find.cmd')
PREFIX = owned.PREFIX + 'CaptionExport.'
TIMEOUT = 110
HISTORY_FOLDER, HISTORY_LABEL = 43, 46
DEFAULT_CAPTION_FOLDER = r'D:\LumaLive\Subtitles'
OPEN, FOLDER, EXPORT, CANCEL, NOTICE, SRT = range(56, 62)
BM_GETCHECK = 0xF0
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


def check_captions(path, context, srt):
    # The meeting speakers overlap: preserve the two 0-5 s cues in input order.
    first = '00:00:00.000 --> 00:00:05.000'
    second = '00:00:05.000 --> 00:00:10.000'
    third = '00:00:10.000 --> 00:00:15.000'
    if context == 'call':
        plan = '发布计划 ＜A＞ ＆ B' if srt else '发布计划 &lt;A&gt; &amp; B'
        cues = [(first, '[小林] ' + plan, 'Launch plan'),
                (second, '[小林] 检查双向字幕', 'Check both directions'),
                (third, '[小林] 明天见', 'See you tomorrow')]
    else:
        assert context == 'meeting'
        cues = [(first, '[小林] 讨论预算', 'Discuss the budget'),
                (first, '[Alex] 预算已确认', 'Budget confirmed'),
                (second, '[小林] 明天见', 'See you tomorrow')]
    expected = [] if srt else ['WEBVTT', '']
    for index, (times, original, translation) in enumerate(cues, 1):
        if srt:
            expected.append(str(index))
            times = times.replace('.', ',')
        expected.extend((times, original, translation, ''))
    # Exact UTF-8 bytes also check BOM absence, CRLF, cue separators and final blank line.
    assert path.read_bytes() == ('\r\n'.join(expected) + '\r\n').encode('utf-8')


def caption_hashes(work):
    return hashes(p for p in work.rglob('*') if p.suffix.lower() in ('.vtt', '.srt'))


class CaptionPanel:
    def __init__(self, root, context, work):
        self.panel = ui.wait(lambda: transcript.visible_panel(root))
        self.context = context
        self.work = work

    def control(self, i):
        handle = u.GetDlgItem(self.panel, i)
        assert ui.owned(handle)
        return handle

    def visible(self, i):
        return bool(u.IsWindowVisible(self.control(i)))

    def click(self, i):
        h = self.control(i)
        assert self.visible(i) and u.IsWindowEnabled(h)
        if i == EXPORT:
            # Never submit the displayed default or a path outside this run.
            target = Path(ui.text(self.control(FOLDER)))
            assert self.work in target.parents and target.resolve() == target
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

    def check_format(self, srt):
        assert ui.message(self.control(SRT), BM_GETCHECK) == int(srt)
        hint = self.notice().lower()
        assert 'plain text' in hint and self.context in hint
        assert ('.srt' if srt else '.vtt') in hint and ('.vtt' if srt else '.srt') not in hint

    def open_captions(self):
        assert ui.text(self.control(OPEN)) == 'Export captions'
        self.click(OPEN)

    def open_form(self, srt=False):
        self.open_captions()
        ui.wait(lambda: self.visible(FOLDER))
        assert all(self.visible(i) for i in (EXPORT, CANCEL, SRT, NOTICE))
        assert [ui.text(self.control(i)) for i in (EXPORT, CANCEL, SRT)] == ['Export', 'Cancel', 'SRT']
        assert transcript.rect(self.control(SRT)).right <= transcript.rect(self.control(NOTICE)).left
        assert u.GetWindowLongW(self.control(NOTICE), -16) & 0x0800  # ES_READONLY
        order = (4, FOLDER, EXPORT, CANCEL, SRT, NOTICE)
        for a, b in zip(order, order[1:]):
            assert u.GetNextDlgTabItem(self.panel, self.control(a), False) == self.control(b)
            assert u.GetNextDlgTabItem(self.panel, self.control(b), True) == self.control(a)
        self.check_format(False)
        if srt:
            self.click(SRT)
            self.check_format(True)

    def export(self, folder, srt):
        self.choose(folder)
        assert ui.message(self.control(SRT), BM_GETCHECK) == int(srt)
        self.click(EXPORT)
        # Layout updates the controls sequentially. The timer can expose OPEN
        # before it hides SRT, so wait for the entire confirmation row to close.
        ui.wait(lambda: self.visible(OPEN) and self.visible(NOTICE)
                and not any(self.visible(i) for i in (FOLDER, EXPORT, CANCEL, SRT)))
        lines = self.notice().splitlines()
        assert len(lines) == 2 and lines[0] == 'Captions exported.'
        saved = Path(lines[1])
        assert saved.parent == folder / self.context and saved.suffix == ('.srt' if srt else '.vtt')
        assert saved.resolve() == saved and saved.is_file()
        check_captions(saved, self.context, srt)
        return saved


def sample(job, work, profile, report, stage, context):
    stage(context + '_launch_sample_cmd')
    command = [str(Path(os.environ['SystemRoot']) / 'System32/cmd.exe'), '/d', '/c',
               str(LAUNCHERS[context].relative_to(ROOT))]
    launcher = subprocess.Popen(command, cwd=ROOT, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                                stderr=subprocess.DEVNULL, creationflags=subprocess.CREATE_NO_WINDOW)
    window = ui.wait(lambda: sample_window(job, launcher))
    panel = CaptionPanel(window, context, work)
    assert not u.IsWindowEnabled(panel.control(2)) and not u.IsWindowEnabled(panel.control(12))
    stage(context + '_toggle_notice_and_cancel')
    panel.open_form(srt=True)
    assert ui.text(panel.control(FOLDER)) == DEFAULT_CAPTION_FOLDER
    cancelled = work / ('cancelled-' + context)
    panel.choose(cancelled)
    for checked in (False, True):
        panel.click(SRT)
        panel.check_format(checked)
        assert ui.text(panel.control(FOLDER)) == str(cancelled)
    panel.click(CANCEL)
    ui.wait(lambda: panel.visible(OPEN) and not panel.visible(FOLDER))
    assert not panel.visible(SRT) and not cancelled.exists()
    assert ui.text(panel.control(FOLDER)) == DEFAULT_CAPTION_FOLDER

    folder = work / '字幕 export'
    blocked = profile / ('blocked-' + context)
    blocked.write_bytes(b'keep')
    for srt in (False, True):
        prefix = context + ('_srt_' if srt else '_vtt_')
        stage(prefix + 'blocked_folder_preserves_file_and_format')
        panel.open_form(srt)
        panel.choose(blocked / 'nested')
        panel.click(EXPORT)
        ui.wait(lambda: panel.visible(FOLDER) and u.IsWindowEnabled(panel.control(EXPORT))
                and 'Export failed' in panel.notice())
        assert str(blocked) not in panel.notice() and blocked.read_bytes() == b'keep'
        assert ui.message(panel.control(SRT), BM_GETCHECK) == int(srt)

        stage(prefix + 'retry_bilingual')
        first = panel.export(folder, srt)
        before = first.stat()
        stage(prefix + 'repeat_without_overwrite')
        panel.open_form(srt)
        second = panel.export(folder, srt)
        after = first.stat()
        assert first != second and not first.samefile(second)
        assert before.st_ino == after.st_ino and before.st_mtime_ns == after.st_mtime_ns
        assert first.read_bytes() == second.read_bytes()
        report['outputs'].update(hashes([first, second]))
        assert caption_hashes(work) == report['outputs']
    assert {str(p) for p in (folder / context).iterdir()} == {
        path for path in report['outputs'] if Path(path).parent == folder / context}
    stage(context + '_close_sample')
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
            panel = CaptionPanel(root, name, profile.parent)
            assert panel.panel not in seen
            seen.add(panel.panel)
            assert ui.text(panel.control(2)) == 'Start captions'
            assert ui.text(panel.control(FOLDER)) == DEFAULT_CAPTION_FOLDER
            panel.open_captions()
            ui.wait(lambda: panel.visible(NOTICE))
            assert panel.notice() == 'No captions to export.'
            assert panel.visible(OPEN) and not any(panel.visible(i) for i in (FOLDER, EXPORT, CANCEL, SRT))
            assert ui.text(panel.control(2)) == 'Start captions'
            stage(name + '_history_export_defaults')
            panel.click(transcript.HISTORY)
            ui.wait(lambda: panel.visible(HISTORY_FOLDER) and panel.visible(HISTORY_LABEL))
            assert ui.text(panel.control(HISTORY_FOLDER)) == r'D:\LumaLive\Exports'
            assert ui.text(panel.control(HISTORY_LABEL)) == 'Export folder · Markdown'
            panel.click(transcript.SESSION)
            ui.wait(lambda: panel.visible(OPEN) and not panel.visible(HISTORY_FOLDER))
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
    report = dict(status='running', steps=[], outputs={}, in_owned_job=True)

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
            for context in LAUNCHERS:
                sample(job, work, profile, report, stage, context)
            empty_studio(profile, stage)
            stage('no_extra_outputs_or_gateway_connections')
            assert not select([probe], [], [], .2)[0]
            assert caption_hashes(work) == report['outputs']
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
    inputs = [SCRIPT, *LAUNCHERS.values(), SAMPLE_COMMAND, SAMPLE, STUDIO, BIN / 'luma_account_ui_fixture.exe',
              SCRIPT.with_name('workspace_auth_fixture.py'), SCRIPT.with_name('run_account_lookup_ui.py'),
              Path(ui.__file__), Path(owned.__file__), Path(jobs.__file__), Path(transcript.__file__),
              source / 'tests/TranscriptPanelTests.cpp', source / 'include/AiPanel.hpp',
              source / 'include/SessionAi.hpp', source / 'include/CaptionFile.hpp',
              source / 'include/CaptionExport.hpp', source / 'include/SessionArchive.hpp',
              source / 'include/SessionExportFolders.hpp',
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
        assert len(report['outputs']) == 8 and caption_hashes(work) == report['outputs']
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

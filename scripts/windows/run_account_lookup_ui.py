"""Run the account lookup UI test with its local fixture in a private Windows Job (Python 3.12+)."""
import argparse
import ctypes
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time
import uuid

import manage_account_service as ownership


SCRIPT = Path(__file__).resolve()
ROOT = SCRIPT.parents[2]
DRIVER = SCRIPT.with_name('test_account_lookup_ui.py')
DEFAULT_WORK = ROOT / 'output/codex-work/user-lookup-ui'
TIMEOUT = 240
PERMIT = b'LumaLive account lookup UI 1\n'
JOB_PREFIX = 'Local\\LumaLive.LookupUI.'
EXPECTED = (
    'real_fixture_two_accounts', 'actor_signed_in', 'find_user_entry', 'lookup_public_result_only',
    'resize_preserves_public_result', 'edit_clears_previous', 'missing_clears_previous',
    'resize_preserves_missing_notice', 'invalid_id_clears_previous', 'switch_section_clears_previous',
    'hide_clears_previous', 'navigation_clears_previous', 'sign_out_clears_previous',
)


class CheckFailed(Exception):
    """Only fixed, non-sensitive diagnostics go into the summary."""


def require(condition, message):
    if not condition:
        raise CheckFailed(message)


def worker(job_name, binary, work):
    if not job_name.startswith(JOB_PREFIX) or sys.stdin.buffer.readline(64) != PERMIT:
        return 2
    kernel = ownership.kernel
    handle = kernel.OpenJobObjectW(4, False, job_name)
    if not handle:
        return 2
    try:
        member = ownership.w.BOOL()
        if not kernel.IsProcessInJob(kernel.GetCurrentProcess(), handle, ctypes.byref(member)) or not member.value:
            return 2
    finally:
        kernel.CloseHandle(handle)
    # The controller's timeout covers this worker, the driver, the fixture and the client.
    return subprocess.run([sys.executable, '-B', str(DRIVER), str(binary), '--evidence-dir', str(work)],
                          cwd=ROOT, stdin=subprocess.DEVNULL, creationflags=subprocess.CREATE_NO_WINDOW).returncode


def run_owned(binary, work, profile, result):
    for name in ('Local', 'Roaming', 'Temp', 'Cache'):
        (profile / name).mkdir()
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith(('LUMALIVE_', 'OPENAI_', 'ANTHROPIC_'))}
    env.update(TEMP=str(profile / 'Temp'), TMP=str(profile / 'Temp'), LOCALAPPDATA=str(profile / 'Local'),
               APPDATA=str(profile / 'Roaming'), XDG_CACHE_HOME=str(profile / 'Cache'), PYTHONDONTWRITEBYTECODE='1')
    job_name = JOB_PREFIX + uuid.uuid4().hex
    command = [sys.executable, '-B', str(SCRIPT), str(binary), '--evidence-dir', str(work), '--owned-job', job_name]
    process = job = None
    try:
        process = subprocess.Popen(command, cwd=ROOT, env=env, stdin=subprocess.PIPE, stdout=subprocess.DEVNULL,
                                   stderr=subprocess.DEVNULL, creationflags=subprocess.CREATE_NO_WINDOW)
        job = ownership.child_job(process, job_name)
        process.communicate(PERMIT, timeout=TIMEOUT)
        result['driver_exit_code'] = process.returncode
    finally:
        if job:
            try:
                ownership.terminate_startup(job, process, timeout=10)
                result['owned_job_empty'] = True
            finally:
                ownership.kernel.CloseHandle(job)
        elif process is not None and process.poll() is None:
            # No permit was sent before assignment, so there can be no descendants.
            process.kill()
            process.wait(timeout=10)
        if process is not None:
            process.stdin.close()


def hashes(paths):
    values = {}
    for path in paths:
        require(path.resolve().drive.lower() == 'd:' and path.is_file(), 'Missing input or input outside D')
        with path.open('rb') as stream:
            values[str(path)] = hashlib.file_digest(stream, 'sha256').hexdigest()
    return values


def validate(report, work, result, driver_inputs):
    require(report.get('status') == 'passed' and result['driver_exit_code'] == 0, 'UI driver failed')
    require(report.get('checks') == [dict(name=name, status='passed') for name in EXPECTED],
            'Missing, unexpected or failed UI checks')
    for key in ('in_root_owned_job', 'own_children_exited', 'private_profile_removed'):
        require(report.get(key) is True, 'Missing driver confirmation for ' + key)
    require(result['owned_job_empty'], 'Job cleanup unconfirmed')
    require(not driver_profile(report, work).exists(), 'Driver profile still exists')
    before = report.get('sha256_before')
    require(before and before == report.get('sha256_after'), 'Driver inputs changed')
    require(result['sha256_before'] == result['sha256_after'], 'Runner inputs changed')
    require(before == {str(path): result['sha256_before'][str(path)] for path in driver_inputs},
            'Driver hashes do not match the tested inputs')
    require((work / 'ui-fixture.stderr.log').stat().st_size == 0, 'Fixture reported errors')
    result.update(checks=EXPECTED, check_count=len(EXPECTED),
                  own_children_exited=True, in_root_owned_job=True)


def driver_profile(report, work):
    path = Path(report['private_profile'])
    require(path.parent == work and re.fullmatch(r'ui-private-[0-9a-f]{32}', path.name),
            'Unexpected UI profile path')
    return path


def remove_profile(path, work):
    require(path.parent == work and path.resolve() == path and path.drive.lower() == 'd:' and
            not path.is_symlink() and not path.is_junction(), 'Unsafe profile cleanup path')
    if path.exists():
        shutil.rmtree(path)
    require(not path.exists(), 'Profile cleanup incomplete')


def run(binary, work):
    started = time.monotonic()
    fixture = binary.parent / 'luma_account_ui_fixture.exe'
    profile = work / ('runner-private-' + uuid.uuid4().hex)
    driver_report = work / 'ui-driver.json'
    result = dict(status='failed', binary=str(binary), fixture=str(fixture), report_path=str(driver_report),
                  timeout_seconds=TIMEOUT, timed_out=False, owned_job_empty=False, private_profile_removed=False)
    created = False
    report = {}
    try:
        require(__debug__, 'Run Python without optimization so the UI assertions are active')
        require(binary.is_file(), 'Client executable missing')
        require(fixture.is_file(), 'Expected luma_account_ui_fixture.exe beside the client')
        source = ROOT / 'LumaLive/client/ui/studio-preview/src'
        driver_inputs = (binary, fixture, DRIVER, source / 'AccountPanel.cpp', source / 'StudioPreview.cpp')
        inputs = (*driver_inputs, SCRIPT, Path(ownership.__file__).resolve())
        result['sha256_before'] = hashes(inputs)
        profile.mkdir()
        created = True
        run_owned(binary, work, profile, result)
        result['sha256_after'] = hashes(inputs)
        require(driver_report.is_file(), 'UI driver did not produce ui-driver.json')
        report = json.loads(driver_report.read_text(encoding='utf-8'))
        validate(report, work, result, driver_inputs)
        result['status'] = 'passed'
    except BaseException as error:
        result['error_type'] = type(error).__name__
        if isinstance(error, subprocess.TimeoutExpired):
            result.update(error='UI test timed out', timed_out=True)
        elif isinstance(error, CheckFailed):
            result['error'] = str(error)
        else:
            result['error'] = 'UI run or evidence validation interrupted'
    finally:
        try:
            if created:
                remove_profile(profile, work)
            if result['owned_job_empty'] and driver_report.is_file():
                # On timeout, only remove the exact profile recorded by this run's driver.
                if not report:
                    report = json.loads(driver_report.read_text(encoding='utf-8'))
                remove_profile(driver_profile(report, work), work)
            require(not any(work.glob('ui-private-*')), 'Driver profile cleanup unconfirmed')
            result['private_profile_removed'] = True
        except BaseException as error:
            result.update(status='failed', cleanup_error=type(error).__name__)
        result['elapsed_seconds'] = round(time.monotonic() - started, 3)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('binary', type=Path, help='luma_studio.exe with luma_account_ui_fixture.exe beside it')
    parser.add_argument('--evidence-dir', type=Path, help='New or empty directory on D')
    parser.add_argument('--owned-job', help=argparse.SUPPRESS)
    args = parser.parse_args()
    if sys.version_info < (3, 12):
        parser.error('Python 3.12 or later is required')
    binary = args.binary.resolve()
    work = (args.evidence_dir or DEFAULT_WORK / ('ui-run-' + uuid.uuid4().hex)).resolve()
    if ROOT.drive.lower() != 'd:' or work.drive.lower() != 'd:':
        parser.error('Project and evidence must be on D')
    if args.owned_job:
        return worker(args.owned_job, binary, work)
    try:
        work.mkdir(parents=True, exist_ok=True)
        if any(work.iterdir()):
            parser.error('Evidence directory is not empty. Choose a new directory to preserve earlier results.')
        summary = work / 'summary.json'
        with summary.open('x', encoding='utf-8') as output:
            result = run(binary, work)
            json.dump(result, output, indent=2)
            output.write('\n')
    except OSError as error:
        parser.error('Cannot create or write evidence on D (' + type(error).__name__ + ')')
    print(json.dumps(dict(status=result['status'], summary=str(summary), checks=result.get('check_count', 0),
                          error=result.get('error') or result.get('cleanup_error'))))
    return 0 if result['status'] == 'passed' else 1


if __name__ == '__main__':
    raise SystemExit(main())

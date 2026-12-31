"""Render native meeting layouts and verify controls without a PowerShell dependency."""
import os
from pathlib import Path
import subprocess
import sys
from meeting_ui_fixture import MeetingUiFixture

binary = Path(sys.argv[1]).resolve()
results = binary / "ui-checks"
results.mkdir(parents=True, exist_ok=True)
env = {k: v for k, v in os.environ.items() if not k.startswith("LUMALIVE_MEETING_")}
startup = subprocess.STARTUPINFO()
startup.dwFlags = subprocess.STARTF_USESHOWWINDOW
startup.wShowWindow = 0

def render(name, fixture=None):
    path = results / (name + ".bmp")
    env["LUMALIVE_MEETING_RENDER_PATH"] = str(path)
    if path.exists():
        path.unlink()
    if fixture is not None:
        env["LUMALIVE_MEETING_TEST_SERVER"] = fixture.server
    subprocess.run([str(binary / "luma_meeting_render_tests.exe")],
                   env=env, startupinfo=startup, check=True, timeout=20)
    assert path.is_file() and path.stat().st_size > 54, "Render missing"
    print("PASS:", name, flush=True)

for dpi in (96, 144, 192):
    env["LUMALIVE_MEETING_RENDER_DPI"] = str(dpi)
    render("idle-" + str(dpi))

fixture = MeetingUiFixture(binary / "luma_meeting_ui_fixture.exe", results, startupinfo=startup)
try:
    env.update(LUMALIVE_MEETING_RENDER_DPI="96",
               LUMALIVE_MEETING_TEST_ROOM="ui-review",
               LUMALIVE_MEETING_TEST_IDENTITY="review-host",
               LUMALIVE_MEETING_TEST_ACTION="create",
               LUMALIVE_MEETING_TEST_CONTROLS="1")
    render("joined-controls", fixture)
    fixture.wait_for_end(timeout=5)
finally:
    fixture.close()
print("PASS: three-member controls and 100/150/200 percent diagnostic renders")

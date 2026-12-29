"""Exercise packaged Windows launchers using only a synthetic Python entry point."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


HERE = Path(__file__).resolve().parent
TEMP = HERE.parents[1] / "output" / "codex-temp"
START = "Start-LumaLive.cmd"
CHECK = "Check-LumaLive.cmd"

# This script cannot launch a client, load deployment details or contact a service.
STUB = """
import os, sys
from pathlib import Path
root = Path.cwd()
assert sys.dont_write_bytecode
assert sys.argv[1:] == (['--check'] if os.environ['EXPECT_CHECK'] == '1' else [])
profile = root / 'profile'
assert Path(os.environ['TEMP']) == Path(os.environ['TMP']) == profile / 'temp'
if os.environ.get('LUMA_LOCAL_REUSE_ONLY') == '1':
    profile = root / 'isolated'
for var, name in [('LOCALAPPDATA', 'Local'), ('APPDATA', 'Roaming')]:
    assert Path(os.environ[var]) == profile / name
    assert (profile / name).is_dir()
print('STUB_OK')
sys.exit(int(os.environ.get('STUB_EXIT', 0)))
"""


@unittest.skipUnless(os.name == "nt" and TEMP.resolve().drive.upper() == "D:", "Windows D: required")
class LocalBundleCmdTests(unittest.TestCase):
    def setUp(self):
        TEMP.mkdir(parents=True, exist_ok=True)
        temp = tempfile.TemporaryDirectory(prefix="本机 启动 & (!)", dir=TEMP)
        self.root = Path(temp.name).resolve()
        self.assertEqual(self.root.parent, TEMP.resolve())
        self.addCleanup(temp.cleanup)
        for name in (START, CHECK):
            shutil.copyfile(HERE / name.replace(".cmd", "-Local.cmd"), self.root / name)
        self.env = {k: os.environ[k] for k in ("SystemRoot", "ComSpec", "PATH")}
        self.env.update(TEMP=str(TEMP), TMP=str(TEMP), EXPECT_CHECK="1", LUMALIVE_START_NONINTERACTIVE="1")
        self.runtime = self.root / "ai-service/runtime"
        self.scripts = self.root / "scripts/windows"

    def add_stub(self):
        self.runtime.mkdir(parents=True)
        self.scripts.mkdir(parents=True)
        # Copy the test interpreter only, with an isolated standard library path.
        base = Path(sys.base_prefix)
        stem = "python%d%d" % sys.version_info[:2]
        for filename in ("python.exe", stem + ".dll"):
            shutil.copyfile(base / filename, self.runtime / filename)
        for filename in ("python314.dll", "python314.zip", "python314._pth"):
            (self.runtime / filename).touch()
        (self.runtime / (stem + "._pth")).write_text(str(base / "Lib") + "\n", encoding="utf-8")
        for name in ("bootstrap_local_postgres", "manage_account_service", "local_bundle_database"):
            (self.scripts / (name + ".py")).touch()
        (self.scripts / "run_local_client.py").write_text(STUB, encoding="utf-8")

    def invoke(self, command=CHECK, code=0, **env):
        result = subprocess.run([self.env["ComSpec"], "/d", "/v:on", "/c", command],
                                cwd=self.root, env={**self.env, **env}, input=b"x", timeout=10,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.assertEqual(result.returncode, code, result.stdout)
        return result.stdout

    def test_missing_start_and_runtime(self):
        self.assertIn(b"python.exe", self.invoke(code=2))
        (self.root / START).unlink()
        self.assertIn(b"[LL-002] Missing Start-LumaLive.cmd", self.invoke(code=2))

    def test_missing_script_and_bad_argument(self):
        self.add_stub()
        (self.scripts / "run_local_client.py").unlink()
        self.assertIn(b"run_local_client.py", self.invoke(code=2))
        self.assertIn(b"[LL-900]", self.invoke(START + " --chek", 2))

    def test_temp_or_profile_path_blocked(self):
        self.add_stub()
        profile = self.root / "profile"
        profile.mkdir()
        for part in ("temp", "Local", "Roaming"):
            with self.subTest(part=part):
                path = profile / part
                path.touch()
                self.assertIn(b"[LL-102]", self.invoke(code=2))
                path.unlink()

    def test_check_and_start_in_isolated_profile(self):
        self.add_stub()
        self.assertIn(b"STUB_OK", self.invoke())
        self.assertIn(b"STUB_OK", self.invoke(START + " --check"))
        self.assertIn(b"STUB_OK", self.invoke(START, EXPECT_CHECK="0"))
        isolated = self.root / "isolated"
        for name in ("Local", "Roaming"):
            (isolated / name).mkdir(parents=True)
        self.assertIn(b"STUB_OK", self.invoke(LUMA_LOCAL_REUSE_ONLY="1",
                      LOCALAPPDATA=str(isolated / "Local"), APPDATA=str(isolated / "Roaming")))

    def test_pause_once_interactively_and_forward_failure(self):
        self.add_stub()
        prompt = self.invoke("pause").strip()
        self.assertTrue(prompt)
        self.assertNotIn(prompt, self.invoke(code=17, STUB_EXIT="17", ERRORLEVEL="0", CD="invalid"))
        del self.env["LUMALIVE_START_NONINTERACTIVE"]
        self.assertNotIn(prompt, self.invoke(CI="1"))
        self.assertEqual(self.invoke().count(prompt), 1)
        self.assertEqual(self.invoke(code=17, STUB_EXIT="17").count(prompt), 1)


if __name__ == "__main__":
    unittest.main()

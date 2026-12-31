"""Check the meeting fixture handshake without launching a UI or a listener."""
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import Mock, patch

from meeting_ui_fixture import MeetingUiFixture, parse_ready


READY = b"READY: 127.0.0.1:53421 / ui-review [loopback]\r\n"


class ReadyTests(unittest.TestCase):
    def test_complete_loopback_line(self):
        self.assertEqual(parse_ready(READY), "127.0.0.1:53421")
        for port in (1, 65535):
            line = f"READY: 127.0.0.1:{port} / ui-review [loopback]\n"
            self.assertEqual(parse_ready(line.encode("ascii")), f"127.0.0.1:{port}")

    def test_reject_legacy_remote_malformed_and_ambiguous_output(self):
        invalid = [
            READY.replace(b" [loopback]", b""),
            READY.replace(b"127.0.0.1", b"0.0.0.0"),
            READY.replace(b"127.0.0.1", b"127.0.0.2"),
            READY.replace(b"ui-review", b"other"),
            READY.rstrip(), b"error: " + READY, READY + READY, READY + b"noise",
        ]
        for port in (b"0", b"01", b"-1", b"+1", b"65536", b"100000", b"1a", b"\xff"):
            invalid.append(READY.replace(b"53421", port))
        for line in invalid:
            with self.subTest(line=line), self.assertRaises(ValueError):
                parse_ready(line)


class FixtureTests(unittest.TestCase):
    def setUp(self):
        tmp = Path(__file__).resolve().parents[2] / "output" / "codex-temp"
        tmp.mkdir(parents=True, exist_ok=True)
        directory = tempfile.TemporaryDirectory(dir=tmp)
        self.addCleanup(directory.cleanup)
        self.logs = Path(directory.name)
        self.child = Mock()
        self.child.poll.return_value = None
        self.output = READY

        def launch(command, **options):
            self.assertEqual(command, ["fixture.exe"])
            self.assertNotEqual(options.get("stderr"), subprocess.STDOUT)
            options["stdout"].write(self.output)
            self.log = Path(options["stdout"].name)
            return self.child

        patcher = patch("meeting_ui_fixture.subprocess.Popen", side_effect=launch)
        patcher.start()
        self.addCleanup(patcher.stop)

    def start(self, **kwargs):
        return MeetingUiFixture("fixture.exe", self.logs, **kwargs)

    def test_waits_for_complete_line_and_ignores_stale_logs(self):
        (self.logs / "fixture.log").write_bytes(READY.replace(b"53421", b"1234"))
        self.output = READY[:-1]
        with patch("meeting_ui_fixture.time.sleep", side_effect=lambda _: self.log.write_bytes(READY)) as sleep:
            fixture = self.start()
        sleep.assert_called_once()
        self.assertEqual(fixture.server, "127.0.0.1:53421")
        self.child.wait.return_value = 0
        fixture.wait_for_end(timeout=8)
        self.child.wait.assert_called_once_with(timeout=8)
        self.child.poll.return_value = 0
        with self.assertRaisesRegex(RuntimeError, "exited early"):
            _ = fixture.server
        fixture.close()
        self.child.kill.assert_not_called()

    def test_disjoint_logs(self):
        first = self.start()
        self.output = READY.replace(b"53421", b"54321")
        second = self.start()
        self.assertNotEqual(first.log_path, second.log_path)
        self.assertEqual(first.log_path.read_bytes(), READY)
        self.assertEqual(second.server, "127.0.0.1:54321")
        first.close()
        second.close()

    def test_bad_output_kills_and_reaps(self):
        self.output = b"READY: 0.0.0.0:54321 / ui-review [loopback]\n"
        with self.assertRaisesRegex(RuntimeError, "Invalid loopback"):
            self.start()
        self.child.kill.assert_called_once()
        self.child.wait.assert_called_once_with(timeout=5)

    def test_timeout_kills_and_reaps(self):
        self.output = b"READY: "
        with self.assertRaises(TimeoutError):
            self.start(timeout=.01)
        self.child.kill.assert_called_once()
        self.child.wait.assert_called_once_with(timeout=5)

    def test_exit_during_ready_is_rejected_even_with_valid_output(self):
        self.child.poll.side_effect = [None, 0, 0]
        with self.assertRaisesRegex(RuntimeError, "exited early"):
            self.start()
        self.child.kill.assert_not_called()

    def test_nonzero_exit_is_failure(self):
        fixture = self.start()
        self.child.wait.return_value = 1
        self.child.poll.return_value = 1
        with self.assertRaisesRegex(RuntimeError, "fixture failed"):
            fixture.wait_for_end(timeout=5)
        fixture.close()
        self.child.kill.assert_not_called()


if __name__ == "__main__":
    unittest.main()

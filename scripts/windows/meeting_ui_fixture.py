"""Own a meeting fixture and use only its live, loopback-only listener."""
from pathlib import Path
import re
import subprocess
import time
import uuid


def parse_ready(line):
    # Legacy binaries announced a fixed listener on all interfaces. Reject
    # their output even when it names 127.0.0.1.
    match = re.fullmatch(
        rb"READY: 127\.0\.0\.1:([1-9][0-9]{0,4}) / ui-review \[loopback\]\r?\n",
        line,
    )
    if not match or int(match[1]) > 65535:
        raise ValueError("Invalid loopback meeting fixture READY line")
    return "127.0.0.1:" + match[1].decode("ascii")


class MeetingUiFixture:
    def __init__(self, executable, log_dir, *, startupinfo=None, timeout=5):
        log_dir = Path(log_dir)
        log_dir.mkdir(parents=True, exist_ok=True)
        self.log_path = log_dir / f"meeting-fixture-{uuid.uuid4().hex}.log"
        # Only this child's stdout may supply READY. Diagnostics go to the
        # driver's stderr, and parallel runs never share a log.
        with self.log_path.open("xb") as log:
            self.process = subprocess.Popen([str(executable)], startupinfo=startupinfo,
                                            stdin=subprocess.DEVNULL, stdout=log)
        try:
            self._server = self._wait_ready(timeout)
        except BaseException:
            self.close()
            raise

    def _wait_ready(self, timeout):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            self.require_running()
            with self.log_path.open("rb") as log:
                line = log.read(128)
            if b"\n" in line or len(line) == 128:
                try:
                    server = parse_ready(line)
                except ValueError as error:
                    raise RuntimeError(f"{error}; see {self.log_path}") from error
                self.require_running()
                return server
            time.sleep(.05)
        raise TimeoutError(f"Meeting fixture READY timed out; see {self.log_path}")

    def require_running(self):
        code = self.process.poll()
        if code is not None:
            raise RuntimeError(f"Meeting fixture exited early ({code}); see {self.log_path}")

    @property
    def server(self):
        self.require_running()
        return self._server

    def wait_for_end(self, timeout):
        code = self.process.wait(timeout=timeout)
        if code != 0:
            raise RuntimeError(f"Meeting fixture failed ({code}); see {self.log_path}")

    def close(self):
        if self.process.poll() is None:
            self.process.kill()
            self.process.wait(timeout=5)

#!/usr/bin/env python3
"""tsan_smoke.py — TSan-aware S5 smoke runner (bead arlobot-pry.6).

smoke_wdt_reset in sim_smoke.py sends the sim's stdout/stderr to DEVNULL
and tears it down with terminate()/kill(), so a ThreadSanitizer report
would be silently lost and the exit status never inspected. This runner
re-runs the same S5 scenario (ARLO_SIM_STALL_AFTER_MS hang -> FAULT
(wdt_reset) -> link severed -> rebooted HELLO/IDLE) with the four extra
gates the TSan leg needs:

  1. the sim's stdout+stderr are captured (merged into one pipe — TSan
     writes reports to stderr; merging avoids two-pipe deadlock),
  2. the scenario reaches HELLO_ACK — which also proves the TSan runtime
     initialized, since a startup FATAL kills the sim before it listens,
  3. all existing S5 assertions pass (FAULT wdt_reset masks, link
     severed, rebooted HELLO_ACK + IDLE) — the scenario completed,
  4. no captured line pairs "ThreadSanitizer" with WARNING or FATAL,
  5. the sim exits 0 via the SIGTERM clean-shutdown path (bead
     arlobot-pry.3), not via kill().

test binaries (test_wdt, test_wdt_seam) can be passed with --test: each
is run to completion with an exit-code check and the same
no-ThreadSanitizer-line scan over its captured output.

usage: tsan_smoke.py /path/to/arlobot_sim [--test /path/to/test_binary]...
       tsan_smoke.py --self-test   # check the assertion helpers only

Exit status: 0 all checks passed, 1 a check failed, 2 bad usage.
"""
from __future__ import annotations

import os
import signal
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
# Imports must follow the path insert above.
import sim_smoke as sm
from arlobot.gen import codec

STARTUP_TIMEOUT_S = 10.0   # sim boot + TSan runtime init
FAULT_WAIT_S = 5.0         # same budget as smoke_wdt_reset
SHUTDOWN_TIMEOUT_S = 10.0  # SIGTERM -> exit 0 (generous under TSan)
TEST_TIMEOUT_S = 120.0     # per --test binary

# A TSan report line pairs the tool name with WARNING ("==pid==WARNING:
# ThreadSanitizer: data race ...") or FATAL ("FATAL: ThreadSanitizer:
# encountered an incompatible memory layout"); order varies by message,
# so check both substrings per line instead of one anchored pattern.
_TSAN_MARK = "ThreadSanitizer"


def tsan_problem_lines(lines: list[str]) -> list[str]:
    """Lines that indicate a TSan report or runtime abort (bead AC 3)."""
    return [ln for ln in lines
            if _TSAN_MARK in ln and ("WARNING" in ln or "FATAL" in ln)]


class CapturedSim:
    """arlobot_sim with stdout+stderr merged into one captured pipe.

    A daemon thread drains the pipe into a line list so the pipe never
    fills up and blocks the sim (TSan reports can be large), and so the
    scenario code can read the transcript at any time.
    """

    def __init__(self, binary: str, port: int, nvm_path: str,
                 env_extra: dict[str, str] | None = None) -> None:
        env = dict(os.environ)
        if env_extra:
            env.update(env_extra)
        self.proc = subprocess.Popen(
            [binary, "--tcp", f"127.0.0.1:{port}", "--nvm-file", nvm_path],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env,
        )
        self._lines: list[str] = []
        self._lock = threading.Lock()
        self._eof = threading.Event()
        threading.Thread(target=self._pump, daemon=True).start()

    def _pump(self) -> None:
        for raw in self.proc.stdout:
            with self._lock:
                self._lines.append(raw.decode("utf-8", "replace").rstrip("\r\n"))
        self._eof.set()

    def lines(self) -> list[str]:
        with self._lock:
            return list(self._lines)

    def text(self) -> str:
        return "\n".join(self.lines())

    def tail(self, n: int = 10) -> str:
        return " | ".join(self.lines()[-n:])

    def wait_for(self, needle: str, timeout: float) -> bool:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if any(needle in ln for ln in self.lines()):
                return True
            if self._eof.is_set():
                break
            time.sleep(0.01)
        return any(needle in ln for ln in self.lines())

    def wait_eof(self, timeout: float) -> bool:
        return self._eof.wait(timeout)

    def kill(self) -> None:
        """Safety-net teardown; the scenario's own path is SIGTERM."""
        if self.proc.poll() is None:
            self.proc.kill()
            self.proc.wait()


def _expect_hello_ack(sock, buf: bytearray, label: str,
                      problems: list[str], seq: int) -> None:
    """Send HELLO and require HELLO_ACK (bead AC: startup/completion gate)."""
    hello = codec.hello_encode(codec.HelloFields(
        major=sm.PROTOCOL_MAJOR, minor=0, host_id="tsan-s5-smoke!!!"))
    try:
        sock.sendall(codec.frame_encode(int(codec.MsgId.HELLO), seq, hello))
        fr = sm.read_frame(sock, buf)
    except (OSError, RuntimeError, ValueError) as exc:
        problems.append(f"{label}: HELLO exchange failed before HELLO_ACK: {exc!r}")
        return
    if fr.msg_id != int(codec.MsgId.HELLO_ACK):
        problems.append(f"{label}: expected HELLO_ACK, got msg_id {fr.msg_id}")


def _sigterm_problems(sim: CapturedSim) -> list[str]:
    """Bead AC 4: exit status 0 via the SIGTERM clean-shutdown path."""
    problems: list[str] = []
    if sim.proc.poll() is not None:
        return [(f"sim exited early with code {sim.proc.returncode} before the "
                 "SIGTERM completion check")]
    sim.proc.send_signal(signal.SIGTERM)
    try:
        rc = sim.proc.wait(timeout=SHUTDOWN_TIMEOUT_S)
    except subprocess.TimeoutExpired:
        return [(f"sim did not exit within {SHUTDOWN_TIMEOUT_S}s of SIGTERM — "
                 "clean-shutdown path (arlobot-pry.3) broken")]
    if rc != 0:
        problems.append(f"sim exited with code {rc} after SIGTERM (expected 0 "
                        "via the clean-shutdown path)")
    if not sim.wait_eof(2.0):
        problems.append("captured stream did not reach EOF after the sim exited")
    if "shutdown signal received" not in sim.text():
        problems.append("captured output lacks the 'shutdown signal received' "
                        "marker — the SIGTERM handler did not run")
    return problems


def s5_sanitizer_run(binary: str, nvm_path: str | None = None) -> list[str]:
    """Run S5 with all TSan-leg gates; returns problems (empty = pass)."""
    problems: list[str] = []
    port = sm.free_port()
    ctx = tempfile.TemporaryDirectory(prefix="tsan-s5-")
    sim: CapturedSim | None = None
    try:
        sim = CapturedSim(binary, port,
                          nvm_path or str(Path(ctx.name) / "nvm.bin"),
                          env_extra={"ARLO_SIM_STALL_AFTER_MS": "400"})
        # Startup gate: the boot banner proves the process (and, in a TSan
        # build, the TSan runtime) got far enough to listen.
        if not sim.wait_for("listening on", STARTUP_TIMEOUT_S):
            problems.append(f"startup: sim never printed 'listening on' within "
                            f"{STARTUP_TIMEOUT_S}s (early death — TSan runtime "
                            f"FATAL?); captured: {sim.tail()!r}")
        else:
            try:
                sock = sm.sim_connect(sim.proc, port)
            except (OSError, RuntimeError) as exc:
                problems.append(f"startup: cannot connect to reach HELLO_ACK: {exc!r}")
                sock = None
            if sock is not None:
                try:
                    _expect_hello_ack(sock, bytearray(), "startup", problems, 1)

                    # S5: injected hang -> FAULT frame with wdt_reset
                    # (mask bit 1 -> 0x0002) active+latched.
                    fault = None
                    end = time.monotonic() + FAULT_WAIT_S
                    buf = bytearray()
                    while fault is None and time.monotonic() < end:
                        fr = sm.read_frame(sock, buf)
                        if fr.msg_id == int(codec.MsgId.FAULT):
                            fault = codec.fault_decode(fr.body)
                    if fault is None:
                        problems.append("S5: no FAULT frame after the injected "
                                        "superloop hang")
                    elif not (fault.active_mask & 0x0002
                              and fault.latched_mask & 0x0002):
                        problems.append(f"S5: FAULT masks {fault.active_mask:#06x}/"
                                        f"{fault.latched_mask:#06x} lack wdt_reset "
                                        "(0x0002)")

                    # A reset severs the link.
                    try:
                        if sock.recv(4096):
                            problems.append("S5: sim kept the link open after the reset")
                    except OSError:
                        pass  # a reset RST counts as severing too

                    # The "rebooted" sim stays up in boot state: fresh HELLO
                    # gets HELLO_ACK and STATUS reports IDLE.
                    if sim.proc.poll() is not None:
                        problems.append(f"S5: sim exited after the reset (code "
                                        f"{sim.proc.returncode}) — the rebooted "
                                        "sim must keep listening")
                    else:
                        sock.close()
                        try:
                            sock2 = sm.sim_connect(sim.proc, port)
                        except (OSError, RuntimeError) as exc:
                            problems.append(f"S5: reconnect after the simulated "
                                            f"reset failed: {exc!r}")
                            sock2 = None
                        if sock2 is not None:
                            buf2 = bytearray()
                            _expect_hello_ack(sock2, buf2, "reboot", problems, 2)
                            st = sm.next_status(sock2, buf2, 2.0)
                            if st is None or st.mode != int(codec.Mode.IDLE):
                                problems.append(f"S5: rebooted sim not IDLE: {st}")
                            sock2.close()
                except (OSError, RuntimeError, ValueError) as exc:
                    problems.append(f"S5: scenario aborted mid-stream: {exc!r}")
                finally:
                    sock.close()

        problems.extend(_sigterm_problems(sim))
        for ln in tsan_problem_lines(sim.lines()):
            problems.append(f"sanitizer output on captured stream: {ln}")
        if problems:
            problems.append(f"captured sim output: {sim.tail(20)!r}")
    finally:
        if sim is not None:
            sim.kill()
        ctx.cleanup()
    return problems


def run_test_binary(path: str) -> list[str]:
    """Run a unit-test binary to completion: exit code + TSan-line scan."""
    problems: list[str] = []
    try:
        cp = subprocess.run([path], check=False, capture_output=True,
                            text=True, timeout=TEST_TIMEOUT_S)
    except subprocess.TimeoutExpired:
        return [f"{path}: timed out after {TEST_TIMEOUT_S}s"]
    except OSError as exc:
        return [f"{path}: could not run: {exc!r}"]
    if cp.returncode != 0:
        problems.append(f"{path}: exit status {cp.returncode}")
    for ln in tsan_problem_lines((cp.stdout + cp.stderr).splitlines()):
        problems.append(f"{path}: sanitizer output: {ln}")
    return problems


def self_test() -> list[str]:
    """Check the assertion helpers against synthetic failures (bead evidence b)."""
    problems: list[str] = []

    # tsan_problem_lines: catches both report forms, no false positives.
    for ln in ["==42==WARNING: ThreadSanitizer: data race at 0x7f00",
               ("FATAL: ThreadSanitizer: encountered an incompatible memory "
                "layout but was unable to disable ASLR")]:
        if not tsan_problem_lines([ln]):
            problems.append(f"self-test: tsan_problem_lines missed: {ln}")
    for ln in ["arlobot_sim: listening on 127.0.0.1:5000",
               "arlobot_sim: simulated reset to boot state (boot cause 2)",
               "10/10 tests passed"]:
        if tsan_problem_lines([ln]):
            problems.append(f"self-test: tsan_problem_lines false positive: {ln}")

    with tempfile.TemporaryDirectory(prefix="tsan-self-") as tmp:
        def fake(name: str, body: str) -> str:
            p = Path(tmp) / name
            p.write_text("#!/usr/bin/env python3\n" + body)
            p.chmod(0o755)
            return str(p)

        # A sim that prints the banner then dies: no HELLO_ACK reachable.
        early = fake("early_death.py", """
import sys
sys.stderr.write("arlobot_sim: listening on %s\\n" % sys.argv[sys.argv.index("--tcp") + 1])
sys.stderr.flush()
sys.exit(1)
""")
        probs = s5_sanitizer_run(early)
        if not any("HELLO_ACK" in p for p in probs):
            problems.append(f"self-test: early-death sim did not trip the "
                            f"HELLO_ACK gate: {probs}")
        if not any("exited early" in p for p in probs):
            problems.append("self-test: early-death sim did not trip the "
                            "exit-status gate")

        # A sim killed by a TSan startup FATAL: gate must flag the line.
        fatal = fake("tsan_fatal.py", """
import sys
sys.stderr.write("FATAL: ThreadSanitizer: encountered an incompatible memory "
                 "layout but was unable to disable ASLR\\n")
sys.exit(66)
""")
        probs = s5_sanitizer_run(fatal)
        if not any("sanitizer output" in p for p in probs):
            problems.append(f"self-test: injected TSan FATAL line not flagged: {probs}")

        # A test binary exiting nonzero, and one printing a fake report.
        bad_rc = fake("bad_rc.py", "import sys; sys.exit(3)\n")
        probs = run_test_binary(bad_rc)
        if not any("exit status 3" in p for p in probs):
            problems.append(f"self-test: nonzero test exit not flagged: {probs}")
        bad_tsan = fake("bad_tsan.py", """
import sys
sys.stderr.write("==7==WARNING: ThreadSanitizer: data race at 0x1\\n")
""")
        probs = run_test_binary(bad_tsan)
        if not any("sanitizer output" in p for p in probs):
            problems.append(f"self-test: fake TSan WARNING in test output not "
                            f"flagged: {probs}")
    return problems


def main() -> int:
    args = sys.argv[1:]
    if args == ["--self-test"]:
        problems = self_test()
        if problems:
            for p in problems:
                print(f"FAIL: {p}", file=sys.stderr)
            return 1
        print("tsan_smoke: self-test PASS (helper checks only)")
        return 0

    binary: str | None = None
    tests: list[str] = []
    i = 0
    while i < len(args):
        if args[i] == "--test" and i + 1 < len(args):
            tests.append(str(Path(args[i + 1]).resolve()))
            i += 2
        elif binary is None:
            binary = str(Path(args[i]).resolve())
            i += 1
        else:
            print(f"usage: {sys.argv[0]} /path/to/arlobot_sim "
                  "[--test /path/to/test_binary]... | --self-test",
                  file=sys.stderr)
            return 2
    if binary is None:
        print(f"usage: {sys.argv[0]} /path/to/arlobot_sim "
              "[--test /path/to/test_binary]... | --self-test",
              file=sys.stderr)
        return 2

    problems = s5_sanitizer_run(binary)
    for t in tests:
        problems.extend(run_test_binary(t))

    if problems:
        for p in problems:
            print(f"FAIL: {p}", file=sys.stderr)
        return 1
    checked = "S5 (captured output, HELLO_ACK gates, FAULT wdt_reset, link " \
              "severed, reboot HELLO/IDLE, SIGTERM exit 0, no TSan lines)"
    if tests:
        checked += f" + {len(tests)} test binaries (exit codes, no TSan lines)"
    print(f"tsan_smoke: PASS — {checked}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""End-to-end tests for speedtestd against the loopback mock node."""

import argparse
import json
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import urllib.request

# Repository root and the mock server script used by each scenario.
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MOCK = os.path.join(ROOT, "tests", "mock_node.py")
# Set by --verbose; adds --verbose to every daemon command.
VERBOSE = False


# Raised when an integration assertion fails.
class Failure(Exception):
    pass


# Raises Failure when the condition is false.
def check(condition, message):
    if not condition:
        raise Failure(message)


# Starts mock_node.py and waits for its port file.
def start_mock(extra=()):
    work = tempfile.mkdtemp(prefix="speedtest-mock-")
    port_file = os.path.join(work, "port")
    proc = subprocess.Popen(
        [sys.executable, MOCK, "--port-file", port_file, *extra],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.PIPE,
    )
    deadline = time.time() + 10
    while time.time() < deadline:
        if proc.poll() is not None:
            err = proc.stderr.read().decode(errors="replace")
            raise Failure("mock exited early: " + err)
        if os.path.exists(port_file) and os.path.getsize(port_file) > 0:
            with open(port_file, "r", encoding="utf-8") as handle:
                return proc, int(handle.read().strip()), work
        time.sleep(0.05)
    proc.kill()
    raise Failure("mock did not report a port")


# Terminates the mock and removes its temp directory.
def stop_mock(proc, work):
    if proc is not None and proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
    if work is not None:
        shutil.rmtree(work, ignore_errors=True)


# Fetches the /mock/stats counters.
def stats(port):
    with urllib.request.urlopen(
        f"http://127.0.0.1:{port}/mock/stats", timeout=5
    ) as response:
        return json.loads(response.read().decode())


# Loads the daemon state JSON, or None while absent.
def read_state(path):
    try:
        with open(path, "r", encoding="utf-8") as handle:
            return json.load(handle)
    except (FileNotFoundError, json.JSONDecodeError):
        return None


# Polls the state file until the predicate matches.
def wait_state(path, predicate, timeout, description):
    deadline = time.time() + timeout
    last = None
    while time.time() < deadline:
        last = read_state(path)
        if last is not None and predicate(last):
            return last
        time.sleep(0.05)
    raise Failure(f"timeout waiting for {description}; last state: {last}")


# Returns the last bytes of the run log for failure messages.
def log_tail(path, limit=2000):
    try:
        with open(path, "rb") as handle:
            return handle.read()[-limit:].decode(errors="replace")
    except FileNotFoundError:
        return "(no log)"


# Returns --verbose when the runner was started verbose.
def verbose_flag():
    return ["--verbose"] if VERBOSE else []


# Builds the shared daemon command line.
def base_command(binary, port, work, state=None, log=None):
    return [
        binary,
        "--control-url",
        f"http://127.0.0.1:{port}",
        "--state",
        state or os.path.join(work, "state.json"),
        "--log",
        log or os.path.join(work, "run.log"),
        *verbose_flag(),
    ]


# Runs one short daemon invocation and returns its result/state/log.
def run_binary(binary, port, work, extra=(), timeout=60):
    state = os.path.join(work, "state.json")
    log = os.path.join(work, "run.log")
    command = base_command(binary, port, work, state, log)
    command += ["--duration", "2", "--threads", "2", *extra]
    result = subprocess.run(command, capture_output=True, timeout=timeout)
    return result, state, log


# Checks a full run: DONE, nonzero rates, two released sessions.
def test_complete(binary):
    mock, port, work = start_mock()
    try:
        result, state_path, log = run_binary(binary, port, work)
        check(result.returncode == 0,
              f"exit code {result.returncode}, stderr: "
              f"{result.stderr.decode(errors='replace')}\n{log_tail(log)}")
        state = read_state(state_path)
        check(state is not None, "state file missing")
        check(state["phase"] == "DONE", f"phase is {state['phase']}")
        check(state["download_mbps"] > 0, "download speed is zero")
        check(state["upload_mbps"] > 0, "upload speed is zero")
        check(state["ping_ms"] > 0, "ping is zero")
        check(state["jitter_ms"] >= 0, "jitter is negative")
        check(state["ip"] == "1.2.3.4", f"ip is {state['ip']}")
        check(state["sponsor"] == "电信", f"sponsor is {state['sponsor']}")
        check(state["server"] == "北京", f"server is {state['server']}")
        check(state["error"] is None, "error is not null")

        data = stats(port)
        check(data["tokens_bad"] == 0,
              f"{data['tokens_bad']} dovalid token(s) rejected")
        check(data["issued"] >= 2, f"issued {data['issued']} session(s)")
        check(data["released"] >= 2, f"released {data['released']} session(s)")
        check(data["upload_bytes"] > 0, "mock received no upload payload")
        check(data["download_requests"] > 0, "mock served no downloads")
        print(f"  download {state['download_mbps']:.2f} Mbps, "
              f"upload {state['upload_mbps']:.2f} Mbps, "
              f"ping {state['ping_ms']:.1f} ms, "
              f"sessions {data['issued']}/{data['released']}")
    finally:
        stop_mock(mock, work)


# Checks chunked control-plane responses end to end.
def test_chunked_control(binary):
    mock, port, work = start_mock(["--chunked-control"])
    try:
        result, state_path, log = run_binary(
            binary, port, work, ["--duration", "1", "--no-upload"])
        check(result.returncode == 0,
              f"exit code {result.returncode}\n{log_tail(log)}")
        state = read_state(state_path)
        check(state["phase"] == "DONE", f"phase is {state['phase']}")
        check(state["download_mbps"] > 0, "download speed is zero")
        print("  chunked control responses decoded")
    finally:
        stop_mock(mock, work)


# Checks a custom node without the control plane.
def test_custom_url(binary):
    mock, port, work = start_mock()
    try:
        state = os.path.join(work, "state.json")
        log = os.path.join(work, "run.log")
        command = [
            binary,
            "--custom-url", f"127.0.0.1:{port}",
            "--state", state,
            "--log", log,
            "--duration", "1",
            "--no-upload",
            *verbose_flag(),
        ]
        result = subprocess.run(command, capture_output=True, timeout=60)
        check(result.returncode == 0,
              f"exit code {result.returncode}, stderr: "
              f"{result.stderr.decode(errors='replace')}\n{log_tail(log)}")
        data = read_state(state)
        check(data["phase"] == "DONE", f"phase is {data['phase']}")
        check(data["download_mbps"] > 0, "download speed is zero")
        check(stats(port)["issued"] >= 1, "no session issued")
        print("  custom node works without the control plane")
    finally:
        stop_mock(mock, work)


# Checks SIGTERM stops the run and releases the session.
def test_cancel(binary):
    mock, port, work = start_mock()
    proc = None
    try:
        state = os.path.join(work, "state.json")
        log = os.path.join(work, "run.log")
        command = base_command(binary, port, work, state, log)
        command += ["--duration", "30", "--threads", "2"]
        proc = subprocess.Popen(command, stdout=subprocess.DEVNULL,
                                stderr=subprocess.DEVNULL)
        wait_state(state, lambda s: s.get("phase") == "DOWNLOAD", 20,
                   "download phase")
        deadline = time.time() + 5
        while stats(port)["issued"] < 1 and time.time() < deadline:
            time.sleep(0.05)
        check(stats(port)["issued"] >= 1, "session was not issued before cancel")
        proc.send_signal(signal.SIGTERM)
        proc.wait(timeout=20)
        check(proc.returncode == 1,
              f"exit code {proc.returncode} after SIGTERM")
        final = read_state(state)
        check(final["phase"] == "IDLE", f"phase is {final['phase']}")
        check(stats(port)["released"] >= 1, "session was not released")
        print("  SIGTERM stops the run and releases the session")
    finally:
        if proc is not None and proc.poll() is None:
            proc.kill()
        stop_mock(mock, work)


# Checks a second instance is rejected with exit code 3.
def test_busy(binary):
    mock, port, work = start_mock()
    first = None
    try:
        state = os.path.join(work, "state.json")
        log = os.path.join(work, "run.log")
        command = base_command(binary, port, work, state, log)
        command += ["--duration", "30", "--no-upload"]
        first = subprocess.Popen(command, stdout=subprocess.DEVNULL,
                                 stderr=subprocess.DEVNULL)
        wait_state(state, lambda s: s.get("phase") == "DOWNLOAD", 20,
                   "download phase")
        second = subprocess.run(command, capture_output=True, timeout=10)
        check(second.returncode == 3,
              f"second instance exited {second.returncode}, expected 3")
        print("  concurrent run rejected with exit code 3")
    finally:
        if first is not None and first.poll() is None:
            first.terminate()
            try:
                first.wait(timeout=10)
            except subprocess.TimeoutExpired:
                first.kill()
        stop_mock(mock, work)


# Checks a rejected dovalid surfaces as FAILED with the phase.
def test_reject(binary):
    mock, port, work = start_mock(["--reject"])
    try:
        result, state_path, log = run_binary(
            binary, port, work, ["--duration", "1", "--no-upload"])
        check(result.returncode == 1,
              f"exit code {result.returncode}, expected 1\n{log_tail(log)}")
        state = read_state(state_path)
        check(state["phase"] == "FAILED", f"phase is {state['phase']}")
        check(state["failed_phase"] is not None, "failed_phase is null")
        check("rejected" in (state["error"] or "").lower(),
              f"unexpected error: {state['error']}")
        print(f"  rejection surfaced as {state['failed_phase']}: {state['error']}")
    finally:
        stop_mock(mock, work)


# Checks that upload throughput counts only 2xx-confirmed payload bytes.
def test_upload_confirmed_rate(binary):
    mock, port, work = start_mock(["--upload-mode", "mixed"])
    try:
        state = os.path.join(work, "state.json")
        log = os.path.join(work, "run.log")
        command = [
            binary,
            "--custom-url", f"127.0.0.1:{port}",
            "--state", state,
            "--log", log,
            "--duration", "1",
            "--threads", "1",
            "--no-download",
        ]
        result = subprocess.run(command, capture_output=True, timeout=30)
        check(result.returncode == 0,
              f"exit code {result.returncode}\n{log_tail(log)}")
        final = read_state(state)
        data = stats(port)
        check(final["phase"] == "DONE", f"phase is {final['phase']}")
        check(data["upload_confirmed"] == 4096,
              f"confirmed {data['upload_confirmed']} bytes, expected 4096")
        check(data["upload_bytes"] > 64 * 1024,
              f"only {data['upload_bytes']} bytes sent")
        check(final["upload_mbps"] < 1.0,
              f"upload rate {final['upload_mbps']} includes unconfirmed bytes")
        print("  upload rate counts only confirmed bytes")
    finally:
        stop_mock(mock, work)


# Checks that a 403 after confirmed data still fails the upload phase.
def test_upload_fatal_after_data(binary):
    mock, port, work = start_mock(["--upload-mode", "fatal"])
    try:
        state = os.path.join(work, "state.json")
        log = os.path.join(work, "run.log")
        command = [
            binary,
            "--custom-url", f"127.0.0.1:{port}",
            "--state", state,
            "--log", log,
            "--duration", "1",
            "--threads", "1",
            "--no-download",
        ]
        result = subprocess.run(command, capture_output=True, timeout=30)
        check(result.returncode == 1,
              f"exit code {result.returncode}, expected 1\n{log_tail(log)}")
        final = read_state(state)
        check(final["phase"] == "FAILED", f"phase is {final['phase']}")
        check(final["failed_phase"] == "UPLOAD",
              f"failed phase is {final['failed_phase']}")
        check("rejected" in (final["error"] or "").lower(),
              f"unexpected error: {final['error']}")
        print("  upload 403 fails even after confirmed data")
    finally:
        stop_mock(mock, work)


# Checks that state directory and lock setup failures stop the daemon.
def test_lock_setup_failure(binary):
    with tempfile.TemporaryDirectory(prefix="speedtest-lock-") as work:
        blocker = os.path.join(work, "blocker")
        with open(blocker, "w", encoding="utf-8") as handle:
            handle.write("not a directory")
        state = os.path.join(blocker, "state.json")
        command = [
            binary,
            "--custom-url", "127.0.0.1:1",
            "--state", state,
            "--log", os.path.join(work, "run.log"),
            "--duration", "1",
        ]
        result = subprocess.run(command, capture_output=True, timeout=10)
        stderr = result.stderr.decode(errors="replace")
        check(result.returncode == 1,
              f"exit code {result.returncode}, expected 1: {stderr}")
        check("cannot open state lock" in stderr,
              f"missing lock error: {stderr}")

        state = "/proc/speedtest-test-%d/state.json" % os.getpid()
        command[command.index("--state") + 1] = state
        result = subprocess.run(command, capture_output=True, timeout=10)
        stderr = result.stderr.decode(errors="replace")
        check(result.returncode == 1,
              f"exit code {result.returncode}, expected 1: {stderr}")
        check("cannot create state directory" in stderr,
              f"missing directory error: {stderr}")
        print("  state directory and lock setup failures stop the daemon")


# Runs the integration suite and returns non-zero on failures.
def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--binary", default=os.path.join(ROOT, "build", "speedtestd"))
    parser.add_argument("--verbose", action="store_true")
    parser.add_argument("--only", default=None)
    args = parser.parse_args()
    global VERBOSE
    VERBOSE = args.verbose

    binary = os.path.abspath(args.binary)
    if not os.path.isfile(binary):
        print(f"binary not found: {binary}", file=sys.stderr)
        return 2

    tests = [
        ("complete run", test_complete),
        ("chunked control", test_chunked_control),
        ("custom node", test_custom_url),
        ("cancel", test_cancel),
        ("busy lock", test_busy),
        ("rejected session", test_reject),
        ("upload confirmed rate", test_upload_confirmed_rate),
        ("upload fatal after data", test_upload_fatal_after_data),
        ("lock setup failure", test_lock_setup_failure),
    ]
    if args.only:
        tests = [item for item in tests if item[0] == args.only]
        if not tests:
            print(f"unknown test: {args.only}", file=sys.stderr)
            return 2
    failed = 0
    for name, fn in tests:
        print(f"[test] {name}")
        try:
            fn(binary)
            print(f"[ok]   {name}")
        except Exception as exc:  # noqa: BLE001 - report every failure
            failed += 1
            print(f"[fail] {name}: {exc}", file=sys.stderr)
    if failed:
        print(f"{failed} integration test(s) failed", file=sys.stderr)
        return 1
    print("all integration tests passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
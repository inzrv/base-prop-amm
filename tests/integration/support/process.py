"""Lifecycle of a subprocess owned by one integration scenario."""

from contextlib import contextmanager
import os
import signal
import subprocess
import time


def wait_until(process, timeout, description, predicate):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if process.poll() is not None:
            raise RuntimeError(f"{process.args[0]} exited ({process.returncode}) "
                               f"while waiting for {description}")
        value = predicate()
        if value:
            return value
        time.sleep(0.02)
    raise RuntimeError(f"Timed out waiting for {description}")


@contextmanager
def defer_interrupts():
    """Finish acquiring or reaping a child before unwinding the scenario."""
    pending = []

    def remember(signum, _frame):
        pending.append(signum)

    previous = {sig: signal.signal(sig, remember) for sig in (signal.SIGINT, signal.SIGTERM)}
    try:
        yield
    finally:
        for sig, handler in previous.items():
            signal.signal(sig, handler)
        if pending:
            signal.raise_signal(pending[0])


def run_command(command, *, check=True):
    """Wait for a launcher or build and forward interruptions to its process group."""
    process = None
    try:
        with defer_interrupts():
            process = subprocess.Popen(command, start_new_session=True)
        status = process.wait()
    finally:
        if process and process.poll() is None:
            try:
                os.killpg(process.pid, signal.SIGTERM)
            except ProcessLookupError:
                pass
            process.wait()
    if check and status:
        raise subprocess.CalledProcessError(status, command)
    return status


@contextmanager
def child(command, *, cwd, env, log, timeout, record):
    process = None
    with log.open("wb") as output:
        try:
            with defer_interrupts():
                process = subprocess.Popen(command, cwd=cwd, env=env, stdout=output,
                                           stderr=subprocess.STDOUT, start_new_session=True)
                record["pid"] = process.pid
            yield process
            if process.poll() is not None:
                raise RuntimeError(f"{command[0]} exited before shutdown ({process.returncode})")
        finally:
            if process is not None:
                with defer_interrupts():
                    if process.poll() is None:
                        # A publication scenario can be interrupted while MM is paused.
                        process.send_signal(signal.SIGCONT)
                        process.send_signal(signal.SIGINT)
                    try:
                        process.wait(timeout=timeout)
                    except subprocess.TimeoutExpired as error:
                        process.kill()
                        process.wait()
                        raise RuntimeError(f"{command[0]} required SIGKILL") from error
                    finally:
                        record["exit_code"] = process.returncode
        if process.returncode:
            raise RuntimeError(f"{command[0]} stopped with status {process.returncode}")

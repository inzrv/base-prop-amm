"""Build once and run every integration scenario in its own process."""

from pathlib import Path
import signal
import subprocess
import sys

from support import environment
from support.process import run_command


def run_scenario(launcher, args):
    command = [launcher, *sys.argv[1:], "--skip-build"]
    if args.output_dir:
        command.extend(["--output-dir", args.output_dir / launcher.parent.name])
    return run_command(command, check=False)


def main():
    args = environment.arguments(__doc__)
    signal.signal(signal.SIGINT, environment.interrupted)
    signal.signal(signal.SIGTERM, environment.interrupted)
    try:
        launchers = sorted(Path(__file__).parent.glob("*/run.sh"))
        if not launchers:
            raise RuntimeError("No integration scenarios found")
        environment.prepare(args, with_contracts=True)
        failed = []
        for launcher in launchers:
            name = launcher.parent.name
            print(f"\nRunning {name}", flush=True)
            status = run_scenario(launcher, args)
            if status == 130:
                return status
            if status:
                failed.append(name)
        print(f"\nPassed {len(launchers) - len(failed)}/{len(launchers)} integration scenarios")
        if failed:
            print("Failed: " + ", ".join(failed), file=sys.stderr)
            return 1
        return 0
    except (OSError, RuntimeError, subprocess.SubprocessError, KeyboardInterrupt) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        return 130 if isinstance(error, KeyboardInterrupt) else 1


if __name__ == "__main__":
    sys.exit(main())

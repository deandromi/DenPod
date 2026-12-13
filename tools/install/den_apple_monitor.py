#!/usr/bin/env python3
"""den_apple_monitor.py -- keep Apple's device helpers paused during DFU.

Mirrors the Apple-device monitor in the HFSPlus Rockbox README: while an
iPod is being put into DFU and flashed, Apple's helpers can claim the
device first. This monitor pauses them with SIGSTOP (``kill -STOP``) as
they appear and resumes them with SIGCONT (``kill -CONT``) when it stops.
Run it in a separate terminal, leave it open, and stop it with Control-C;
do not close the window without stopping it that way.

A line is printed only when a process is paused or resumed -- with a
timestamp and the PID -- never on a quiet poll, so a silent terminal means
nothing had to be touched. The paused set is restored on Control-C and on
SIGTERM alike.

    python3 den_apple_monitor.py [--interval 0.25]
"""

from __future__ import annotations

import argparse
import datetime
import os
import signal
import subprocess
import sys
import time

NAMES = {
    "AMPDevicesAgent",
    "AMPDeviceDiscoveryAgent",
    "com.apple.amp.devicesui",
    "iTunesHelper",
}

DEFAULT_INTERVAL = 0.25


def _stamp():
    return datetime.datetime.now().strftime("%Y-%m-%d %H:%M:%S")


def _pids_via_pgrep():
    """This user's PIDs from `pgrep -u <uid>`; None when pgrep cannot say."""
    try:
        result = subprocess.run(
            ["pgrep", "-u", str(os.getuid())],
            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
    except OSError:
        return None
    if result.returncode not in (0, 1):  # 1 is pgrep's "no processes matched"
        return None
    pids = []
    for line in result.stdout.splitlines():
        try:
            pids.append(int(line.strip()))
        except ValueError:
            continue
    return pids


def processes():
    """{pid: (state, basename)} for this user's processes.

    PIDs come from `pgrep -u <uid>`; state and command from one `ps` call
    over exactly those PIDs. If pgrep is unavailable, `ps` enumerates
    directly -- the same answer the README's monitor starts from.
    """
    pids = _pids_via_pgrep()
    if pids is None:
        command = ["ps", "-u", str(os.getuid()), "-o", "pid=,stat=,comm="]
    elif not pids:
        return {}
    else:
        command = ["ps", "-p", ",".join(str(pid) for pid in pids),
                   "-o", "pid=,stat=,comm="]
    try:
        output = subprocess.check_output(
            command, stderr=subprocess.DEVNULL, text=True)
    except (OSError, subprocess.CalledProcessError):
        return {}
    result = {}
    for line in output.splitlines():
        parts = line.strip().split(None, 2)
        if len(parts) == 3:
            pid, state, command_name = parts
            try:
                pid_number = int(pid)
            except ValueError:
                continue
            result[pid_number] = (state, os.path.basename(command_name))
    return result


def pause_new(paused):
    """SIGSTOP every helper not already paused; print only the changes.

    `paused` maps pid -> name and is updated in place. Returns the number
    paused by this call.
    """
    count = 0
    for pid, (state, name) in processes().items():
        if name in NAMES and "T" not in state and pid not in paused:
            try:
                os.kill(pid, signal.SIGSTOP)
            except (ProcessLookupError, PermissionError):
                continue
            paused[pid] = name
            count += 1
            print("%s Paused: %s (%d)" % (_stamp(), name, pid), flush=True)
    return count


def resume_all(paused):
    """SIGCONT every process this monitor paused (same pid, same name)."""
    if not paused:
        return 0
    current = processes()
    count = 0
    for pid, name in paused.items():
        if current.get(pid, (None, None))[1] == name:
            try:
                os.kill(pid, signal.SIGCONT)
            except (ProcessLookupError, PermissionError):
                continue
            count += 1
            print("%s Resumed: %s (%d)" % (_stamp(), name, pid), flush=True)
    paused.clear()
    return count


def _stop(signum, frame):
    raise KeyboardInterrupt


def main(argv=None):
    parser = argparse.ArgumentParser(
        prog="den_apple_monitor.py",
        description="Pause Apple's device helpers (SIGSTOP) while an iPod "
                    "is in DFU, and resume them (SIGCONT) on exit.")
    parser.add_argument("--interval", type=float, default=DEFAULT_INTERVAL,
                        help="seconds between polls (default %(default)s)")
    args = parser.parse_args(argv)
    if args.interval <= 0:
        parser.error("--interval must be positive")

    signal.signal(signal.SIGTERM, _stop)
    signal.signal(signal.SIGINT, _stop)
    paused = {}
    print("%s Apple-device monitor active. Stop with Control-C."
          % _stamp(), flush=True)
    try:
        while True:
            pause_new(paused)
            time.sleep(args.interval)
    except KeyboardInterrupt:
        pass
    finally:
        resume_all(paused)
        print("%s Monitor stopped; paused helpers resumed." % _stamp(),
              flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())

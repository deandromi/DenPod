#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Run one command while holding a directory lock.
#
# `build/host-images` is a single path in a checkout that more than one agent
# uses, and a fixture set is only useful if it is read while it is whole: two
# `make test` runs used to regenerate the images on top of each other and fail
# in the second run's mount, which is a red result for code that is fine.
#
# mkdir is the lock: it is atomic on every filesystem this runs on, and there is
# nothing to clean out of a stale lock beyond the directory itself.
#
#   with-lock.sh <lock-path> -- <command> [args...]

set -eu

if [ $# -lt 3 ]; then
    echo "usage: with-lock.sh <lock-path> -- <command> [args...]" >&2
    exit 2
fi

lock=$1
shift
if [ "$1" != "--" ]; then
    echo "usage: with-lock.sh <lock-path> -- <command> [args...]" >&2
    exit 2
fi
shift

attempts=0
until mkdir "$lock" 2>/dev/null; do
    attempts=$((attempts + 1))
    if [ "$attempts" -gt 1500 ]; then
        echo "with-lock: $lock has been held for 300 seconds; giving up" >&2
        exit 1
    fi
    sleep 0.2
done

release() {
    rmdir "$lock" 2>/dev/null || true
}
trap release EXIT INT TERM

"$@"

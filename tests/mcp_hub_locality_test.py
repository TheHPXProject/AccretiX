# Copyright (c) 2026 Apoorv Shah
#
# SPDX-License-Identifier: BSL-1.0
# Distributed under the Boost Software License, Version 1.0. (See accompanying
# file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

"""Integration tests for --serve-mcp with --hub-locality."""

import os
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from mcp_test import Client
from mcp_end_test import open_call

SOON = 10


def ask_rod(client):
    req = open_call(client)
    result = client.receive([req])[0]["result"]
    return not result.get("isError")


def happy_path(command, **options):
    client = Client(command + ["--hub-locality=here"], **options)
    ok = ask_rod(client)
    client.server.stdin.close()
    return ok and client.server.wait(SOON) == 0


def option_guard_state_locality(command, **options):
    client = Client(command + ["--state-locality"], **options)
    return client.server.wait(SOON) != 0


def find_hub_child_pids(parent_pid):
    out = subprocess.check_output(
        ["pgrep", "-P", str(parent_pid)], text=True).strip()
    pids = [int(p) for p in out.splitlines() if p]
    children = []
    for pid in pids:
        children.append(pid)
        try:
            sub = subprocess.check_output(
                ["pgrep", "-P", str(pid)], text=True).strip()
            children.extend(int(p) for p in sub.splitlines() if p)
        except subprocess.CalledProcessError:
            pass
    return children


def hub_crash_and_recovery(command, **options):
    client = Client(
        command + ["--hub-locality=here", "--detect-ms=500"], **options)
    if not ask_rod(client):
        return False

    # Kill the hub locality child process (leave accretix_mcp and locality 0)
    children = find_hub_child_pids(client.server.pid)
    if not children:
        return False
    os.kill(children[-1], signal.SIGKILL)

    # Give supervision a moment to detect and replace the hub locality
    time.sleep(1.5)
    ok = ask_rod(client)
    client.server.stdin.close()
    return ok and client.server.wait(SOON) == 0


def main():
    failed = 0
    for check in (happy_path, option_guard_state_locality,
                  hub_crash_and_recovery):
        with tempfile.TemporaryDirectory() as directory:
            ok = check(
                sys.argv[1:], env={**os.environ, "TMPDIR": directory})
        print(f"{check.__name__}: {'passed' if ok else 'failed'}")
        if not ok:
            failed += 1
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()

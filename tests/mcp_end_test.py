#  Copyright (c) 2026 TheHPXProject
#
#  SPDX-License-Identifier: BSL-1.0
#  Distributed under the Boost Software License, Version 1.0. (See accompanying
#  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

"""Ends the MCP server, its client or AccretiX while a call is open or during
the start, and checks that nothing hangs and nothing is left behind, and that
the server starts an AccretiX again that has failed.

    mcp_end_test.py accretix_mcp [options]
"""

import os
import signal
import sys
import tempfile
import time

from mcp_test import Client, children_of

QUESTION = ("The left end has 50 degrees, the right end 0, and the rest starts "
            "at 0. What is the temperature of point 10 after 200 steps?")

# The model thinks so long that a call is open when something ends, and far
# longer than anything here may take
SLOW = "--think-us=60000000"
SOON = 10    # seconds


def open_call(client):
    """Asks a question, and gives it the time to reach the model."""
    client.initialize()
    request = client.send("tools/call", {
        "name": "ask_rod_agent", "arguments": {"question": QUESTION}})
    time.sleep(1)
    return request


def terminate_with_open_call(command, **options):
    client = Client(command + [SLOW], **options)
    open_call(client)
    client.server.terminate()
    return client.server.wait(SOON) != 0


def terminate_after_client_left(command, **options):
    client = Client(command + [SLOW], **options)
    open_call(client)
    client.server.stdin.close()
    time.sleep(1)
    client.server.terminate()
    return client.server.wait(SOON) != 0


def terminate_during_start(command, **options):
    client = Client(command, **options)
    while not children_of(client.server.pid):
        time.sleep(0.001)
    client.server.terminate()
    return client.server.wait(SOON) != 0


def kill_instance(server):
    for child in children_of(server.pid):
        os.kill(child, signal.SIGKILL)


def kill_instance_with_open_call(command, **options):
    """Without restarts, the client gets an error, soon."""
    client = Client(command + [SLOW, "--restarts=0"], **options)
    request = open_call(client)
    start = time.monotonic()
    kill_instance(client.server)
    result = client.receive([request])[0]["result"]
    seconds = time.monotonic() - start
    client.server.stdin.close()
    code = client.server.wait(SOON)
    return result.get("isError") and seconds < SOON and code != 0


def started_by(directory):
    """The processes that run with this TMPDIR, except for the server, and for
    the one with which HPX's Blackhole parcelport keeps the host's memory: that
    ends by itself, once no node can write there anymore."""
    found = []
    for pid in filter(str.isdigit, os.listdir("/proc")):
        try:
            with open(f"/proc/{pid}/environ", "rb") as f:
                variables = f.read().split(b"\0")
            with open(f"/proc/{pid}/stat") as f:
                name, state = f.read().split("(", 1)[1].rsplit(")", 1)
        except OSError:
            continue
        if (f"TMPDIR={directory}".encode() in variables
                and state.split()[0] != "Z" and name != "bh-host-keeper"):
            found.append(int(pid))
    return found


def restart_with_open_call(command, **options):
    """The next AccretiX answers the open question and later ones."""
    client = Client(command + ["--think-us=1000000"], **options)
    request = open_call(client)
    first = children_of(client.server.pid)
    kill_instance(client.server)
    results = [client.receive([request])[0]["result"],
               client.request("tools/call", {
                   "name": "ask_rod_agent",
                   "arguments": {"question": QUESTION}})["result"]]
    second = children_of(client.server.pid)
    client.server.stdin.close()
    return (not any(result.get("isError") for result in results)
            and results[0]["content"] == results[1]["content"]
            and len(second) == 1 and second != first
            and client.server.wait(SOON) == 0)


def log_has(log, text):
    """Waits until the server has written the text to its standard error."""
    end = time.monotonic() + SOON
    while time.monotonic() < end:
        # (pread, as the server shares the position in the file)
        if text.encode() in os.pread(log.fileno(), 1 << 20, 0):
            return True
        time.sleep(0.01)
    return False


def fail_with_each_attempt(command, **options):
    """A question is passed on twice. One that makes AccretiX fail each time
    ends with an error, and others are still answered."""
    client = Client(command + ["--think-us=2000000"], **options)
    request = open_call(client)
    if not kill_and_wait_for_next(client.server, options["env"]):
        return False
    time.sleep(1)    # the question reaches the model
    kill_instance(client.server)
    lost = client.receive([request])[0]["result"]
    later = client.request("tools/call", {
        "name": "ask_rod_agent", "arguments": {"question": QUESTION}})
    client.server.stdin.close()
    return (lost.get("isError") and not later["result"].get("isError")
            and client.server.wait(SOON) == 0)


def kill_and_wait_for_next(server, env):
    """Kills AccretiX, and waits until the next one is ready."""
    # each run has a directory of its own, with its URL once it is ready
    earlier = set(os.listdir(env["TMPDIR"]))
    kill_instance(server)
    end = time.monotonic() + 3 * SOON
    while time.monotonic() < end:
        if any(os.path.exists(os.path.join(env["TMPDIR"], name, "url"))
               for name in set(os.listdir(env["TMPDIR"])) - earlier):
            return True
        time.sleep(0.01)
    return False


def no_more_restarts(command, **options):
    """After the last restart, the open calls get an error."""
    client = Client(command + [SLOW, "--restarts=1"], **options)
    request = open_call(client)
    if not kill_and_wait_for_next(client.server, options["env"]):
        return False
    kill_instance(client.server)
    result = client.receive([request])[0]["result"]
    client.server.stdin.close()
    return result.get("isError") and client.server.wait(SOON) != 0


def leave_during_restart(command, env):
    """If the client leaves while AccretiX is started again, all ends."""
    # at different moments of the restart
    for delay in (0, 0.3, 0.6, 1, 1.5):
        with tempfile.TemporaryFile() as log:
            client = Client(
                command + ["--start-localities=2", "--start-timeout=60"],
                env=env, stderr=log)
            client.initialize()
            kill_instance(client.server)
            if not log_has(log, "starting it again"):
                return False
            time.sleep(delay)
            client.server.stdin.close()
            client.server.wait(2 * SOON)
            # Also a locality that was just being started: it is in the list of
            # processes, or finds that there is none any more
            end = time.monotonic() + SOON
            while started_by(env["TMPDIR"]):
                if time.monotonic() > end:
                    return False
                time.sleep(0.1)
    return True


def restart_with_localities(command, env):
    """The localities of the lost AccretiX have ended when the next one answers,
    also one that is stopped, and the next one has localities of its own."""
    client = Client(command + ["--start-localities=2"], env=env)
    client.initialize()
    instance, = children_of(client.server.pid)
    lost = set(started_by(env["TMPDIR"])) - {client.server.pid}
    os.kill(min(lost - {instance}), signal.SIGSTOP)
    os.kill(instance, signal.SIGKILL)
    result = client.request("tools/call", {
        "name": "ask_rod_agent",
        "arguments": {"question": QUESTION}})["result"]
    now = set(started_by(env["TMPDIR"])) - {client.server.pid}
    client.server.stdin.close()
    code = client.server.wait(SOON)
    return (not result.get("isError") and len(lost) == 3 and len(now) == 3
            and not lost & now and code == 0)


def refuse_restarts_with_card(command, env):
    """Opening a card again after a failure can hang it. (The programs and files
    don't exist, and AccretiX isn't started either.)"""
    for arguments, variables in (
            (["--hold-card=/nonexistent"], {}),
            (["--tensix", "card"], {}),
            (["@/nonexistent"], {}),
            ([], {"HPX_PARCELPORT_BLACKHOLE_NODES": "0"}),
            ([], {"HPX_COMMANDLINE_OPTIONS": "--hold-card=/nonexistent"})):
        with tempfile.TemporaryFile() as log:
            client = Client(command + ["--restarts=1"] + arguments,
                            env={**env, **variables}, stderr=log)
            if (client.server.wait(SOON) == 0
                    or not log_has(log, "doesn't work with a card")):
                return False
    return True


def no_restart_with_card(command, env):
    """Without --restarts, AccretiX isn't started again if it may use a card.
    (With 0 nodes, the variable leaves the card alone, but the server doesn't
    look at its value.)"""
    client = Client(command + [SLOW],
                    env={**env, "HPX_PARCELPORT_BLACKHOLE_NODES": "0"})
    request = open_call(client)
    kill_instance(client.server)
    result = client.receive([request])[0]["result"]
    client.server.stdin.close()
    return result.get("isError") and client.server.wait(SOON) != 0


def kill_instance_with_localities(command, env):
    """The localities that AccretiX has started end with it, also one that is
    stopped. Without the server, supervision would need two minutes for the
    others, and the stopped one would stay."""
    client = Client(command + ["--start-localities=2", "--restarts=0"],
                    env=env)
    client.initialize()
    instance, = children_of(client.server.pid)
    localities = [p for p in started_by(env["TMPDIR"])
                  if p not in (instance, client.server.pid)]
    os.kill(localities[0], signal.SIGSTOP)
    os.kill(instance, signal.SIGKILL)
    client.server.stdin.close()
    code = client.server.wait(SOON)
    left = started_by(env["TMPDIR"])
    for pid in left:
        os.kill(pid, signal.SIGKILL)
    print(f"  {len(localities)} localities, {len(left)} left", flush=True)
    return len(localities) == 2 and not left and code != 0


def close_with_open_call(command, **options):
    """The open question is still answered."""
    client = Client(command + ["--think-us=1000000"], **options)
    request = open_call(client)
    client.server.stdin.close()
    result = client.receive([request])[0]["result"]
    return not result.get("isError") and client.server.wait(SOON) == 0


def fail_to_start(command, **options):
    """Also if the program that starts the server ignores SIGCHLD."""
    client = Client(
        command + ["--state-locality"],
        preexec_fn=lambda: signal.signal(signal.SIGCHLD, signal.SIG_IGN),
        **options)
    return client.server.wait(SOON) != 0


def main():
    failed = 0
    for check in (terminate_with_open_call, terminate_after_client_left,
                  terminate_during_start, kill_instance_with_open_call,
                  kill_instance_with_localities, restart_with_open_call,
                  fail_with_each_attempt, no_more_restarts,
                  leave_during_restart, restart_with_localities,
                  refuse_restarts_with_card, no_restart_with_card,
                  close_with_open_call, fail_to_start):
        with tempfile.TemporaryDirectory() as directory:
            start = time.monotonic()
            ok = check(sys.argv[1:], env={**os.environ, "TMPDIR": directory})
            left = os.listdir(directory)
            print(f"{check.__name__}: {'passed' if ok else 'failed'}, "
                  f"{time.monotonic() - start:.1f} s, left behind: {left}",
                  flush=True)
            failed += not ok or len(left) != 0
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()

#  Copyright (c) 2026 TheHPXProject
#
#  SPDX-License-Identifier: BSL-1.0
#  Distributed under the Boost Software License, Version 1.0. (See accompanying
#  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

"""Ends the MCP server over HTTP, or AccretiX, while a call is open or during
the start, and checks that nothing hangs and nothing is left behind. Also
checks the start with a port in use, with the URL file of an earlier run and
with an AccretiX that fails, that AccretiX doesn't hold the server's sockets,
and that the server starts an AccretiX again that has failed. Over HTTPS: the
server on all addresses, a restart, and that it doesn't start with a
certificate or key that it can't use, nor on another address without HTTPS.

    mcp_http_end_test.py accretix_mcp [options]
"""

import concurrent.futures
import os
import secrets
import signal
import socket
import ssl
import subprocess
import sys
import tempfile
import time

from mcp_end_test import QUESTION, SLOW, SOON, started_by
from mcp_http_test import Client, launch, make_certificates, start
from mcp_test import children_of


def open_call(client):
    """Asks a question in a thread of its own, and gives it the time to reach
    the model. Returns the future of the response."""
    pool = concurrent.futures.ThreadPoolExecutor(1)
    call = pool.submit(client.ask, "ask_rod_agent", QUESTION, client.next_id())
    pool.shutdown(wait=False)
    time.sleep(1)
    return call


def connect(command, env, think, context=None, **options):
    """Starts the server, and a client with a session. The URL file is
    elsewhere, as nothing may be left in TMPDIR. Over HTTPS, the context says
    which authorities the client trusts."""
    token = secrets.token_hex(32)
    with tempfile.TemporaryDirectory() as directory:
        server, url = start(command + [think], directory, token, env=env,
                            **options)
    client = Client(url, token, context)
    if url is None or not client.initialize():
        sys.exit("the server didn't start")
    return server, client


def terminate_with_open_call(command, env):
    """The first SIGTERM lets the open question end."""
    return end_with_open_call(
        command, env, lambda server: server.send_signal(signal.SIGTERM))


def interrupt_with_open_call(command, env):
    """Ctrl-C in a terminal: SIGINT to the process group of the server,
    which has one of its own here, as in a terminal. AccretiX isn't in it,
    and goes on until the open question is answered."""
    return end_with_open_call(
        command, env, lambda server: os.killpg(server.pid, signal.SIGINT),
        start_new_session=True)


def end_with_open_call(command, env, end, **options):
    """Calls end(server) while a question is open. The open question is still
    answered, a new one is refused, and the server ends with 0."""
    server, client = connect(command, env, "--think-us=1000000", **options)
    call = open_call(client)
    end(server)
    time.sleep(0.5)
    status, _ = Client(client.url, client.token).post({
        "jsonrpc": "2.0", "id": 1, "method": "tools/list"})
    response = call.result(SOON)
    answered = response is not None and \
        not response["result"].get("isError")
    code = server.wait(SOON)
    print(f"  refused with {status}, answered: {answered}, exit code {code}")
    return status == 503 and answered and code == 0


def terminate_twice_with_open_call(command, env):
    """The second signal doesn't wait for the open question."""
    server, client = connect(command, env, SLOW)
    open_call(client)
    server.send_signal(signal.SIGTERM)
    time.sleep(0.5)
    server.send_signal(signal.SIGTERM)
    # (a crash would give a negative code)
    return server.wait(SOON) > 0


def kill_instance_with_open_call(command, env):
    """Without restarts, the client gets an error, soon, and the server ends
    by itself."""
    server, client = connect(command + ["--restarts=0"], env, SLOW)
    call = open_call(client)
    start_time = time.monotonic()
    for child in children_of(server.pid):
        os.kill(child, signal.SIGKILL)
    response = call.result(SOON)
    seconds = time.monotonic() - start_time
    code = server.wait(SOON)
    return (response is not None and response["result"].get("isError")
            and seconds < SOON and code > 0)


def restart_with_open_call(command, env, context=None, **options):
    """The client keeps its session, and the next AccretiX answers the open
    question. It holds no socket of the server, not even that of the client,
    which was connected before it was started."""
    server, client = connect(command, env, "--think-us=1000000", context,
                             **options)
    call = open_call(client)
    first, = children_of(server.pid)
    os.kill(first, signal.SIGKILL)
    response = call.result(3 * SOON)
    second, = children_of(server.pid)
    shared = sockets_of(server.pid) & sockets_of(second)
    later = client.ask("ask_rod_agent", QUESTION, client.next_id())
    server.send_signal(signal.SIGTERM)
    return (second != first and not shared
            and response is not None and not response["result"].get("isError")
            and later is not None and not later["result"].get("isError")
            and server.wait(SOON) == 0)


def terminate_during_restart(command, env):
    """The first SIGTERM still lets the open question end, which the next
    AccretiX answers."""
    server, client = connect(command, env, "--think-us=1000000")
    call = open_call(client)
    for child in children_of(server.pid):
        os.kill(child, signal.SIGKILL)
    server.send_signal(signal.SIGTERM)
    response = call.result(3 * SOON)
    return (response is not None and not response["result"].get("isError")
            and server.wait(SOON) == 0)


def terminate_twice_during_restart(command, env):
    """The second SIGTERM ends all at once."""
    server, client = connect(command, env, SLOW)
    open_call(client)
    for child in children_of(server.pid):
        os.kill(child, signal.SIGKILL)
    server.send_signal(signal.SIGTERM)
    time.sleep(0.1)
    server.send_signal(signal.SIGTERM)
    # Its exit code depends on how far the restart was, but nothing may crash:
    # neither the server (negative) nor AccretiX (128 and the signal)
    code = server.wait(SOON)
    crashes = (signal.SIGSEGV, signal.SIGABRT, signal.SIGBUS, signal.SIGFPE,
               signal.SIGILL)
    return not any(code in (-s, 128 + s) for s in crashes)


def sockets_of(pid):
    """The sockets that a process holds."""
    found = set()
    for fd in os.listdir(f"/proc/{pid}/fd"):
        try:
            found.add(os.readlink(f"/proc/{pid}/fd/{fd}"))
        except OSError:
            pass    # closed meanwhile
    return {name for name in found if name.startswith("socket:")}


def terminate_during_start(command, env):
    """Over HTTP as well, a signal during the start ends it at once."""
    with tempfile.TemporaryDirectory() as directory:
        server = launch(command, os.path.join(directory, "url"),
                        secrets.token_hex(32), env=env)
        while not children_of(server.pid):
            time.sleep(0.001)
        server.terminate()
        return server.wait(SOON) > 0


def refused_at_start(command, env, message, unsaid=None, **options):
    """The server ends at once, before AccretiX starts, and says why, but
    not what is unsaid."""
    with tempfile.TemporaryDirectory() as directory:
        server = launch(command, os.path.join(directory, "url"),
                        secrets.token_hex(32), env=env,
                        stderr=subprocess.PIPE, **options)
        started = False
        end = time.monotonic() + SOON
        while server.poll() is None and time.monotonic() < end:
            started = started or bool(children_of(server.pid))
            time.sleep(0.001)
        _, errors = server.communicate(timeout=SOON)
        return (server.returncode > 0 and not started and message in errors
                and (unsaid is None or unsaid not in errors))


def port_in_use(command, env):
    """A port in use ends the server at once, before AccretiX starts."""
    with socket.socket() as taken:
        taken.bind(("127.0.0.1", 0))
        taken.listen()
        return refused_at_start(command, env, b"Address already in use",
                                port=taken.getsockname()[1])


def address_needs_tls(command, env):
    """An address that isn't a loopback one takes HTTPS: without a
    certificate, the server doesn't start."""
    return refused_at_start(command + ["--http-address=0.0.0.0"], env,
                            b"needs --http-certificate")


def unusable_certificate(command, env):
    """A certificate that can't be read ends the server at once, before
    AccretiX starts, like a port in use."""
    with tempfile.TemporaryDirectory() as directory:
        missing = os.path.join(directory, "missing.pem")
        return refused_at_start(command, env,
                                b"Cannot load the server certificate",
                                tls=(missing, missing))


def empty_certificate(command, env):
    """Empty file names, as from variables that aren't set, don't make the
    server go on without HTTPS."""
    return refused_at_start(command, env, b"need a file each", tls=("", ""))


def unusable_key(command, env):
    """A key with a passphrase is refused at once, instead of asking for the
    passphrase, and so is the key of another certificate."""
    with tempfile.TemporaryDirectory() as directory:
        authority, certificate, key = make_certificates(directory)
        locked = os.path.join(directory, "locked.key")
        subprocess.run(["openssl", "pkey", "-in", key, "-aes256",
                        "-passout", "pass:secret", "-out", locked],
                       check=True, stdout=subprocess.DEVNULL,
                       stderr=subprocess.DEVNULL)
        other = os.path.splitext(authority)[0] + ".key"
        return (refused_at_start(command, env, b"has a passphrase",
                                 b"pass phrase", tls=(certificate, locked))
                and refused_at_start(command, env,
                                     b"Cannot load the server key",
                                     tls=(certificate, other)))


def all_addresses_over_https(command, env):
    """With a certificate, the server can listen on all addresses. The URL
    file names 127.0.0.1, and a client that trusts the authority gets its
    answer through it."""
    with tempfile.TemporaryDirectory() as directory:
        authority, certificate, key = make_certificates(directory)
        server, client = connect(
            command + ["--http-address=0.0.0.0"], env, "--think-us=1000",
            ssl.create_default_context(cafile=authority),
            tls=(certificate, key))
        port = int(client.url.split(":")[-1].split("/")[0])
        with open("/proc/net/tcp", encoding="ascii") as f:
            everywhere = any(row[1] == f"00000000:{port:04X}"
                             and row[3] == "0A" for row in map(str.split, f))
        answer = client.ask("ask_rod_agent", QUESTION, client.next_id())
        server.send_signal(signal.SIGTERM)
        return (everywhere and client.url.startswith("https://127.0.0.1:")
                and answer is not None
                and not answer["result"].get("isError")
                and server.wait(SOON) == 0)


def restart_over_https(command, env):
    """The same as restart_with_open_call over HTTPS: the endpoint and its
    certificate stay, only AccretiX is new."""
    with tempfile.TemporaryDirectory() as directory:
        authority, certificate, key = make_certificates(directory)
        return restart_with_open_call(
            command, env, ssl.create_default_context(cafile=authority),
            tls=(certificate, key))


def earlier_url_file(command, env):
    """The URL file of an earlier run is removed at the start, so whoever
    waits for the file gets the URL of this one."""
    earlier = "http://127.0.0.1:1/mcp"
    with tempfile.TemporaryDirectory() as directory:
        url_file = os.path.join(directory, "url")
        with open(url_file, "w", encoding="ascii") as f:
            f.write(earlier + "\n")
        token = secrets.token_hex(32)
        server = launch(command, url_file, token, env=env)
        # AccretiX starts after the file is removed
        while not children_of(server.pid) or not os.path.exists(url_file):
            if server.poll() is not None:
                return False
            time.sleep(0.001)
        with open(url_file, encoding="ascii") as f:
            url = f.read().strip()
        right = url != earlier and Client(url, token).initialize()
        server.send_signal(signal.SIGTERM)
        return right and server.wait(SOON) == 0


def socket_not_inherited(command, env):
    """AccretiX doesn't hold the socket that the server listens on, which
    would keep the port in use after the server has ended."""
    server, client = connect(command, env, "--think-us=1000000")
    port = int(client.url.split(":")[-1].split("/")[0])
    with open("/proc/net/tcp", encoding="ascii") as f:
        listening = {f"socket:[{row[9]}]" for row in map(str.split, f)
                     if row[1].endswith(f":{port:04X}") and row[3] == "0A"}
    held = set()
    for child in children_of(server.pid):
        try:
            for fd in os.listdir(f"/proc/{child}/fd"):
                held.add(os.readlink(f"/proc/{child}/fd/{fd}"))
        except OSError:
            pass
    server.send_signal(signal.SIGTERM)
    return (server.wait(SOON) == 0 and bool(listening)
            and not listening & held)


def fail_to_start(command, env):
    """If AccretiX fails to start, the server ends with an error, and writes
    no URL."""
    with tempfile.TemporaryDirectory() as directory:
        url_file = os.path.join(directory, "url")
        server = launch(command + ["--state-locality"], url_file,
                        secrets.token_hex(32), env=env)
        return server.wait(SOON) > 0 and not os.path.exists(url_file)


def main():
    failed = 0
    for check in (terminate_with_open_call, interrupt_with_open_call,
                  terminate_twice_with_open_call,
                  kill_instance_with_open_call, restart_with_open_call,
                  terminate_during_restart, terminate_twice_during_restart,
                  terminate_during_start,
                  port_in_use, earlier_url_file, socket_not_inherited,
                  fail_to_start, address_needs_tls, unusable_certificate,
                  empty_certificate, unusable_key, all_addresses_over_https,
                  restart_over_https):
        with tempfile.TemporaryDirectory() as directory:
            start_time = time.monotonic()
            try:
                ok = check(sys.argv[1:], {**os.environ, "TMPDIR": directory})
            except Exception as e:
                print(f"  {type(e).__name__}: {e}")
                ok = False
            # processes that still run would be in the way of the next check
            running = started_by(directory)
            for pid in running:
                os.kill(pid, signal.SIGKILL)
            left = os.listdir(directory)
            print(f"{check.__name__}: {'passed' if ok else 'failed'}, "
                  f"{time.monotonic() - start_time:.1f} s, "
                  f"left behind: {left}, still running: {len(running)}",
                  flush=True)
            failed += not ok or len(left) != 0 or len(running) != 0
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()

"""Exercise ioswine's Foundation listener across two Windows processes in one WSM session."""
import argparse
from contextlib import ExitStack
import os
from pathlib import Path
import queue
import re
import subprocess
import tempfile
import threading
import time

from named_listener import NAME, SERVICE, ROOT, build, default_host


def split_roles(text):
    """Share upstream protocol, delegate, nonce generation, proxy and run loop."""
    def change(start, end, replacement):
        nonlocal text
        a = text.index(start)
        b = text.index(end, a + len(start))
        text = text[:a] + replacement + text[b:]

    change("int main(void)", "    @autoreleasepool", """int main(int argc, char **argv) {
    if (argc != 2) return 10;
    int listening = argv[1][0] == 's';
""")
    change("        delegate = ", "        [client setRemoteObjectInterface", """        if (!interface) return 11;
        if (listening) {
            delegate = [EchoDelegate new];
            listener = [[NSXPCListener alloc] initWithMachServiceName:service];
            if (!listener || !delegate) return 11;
            [listener setDelegate:delegate];
            [listener resume];
            LOG("listener ready");
        } else {
        client = [[NSXPCConnection alloc] initWithMachServiceName:service options:0];
        if (!client) return 11;
""")
    # Each process has its own clock and counters. The parent checks the
    # complete nonce chain without passing the client's nonce to the listener.
    change("        int ok = value == nonce", "        /* Keep the original", """        finish(value == nonce ? 0 : 16);
        }];
        }
""")
    change("if (value != nonce || !reply", " || __atomic_exchange_n", "if (!value || !reply")
    change("    [connection resume];", "    return 1;", """    [connection setInvalidationHandler:^{
        LOG("server disconnected");
        finish(__atomic_load_n(&handled, __ATOMIC_ACQUIRE) ? 0 : 17);
    }];
    [connection resume];
""")
    change("@interface NSXPCConnection : NSObject", "- (instancetype)initWithMachServiceName", """@interface NSXPCConnection : NSObject
- (void)setInvalidationHandler:(void (^)(void))handler;
- (void)invalidate;
""")
    # The forced-exit case must leave the connection intact. Only signal
    # the parent once Foundation actually invoked the validated reply block.
    text = text.replace('        LOG("%s code=', r"""
        if (argv[1][0] == 'h' && code == 0 && !accepted && !handled) {
            extern long write(int, const void *, size_t);
            extern int usleep(unsigned int);
            char marker[96];
            int len = snprintf(marker, sizeof marker, "XPC verified reply nonce=%llu\n", nonce);
            if (write(2, marker, len) != len) return 18;
            for (;;) usleep(100000);
        }
        if (!listening) [client invalidate];
        LOG("%s code=""")
    return text.replace("20.0 * NSEC_PER_SEC", "60.0 * NSEC_PER_SEC")


def run(host, daemon, sysroot, program, work, private, kill_client, other_service):
    # Mirror WSM Session::start and Drop. Keep the endpoint in the private
    # pipe and child environments only, never in argv or diagnostics.
    with ExitStack() as cleanup:
        def start(*args, **options):
            proc = subprocess.Popen(args, **options)

            def stop():
                if proc.stdin:
                    proc.stdin.close()
                if proc.poll() is None:
                    try:
                        proc.wait(timeout=2 if proc.stdin else 0)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait()
                if proc.stdout:
                    proc.stdout.close()
            cleanup.callback(stop)
            return proc

        env = os.environ.copy()
        env.pop("WSM_SESSION", None)
        env.pop("IUWP_IPC_SERVICE", None)
        if not private:
            session = start(daemon, stdin=subprocess.PIPE, stdout=subprocess.PIPE, env=env)
            ready = queue.Queue(maxsize=1)
            threading.Thread(target=lambda: ready.put(session.stdout.readline(64)), daemon=True).start()
            try:
                endpoint = ready.get(timeout=10).strip()
            except queue.Empty:
                raise TimeoutError("WSM session startup") from None
            if not re.fullmatch(rb"[0-9]{1,5}:[0-9a-f]{32}", endpoint):
                raise RuntimeError("WSM session failed to start")
            env.update(WSM_SESSION=endpoint.decode(), IUWP_IPC_SERVICE=SERVICE)
        actors = {}
        for role in ("server", "client"):
            home = work / role
            home.mkdir()
            output = work / (role + ".out")
            trace = work / (role + ".log")
            if role == "client" and other_service:
                # Even with the same authenticated session, the client has
                # only been authorized for another name with a common prefix.
                env["IUWP_IPC_SERVICE"] = SERVICE + ".other"
            with output.open("wb") as out, trace.open("wb") as err:
                child = start(host, "--trace", "--sysroot", sysroot, "--network", "off", "--home", home,
                              "--timeout-ms", "90000", "--instruction-limit", "3000000000",
                              program, "hold" if role == "client" and kill_client else role,
                              env=env, stdout=out, stderr=err)
            (work / (role + ".pid")).write_text(str(child.pid), encoding="ascii")
            print(f"{role} PID={child.pid}", flush=True)
            actors[role] = child, output, trace
            if role == "server":
                deadline = time.monotonic() + 45
                # stdout may remain buffered in the Windows C runtime.
                # The Mach check-in on stderr precedes the first client lookup.
                while not re.search(rb"(?:checkin=|ipc=checkin name=)" + re.escape(SERVICE.encode()) +
                                    rb" ", trace.read_bytes()):
                    if child.poll() is not None or time.monotonic() >= deadline:
                        raise RuntimeError(f"listener did not start, exit={child.poll()}")
                    time.sleep(.05)

        if actors["server"][0].pid == actors["client"][0].pid:
            raise RuntimeError("expected separate processes")
        if kill_client:
            child, _, trace = actors["client"]
            deadline = time.monotonic() + 75
            while not (verified := re.search(rb"XPC verified reply nonce=(\d+)\r?\n", trace.read_bytes())):
                if child.poll() is not None or time.monotonic() >= deadline:
                    raise RuntimeError(f"no verified reply before client exit or timeout: {child.poll()}")
                time.sleep(.05)
            if actors["server"][0].poll() is not None:
                raise RuntimeError("server exited before client termination")
            child.kill()
            print(f"terminated client after Foundation verified nonce={verified[1].decode()}")
        tasks = {}
        routes = {}
        for role in ("client", "server"):
            child, output, trace = actors[role]
            status = child.wait(timeout=95)
            lines = output.read_bytes()
            if private or other_service:
                # The listener is still running, but this client must not
                # see another process's private service, even by exact name.
                if (status != 15 or b"NSCocoaErrorDomain code=4099" not in lines or
                        b"client reply" in lines or actors["server"][0].poll() is not None or
                        b"lookup=" + SERVICE.encode() not in trace.read_bytes() or
                        b"ipc=lookup" in trace.read_bytes()):
                    raise RuntimeError("expected a private namespace lookup failure")
                if other_service:
                    if b"ipc=checkin name=" + SERVICE.encode() not in actors["server"][2].read_bytes():
                        raise RuntimeError("listener failed to join the session")
                    print("PASS unrelated service denied in shared session (NSCocoaErrorDomain 4099)")
                else:
                    print("PASS private namespaces isolated (NSCocoaErrorDomain 4099)")
                return
            print(lines.decode(errors="replace"), end="")
            expected = b"accepted=1 handled=1" if role == "server" else b"accepted=0 handled=0"
            if role == "client" and kill_client:
                if status == 0:
                    raise RuntimeError("client exited normally instead of being terminated")
            elif status or b"PASS code=0 " + expected not in lines:
                raise RuntimeError(f"{role} failed, exit={status}")
            log = trace.read_bytes()
            action = b"checkin" if role == "server" else b"lookup"
            registration = re.search(rb"ipc=" + action + rb" name=" + re.escape(SERVICE.encode()) +
                                     rb" port=[0-9a-f]+ kr=0 task=(\d+)\b", log)
            if not registration:
                raise RuntimeError(f"missing shared service {action.decode()}")
            if role == "server" and not re.search(rb"connection=[0-9a-f]+ service=[0-9a-f]+ match=1 mig=3240\b", log):
                raise RuntimeError("Foundation connection did not match the listener")
            tasks[role] = int(registration[1])
            routes[role] = set()
            for op, msg, size, source in re.findall(
                    rb"ipc=(send|recv) port=[0-9a-f]+ id=([0-9a-f]+) size=(\d+) kr=0\b(?: sender=(\d+))?", log):
                routes[role].add((op, int(msg, 16), int(size), int(source or 0)))
        # Match both the transport's task identity and the XPC message.
        # The two hosts allocate their Mach port names independently.
        if len(set(tasks.values())) != 2 or min(tasks.values()) <= 1:
            raise RuntimeError(f"invalid session task identities: {tasks}")
        for sender, receiver, message in (("client", "server", 0x77303074),
                                          ("client", "server", 0x10000000),
                                          ("server", "client", 0x20000000)):
            sizes = {size for op, msg, size, _ in routes[sender] if op == b"send" and msg == message}
            if not any((b"recv", message, size, tasks[sender]) in routes[receiver] for size in sizes):
                raise RuntimeError(f"missing {sender} -> {receiver} route for {message:x}: {tasks} {routes}")
            print(f"{sender} task={tasks[sender]} -> {receiver} task={tasks[receiver]} "
                  f"id={message:x} bytes={sorted(sizes)}")
        server = actors["server"][1].read_bytes()
        client = actors["client"][1].read_bytes()
        if server.count(b"server disconnected") != 1:
            raise RuntimeError("expected one Foundation disconnect")
        if kill_client:
            if not re.search(rb"server received nonce=" + verified[1] + rb"\b", server):
                raise RuntimeError("server received a different nonce")
            if b"ipc=no-senders" not in actors["server"][2].read_bytes():
                raise RuntimeError("missing no-senders notification after client termination")
            return
        sent = re.findall(rb"client sends nonce=(\d+)", client)
        if (len(sent) != 1 or sent != re.findall(rb"server received nonce=(\d+)", server)
                or sent != re.findall(rb"client reply nonce=(\d+)", client)):
            raise RuntimeError("incomplete Foundation round trip or disconnect")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("--ioswine", type=Path, default=ROOT / ".cache/ioswine")
    parser.add_argument("--host", type=Path, default=default_host())
    parser.add_argument("--daemon", type=Path, default=ROOT / ".cache/wsm-phase3/bin/release/phase3-sessiond.exe")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--kill-client", action="store_true", help="terminate the client before it can invalidate")
    mode.add_argument("--other-service", action="store_true", help="grant the client a different service name")
    mode.add_argument("--private", action="store_true", help="check that unshared listeners stay private")
    parser.add_argument("--logs", type=Path, help="retain output in a new directory")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        if args.logs:
            args.logs.mkdir()
        program = build(args.ioswine.resolve(), folder, NAME, adapt_source=split_roles)
        run(args.host.resolve(), args.daemon.resolve(), args.sysroot.resolve(), program, args.logs or folder,
            args.private, args.kill_client, args.other_service)

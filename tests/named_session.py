"""Exercise ioswine's Foundation listener across two Windows processes in one WSM session."""
import argparse
import json
from contextlib import ExitStack, contextmanager
import os
from pathlib import Path
import queue
import re
import subprocess
import tempfile
import threading
import time

from named_listener import NAME, SERVICE, ROOT, build, default_host
from tools.ipa import clean_session_environment, session_endpoint


NOTIFY_LISTENER = "org.iuwp.notifyd"
NOTIFICATION_CENTER = "com.apple.system.notification_center"


def split_roles(text, *, catalog=False):
    """Share upstream protocol, delegate, nonce generation, proxy and run loop."""
    def change(start, end, replacement):
        nonlocal text
        a = text.index(start)
        b = text.index(end, a + len(start))
        text = text[:a] + replacement + text[b:]

    change("int main(void)", "    @autoreleasepool", """static int echo_round(char mode) {
    static int interruptions;
    int restart = mode == 'r' || mode == 'p' || mode == 'd';
    int listening = mode == 's';
    int local = mode == 'l';
    NSString *endpoint = local ? @"org.ioswine.test.private" : service;
""")
    change("        delegate = ", "        [client setRemoteObjectInterface", """        if (!interface) return 11;
        id<NamedListenerEcho> proxy = 0;
        if (listening || local) {
            delegate = [EchoDelegate new];
            listener = [[NSXPCListener alloc] initWithMachServiceName:service];
            if (!listener || !delegate) return 11;
            [listener setDelegate:delegate];
            [listener resume];
            LOG("listener ready");
        }
        if (!listening) {
        client = [[NSXPCConnection alloc] initWithMachServiceName:service options:0];
        if (!client) return 11;
        if (restart) [client setInterruptionHandler:^{
            LOG("client interrupted");
            __atomic_add_fetch(&interruptions, 1, __ATOMIC_RELEASE);
        }];
""")
    text = text.replace("[service UTF8String]", "[endpoint UTF8String]")
    text = text.replace("initWithMachServiceName:service", "initWithMachServiceName:endpoint")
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
- (void)setInterruptionHandler:(void (^)(void))handler;
- (void)setInvalidationHandler:(void (^)(void))handler;
- (void)invalidate;
""")
    # Keep the original proxy alive across an interruption. Re-enter only
    # the upstream echo and run-loop code, without recreating the connection.
    text = text.replace("id<NamedListenerEcho> proxy = [client", "proxy = [client")
    text = text.replace('        LOG("client sends', """        }
        int code;
        for (;;) {
        if (!listening) {
        LOG("client sends""")
    text = text.replace("        int code;\n        while", "        while")
    # The forced-exit case must leave the connection intact. Only signal
    # the parent once Foundation actually invoked the validated reply block.
    text = text.replace('        LOG("%s code=', r"""
        if ((restart || mode == 'h') && code == 0 && !accepted && !handled) {
            extern long write(int, const void *, size_t);
            extern int usleep(unsigned int);
            char marker[96];
            int len = snprintf(marker, sizeof marker, "XPC verified reply nonce=%llu\n", nonce);
            if (write(2, marker, len) != len) return 18;
            if (!restart) for (;;) usleep(100000);
            extern int open(const char *, int, ...);
            extern int close(int);
            for (;;) {
                if (mach_absolute_time() - nonce >= timeoutTicks) return 19;
                @autoreleasepool { [loop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.05]]; }
                if (!__atomic_load_n(&interruptions, __ATOMIC_ACQUIRE)) continue;
                if (mode == 'p' || mode == 'd') break;
                int fd = open("/Data/restart-ready", 0);
                if (fd < 0) continue;
                close(fd);
                break;
            }
            if (mode == 'p' || mode == 'd') {
                restart = 0;
                nonce = mach_absolute_time();
                __atomic_store_n(&outcome, -1, __ATOMIC_RELEASE);
                continue;
            }
        }
        break;
        }
        if (!listening) [client invalidate];
        if (mode == 'd' && code == 15) return code;
        LOG("%s code=""")
    text += """
int main(int argc, char **argv) {
    if (argc != 2) return 10;
    char mode = argv[1][0];
    int code = echo_round(mode);
    if (mode == 'd' && code == 15) {
        __atomic_store_n(&outcome, -1, __ATOMIC_RELEASE);
        return echo_round('l');
    }
    if (mode != 'r' || code) return code;
    __atomic_store_n(&outcome, -1, __ATOMIC_RELEASE);
    return echo_round('c');
}
"""
    if catalog:
        text = text.replace("NSString *const service", "NSString *service")
        for counter in ("accepted", "handled"):
            text = text.replace(f"__atomic_exchange_n(&{counter}, 1, __ATOMIC_ACQ_REL)",
                                f"(__atomic_add_fetch(&{counter}, 1, __ATOMIC_ACQ_REL), 0)")
        text = text.replace("    if (argc != 2) return 10;", f"""    if (argc != 3) return 10;
    if (argv[2][0] == 'b') service = argv[1][0] == 's' ? @"{NOTIFY_LISTENER}" : @"{NOTIFICATION_CENTER}";
    if (argv[1][0] == 'n') {{
        extern unsigned bootstrap_port;
        extern int bootstrap_look_up(unsigned, const char *, unsigned *);
        unsigned denied = 0;
        int code = bootstrap_look_up(bootstrap_port, [service UTF8String], &denied);
        return code == 113 && !denied ? 0 : 20;
    }}""")
    return text.replace("20.0 * NSEC_PER_SEC", "60.0 * NSEC_PER_SEC")


def terminate_listener(session, log, *, kill_daemon=False):
    import _winapi
    import ctypes

    starts = re.findall(rb"service-start pid=(\d+)", log.read_bytes())
    if len(starts) != 1:
        raise RuntimeError("expected one initial service process")
    pid = int(starts[0])
    # Validate the parent on the same live process handle we terminate.
    handle = _winapi.OpenProcess(0x100401, False, pid)  # synchronize, query, terminate
    try:
        info = (ctypes.c_size_t * 6)()  # PROCESS_BASIC_INFORMATION
        query = ctypes.windll.ntdll.NtQueryInformationProcess
        if (query(ctypes.c_void_p(handle), 0, info, ctypes.sizeof(info), None)
                or info[4] != pid or info[5] != session.pid or session.poll() is not None):
            raise RuntimeError("listener does not belong to this test daemon")
        if kill_daemon:
            session.kill()
            session.wait(timeout=5)
        else:
            _winapi.TerminateProcess(handle, 23)
        if _winapi.WaitForSingleObject(handle, 5000):
            if kill_daemon:
                # Never leave the verified test listener orphaned on failure.
                _winapi.TerminateProcess(handle, 23)
            raise TimeoutError("listener did not stop")
    finally:
        _winapi.CloseHandle(handle)
    return pid


def run(host, daemon, sysroot, program, work, private, kill_client, other_service, restart, persistent, managed, kill_daemon):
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
        env.pop("IUWP_KEEP_SERVICE", None)
        def host_args(home, mode):
            return ("--trace", "--sysroot", sysroot, "--network", "off", "--home", home,
                    "--timeout-ms", "90000", "--instruction-limit", "3000000000", program, mode)

        if not private:
            daemon_env = env.copy()
            if persistent and not managed:
                daemon_env["IUWP_KEEP_SERVICE"] = SERVICE
            options = []
            diagnostics = None
            if managed:
                home = work / "server"
                home.mkdir()
                diagnostics = cleanup.enter_context((work / "server.log").open("wb"))
                options = ["--service", SERVICE, *host_args(home, "server")]
            session = start(daemon, *options, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            stderr=diagnostics, env=daemon_env)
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
        client_mode = "hold" if kill_client else "client"
        if restart:
            client_mode = "persistent" if persistent else "restart"

        if kill_daemon:
            client_mode = "daemon-loss"

        def launch(role):
            home = work / role
            home.mkdir()
            output = work / (role + ".out")
            trace = work / (role + ".log")
            if role == "client" and other_service:
                # Even with the same authenticated session, the client has
                # only been authorized for another name with a common prefix.
                env["IUWP_IPC_SERVICE"] = SERVICE + ".other"
            with output.open("wb") as out, trace.open("wb") as err:
                child = start(host, *host_args(home, client_mode if role == "client" else "server"),
                              env=env, stdout=out, stderr=err)
            (work / (role + ".pid")).write_text(str(child.pid), encoding="ascii")
            print(f"{role} PID={child.pid}", flush=True)
            actors[role] = child, output, trace
            if role != "client":
                deadline = time.monotonic() + 45
                # stdout may remain buffered in the Windows C runtime.
                # The Mach check-in on stderr precedes the first client lookup.
                name = re.escape(SERVICE.encode())
                ready = (rb"checkin=" + name + rb" " if private else
                         rb"ipc=checkin name=" + name + rb" port=[0-9a-f]+ kr=0 task=\d+\b")
                while not re.search(ready, trace.read_bytes()):
                    if child.poll() is not None or time.monotonic() >= deadline:
                        raise RuntimeError(f"listener did not start, exit={child.poll()}")
                    time.sleep(.05)

        first = "original" if restart else "server"
        if managed:
            trace = work / "server.log"
            if trace.stat().st_size:
                raise RuntimeError("service started before demand")
            actors[first] = session, trace, trace
        else:
            launch(first)
        launch("client")
        if actors[first][0].pid == actors["client"][0].pid:
            raise RuntimeError("expected separate processes")
        if kill_client or restart or kill_daemon:
            child, _, trace = actors["client"]
            deadline = time.monotonic() + 75
            while not (verified := re.search(rb"XPC verified reply nonce=(\d+)\r?\n", trace.read_bytes())):
                if child.poll() is not None or time.monotonic() >= deadline:
                    raise RuntimeError(f"no verified reply before client exit or timeout: {child.poll()}")
                time.sleep(.05)
            if actors[first][0].poll() is not None:
                raise RuntimeError("server exited before forced termination")
            if kill_daemon:
                listener = terminate_listener(session, actors[first][2], kill_daemon=True)
                status = child.wait(timeout=15)
                lines = actors["client"][1].read_bytes()
                log = trace.read_bytes()
                print(lines.decode(errors="replace"), end="")
                replies = re.findall(rb"client reply nonce=(\d+)", lines)
                if (status or lines.count(b"client interrupted") != 1
                        or b"NSCocoaErrorDomain code=4099" not in lines or len(replies) != 2
                        or replies[0] != verified[1] or replies[0] == replies[1]
                        or b"server received nonce=" + replies[1] not in lines
                        or b"PASS code=0 accepted=1 handled=1" not in lines
                        or b"checkin=org.ioswine.test.private " not in log
                        or log.count(b"ipc=session-lost") != 1 or b"ipc=port-destroyed" not in log):
                    raise RuntimeError(f"unexpected client result after daemon loss: {status}")
                print(f"PASS daemon {session.pid} killed, listener {listener} reaped, client {child.pid} handled loss")
                return
            if managed:
                victim_pid = terminate_listener(session, actors[first][2])
            else:
                victim = actors[first][0] if restart else child
                victim.kill()
                victim.wait(timeout=5)
                victim_pid = victim.pid
            print(f"terminated PID={victim_pid} after Foundation verified nonce={verified[1].decode()}", flush=True)
            if restart and not managed:
                if persistent:
                    # Prove the existing send right works while no listener
                    # is running. The guest gets no readiness signal.
                    deadline = time.monotonic() + 20
                    while len(re.findall(rb"ipc=send port=[0-9a-f]+ id=10000000 size=\d+ kr=0\b",
                                         trace.read_bytes())) < 2:
                        if child.poll() is not None or time.monotonic() >= deadline:
                            raise RuntimeError("proxy failed to queue the second request during restart")
                        time.sleep(.05)
                launch("server")
                if not persistent:
                    (work / "client" / "restart-ready").touch()
        tasks = {}
        routes = {}
        if managed:
            trace = actors[first][2]
            deadline = time.monotonic() + 75
            while trace.read_bytes().count(b"service-exit ") < 2:
                if session.poll() is not None or time.monotonic() >= deadline or child.poll() not in (None, 0):
                    raise RuntimeError("managed listener did not restart and exit")
                time.sleep(.05)
            session.stdin.close()
            if session.wait(timeout=5):
                raise RuntimeError("daemon failed during shutdown")
            log = trace.read_bytes()
            starts = re.findall(rb"service-start pid=(\d+)", log)
            exits = re.findall(rb"service-exit pid=(\d+) code=(\d+)", log)
            if (len(starts) != 2 or int(starts[0]) != victim_pid or
                    exits != [(starts[0], b"23"), (starts[1], b"0")] or
                    int(starts[1]) in (session.pid, child.pid, victim_pid)):
                raise RuntimeError(f"unexpected managed service lifecycle: {starts}, {exits}")
            print(f"daemon PID={session.pid}, replacement PID={starts[1].decode()}")
            original, _, replacement = log.partition(b"service-exit ")
            for role, pid, part in (("original", starts[0], original), ("server", starts[1], replacement)):
                (work / (role + ".pid")).write_bytes(pid)
                output = work / (role + ".out")
                output.write_bytes(b"".join(line for line in part.splitlines(keepends=True)
                                            if b"NamedListenerProbe:" in line))
                route = work / (role + ".route")
                route.write_bytes(part)
                actors[role] = session, output, route

        for role in (("original", "client", "server") if restart else ("client", "server")):
            child, output, trace = actors[role]
            if managed and role != "client":
                status = int(exits[0 if role == "original" else 1][1])
            else:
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
            if role == "original" or (role == "client" and kill_client):
                if status == 0:
                    raise RuntimeError("target exited normally instead of being terminated")
            elif status or b"PASS code=0 " + expected not in lines:
                raise RuntimeError(f"{role} failed, exit={status}")
            log = trace.read_bytes()
            action = b"checkin" if role != "client" else b"lookup"
            registration = re.search(rb"ipc=" + action + rb" name=" + re.escape(SERVICE.encode()) +
                                     rb" port=[0-9a-f]+ kr=0 task=(\d+)\b", log)
            if not registration:
                raise RuntimeError(f"missing shared service {action.decode()}")
            if role != "client" and not re.search(rb"connection=[0-9a-f]+ service=[0-9a-f]+ match=1 mig=3240\b", log):
                raise RuntimeError("Foundation connection did not match the listener")
            tasks[role] = int(registration[1])
            routes[role] = set()
            for op, msg, size, source in re.findall(
                    rb"ipc=(send|recv) port=[0-9a-f]+ id=([0-9a-f]+) size=(\d+) kr=0\b(?: sender=(\d+))?", log):
                routes[role].add((op, int(msg, 16), int(size), int(source or 0)))
        # Match both the transport's task identity and the XPC message.
        # The two hosts allocate their Mach port names independently.
        if len(set(tasks.values())) != len(actors) or min(tasks.values()) <= 1:
            raise RuntimeError(f"invalid session task identities: {tasks}")

        def check_route(sender, receiver, message):
            sizes = {size for op, msg, size, _ in routes[sender] if op == b"send" and msg == message}
            if not any((b"recv", message, size, tasks[sender]) in routes[receiver] for size in sizes):
                raise RuntimeError(f"missing {sender} -> {receiver} route for {message:x}: {tasks} {routes}")
            print(f"{sender} task={tasks[sender]} -> {receiver} task={tasks[receiver]} "
                  f"id={message:x} bytes={sorted(sizes)}")

        for listener in (("original", "server") if restart else ("server",)):
            check_route("client", listener, 0x77303074)
            check_route("client", listener, 0x10000000)
            check_route(listener, "client", 0x20000000)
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
        received = re.findall(rb"server received nonce=(\d+)", server)
        if restart:
            log = actors["client"][2].read_bytes()
            if (client.count(b"client interrupted") != 1 or b"ipc=port-destroyed" not in log
                    or log.count(b"ipc=lookup name=" + SERVICE.encode() + b" ") != (1 if persistent else 2)):
                raise RuntimeError("missing interruption or replacement service lookup")
            if persistent:
                ports = re.findall(rb"ipc=send port=([0-9a-f]+) id=77303074 size=52 kr=0\b", log)
                if (client.count(b"client resume") != 1 or len(ports) != 2 or ports[0] != ports[1]
                        or b"restart-ready" in log):
                    raise RuntimeError("expected one connection and two handshakes on the same service port")
            received.insert(0, verified[1])
        if (len(set(sent)) != (2 if restart else 1) or sent != received
                or sent != re.findall(rb"client reply nonce=(\d+)", client)):
            raise RuntimeError("incomplete Foundation round trip or disconnect")



@contextmanager
def managed_catalog(daemon, manifest, diagnostics):
    """Start a private catalog and keep its control pipe and evidence together."""
    clean = clean_session_environment()
    with diagnostics.open("wb") as log:
        server = subprocess.Popen([daemon, "--catalog", manifest], env=clean, stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE, stderr=log)
        try:
            ready = queue.Queue(maxsize=1)
            threading.Thread(target=lambda: ready.put(server.stdout.readline(4096)), daemon=True).start()
            try:
                endpoints = json.loads(ready.get(timeout=15))
            except (queue.Empty, ValueError) as error:
                raise RuntimeError("managed catalog did not supply valid endpoints") from error
            if (not isinstance(endpoints, dict) or not endpoints
                    or not all(session_endpoint(value) for value in endpoints.values())
                    or len(set(endpoints.values())) != len(endpoints)):
                raise RuntimeError("managed catalog returned invalid or duplicate endpoints")
            yield server, endpoints, clean
        finally:
            try:
                server.stdin.close()
            except BrokenPipeError:
                pass
            try:
                server.wait(timeout=10)
            except subprocess.TimeoutExpired:
                server.kill()
                server.wait(timeout=10)
            server.stdout.close()


def catalog_run(host, daemon, sysroot, program, folder):
    """One authenticated catalog, two actual Foundation services and scoped lookup."""
    secondary = NOTIFY_LISTENER
    def args(data, role, service):
        data.mkdir()
        return [str(v) for v in ("--sysroot", sysroot, "--network", "off", "--home", data,
                                  "--trace", "--timeout-ms", "75000", "--instruction-limit",
                                  "3000000000", program, role, service)]
    manifest = folder / "catalog.json"
    manifest.write_text(json.dumps({
        "services": [{"name": name, "arguments": args(folder / f"server-{key}", "server", key)}
                     for name, key in ((SERVICE, "a"), (secondary, "b"))],
        "clients": [{"id": "both", "services": [SERVICE, secondary]},
                    {"id": "restricted", "services": [SERVICE]}],
    }), encoding="ascii")
    diagnostics = folder / "catalog.log"
    with managed_catalog(daemon, manifest, diagnostics) as (server, endpoints, clean), ExitStack() as cleanup:
        assert endpoints.keys() == {"both", "restricted"}

        def client(grant, role, name, *, suffix=""):
            label = f"{grant}-{role}-{name}{suffix}"
            env = dict(clean, WSM_SESSION=endpoints[grant], IUWP_IPC_SERVICES=SERVICE + "," + secondary)
            out = cleanup.enter_context((folder / (label + ".out")).open("wb"))
            err = folder / (label + ".log")
            proc = subprocess.Popen([host, *args(folder / label, role, name)],
                                    stdout=out, stderr=cleanup.enter_context(err.open("wb")), env=env)
            def reap():
                if proc.poll() is None:
                    proc.kill()
                proc.wait(timeout=10)
            cleanup.callback(reap)
            return proc, Path(out.name), err

        denied, _, deny_trace = client("restricted", "no", "b")
        assert denied.wait(timeout=35) == 0, deny_trace.read_bytes()[-1800:]
        assert b" bootstrap-lookup=" + NOTIFICATION_CENTER.encode() in deny_trace.read_bytes()
        assert b" name=" + secondary.encode() + b" port=0 kr=71" in deny_trace.read_bytes()
        assert b"service-start" not in diagnostics.read_bytes()

        # Keep the first XPC connection alive while the second listener is
        # started, so two Foundation services run in the same WSM session.
        first, _, first_trace = client("both", "hold", "a")
        deadline = time.monotonic() + 55
        while b"XPC verified reply nonce=" not in first_trace.read_bytes():
            assert first.poll() is None and time.monotonic() < deadline, first_trace.read_bytes()[-1800:]
            time.sleep(.025)
        second, _, second_trace = client("both", "hold", "b")
        deadline = time.monotonic() + 55
        while b"XPC verified reply nonce=" not in second_trace.read_bytes():
            assert first.poll() is None and second.poll() is None and time.monotonic() < deadline
            time.sleep(.025)
        assert b" bootstrap-lookup=" + NOTIFICATION_CENTER.encode() in second_trace.read_bytes()
        shared, shared_out, shared_trace = client("restricted", "client", "a")
        assert shared.wait(timeout=60) == 0, shared_trace.read_bytes()[-1800:]
        assert b"PASS code=0" in shared_out.read_bytes()

        record = diagnostics.read_bytes()
        starts = re.findall(rb"service-start pid=(\d+) name=([^\r\n]+)", record)
        assert len(starts) == 2 and len({pid for pid, _ in starts}) == 2, starts
        scope = {name.decode(): int(pid) for pid, name in starts}
        assert set(scope) == {SERVICE, secondary}
        tasks = re.findall(rb"ipc=checkin name=([^ ]+) port=[0-9a-f]+ kr=0 task=(\d+)", record)
        assert len(set(tasks)) == 2, tasks
        server.stdin.write(f"retire {SERVICE}\n".encode("ascii"))
        server.stdin.flush()
        retired = f"service-exit pid={scope[SERVICE]} ".encode("ascii")
        deadline = time.monotonic() + 10
        while retired not in diagnostics.read_bytes():
            assert server.poll() is None and time.monotonic() < deadline
            time.sleep(.025)
        stale, _, denied_after = client("both", "no", "a")
        assert stale.wait(timeout=35) == 0, denied_after.read_bytes()[-1800:]
        assert b" name=" + SERVICE.encode() + b" port=0 kr=71" in denied_after.read_bytes()
        surviving, survivor_out, survivor_trace = client("both", "client", "b", suffix="-after-retire")
        assert surviving.wait(timeout=60) == 0, survivor_trace.read_bytes()[-1800:]
        assert b"PASS code=0" in survivor_out.read_bytes()
        assert re.findall(rb"service-start pid=(\d+) name=([^\r\n]+)", diagnostics.read_bytes()) == starts
        # No remaining grant authorizes the second listener after this revoke.
        # The two original clients have not been told to exit.
        server.stdin.write(b"revoke both\n")
        server.stdin.flush()
        assert server.wait(timeout=10) == 0
        record = diagnostics.read_bytes()
        assert b"catalog-client-revoked id=both" in record
        assert f"service-exit pid={scope[secondary]} ".encode("ascii") in record
        assert first.poll() is None and second.poll() is None
        print(f"catalog PID={server.pid}, services={scope}, WSM service tasks={tasks}")
        print(f"restricted denied secondary (113), clients {first.pid}/{shared.pid} used the same first service")
        print("Retired the first service, reused the second worker, then reaped it after its last grant was revoked.")

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("--ioswine", type=Path, default=ROOT / ".cache/ioswine")
    parser.add_argument("--host", type=Path, default=default_host())
    parser.add_argument("--daemon", type=Path)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--catalog", action="store_true", help="check two Foundation services and per-client grants")
    mode.add_argument("--kill-daemon", action="store_true", help="verify process cleanup and client interruption")
    mode.add_argument("--on-demand", action="store_true", help="verify automatic service startup and restart on the same proxy")
    mode.add_argument("--keep-service", action="store_true", help="reuse the proxy while the listener restarts")
    mode.add_argument("--restart-server", action="store_true", help="restart the listener after one reply")
    mode.add_argument("--kill-client", action="store_true", help="terminate the client before it can invalidate")
    mode.add_argument("--other-service", action="store_true", help="grant the client a different service name")
    mode.add_argument("--private", action="store_true", help="check that unshared listeners stay private")
    parser.add_argument("--logs", type=Path, help="retain output in a new directory")
    args = parser.parse_args()
    if args.daemon is None:
        directory = args.host.parent if args.on_demand or args.kill_daemon or args.catalog else ROOT / ".cache/wsm-phase3/bin/release"
        args.daemon = directory / "phase3-sessiond.exe"
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        if args.logs:
            args.logs.mkdir()
        program = build(args.ioswine.resolve(), folder, NAME,
                        adapt_source=lambda source: split_roles(source, catalog=args.catalog))
        if args.catalog:
            catalog_run(args.host.resolve(), args.daemon.resolve(), args.sysroot.resolve(), program, args.logs or folder)
            raise SystemExit(0)
        run(args.host.resolve(), args.daemon.resolve(), args.sysroot.resolve(), program, args.logs or folder,
            args.private, args.kill_client, args.other_service, args.restart_server or args.keep_service or args.on_demand,
            args.keep_service or args.on_demand, args.on_demand or args.kill_daemon, args.kill_daemon)

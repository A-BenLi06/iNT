# SPDX-License-Identifier: GPL-3.0-or-later
"""Verify original iOS notifyd through the Hybrid WSM catalog on Windows x64."""
import argparse
from contextlib import ExitStack, contextmanager
from hashlib import file_digest
import json
from pathlib import Path
import re
import shutil
import subprocess
import time
from uuid import uuid4

from named_listener import default_host
from named_session import managed_catalog

LISTENER = "org.iuwp.notifyd"
PUBLIC_NAME = "com.apple.system.notification_center"
VALUE = 4198461


def digest(path):
    with path.open("rb") as source:
        return file_digest(source, "sha256").hexdigest()


@contextmanager
def run_probe(host, sysroot, program, folder, env, mode, key):
    folder.mkdir()
    output, trace = folder / "stdout.log", folder / "stderr.log"
    home = folder / "Data"
    home.mkdir()
    with output.open("wb") as out, trace.open("wb") as err:
        child = subprocess.Popen([host, "--sysroot", sysroot, "--home", home, "--network", "off",
                                  "--trace", "--timeout-ms", "30000", "--instruction-limit", "2000000000",
                                  program, mode, key], env=env, stdout=out, stderr=err)
        try:
            yield child, output, trace
        finally:
            if child.poll() is None:
                child.terminate()
            child.wait(timeout=10)


def until(description, check, process, seconds):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if result := check():
            return result
        if process.poll() is not None:
            raise RuntimeError(f"{description}: guest exited {process.returncode}")
        time.sleep(.05)
    raise TimeoutError(description)


def check_registration(trace, diagnostics):
    client = trace.read_text(encoding="utf-8", errors="replace")
    listener = re.escape(LISTENER)
    route = re.search(rf"bootstrap-lookup={re.escape(PUBLIC_NAME)} ipc=lookup name={listener} "
                      r"port=[0-9a-f]+ kr=0 task=(\d+)", client)
    if route is None:
        return None
    worker = diagnostics.read_text(encoding="utf-8", errors="replace")
    start = re.findall(rf"service-start pid=(\d+) name={listener}(?=\s|$)", worker)
    check_in = re.search(rf"ipc=checkin name={listener} port=([0-9a-f]+) kr=0 task=(\d+)", worker)
    if len(start) > 1:
        raise RuntimeError("catalog started more than one notifyd worker")
    if not start or check_in is None:
        return None
    port, task = check_in.groups()
    if task == route[1]:
        raise RuntimeError("client and worker have the same WSM task")
    queued = re.search(rf"ipc=recv port={port} id=([0-9a-f]+) size=(\d+) kr=0 sender={route[1]}\b", worker)
    if queued is None:
        return None
    return {"workerPid": int(start[0]), "workerTask": int(task), "clientTask": int(route[1]),
            "receivePort": port, "queuedMessageId": int(queued[1], 16),
            "queuedMessageBytes": int(queued[2])}


def check_roundtrip(listener, poster):
    for (process, output, _), expected in (
        (poster, {"register-check status=0", "set status=0", "post status=0"}),
        (listener, {"register-mach status=0", "receive status=0"}),
    ):
        status = process.wait(timeout=25)
        text = output.read_text(encoding="utf-8")
        expected.update({"get status=0", f"state={VALUE}", "cancel status=0"})
        if status or not expected.issubset(text.splitlines()):
            raise RuntimeError(f"notify probe {process.pid} exited {status}: {text.strip()}")


def check_revocation(daemon, listener, report):
    process, output, trace = listener
    until("waiting for a synchronous libnotify reply",
          lambda: re.search(r"ipc=send port=[0-9a-f]+ id=[0-9a-f]+ size=\d+ kr=0 -> waiting thread=",
                            trace.read_text(encoding="utf-8", errors="replace")), process, 10)
    daemon.stdin.write(b"revoke listener\n")
    daemon.stdin.flush()
    status = process.wait(timeout=10)
    guest = trace.read_text(encoding="utf-8", errors="replace")
    if (status != 30 or "register-mach status=9" not in output.read_text(encoding="utf-8").splitlines()
            or "ipc=reply-abandoned" not in guest):
        raise RuntimeError(f"libnotify did not return a guest registration error after revocation (exit {status})")
    report["revokedReplyReturned"] = True


def verify(options, report):
    sysroot, host, program, evidence = (path.resolve() for path in
                                        (options.sysroot, options.host, options.probe, options.evidence_dir))
    firmware_image = sysroot / "usr/sbin/notifyd"
    bundle = evidence / "Service"
    bundle.mkdir()
    original = bundle / "notifyd"
    report["workerSha256"] = digest(firmware_image)
    report["hostSha256"] = digest(host)
    report["probeSha256"] = digest(program)
    daemon_path = host.with_name("phase3-sessiond.exe")
    report["sessionDaemonSha256"] = digest(daemon_path)
    report["sessionBridgeSha256"] = digest(host.with_name("iuwp_phase3.dll"))
    shutil.copyfile(firmware_image, original)
    if digest(original) != report["workerSha256"]:
        raise RuntimeError("copied notifyd differs from the original firmware image")
    home = evidence / "ServiceData"
    home.mkdir()
    manifest = evidence / "catalog.json"
    arguments = ["--sysroot", sysroot, "--home", home, "--network", "off", "--trace",
                 "--timeout-ms", 60000, "--instruction-limit", 2500000000, original,
                 "-shm_pages", 0, "-service", LISTENER]
    manifest.write_text(json.dumps({
        "services": [{"name": LISTENER, "arguments": list(map(str, arguments))}],
        "clients": [{"id": "listener", "services": [LISTENER]}, {"id": "poster", "services": [LISTENER]},
                    {"id": "outside", "services": []}],
    }), encoding="ascii")
    diagnostics = evidence / "catalog.log"
    key = f"org.iuwp.test.notify.{uuid4().hex}"
    with managed_catalog(daemon_path, manifest, diagnostics) as (daemon, endpoints, env):
        if endpoints.keys() != {"listener", "poster", "outside"}:
            raise RuntimeError("unexpected catalog grants")
        report["catalogPid"] = daemon.pid

        def client(grant, mode):
            private = dict(env, WSM_SESSION=endpoints[grant], IUWP_IPC_SERVICES=LISTENER)
            return run_probe(host, sysroot, program, evidence / grant, private, mode, key)

        with client("outside", "listen") as (outsider, output, trace):
            status = outsider.wait(timeout=25)
            denied = re.search(rf"bootstrap-lookup={re.escape(PUBLIC_NAME)} ipc=lookup name={re.escape(LISTENER)} "
                               r"port=0 kr=71", trace.read_text(encoding="utf-8", errors="replace"))
            if status != 30 or "register-mach status=9" not in output.read_text(encoding="utf-8") or not denied:
                raise RuntimeError(f"unauthorized libnotify check returned {status}, expected server not found")
            if "service-start" in diagnostics.read_text(encoding="utf-8", errors="replace"):
                raise RuntimeError("an unauthorized client started the worker")
            report["outsideLookupDenied"] = True

        with ExitStack() as leases:
            listener = leases.enter_context(client("listener", "listen"))
            report["listenerPid"] = listener[0].pid
            report["registration"] = until(
                "waiting for original notifyd registration and an authorized libnotify request",
                lambda: check_registration(listener[2], diagnostics), listener[0], 25)
            if options.revoke:
                check_revocation(daemon, listener, report)
            if options.roundtrip:
                until("waiting for libnotify to register a notification token",
                      lambda: re.search(r"^registered port=\d+ token=\d+$", listener[1].read_text(encoding="utf-8"),
                                        re.MULTILINE), listener[0], 25)
                poster = leases.enter_context(client("poster", "post"))
                report["posterPid"] = poster[0].pid
                check_roundtrip(listener, poster)
                poster_call = check_registration(poster[2], diagnostics)
                registration = report["registration"]
                if (not poster_call or poster_call["workerPid"] != registration["workerPid"]
                        or poster_call["clientTask"] == registration["clientTask"]):
                    raise RuntimeError("poster did not use an independent task with the same original notifyd")
                report["posterRegistration"] = poster_call
                report["businessRoundtrip"] = True

    if daemon.returncode:
        raise RuntimeError(f"catalog exited {daemon.returncode}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("--host", type=Path, default=default_host())
    parser.add_argument("--probe", type=Path, required=True, help="ARM64 Mach-O built by tests/notify.py")
    parser.add_argument("--evidence-dir", type=Path, required=True)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--roundtrip", action="store_true", help="require state read/write and notification delivery")
    mode.add_argument("--revoke", action="store_true", help="revoke a client waiting for the service reply")
    options = parser.parse_args()
    options.evidence_dir.mkdir(parents=True)
    report = {"mode": "roundtrip" if options.roundtrip else "revocation" if options.revoke else "registration",
              "outsideLookupDenied": False, "businessRoundtrip": None, "workerReaped": False}
    try:
        verify(options, report)
    except (OSError, RuntimeError, ValueError, subprocess.TimeoutExpired) as error:
        report["error"] = str(error)
        if options.roundtrip:
            report["businessRoundtrip"] = False
    if registration := report.get("registration"):
        pid = registration["workerPid"]
        log = (options.evidence_dir / "catalog.log").read_text(encoding="utf-8", errors="replace")
        report["eventPublisherMessages"] = sorted(set(re.findall(
            r"mach_msg2_trap\[-47\][^\r\n]*\b(40000193|40000196)[0-9a-f]{8}\b", log)))
        report["workerReaped"] = f"service-exit pid={pid} " in log
        if not report["workerReaped"]:
            report.setdefault("error", f"catalog did not reap notifyd {pid}")
    path = options.evidence_dir / "verification.json"
    path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(path)
    if "error" in report:
        print(report["error"])
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

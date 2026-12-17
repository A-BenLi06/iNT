"""Run the Windows CLI in a fresh, capability-free AppContainer, without installing a package."""
import ctypes as c
from ctypes import wintypes as w
from contextlib import contextmanager
import msvcrt
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time
import uuid

kernel = c.WinDLL("kernel32", use_last_error=True)
advapi = c.WinDLL("advapi32", use_last_error=True)
userenv = c.WinDLL("userenv", use_last_error=True)
BUILD = Path(__file__).resolve().parents[1] / "build"
P = c.c_void_p
SIZE = c.c_size_t
SECURITY_CAPABILITIES = 0x00020009
HANDLE_LIST = 0x00020002
EXTENDED_STARTUPINFO_PRESENT = 0x80000
STARTF_USESTDHANDLES = 0x100
CREATE_NO_WINDOW = 0x08000000
TOKEN_QUERY = 8
TOKEN_IS_APP_CONTAINER = 29


class Capabilities(c.Structure):
    _fields_ = [("sid", P), ("capabilities", P), ("count", w.DWORD), ("reserved", w.DWORD)]


class StartupInfoEx(c.Structure):
    _fields_ = [("size", w.DWORD), ("reserved", P), ("desktop", P), ("title", P),
                ("position_and_size", w.DWORD * 7), ("flags", w.DWORD),
                ("show", w.WORD), ("reserved_size", w.WORD), ("reserved_ptr", P),
                ("stdin", w.HANDLE), ("stdout", w.HANDLE), ("stderr", w.HANDLE),
                ("attributes", P)]


class ProcessInfo(c.Structure):
    _fields_ = [("process", w.HANDLE), ("thread", w.HANDLE),
                ("pid", w.DWORD), ("tid", w.DWORD)]


def api(module, name, result, *args):
    func = getattr(module, name)
    func.restype, func.argtypes = result, args
    return func


create_profile = api(userenv, "CreateAppContainerProfile", c.c_long,
                     w.LPCWSTR, w.LPCWSTR, w.LPCWSTR, P, w.DWORD, P)
delete_profile = api(userenv, "DeleteAppContainerProfile", c.c_long, w.LPCWSTR)
sid_string = api(advapi, "ConvertSidToStringSidW", w.BOOL, P, P)
free_sid = api(advapi, "FreeSid", P, P)
local_free = api(kernel, "LocalFree", P, P)
init_attrs = api(kernel, "InitializeProcThreadAttributeList", w.BOOL, P, w.DWORD, w.DWORD, P)
update_attrs = api(kernel, "UpdateProcThreadAttribute", w.BOOL, P, w.DWORD, SIZE, P, SIZE, P, P)
delete_attrs = api(kernel, "DeleteProcThreadAttributeList", None, P)
create_process = api(kernel, "CreateProcessW", w.BOOL, w.LPCWSTR, w.LPWSTR, P, P,
                     w.BOOL, w.DWORD, P, w.LPCWSTR, P, P)
open_token = api(advapi, "OpenProcessToken", w.BOOL, w.HANDLE, w.DWORD, P)
query_token = api(advapi, "GetTokenInformation", w.BOOL, w.HANDLE, c.c_int, P, w.DWORD, P)
wait = api(kernel, "WaitForSingleObject", w.DWORD, w.HANDLE, w.DWORD)
exit_code = api(kernel, "GetExitCodeProcess", w.BOOL, w.HANDLE, P)
close = api(kernel, "CloseHandle", w.BOOL, w.HANDLE)
terminate = api(kernel, "TerminateProcess", w.BOOL, w.HANDLE, w.UINT)


def checked(ok):
    if not ok:
        raise c.WinError(c.get_last_error())


@contextmanager
def profile():
    name = "iUWP.Test." + uuid.uuid4().hex
    sid = P()
    hr = create_profile(name, name, "iUWP execution test", None, 0, c.byref(sid))
    if hr < 0:
        raise c.WinError(hr)
    try:
        text = w.LPWSTR()
        checked(sid_string(sid, c.byref(text)))
        try:
            yield sid, text.value
        finally:
            local_free(text)
    finally:
        free_sid(sid)
        hr = delete_profile(name)
        if hr < 0:
            raise c.WinError(hr)


@contextmanager
def attributes(sid, handles):
    size = SIZE()
    init_attrs(None, 2, 0, c.byref(size))
    attrs = c.create_string_buffer(size.value)
    checked(init_attrs(attrs, 2, 0, c.byref(size)))
    try:
        caps = Capabilities(sid, None, 0, 0)
        checked(update_attrs(attrs, 0, SECURITY_CAPABILITIES, c.byref(caps),
                             c.sizeof(caps), None, None))
        checked(update_attrs(attrs, 0, HANDLE_LIST, handles, c.sizeof(handles), None, None))
        yield c.cast(attrs, P)
    finally:
        delete_attrs(attrs)


def execute(folder, sid, guest):
    exe = str(folder / "iuwp.exe")
    command = c.create_unicode_buffer(subprocess.list2cmdline([exe, guest]))
    with tempfile.TemporaryFile() as output, tempfile.TemporaryFile() as errors, open(os.devnull, "rb") as input_file:
        info = StartupInfoEx()
        info.size, info.flags = c.sizeof(info), STARTF_USESTDHANDLES
        info.stdin = msvcrt.get_osfhandle(input_file.fileno())
        info.stdout = msvcrt.get_osfhandle(output.fileno())
        info.stderr = msvcrt.get_osfhandle(errors.fileno())
        handles = (w.HANDLE * 3)(info.stdin, info.stdout, info.stderr)
        for handle in handles:
            os.set_handle_inheritable(handle, True)
        proc = ProcessInfo()
        with attributes(sid, handles) as attrs:
            info.attributes = attrs
            checked(create_process(exe, command, None, None, True,
                                   EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW,
                                   None, str(folder), c.byref(info), c.byref(proc)))
        close(proc.thread)
        try:
            token = w.HANDLE()
            checked(open_token(proc.process, TOKEN_QUERY, c.byref(token)))
            try:
                flag, size = w.DWORD(), w.DWORD()
                checked(query_token(token, TOKEN_IS_APP_CONTAINER, c.byref(flag), c.sizeof(flag), c.byref(size)))
                if flag.value != 1:
                    raise RuntimeError("child did not enter AppContainer")
            finally:
                close(token)
            if wait(proc.process, 15000) != 0:
                terminate(proc.process, 125)
                wait(proc.process, 5000)
                raise TimeoutError(guest)
            code = w.DWORD()
            checked(exit_code(proc.process, c.byref(code)))
        finally:
            close(proc.process)
        output.seek(0)
        errors.seek(0)
        return code.value, output.read(), errors.read()


@contextmanager
def staging():
    # Windows may hold the image section briefly after the process exits.
    folder = tempfile.TemporaryDirectory()
    try:
        yield folder.name
    finally:
        for attempt in range(6):
            try:
                folder.cleanup()
                break
            except PermissionError as error:
                if error.winerror not in (5, 32) or attempt == 5:
                    raise
                time.sleep(0.05 * 2 ** attempt)


def main():
    cases = {"hello": (42, b"Hello from ARM64 iOS!\n", b""),
             "memory": (17, b"AB", b"ok\n"),
             "environment": (0, b"", b""),
             "machvm": (0, b"MVM", b""),
             "sysctl": (0, b"", b""),
             "ports": (0, b"ipc ok\n", b""),
             "rights": (0, b"", b""),
             "remap": (0, b"", b""),
             "portset": (0, b"", b""),
             "portattrs": (0, b"", b""),
             "mktimer": (0, b"", b""),
             "notifications": (0, b"", b""),
             "machwait": (0, b"", b""),
             "services": (0, b"", b""),
             "workqueue": (0, b"", b""),
             "machevent": (0, b"", b""),
             "timer": (0, b"", b""),
             "ulock": (0, b"", b"")}
    with profile() as (sid, name), staging() as tmp:
        folder = Path(tmp)
        # Only the temporary copies receive read and execute access for this SID.
        subprocess.run(["icacls", tmp, "/grant", f"*{name}:(OI)(CI)RX"],
                       check=True, stdout=subprocess.DEVNULL)
        for item in ["iuwp.exe", "unicorn.dll", *cases]:
            shutil.copyfile(BUILD / item, folder / item)
        for guest, expected in cases.items():
            actual = execute(folder, sid, guest)
            if actual != expected:
                raise RuntimeError(f"{guest}: expected {expected!r}, got {actual!r}")
            print(f"AppContainer {guest}: exit={actual[0]}, output={actual[1]!r}")


if __name__ == "__main__":
    main()

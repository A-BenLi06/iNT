"""Install, remove, list and launch unencrypted development IPAs on Windows x64 or ARM64."""
import argparse
from concurrent.futures import FIRST_COMPLETED, ThreadPoolExecutor, wait
from contextlib import contextmanager, ExitStack
import ctypes
from ctypes import wintypes
import hashlib
import json
import mmap
import os
from pathlib import Path
import plistlib
import re
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
from threading import Event
from typing import NamedTuple
import uuid
import xml.parsers.expat
import zipfile
import zlib

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "third_party/idroid/scripts"))
import ipa_preflight as upstream

MAX_INSTALL = 2 << 30
MAX_IMAGE = 256 << 20
MAX_PLIST = 16 << 20
MAX_SPAWN_HELPERS = 16
ALREADY_INSTALLED = 80  # ERROR_FILE_EXISTS, distinct from upstream preflight errors
LOCALE_NAME_MAX_LENGTH = 85
# plistlib can also raise LookupError for unknown XML encodings or malformed
# dictionaries, and AttributeError for malformed dates.
PLIST_ERRORS = (ValueError, LookupError, AttributeError, TypeError, OverflowError, RuntimeError,
                plistlib.InvalidFileException, xml.parsers.expat.ExpatError, struct.error)
HOSTS = {0x8664: "iuwp.exe", 0xAA64: "iuwp-arm64.exe"}  # IMAGE_FILE_MACHINE_AMD64, ARM64
NETWORK_MODES = ("off", "loopback", "client")
PASTEBOARD_MODES = ("off", "local", "isolated")
PRIVATE_PASTEBOARD = "org.iuwp.private-pasted"
SESSION_ENVIRONMENT = ("WSM_SESSION", "IUWP_IPC_SERVICE", "IUWP_IPC_SERVICES", "IUWP_KEEP_SERVICE")
PASTEBOARD_TRANSFER_KEYS = ("export-pasteboard", "import-pasteboard")


def native_machine():
    # A Python process running under emulation may have a different machine type.
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.GetCurrentProcess.restype = ctypes.c_void_p
    machine = ctypes.c_ushort
    kernel.IsWow64Process2.argtypes = (ctypes.c_void_p, ctypes.POINTER(machine), ctypes.POINTER(machine))
    process, native = machine(), machine()
    if not kernel.IsWow64Process2(kernel.GetCurrentProcess(), ctypes.byref(process), ctypes.byref(native)):
        raise ctypes.WinError(ctypes.get_last_error())
    return native.value


def default_host():
    machine = native_machine()
    if machine not in HOSTS:
        raise ValueError(f"unsupported Windows machine {machine:#x}, specify --host")
    return ROOT / "build" / HOSTS[machine]


def component(value):
    if (not isinstance(value, str) or not value or value.endswith((".", " "))
            or any(ch in '<>:"/\\|?*' or ord(ch) < 32 for ch in value)
            or os.path.isreserved(value)):
        raise ValueError(f"invalid Windows path component {value!r}")
    return value


def location(library, identifier):
    if not re.fullmatch(r"[a-zA-Z0-9.-]+", identifier):
        raise ValueError("invalid bundle identifier")
    return library / hashlib.sha256(identifier.encode()).hexdigest()


def checked(path):
    """Reject junctions and symlinks before descending into installed content."""
    entry = path.lstat()
    if (stat.S_ISLNK(entry.st_mode) or getattr(entry, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT
            or (stat.S_ISREG(entry.st_mode) and entry.st_nlink != 1)):
        raise ValueError(f"unexpected link at {path.name}")
    return entry


def directory(path, *, create=False):
    try:
        entry = checked(path)
    except FileNotFoundError:
        if not create:
            raise
        try:
            path.mkdir()
        except FileExistsError:
            pass  # A concurrent launch may have created it. Validate it too.
        entry = checked(path)
    if not stat.S_ISDIR(entry.st_mode):
        raise ValueError(f"expected a directory at {path.name}")


def check_library(library, *, create=False):
    # Check every component before creating anything below it. Recursive
    # mkdir could otherwise follow a junction above a missing library.
    root = Path(os.path.abspath(library))
    for path in (*reversed(root.parents), root):
        directory(path, create=create)


@contextmanager
def hold_installation(home, *, removing=False):
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.CreateFileW.argtypes = (wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD,
                                  ctypes.c_void_p, wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE)
    kernel.CreateFileW.restype = wintypes.HANDLE
    kernel.CloseHandle.argtypes = (wintypes.HANDLE,)
    kernel.GetFileInformationByHandleEx.argtypes = (wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD)
    list_and_read_attributes = 0x81
    delete_access = 0x10000
    share_read_write = 3
    open_existing = 3
    open_directory_no_reparse = 0x02200000
    access = list_and_read_attributes | (delete_access if removing else 0)
    handle = kernel.CreateFileW(str(home), access, share_read_write, None, open_existing,
                               open_directory_no_reparse, None)
    if handle == wintypes.HANDLE(-1).value:
        error = ctypes.get_last_error()
        if error == 32:
            raise ValueError("close the app or wait for its current library operation to finish")
        raise ctypes.WinError(error)
    try:
        # FILE_ATTRIBUTE_TAG_INFO reports attributes on the opened object.
        attributes = (wintypes.DWORD * 2)()
        if not kernel.GetFileInformationByHandleEx(handle, 9, attributes, ctypes.sizeof(attributes)):
            raise ctypes.WinError(ctypes.get_last_error())
        if not attributes[0] & stat.FILE_ATTRIBUTE_DIRECTORY or attributes[0] & stat.FILE_ATTRIBUTE_REPARSE_POINT:
            raise ValueError(f"expected a regular installation directory at {home.name}")
        yield kernel, handle
    finally:
        kernel.CloseHandle(handle)


def remove_installation(library, identifier):
    # Same-volume rename of the leased directory keeps its data recoverable.
    library = Path(os.path.abspath(library))
    check_library(library)
    home = location(library, identifier)
    archive = library / f".removed-{home.name}-{uuid.uuid4().hex}"
    with hold_installation(home, removing=True) as (kernel, handle):
        installation(home, identifier)

        class RenameInfo(ctypes.Structure):
            _fields_ = [("flags", wintypes.DWORD), ("root", wintypes.HANDLE),
                        ("length", wintypes.DWORD), ("filename", wintypes.WCHAR * 1)]

        target = str(archive).encode("utf-16-le")
        offset = RenameInfo.filename.offset
        buffer = ctypes.create_string_buffer(offset + len(target) + ctypes.sizeof(wintypes.WCHAR))
        RenameInfo.from_buffer(buffer).length = len(target)
        ctypes.memmove(ctypes.addressof(buffer) + offset, target, len(target))
        kernel.SetFileInformationByHandle.argtypes = (wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD)
        if not kernel.SetFileInformationByHandle(handle, 3, buffer, len(buffer)):  # FileRenameInfo
            raise ctypes.WinError(ctypes.get_last_error())
    return archive


def prepare_data(home):
    """Fill missing container directories on install and on older apps' first launch."""
    # Matches ioswine tools/qrun. Preserve the existing home across updates.
    data = home / "data"
    directory(data, create=True)
    for name in ("Documents", "Library", "tmp"):
        directory(data / name, create=True)
    for name in ("Application Support", "Caches", "Preferences", "SharedResources"):
        directory(data / "Library" / name, create=True)
    return data


def installation(home, identifier=None):
    directory(home)
    manifest = home / "current.json"
    if checked(manifest).st_size > 65536:
        raise ValueError("oversized installation record")
    record = json.loads(manifest.read_text(encoding="utf-8"))
    if (not isinstance(record, dict) or not isinstance(record.get("identifier"), str)
            or (identifier is not None and record["identifier"] != identifier)
            or location(home.parent, record["identifier"]) != home
            or not isinstance(record.get("version"), str)
            or not re.fullmatch("[0-9a-f]{32}", record["version"])):
        raise ValueError("invalid installation record")
    component(record.get("executable"))
    return record, home / record["version"]


def stage_shell_icon(home, folder, info, staged, record):
    # Preserve an unrelated or manually replaced file, including on update
    # to a package with no icon. Only the installer owns this cache.
    icon = home / "shell.ico"
    try:
        existing = os.path.lexists(icon)
        if existing:
            entry = checked(icon)
            if not stat.S_ISREG(entry.st_mode) or entry.st_size > 1 << 20:
                return None
            previous = installation(home)[0].get("icon_sha256")
            if not previous or hashlib.sha256(icon.read_bytes()).hexdigest() != previous:
                return None
        if __package__:
            from .ipa_icons import write_ico
        else:
            from ipa_icons import write_ico
        if write_ico(folder, info, staged):
            record["icon_sha256"] = hashlib.sha256(staged.read_bytes()).hexdigest()
        return existing
    except (ImportError, OSError, ValueError, SyntaxError, struct.error, zlib.error):
        return None


def spawn_helper_path(relative):
    if not isinstance(relative, str) or len(relative.encode("utf-8")) > 512:
        raise ValueError("invalid installed helper path")
    parts = [component(part) for part in relative.split("/")]
    if any(not part or part.lower().endswith((".app", ".appex", ".xpc")) for part in parts[:-1]):
        raise ValueError("a nested bundle cannot inherit the application's identity")
    if not parts[-1]:
        raise ValueError("invalid installed helper path")
    return relative


def install(library, path, *, new_only=False, expected_id=None):
    with zipfile.ZipFile(path) as archive:
        if sum(i.file_size for i in archive.infolist()) > MAX_INSTALL:
            raise ValueError("uncompressed IPA exceeds installation budget")
        root, members, info, executable, slices = upstream.preflight(archive)
        bundle = info["CFBundleIdentifier"]
        if expected_id is not None and bundle != expected_id:
            raise ValueError("the selected IPA no longer matches the confirmed application")
        name = component(info["CFBundleExecutable"])
        home = location(library, bundle)
        check_library(library, create=True)
        directory(home, create=True)
        current = home / "current.json"
        with hold_installation(home), ExitStack() as stack:
            if new_only and os.path.lexists(current):
                print(bundle)
                return ALREADY_INSTALLED
            tmp = stack.enter_context(tempfile.TemporaryDirectory(dir=home))
            stage = Path(tmp) / "bundle"
            stage.mkdir()
            used = set()
            helpers = {}
            total = 0
            for key in members:
                relative = key.removeprefix(root)
                parts = [component(p) for p in relative.split("/")]
                target = stage.joinpath(*parts)
                if target in used:
                    raise ValueError(f"duplicate Windows path {relative}")
                used.add(target)
                item = upstream.member(archive, members, root, relative, 1)
                total += item.file_size
                if total > MAX_INSTALL:
                    raise ValueError("expanded bundle exceeds installation budget")
                target.parent.mkdir(parents=True, exist_ok=True)
                header = b""
                with archive.open(item) as source, target.open("xb") as dest:
                    if relative == name:
                        # Prefer plain ARM64 when a universal file also contains ARM64e.
                        def subtype(pair):
                            source.seek(pair[0] + 8)
                            return struct.unpack("<I", source.read(4))[0] & 0xffffff
                        start, size = min(slices, key=subtype)
                        if size > MAX_IMAGE:
                            raise ValueError("executable exceeds runtime budget")
                        source.seek(start)
                        dest.write(upstream.read_at(source, start, size, item.file_size))
                    else:
                        # Only thin ARM64 executables in this bundle can use
                        # its direct child path. Other members still install.
                        header = source.read(32)
                        dest.write(header)
                        shutil.copyfileobj(source, dest)
                if (relative != name and item is members[key] and 32 <= item.file_size <= MAX_IMAGE and len(header) == 32
                        and struct.unpack_from("<II", header) == (upstream.MH_MAGIC_64, upstream.ARM64)
                        and struct.unpack_from("<I", header, 12)[0] == 2  # MH_EXECUTE
                        and len(helpers) < MAX_SPAWN_HELPERS):
                    try:
                        helper = spawn_helper_path(relative)
                    except ValueError:
                        continue
                    with target.open("rb") as staged:
                        helpers[helper] = hashlib.file_digest(staged, "sha256").hexdigest()
            version = uuid.uuid4().hex
            record = dict(identifier=bundle, executable=name, version=version)
            if helpers:
                record["spawn_helpers"] = helpers
            staged_icon = Path(tmp) / "shell.ico"
            had_icon = stage_shell_icon(home, stage, info, staged_icon, record)
            manifest = Path(tmp) / "current.json"
            manifest.write_text(json.dumps(record), encoding="utf-8")
            prepare_data(home)
            stage.rename(home / version)
            if new_only:
                try:
                    # On Windows rename fails if another installer published first.
                    manifest.rename(current)
                except FileExistsError:
                    (home / version).rename(stage)
                    print(bundle)
                    return ALREADY_INSTALLED
            else:
                manifest.replace(current)
            # Publish the optional decoration only for the winning install.
            if had_icon is not None:
                try:
                    if installation(home)[1] == home / version:
                        icon = home / "shell.ico"
                        if "icon_sha256" in record:
                            if had_icon:
                                staged_icon.replace(icon)
                            else:
                                staged_icon.rename(icon)
                        elif had_icon:
                            icon.unlink()
                except (OSError, ValueError):
                    pass
        print(bundle)
        return 0


def valid_group(name):
    return (isinstance(name, str) and len(name) <= 127 and ".." not in name
            and not name.endswith(".") and bool(re.fullmatch(r"group\.[a-zA-Z0-9_.-]+", name)))


def group_hints(image, start, size):
    # XML entitlement slot used by tests/ish.py. These are UI suggestions,
    # never evidence of trust or permission to share a container.
    if start < 0 or size < 12 or start + size > len(image):
        return []
    magic, length, count = struct.unpack_from(">III", image, start)
    if magic != 0xfade0cc0 or length > size or count > 128 or 12 + count * 8 > length:
        return []
    for i in range(count):
        kind, at = struct.unpack_from(">II", image, start + 12 + 8 * i)
        if kind != 5:
            continue
        if at < 12 + count * 8 or at + 8 > length:
            return []
        tag, n = struct.unpack_from(">II", image, start + at)
        if tag != 0xfade7171 or not 8 < n <= min(65536, length - at):
            return []
        try:
            fields = plistlib.loads(image[start + at + 8:start + at + n], fmt=plistlib.FMT_XML)
        except PLIST_ERRORS:
            return []
        names = fields.get("com.apple.security.application-groups") if isinstance(fields, dict) else None
        if isinstance(names, list):
            return list(dict.fromkeys(name for name in names if valid_group(name)))[:32]
        return []
    return []


def private_group(home):
    path = home / "private-group.txt"
    try:
        entry = checked(path)
    except FileNotFoundError:
        return None
    if stat.S_ISREG(entry.st_mode) and entry.st_size <= 127:
        value = path.read_text(encoding="ascii")
        if valid_group(value):
            return value
    raise ValueError("invalid private group setting")


def set_private_group(library, identifier, group):
    check_library(library)
    home = location(library, identifier)
    with hold_installation(home):
        record, folder = installation(home, identifier)
        current = private_group(home)
        path = home / "private-group.txt"
        if group is None:
            if current:
                path.unlink()
            return
        directory(folder)
        choices = []
        if embedded_display(folder / record["executable"], choices) or group not in choices:
            raise ValueError("group not declared by the installed UIKit app")
        with tempfile.TemporaryDirectory(dir=home) as temp:
            staged = Path(temp) / path.name
            staged.write_text(group, encoding="ascii")
            staged.replace(path)


def pasteboard_default(home, version):
    path = home / f"pasteboard-{version}.txt"
    try:
        entry = checked(path)
    except FileNotFoundError:
        return None
    if stat.S_ISREG(entry.st_mode) and entry.st_size <= len("isolated"):
        with path.open("rb") as stream:
            mode = stream.read(len("isolated") + 1)
        if mode in (b"local", b"isolated"):
            return mode.decode("ascii")
    raise ValueError("invalid saved pasteboard mode")


def set_pasteboard_default(library, identifier, mode, expected_version):
    if mode not in PASTEBOARD_MODES:
        raise ValueError("invalid pasteboard mode")
    check_library(library)
    home = location(library, identifier)
    with hold_installation(home):
        record, folder = installation(home, identifier)
        version = record["version"]
        if expected_version is not None and version != expected_version:
            raise ValueError("application changed, reopen its clipboard settings")
        path = home / f"pasteboard-{version}.txt"
        if mode == "off":
            path.unlink(missing_ok=True)
            return
        directory(folder)
        if embedded_display(folder / record["executable"]):
            raise ValueError("saved pasteboard modes require an installed UIKit app")
        with tempfile.TemporaryDirectory(dir=home) as temp:
            staged = Path(temp) / "pasteboard.txt"
            staged.write_text(mode, encoding="ascii")
            staged.replace(path)


def embedded_display(path, groups=None):
    # install() extracts a single ARM64 slice. Only a defined N_SECT symbol
    # identifies the embedded presenter, not an import or a string literal.
    if not 32 <= checked(path).st_size <= MAX_IMAGE:
        raise ValueError("invalid executable size")
    with path.open("rb") as stream, mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as image:
        magic, cpu, _, _, count, size = struct.unpack_from("<6I", image)
        end = 32 + size
        if (magic, cpu) != (upstream.MH_MAGIC_64, upstream.ARM64) or end > len(image) or count > size // 8:
            raise ValueError("invalid ARM64 executable")
        offset, table, signature = 32, None, None
        for _ in range(count):
            cmd, length = struct.unpack_from("<II", image, offset)
            if length < 8 or offset + length > end:
                raise ValueError("invalid Mach-O load command")
            if cmd == 2:  # LC_SYMTAB
                if length < 24 or table is not None:
                    raise ValueError("invalid LC_SYMTAB")
                table = struct.unpack_from("<4I", image, offset + 8)
            elif cmd == 0x1d and length == 16:  # LC_CODE_SIGNATURE
                signature = struct.unpack_from("<II", image, offset + 8)
            offset += length
        if groups is not None and signature:
            groups.extend(group_hints(image, *signature))
        if table is None:
            return False
        symbols, count, strings, size = table
        if symbols + count * 16 > len(image) or strings + size > len(image):
            raise ValueError("truncated Mach-O symbol table")
        target = b"_iuwp_submit_frame\0"
        for index in range(symbols, symbols + count * 16, 16):  # nlist_64
            name, kind, section = struct.unpack_from("<IBB", image, index)
            if kind & 0xe0 or (kind & 0x0e) != 0x0e or not section:
                continue
            start = strings + name
            if name + len(target) <= size and image[start:start + len(target)] == target:
                return True
        return False


def language_tags(tag):
    if not isinstance(tag, str) or len(tag) >= LOCALE_NAME_MAX_LENGTH:
        return
    tag = tag.replace("_", "-").lower()
    parent = ctypes.create_unicode_buffer(LOCALE_NAME_MAX_LENGTH)
    while tag:
        yield tag
        # LOCALE_SPARENT includes script fallbacks such as zh-CN -> zh-Hans.
        if ctypes.windll.kernel32.GetLocaleInfoEx(tag, 0x6d, parent, len(parent)):
            tag = parent.value.lower()
        else:
            tag = tag.rpartition("-")[0]


def bundle_strings(raw):
    try:
        strings = plistlib.loads(raw)
        return strings if isinstance(strings, dict) else {}
    except plistlib.InvalidFileException:
        pass
    encoding = "utf-16" if raw.startswith((b"\xff\xfe", b"\xfe\xff")) else "utf-8-sig"
    # Traditional .strings files also allow comments and unquoted keys.
    entries = re.finditer(r'//[^\r\n]*|/\*.*?\*/|"?\b(CFBundleDisplayName|CFBundleName)"?\s*=\s*'
                          r'("(?:[^"\\]|\\.)*")\s*;', raw.decode(encoding), re.DOTALL)
    return {match[1]: json.loads(match[2].replace(r"\U", r"\u")) for match in entries if match[1]}


def display_name(folder, info, preferred):
    def name(fields):
        for key in ("CFBundleDisplayName", "CFBundleName"):
            value = fields.get(key)
            if isinstance(value, str) and value.strip():
                return value.strip()

    locales = {path.stem.replace("_", "-").lower(): path for path in folder.glob("*.lproj")}
    tags = [*language_tags(preferred), *language_tags(info.get("CFBundleDevelopmentRegion")), "base"]
    for tag in dict.fromkeys(tags):
        if tag not in locales:
            continue
        directory = locales[tag]
        checked(directory)
        path = directory / "InfoPlist.strings"
        try:
            if checked(path).st_size <= MAX_PLIST:
                localized = name(bundle_strings(path.read_bytes()))
                if localized:
                    return localized
        except (FileNotFoundError, *PLIST_ERRORS):
            continue
    return name(info) or info["CFBundleExecutable"]


def catalog(library, preferred=None):
    if __package__:
        from .ipa_icons import read_icon
    else:
        from ipa_icons import read_icon

    apps, issues = [], []
    if not preferred:
        default = ctypes.create_unicode_buffer(LOCALE_NAME_MAX_LENGTH)
        ctypes.windll.kernel32.GetUserDefaultLocaleName(default, len(default))
        preferred = default.value
    try:
        check_library(library)
        homes = sorted(library.iterdir())
    except FileNotFoundError:
        homes = []
    for home in homes:
        if not re.fullmatch("[0-9a-f]{64}", home.name):
            continue
        try:
            record, folder = installation(home)
            checked(folder)
            data = home / "data"
            directory(data)
            plist = folder / "Info.plist"
            if checked(plist).st_size > MAX_PLIST:
                raise ValueError("oversized Info.plist")
            info = plistlib.loads(plist.read_bytes())
            if (not isinstance(info, dict) or info.get("CFBundleIdentifier") != record["identifier"]
                    or info.get("CFBundleExecutable") != record["executable"]):
                raise ValueError("Info.plist does not match installation record")
            choices = []
            embedded = embedded_display(folder / record["executable"], choices)
            options = {}
            if choices and not embedded:
                selected = private_group(home)
                options = dict(groups=choices, privateGroup=selected if selected in choices else None)
            if not embedded:
                options["launchVersion"] = record["version"]
                try:
                    options["pasteboardDefault"] = pasteboard_default(home, record["version"])
                except (OSError, ValueError) as error:
                    issues.append(f"{home.name}: {error}")
            apps.append(dict(identifier=record["identifier"], name=display_name(folder, info, preferred),
                             version=str(info.get("CFBundleShortVersionString", "")),
                             build=str(info.get("CFBundleVersion", "")), data=str(data.resolve(strict=True)),
                             embedded=embedded, icon=read_icon(folder, info), **options))
        except (OSError, *PLIST_ERRORS) as error:
            issues.append(f"{home.name}: {error}")
    apps.sort(key=lambda app: (app["name"].casefold(), app["identifier"]))
    return dict(apps=apps, issues=issues)


def show_error(message):
    ctypes.windll.user32.MessageBoxW(None, str(message), "iUWP", 0x10)


def stage_uikit(folder, runtime):
    """Prepare a private read-only guest mount for this launch only."""
    bridge = ROOT / "build/Runtime/iUWPUIKit.dylib"
    if not bridge.is_file():
        raise ValueError("missing UIKit runtime, run ./build.ps1 -Test")
    shutil.copyfile(bridge, runtime / bridge.name)
    original = (folder / "Info.plist").read_bytes()
    info = plistlib.loads(original)
    if not isinstance(info, dict):
        raise ValueError("invalid application property list")
    # UIApplicationMain with no explicit principal reads this key. Never
    # replace a custom application class, scene configuration or delegate.
    if "NSPrincipalClass" not in info:
        info["NSPrincipalClass"] = "IUWPLocalApplication"
        fmt = plistlib.FMT_BINARY if original.startswith(b"bplist00") else plistlib.FMT_XML
        (runtime / "Application.plist").write_bytes(plistlib.dumps(info, fmt=fmt, sort_keys=False))


class Swipe(str):
    """Distinguish a swipe from a tap without parsing guest coordinates."""


class TypeText(str):
    """Preserve text, including strings that resemble coordinates or keys."""


class EditKey(str):
    """Editing action at its original position in the frame script."""


WAIT_PICKER = object()


def frame_count(value):
    if not value.isascii() or not value.isdecimal() or not 1 <= int(value) <= 0xffffffff:
        raise argparse.ArgumentTypeError("expected a positive 32-bit frame count")
    return int(value)


def run(library, identifier, args, dyld, cache=None, sysroot=None, *, host=None, window=False,
        network=None, display=None, frame=None, trace=False, timeout_ms=None, instruction_limit=None, tap=None,
        uikit=False, auto_uikit=False, type_text=None, keys=(), pick_file=None, guest_env=(), cancel_picker=False,
        local_pasteboard=False, isolated_pasteboard=False, close_after_frame=False, reuse_window=False,
        use_saved_pasteboard=True, catalog_pasteboard=None, catalog_cancel=None):
    if network is not None and network not in NETWORK_MODES:
        raise ValueError(f"--network must be one of {', '.join(NETWORK_MODES)}")
    home = location(library, identifier)
    check_library(library)
    record, folder = installation(home, identifier)
    guest_env = list(guest_env)
    group_variable = "IUWP_PRIVATE_APP_GROUP="
    selected = None
    if (auto_uikit or uikit) and not any(item.startswith(group_variable) for item in guest_env):
        selected = private_group(home)
    choices = [] if selected else None
    if auto_uikit or selected:
        # Decide using the exact version selected for this launch, even when
        # another instance has installed an update since the library was read.
        directory(folder)
        embedded = embedded_display(folder / record["executable"], choices)
        if auto_uikit:
            uikit = not embedded
        if not embedded and selected and selected in choices:
            guest_env.append(group_variable + selected)
    # The CLI supplies one ordered sequence. Keep the original run() API's
    # single-coordinate form and trailing text and keys for Python callers.
    steps = [tap] if isinstance(tap, str) else list(tap or ())
    if type_text is not None:
        steps.append(TypeText(type_text))
    steps.extend(EditKey(key) for key in keys)
    scripted_transfer = frame is not None and any(
        isinstance(step, EditKey) and step in PASTEBOARD_TRANSFER_KEYS for step in steps
    )
    if (use_saved_pasteboard and (window or scripted_transfer) and uikit and sysroot and host is None and dyld is None
            and cache is None and not (local_pasteboard or isolated_pasteboard)):
        # A saved grant applies only to the bundle version selected above.
        mode = pasteboard_default(home, record["version"])
        local_pasteboard = mode == "local"
        isolated_pasteboard = mode == "isolated"
    # Accept the original single Path from Python callers, or the ordered
    # list supplied by the command line for one multi-document selection.
    files = pick_file if isinstance(pick_file, (list, tuple)) else (() if pick_file is None else (pick_file,))
    if (files or cancel_picker) and (not uikit or not frame or window):
        raise ValueError("--pick-file and --cancel-picker require a UIKit runtime and --frame")
    if len(files) > 16 or (files and cancel_picker):
        raise ValueError("use up to 16 --pick-file arguments or --cancel-picker")
    command = [host or default_host(), "--bundle-id", identifier]
    helpers = {} if dyld or cache else record.get("spawn_helpers", {})
    if not isinstance(helpers, dict) or len(helpers) > MAX_SPAWN_HELPERS:
        raise ValueError("invalid installed helper list")
    for path, digest in helpers.items():
        if not isinstance(digest, str) or not re.fullmatch("[0-9a-f]{64}", digest):
            raise ValueError("invalid installed helper digest")
        command.extend(("--spawn-helper", "/App/" + spawn_helper_path(path), digest))
    if close_after_frame:
        if window or not (uikit and sysroot and display and frame):
            raise ValueError("--close-after-frame requires a UIKit runtime, --sysroot, --display and --frame")
        command.append("--close-after-frame")
    if isolated_pasteboard:
        if local_pasteboard or not sysroot or ((window or frame) and not uikit):
            raise ValueError("--isolated-pasteboard requires --sysroot, UIKit for visual output, and no --local-pasteboard")
        if native_machine() != 0x8664 or Path(command[0]).resolve() != default_host().resolve():
            raise ValueError("--isolated-pasteboard requires the default Windows x64 host")
        command.append("--isolated-pasteboard")
    if local_pasteboard:
        if not sysroot or ((window or frame) and not uikit):
            raise ValueError("--local-pasteboard requires --sysroot and, for window or frame output, --uikit")
        command.append("--local-pasteboard")
    if window:
        command.append("--window")
    if window and catalog_pasteboard is not None and catalog_pasteboard.shared_text:
        if reuse_window:
            raise ValueError("a shared clipboard session requires fresh application windows")
        command.append("--exclusive-window")
    elif reuse_window:
        if not window:
            raise ValueError("--reuse-window requires --window")
        command.append("--reuse-window")
    if trace:
        command.append("--trace")
    for option, value in (("--network", network), ("--display", display), ("--frame", frame),
                          ("--timeout-ms", timeout_ms), ("--instruction-limit", instruction_limit)):
        if value is not None:
            command.extend([option, str(value)])
    for step in steps:
        if step is WAIT_PICKER:
            if not files and not cancel_picker:
                raise ValueError("--wait-picker requires --pick-file or --cancel-picker")
            command.append("--wait-picker")
            continue
        if isinstance(step, TypeText):
            if not uikit or not frame or window or not step:
                raise ValueError("--type-text requires nonempty text, a UIKit runtime and --frame")
            option = "--type-text"
        elif isinstance(step, EditKey):
            if not uikit or not frame or window:
                raise ValueError("--key requires a UIKit runtime and --frame")
            if step in PASTEBOARD_TRANSFER_KEYS and not (local_pasteboard or isolated_pasteboard):
                raise ValueError(f"--key {step} requires --local-pasteboard or --isolated-pasteboard")
            option = "--key"
        elif isinstance(step, (int, Swipe)):
            option = "--swipe" if isinstance(step, Swipe) else "--wait-frames"
            if not frame or window:
                raise ValueError(f"{option} requires --frame without --window")
        else:
            option = "--tap"
        command.extend([option, str(step)])
    for file in files:
        command.extend(["--pick-file", file])
    if cancel_picker:
        command.append("--cancel-picker")
    for entry in guest_env:
        command.extend(["--guest-env", entry])
    if sysroot:
        command.extend(["--sysroot", sysroot])
    if dyld:
        command.extend(["--dyld", dyld])
    if cache:
        command.extend(["--cache", cache])
    def start(arguments):
        if catalog_pasteboard is not None:
            current = installation(home, identifier)[0]["version"]
            if (not isolated_pasteboard or current != record["version"] or current != catalog_pasteboard.version
                    or pasteboard_default(home, current) != "isolated"):
                raise ValueError(f"the saved isolated pasteboard grant changed for {identifier}")
            if catalog_cancel is not None and catalog_cancel.is_set():
                return 130
            return launch_host(arguments, identifier, window, private_env=catalog_pasteboard.env,
                               trace=trace, cancel=catalog_cancel)
        if not isolated_pasteboard:
            return launch_host(arguments, identifier, window)
        with pasteboard_session(sysroot, trace) as env:
            return launch_host(arguments, identifier, window, private_env=env, trace=trace)

    with hold_installation(home):
        # Updates keep older versions. A removed and reimported app has a
        # fresh home and cannot provide the original version for this launch.
        if installation(home, identifier)[1] != folder:
            directory(folder)
        tail = ["--home", prepare_data(home), folder / record["executable"], *args]
        if uikit or local_pasteboard:
            with tempfile.TemporaryDirectory(prefix="iuwp-ui-") as tmp:
                runtime = Path(tmp)
                if uikit:
                    stage_uikit(folder, runtime)
                if local_pasteboard:
                    service = ROOT / "build/Runtime/iUWPPasteboard.dylib"
                    if not service.is_file():
                        raise ValueError("missing local pasteboard runtime, run ./build.ps1 -Test")
                    shutil.copyfile(service, runtime / service.name)
                return start([*command, "--uikit-runtime", runtime, *tail])
        return start([*command, *tail])


class CatalogPasteboard(NamedTuple):
    version: str
    env: dict
    shared_text: bool = False


def pasteboard_components():
    root = ROOT / "build"
    daemon = root / "phase3-sessiond.exe"
    worker = root / "Runtime/iUWPPasted"
    for file in (daemon, worker, root / "iuwp_phase3.dll"):
        if not file.is_file():
            raise ValueError(f"missing isolated pasteboard component: {file.name}")
    return daemon, worker


def pasteboard_program(worker, root):
    # The worker may only mount its own executable directory.
    bundle = root / "service"
    bundle.mkdir()
    return shutil.copyfile(worker, bundle / worker.name)


def pasteboard_arguments(sysroot, home, program, trace):
    home.mkdir()
    # The supervisor owns the idle service's lifetime.
    args = ["--sysroot", str(sysroot), "--home", str(home), "--network", "off",
            "--timeout-ms", str(2**32 - 1), "--instruction-limit", str(2**64 - 1)]
    if trace:
        args.append("--trace")
    return [*args, str(program)]


def clean_session_environment():
    return {key: value for key, value in os.environ.items() if key not in SESSION_ENVIRONMENT}


@contextmanager
def pasteboard_daemon(command, trace, catalog=False):
    import queue
    import threading

    env = clean_session_environment()
    with subprocess.Popen(command, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          creationflags=subprocess.CREATE_NO_WINDOW) as session:
        try:
            if trace:
                print(f"pasteboard-session pid={session.pid}" + (" catalog=1" if catalog else ""),
                      file=sys.stderr, flush=True)
            ready = queue.Queue(maxsize=1)
            limit = 4096 if catalog else 64
            threading.Thread(target=lambda: ready.put(session.stdout.readline(limit)), daemon=True).start()
            try:
                response = ready.get(timeout=10)
            except queue.Empty:
                raise RuntimeError("pasteboard session startup timed out") from None
            if not response.endswith(b"\n"):
                raise RuntimeError("pasteboard session startup failed")
            yield env, response.strip(), session.stdin
        finally:
            try:
                session.stdin.close()
            except BrokenPipeError:
                pass
            try:
                session.wait(timeout=5)
            except subprocess.TimeoutExpired:
                session.kill()
                session.wait()


def session_endpoint(value):
    return isinstance(value, str) and re.fullmatch(r"[0-9]{1,5}:[0-9a-f]{32}", value)


@contextmanager
def pasteboard_session(sysroot, trace):
    """Grant one installed app a fresh, private, network-disabled service."""
    daemon, worker = pasteboard_components()
    with tempfile.TemporaryDirectory(prefix="iuwp-pasted-") as tmp:
        root = Path(tmp)
        args = pasteboard_arguments(sysroot, root / "data", pasteboard_program(worker, root), trace)
        with pasteboard_daemon([daemon, "--service", PRIVATE_PASTEBOARD, *args], trace) as (env, response, _):
            endpoint = response.decode("ascii")
            if not session_endpoint(endpoint):
                raise RuntimeError("pasteboard session startup failed")
            yield dict(env, WSM_SESSION=endpoint, IUWP_IPC_SERVICE=PRIVATE_PASTEBOARD)


@contextmanager
def pasteboard_catalog(sysroot, versions, trace, *, shared_text=False):
    daemon, worker = pasteboard_components()
    with tempfile.TemporaryDirectory(prefix="iuwp-pasted-catalog-") as tmp:
        root = Path(tmp)
        program = pasteboard_program(worker, root)
        names = {version: PRIVATE_PASTEBOARD if shared_text else f"{PRIVATE_PASTEBOARD}.{version}"
                 for version in versions.values()}
        if shared_text:
            services = [{"name": PRIVATE_PASTEBOARD,
                         "arguments": [*pasteboard_arguments(sysroot, root / "data", program, trace), "--shared-text"]}]
        else:
            services = [{"name": name, "arguments": pasteboard_arguments(sysroot, root / version, program, trace)}
                        for version, name in names.items()]
        manifest = root / "catalog.json"
        manifest.write_text(json.dumps({
            "services": services,
            "clients": [{"id": version, "services": [name]} for version, name in names.items()],
        }), encoding="ascii")
        with pasteboard_daemon([daemon, "--catalog", manifest], trace, catalog=True) as (env, response, commands):
            try:
                endpoints = json.loads(response)
            except (ValueError, UnicodeError):
                raise RuntimeError("pasteboard catalog startup failed") from None
            if (not isinstance(endpoints, dict) or endpoints.keys() != names.keys()
                    or not all(session_endpoint(value) for value in endpoints.values())
                    or len(set(endpoints.values())) != len(names)):
                raise RuntimeError("pasteboard catalog startup failed")
            def retire(identifier):
                version = versions[identifier]
                control = f"revoke {version}" if shared_text else f"retire {names[version]}"
                try:
                    commands.write(f"{control}\n".encode("ascii"))
                    commands.flush()
                except BrokenPipeError:
                    pass  # The supervisor has already left this catalog.

            grants = {identifier: CatalogPasteboard(version, dict(env, WSM_SESSION=endpoints[version],
                                                                 IUWP_IPC_SERVICE=names[version]), shared_text)
                      for identifier, version in versions.items()}
            yield grants, retire


def isolated_pasteboard_version(library, identifier):
    home = location(library, identifier)
    version = installation(home, identifier)[0]["version"]
    return version if pasteboard_default(home, version) == "isolated" else None


def run_pasteboard_group(library, sysroot, launches, *, trace=False, shared_versions=None):
    """Start independently authorized installed apps under one service supervisor."""
    if native_machine() != 0x8664:
        raise ValueError("the pasteboard catalog requires the default Windows x64 host")
    if not 2 <= len(launches) <= 16:
        raise ValueError("a pasteboard catalog requires 2 to 16 different installed apps")
    check_library(library)
    versions = {}
    for identifier in launches:
        version = isolated_pasteboard_version(library, identifier)
        if not version:
            raise ValueError(f"enable isolated pasteboard for the current version of {identifier}")
        versions[identifier] = version
    if len(set(versions.values())) != len(launches):
        raise ValueError("duplicate installed versions in the pasteboard catalog")
    if shared_versions is not None and (len(versions) != 2 or versions != shared_versions):
        raise ValueError("shared text requires two explicitly selected current installation versions")

    cancel = Event()
    catalog_options = {"shared_text": True} if shared_versions is not None else {}
    with ThreadPoolExecutor(max_workers=len(launches)) as pool, pasteboard_catalog(
            sysroot, versions, trace, **catalog_options) as (grants, retire):
        try:
            active = set(launches)
            tasks = {pool.submit(run, library, identifier, [], None, sysroot=sysroot, trace=trace,
                                 network="off", catalog_pasteboard=grants[identifier], catalog_cancel=cancel, **options): identifier
                     for identifier, options in launches.items()}
            codes, errors = {}, []
            while tasks:
                ready, _ = wait(tasks, timeout=.5, return_when=FIRST_COMPLETED)
                for task in ready:
                    identifier = tasks.pop(task)
                    if identifier in active:
                        active.remove(identifier)
                        retire(identifier)
                    try:
                        codes[identifier] = task.result()
                    except (OSError, ValueError, RuntimeError, KeyError, TypeError) as error:
                        errors.append(error)
                # Existing application processes continue after an update or
                # revocation, but the retired service cannot be looked up again.
                for identifier in tuple(active):
                    try:
                        current = isolated_pasteboard_version(library, identifier)
                    except (OSError, ValueError, KeyError, TypeError):
                        current = None
                    if current != versions[identifier]:
                        active.remove(identifier)
                        retire(identifier)
        except KeyboardInterrupt:
            cancel.set()
            # Keep the services available during the hosts' normal close.
            pool.shutdown(wait=True, cancel_futures=True)
            raise
    if errors:
        raise errors[0]
    return next((codes[identifier] for identifier in launches if codes[identifier]), 0)


def post_catalog_close(pid):
    user = ctypes.WinDLL("user32", use_last_error=True)
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.GetCurrentThreadId.restype = wintypes.DWORD
    user.GetThreadDesktop.argtypes = (wintypes.DWORD,)
    user.GetThreadDesktop.restype = wintypes.HANDLE
    callback_type = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    user.EnumDesktopWindows.argtypes = (wintypes.HANDLE, callback_type, wintypes.LPARAM)
    user.GetWindowThreadProcessId.argtypes = (wintypes.HWND, ctypes.POINTER(wintypes.DWORD))
    user.GetClassNameW.argtypes = (wintypes.HWND, wintypes.LPWSTR, ctypes.c_int)
    user.PostMessageW.argtypes = (wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM)
    posted = False

    @callback_type
    def close(hwnd, _):
        nonlocal posted
        owner = wintypes.DWORD()
        user.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == pid:
            name = ctypes.create_unicode_buffer(32)
            if user.GetClassNameW(hwnd, name, len(name)) and name.value == "iUWP.Desktop":
                posted = bool(user.PostMessageW(hwnd, 0x10, 0, 0))  # WM_CLOSE
        return not posted

    user.EnumDesktopWindows(user.GetThreadDesktop(kernel.GetCurrentThreadId()), close, 0)
    return posted


def wait_catalog_host(host, window, cancel):
    while not cancel.is_set():
        try:
            return host.wait(timeout=.25)
        except subprocess.TimeoutExpired:
            pass
    if host.poll() is None and window and post_catalog_close(host.pid):
        try:
            return host.wait(timeout=15)  # Includes the native UIKit close budget.
        except subprocess.TimeoutExpired:
            pass
    if host.poll() is None:
        host.terminate()
    return host.wait()


def launch_host(command, identifier, window, *, private_env=None, trace=False, cancel=None):
    # A library launch has no grant to join a session inherited from a
    # development shell. Dedicated IPC launchers start the host directly.
    options = {}
    if private_env is not None:
        options["env"] = private_env
    elif any(name in os.environ for name in SESSION_ENVIRONMENT):
        options["env"] = clean_session_environment()
    trace_client = trace and private_env is not None and sys.stderr is not None

    def invoke(**kwargs):
        if cancel is None and not trace_client:
            return subprocess.run(command, **options, **kwargs).returncode
        if cancel is not None:
            # The coordinator handles Ctrl+C and closes the native windows.
            kwargs["creationflags"] = kwargs.get("creationflags", 0) | subprocess.CREATE_NEW_PROCESS_GROUP
        with subprocess.Popen(command, **options, **kwargs) as host:
            if trace_client:
                print(f"pasteboard-client pid={host.pid} app={identifier}", file=sys.stderr, flush=True)
            return wait_catalog_host(host, window, cancel) if cancel is not None else host.wait()

    if window and sys.stderr is None:
        # pythonw has no console. Keep diagnostics for failed launches.
        with tempfile.TemporaryFile() as errors:
            code = invoke(creationflags=subprocess.CREATE_NO_WINDOW, stderr=errors)
            if code and (cancel is None or not cancel.is_set()):
                errors.seek(0)
                details = errors.read(4096).decode("utf-8", "replace").strip()
                show_error(f"{identifier} exited with code {code}\n{details}")
            return code
    return invoke()


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--library", type=Path, default=Path(os.environ["LOCALAPPDATA"]) / "iUWP" / "Apps")
    actions = parser.add_subparsers(dest="action", required=True)
    add = actions.add_parser("install")
    mode = add.add_mutually_exclusive_group()
    mode.add_argument("--new-only", action="store_true",
                      help=f"return {ALREADY_INSTALLED} if the app is already installed")
    mode.add_argument("--expected-id", help="only install the confirmed application")
    add.add_argument("ipa", type=Path)
    listing = actions.add_parser("list")
    listing.add_argument("--locale", help="preferred language tag for application names")
    remove = actions.add_parser("uninstall", help="remove an installation from the library and retain its archive")
    remove.add_argument("identifier")
    group = actions.add_parser("private-group", help="select a private container for one installed UIKit app")
    choice = group.add_mutually_exclusive_group(required=True)
    choice.add_argument("--name")
    choice.add_argument("--clear", action="store_true")
    group.add_argument("identifier")
    default_board = actions.add_parser("pasteboard-default", help="set an installed UIKit app's desktop clipboard mode")
    default_board.add_argument("--mode", choices=PASTEBOARD_MODES, required=True)
    default_board.add_argument("--expected-version")
    default_board.add_argument("identifier")
    managed = actions.add_parser("run-pasteboard-group", help="open explicitly authorized apps in one service catalog")
    managed.add_argument("--sysroot", type=Path, required=True)
    managed.add_argument("--trace", action="store_true")
    managed.add_argument("--share-text-version", action="append", metavar="APP=VERSION",
                         help="authorize two specific installed versions for one shared plain-text clipboard; repeat for each app")
    managed.add_argument("identifiers", nargs="+")
    launch = actions.add_parser("run")
    launch.add_argument("--host", type=Path, help="override the native Windows runtime executable")
    launch.add_argument("--window", action="store_true", help="open an interactive desktop window")
    launch.add_argument("--reuse-window", action="store_true",
                        help="restore a running window for this installation, keeping its current permissions")
    board = launch.add_mutually_exclusive_group()
    board.add_argument("--local-pasteboard", action="store_true",
                       help="provide a private in-process UIPasteboard for this launch")
    board.add_argument("--isolated-pasteboard", action="store_true",
                       help="provide a private UIPasteboard in a separate x64 host process")
    board.add_argument("--no-pasteboard", action="store_true", help="ignore the installed clipboard default for this launch")
    launch.add_argument("--network", choices=NETWORK_MODES,
                        help="guest TCP access, loopback only or Windows name resolution and general TCP (client), default off")
    presenter = launch.add_mutually_exclusive_group()
    presenter.add_argument("--uikit", action="store_true", help="load the local UIKit display and input runtime")
    presenter.add_argument("--auto-uikit", action="store_true", help="use UIKit unless the app provides a presenter")
    launch.add_argument("--dyld", type=Path)
    launch.add_argument("--cache", type=Path)
    launch.add_argument("--sysroot", type=Path)
    launch.add_argument("--display")
    launch.add_argument("--frame", type=Path)
    launch.add_argument("--close-after-frame", action="store_true",
                        help="after the last capture, let UIKit enter the background and terminate")
    picker = launch.add_mutually_exclusive_group()
    picker.add_argument("--pick-file", type=Path, action="append",
                        help="supply a local file to a UIKit import, repeat for one selection of up to 16 files")
    picker.add_argument("--cancel-picker", action="store_true", help="capture after cancelling a UIKit import")
    launch.add_argument("--guest-env", action="append", default=[], metavar="NAME=VALUE",
                        help="set one explicit guest environment entry, repeat for multiple entries")
    launch.add_argument("--tap", dest="steps", action="append", metavar="X,Y",
                        help="tap using image fractions, repeat for successive frames")
    launch.add_argument("--swipe", dest="steps", action="append", type=Swipe, metavar="X1,Y1,X2,Y2",
                        help="swipe between two image fractions in the --frame script")
    launch.add_argument("--wait-frames", dest="steps", action="append", type=frame_count, metavar="N",
                        help="wait for N extra guest frames before the next action or final capture")
    launch.add_argument("--wait-picker", dest="steps", action="append_const", const=WAIT_PICKER,
                        help="wait for the next file or photo picker reply before continuing")
    launch.add_argument("--type-text", dest="steps", action="append", type=TypeText, metavar="TEXT",
                        help="insert text in script order, repeat for multiple fields (UIKit only)")
    launch.add_argument("--key", dest="steps", action="append", type=EditKey, metavar="KEY",
                        help="send an editing key in order. With either pasteboard mode use export-pasteboard "
                             "or import-pasteboard to exchange text with the private capture clipboard")
    launch.add_argument("--trace", action="store_true")
    launch.add_argument("--timeout-ms", type=int)
    launch.add_argument("--instruction-limit", type=int)
    launch.add_argument("identifier")
    launch.add_argument("args", nargs=argparse.REMAINDER)
    cli = parser.parse_args(argv)
    try:
        if cli.action == "install":
            return install(cli.library, cli.ipa, new_only=cli.new_only, expected_id=cli.expected_id)
        if cli.action == "uninstall":
            print(json.dumps(str(remove_installation(cli.library, cli.identifier))))
            return 0
        if cli.action == "private-group":
            set_private_group(cli.library, cli.identifier, cli.name)
            return 0
        if cli.action == "pasteboard-default":
            set_pasteboard_default(cli.library, cli.identifier, cli.mode, cli.expected_version)
            return 0
        if cli.action == "list":
            print(json.dumps(catalog(cli.library, cli.locale), ensure_ascii=True))
            return 0
        if cli.action == "run-pasteboard-group":
            if len(set(cli.identifiers)) != len(cli.identifiers):
                raise ValueError("a pasteboard catalog requires different installed apps")
            shared_versions = None
            if cli.share_text_version:
                pairs = [value.split("=", 1) for value in cli.share_text_version]
                if len(pairs) != 2 or any(len(pair) != 2 for pair in pairs):
                    raise ValueError("specify two --share-text-version APP=VERSION grants")
                shared_versions = dict(pairs)
                if shared_versions.keys() != set(cli.identifiers):
                    raise ValueError("shared text grants must match the two selected apps")
            launches = {identifier: {"window": True, "auto_uikit": True} for identifier in cli.identifiers}
            try:
                return run_pasteboard_group(cli.library, cli.sysroot, launches, trace=cli.trace,
                                            shared_versions=shared_versions)
            except KeyboardInterrupt:
                return 130
        if cli.window and (cli.frame is not None or cli.steps or cli.pick_file is not None or cli.cancel_picker):
            launch.error("--window cannot be combined with --frame, --tap, --swipe, --wait-frames, --wait-picker, "
                         "--type-text, --key or picker scripts")
        if (cli.uikit or cli.auto_uikit) and (not cli.sysroot or not (cli.window or (cli.display and cli.frame))):
            option = "--uikit" if cli.uikit else "--auto-uikit"
            launch.error(f"{option} requires --sysroot and either --window or --display with --frame")
        return run(cli.library, cli.identifier, cli.args, cli.dyld, cli.cache, cli.sysroot,
                   host=cli.host, window=cli.window, reuse_window=cli.reuse_window, network=cli.network, uikit=cli.uikit, auto_uikit=cli.auto_uikit,
                   local_pasteboard=cli.local_pasteboard, isolated_pasteboard=cli.isolated_pasteboard,
                   use_saved_pasteboard=not cli.no_pasteboard,
                   close_after_frame=cli.close_after_frame,
                   display=cli.display, frame=cli.frame, trace=cli.trace, timeout_ms=cli.timeout_ms,
                   instruction_limit=cli.instruction_limit, tap=cli.steps,
                   pick_file=cli.pick_file, guest_env=cli.guest_env, cancel_picker=cli.cancel_picker)
    except (OSError, ValueError, EOFError, RuntimeError, KeyError, TypeError, plistlib.InvalidFileException,
            zipfile.BadZipFile, xml.parsers.expat.ExpatError, struct.error, zlib.error, OverflowError) as error:
        if getattr(cli, "window", False) and sys.stderr is None:
            show_error(error)
        else:
            print(f"iuwp: {error}", file=sys.stderr)
        return 125


if __name__ == "__main__":
    sys.exit(main())

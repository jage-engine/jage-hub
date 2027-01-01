#!/usr/bin/env python3
"""hub.package (docs/development.md "Packaging"): the install folder of this system and its program's links, its unsigned
form packed to the same bytes twice, the manifest, the dry-run signature with the release flags, a release's refusal of the dry run's
stand-ins, publish's and pack's refusal of programs without the vendor's signature, pack's refusal of a development key, the switches for a
Windows release without a publisher and for an archive without a signature, the Linux file that carries one, and the packaging script: the public values of a release, the trusted
keys, no seed or identity in a child of the dry run, the double build's compare.
Keys of this test are made per run (an Ed25519 seed from os.urandom); no real seed or identity is read or needed, and no keychain is read.
Its licence, its notice and the notices of its libraries.
Usage: package_test.py --build <build dir> --source <source dir> --cmake <cmake> --engine <engine dir>"""
import argparse
import ctypes
import hashlib
import importlib.util
import json
import os
import pathlib
import platform
import plistlib
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import zipfile

FAILS = []
# the system libraries the Linux program may load: the C and C++ runtimes and the loader, nothing beside the program
LINUX_LIBRARIES = {"libc.so.6", "libm.so.6", "libstdc++.so.6", "libgcc_s.so.1", "ld-linux-x86-64.so.2", "ld-linux-aarch64.so.1", "libpthread.so.0", "libdl.so.2",
                   "librt.so.1"}
SECRET_NAMES = ("JAGE_HUB_SIGNING_KEY", "JAGE_HUB_SIGNING_KEY_PREVIOUS", "JAGE_APPLE_SIGN_IDENTITY", "JAGE_NOTARY_KEYCHAIN_PROFILE", "JAGE_APPLE_TEAM_ID",
                "JAGE_WINDOWS_SIGN", "JAGE_WINDOWS_TIMESTAMP_URL", "JAGE_WINDOWS_SIGNER_KEY", "JAGE_APPLE_INSTALLER_IDENTITY")
VENDOR = {"JAGE_APPLE_TEAM_ID": "AB12CD34EF", "JAGE_WINDOWS_SIGNER_KEY": "c" * 64}


def check(ok, text):
    print(("ok   " if ok else "FAIL ") + text)
    if not ok:
        FAILS.append(text)
    return ok


# Ed25519's public key of a seed (RFC 8032 section 5.1.5), for the test's own key: the suite needs no crypto library.
Q = 2**255 - 19
D = -121665 * pow(121666, Q - 2, Q) % Q
SQRT_M1 = pow(2, (Q - 1) // 4, Q)


def _x(y):
    xx = (y * y - 1) * pow(D * y * y + 1, Q - 2, Q)
    x = pow(xx, (Q + 3) // 8, Q)
    if (x * x - xx) % Q:
        x = x * SQRT_M1 % Q
    return Q - x if x % 2 else x


def _add(p, r):
    x1, y1, z1, t1 = p
    x2, y2, z2, t2 = r
    a, b = (y1 - x1) * (y2 - x2) % Q, (y1 + x1) * (y2 + x2) % Q
    c, d = t1 * 2 * D * t2 % Q, z1 * 2 * z2 % Q
    e, f, g, h = b - a, d - c, d + c, b + a
    return (e * f % Q, g * h % Q, f * g % Q, e * h % Q)


def public_key(seed_hex):
    by = 4 * pow(5, Q - 2, Q) % Q
    bx = _x(by)
    point, acc = (bx, by, 1, bx * by % Q), (0, 1, 1, 0)
    h = hashlib.sha512(bytes.fromhex(seed_hex)).digest()
    s = (int.from_bytes(h[:32], "little") & ((1 << 254) - 8)) | (1 << 254)
    while s:
        if s & 1:
            acc = _add(acc, point)
        point, s = _add(point, point), s >> 1
    zi = pow(acc[2], Q - 2, Q)
    x, y = acc[0] * zi % Q, acc[1] * zi % Q
    return (y | ((x & 1) << 255)).to_bytes(32, "little").hex()


def run(args, env, cwd=None):
    return subprocess.run([str(a) for a in args], env=env, cwd=cwd, capture_output=True, text=True, encoding="utf-8", errors="replace")


def last_json(r):
    lines = [x for x in r.stdout.splitlines() if x.strip()]
    try:
        return json.loads(r.stdout) if r.stdout.lstrip().startswith("{") else json.loads(lines[-1])
    except (ValueError, IndexError):
        return None


def pe_sections(data):
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe:pe + 4] != b"PE\0\0":
        return None
    count, opt_size = struct.unpack_from("<H", data, pe + 6)[0], struct.unpack_from("<H", data, pe + 20)[0]
    opt = pe + 24
    dirs = opt + (112 if struct.unpack_from("<H", data, opt)[0] == 0x20B else 96)
    sections = [struct.unpack_from("<IIII", data, opt + opt_size + 40 * i + 8) for i in range(count)]

    def offset(rva):
        for vsize, vaddr, rsize, raw in sections:
            if vaddr <= rva < vaddr + max(vsize, rsize):
                return rva - vaddr + raw
        return None

    def directory(index):
        return struct.unpack_from("<II", data, dirs + 8 * index)

    return offset, directory


def pe_imports(data):
    offset, directory = pe_sections(data)
    names = []
    for index, size, name_at in ((1, 20, 12), (13, 32, 4)):
        rva, _ = directory(index)
        at = offset(rva) if rva else None
        while at is not None:
            entry = data[at:at + size]
            if entry == b"\0" * size:
                break
            n = offset(struct.unpack_from("<I", entry, name_at)[0])
            names.append(data[n:data.index(b"\0", n)].decode("ascii").lower())
            at += size
    return names


def sha256_of(path):
    return hashlib.sha256(pathlib.Path(path).read_bytes()).hexdigest()


def pe_resource_types(data):
    offset, directory = pe_sections(data)
    rva, _ = directory(2)
    at = offset(rva) if rva else None
    if at is None:
        return set()
    named, ids = struct.unpack_from("<HH", data, at + 12)
    return {struct.unpack_from("<I", data, at + 16 + 8 * (named + i))[0] for i in range(ids)}


def elf_dynamic(data):
    """DT_NEEDED names and whether DT_RPATH or DT_RUNPATH is present, from the section headers of an ELF64 little-endian file."""
    shoff, shentsize, shnum = struct.unpack_from("<Q", data, 0x28)[0], struct.unpack_from("<H", data, 0x3A)[0], struct.unpack_from("<H", data, 0x3C)[0]
    sections = [struct.unpack_from("<IIQQQQIIQQ", data, shoff + i * shentsize) for i in range(shnum)]
    needed, paths = [], False
    for s in sections:
        if s[1] != 6:
            continue
        strtab = sections[s[6]]
        for at in range(s[4], s[4] + s[5], 16):
            tag, val = struct.unpack_from("<qQ", data, at)
            if tag == 0:
                break
            if tag == 1:
                start = strtab[4] + val
                needed.append(data[start:data.index(b"\0", start)].decode())
            if tag in (15, 29):
                paths = True
    return needed, paths


def pe_dependent_load_flags(data):
    offset, directory = pe_sections(data)
    rva, size = directory(10)
    at = offset(rva) if rva else None
    return None if at is None or size < 80 else struct.unpack_from("<H", data, at + 78)[0]


def check_layout(system, root, status):
    entries = sorted(p.relative_to(root).as_posix() for p in root.rglob("*"))
    check(not any((root / e).is_symlink() for e in entries), "the install folder holds no link")
    if system == "macos":
        check(sorted(p.name for p in root.iterdir()) == ["JAGE Hub.app"], "macOS: the install folder is JAGE Hub.app and nothing beside it")
        contents = root / "JAGE Hub.app" / "Contents"
        plist = plistlib.loads((contents / "Info.plist").read_bytes())
        numbers = status["version"].split("-")[0].split("+")[0]
        want = {"CFBundleIdentifier": "io.jage.hub", "CFBundleExecutable": "JAGE Hub", "CFBundleIconFile": "jage-hub.icns", "CFBundlePackageType": "APPL",
                "CFBundleShortVersionString": numbers, "LSMinimumSystemVersion": "15.0", "NSHighResolutionCapable": True}
        check(all(plist.get(k) == v for k, v in want.items()), f"macOS: Info.plist {dict((k, plist.get(k)) for k in want)}")
        check((contents / "Resources" / "jage-hub.icns").stat().st_size > 1000, "macOS: the icon jage-hub.icns")
        check(os.access(contents / "MacOS" / "JAGE Hub", os.X_OK), "macOS: Contents/MacOS/JAGE Hub is the executable")
        check(sorted(p.name for p in (contents / "MacOS").iterdir()) == ["JAGE Hub", "jage-launcher"] and os.access(contents / "MacOS" / "jage-launcher", os.X_OK),
              "macOS: Contents/MacOS/jage-launcher, the engine's launcher, beside the program")
        data = contents / "Resources" / "share" / "jage-hub"
    elif system == "windows":
        check(all((root / n).is_file() for n in ("JAGE Hub.exe", "bin/jage-hub.exe")), "Windows: JAGE Hub.exe and bin/jage-hub.exe")
        check(all((root / n).is_file() for n in ("jage-launcher.exe", "bin/jage-launcher.exe")), "Windows: jage-launcher.exe beside each program")
        check((root / "bin/jage-hub-launcher.exe").is_file(), "Windows: bin/jage-hub-launcher.exe, the program the system entries start")
        check(not any(e.lower().endswith(".dll") for e in entries), "Windows: no library ships beside the programs")
        system32 = pathlib.Path(os.environ.get("SystemRoot", "C:/Windows")) / "System32"
        crt = ("vcruntime", "msvcp", "ucrtbase", "api-ms-win-crt", "concrt", "vccorlib")
        for exe in ("JAGE Hub.exe", "bin/jage-hub.exe", "jage-launcher.exe", "bin/jage-launcher.exe", "bin/jage-hub-launcher.exe"):
            imports = pe_imports((root / exe).read_bytes())
            foreign = [n for n in imports if n.startswith(crt) or not (n.startswith(("api-ms-win-", "ext-ms-")) or (system32 / n).is_file())]
            check(imports and not foreign, f"Windows: {exe} imports only libraries of Windows itself (foreign: {foreign})")
            check(b"needs an x86-64-v3 CPU" in (root / exe).read_bytes(), f"Windows: {exe} carries the sentence for an older processor")
        r = run([root / "bin/jage-hub.exe", "hub", "status"], dict(os.environ, JAGE_CPU_FLOOR_TEST_LACK="1"))
        check(r.returncode != 0 and "needs an x86-64-v3 CPU" in r.stdout + r.stderr, f"Windows: an older processor gets its sentence ({r.returncode} {(r.stdout + r.stderr).strip()[-200:]})")
        for exe in ("JAGE Hub.exe", "bin/jage-hub.exe"):
            b = (root / exe).read_bytes()
            types = pe_resource_types(b)
            check({3, 14, 16, 24} <= types, f"Windows: {exe} carries icon, version and manifest resources (types {sorted(types)})")
            for mark in (b"asInvoker", b"<longPathAware", b"PerMonitorV2"):
                check(mark in b, f"Windows: {exe}'s manifest names {mark.decode()}")
            check("JAGE Hub".encode("utf-16-le") in b and status["version"].encode("utf-16-le") in b, f"Windows: {exe}'s version resource names JAGE Hub {status['version']}")
            flags = pe_dependent_load_flags(b)
            check(flags == 0x800, f"Windows: {exe} resolves its imports from System32 alone (DependentLoadFlags {flags})")
        data = root / "share" / "jage-hub"
    else:
        check(sorted(p.name for p in root.iterdir()) == ["bin", "share"] and (root / "bin" / "jage-hub").is_file(), "Linux: bin/jage-hub and share/")
        check(os.access(root / "bin" / "jage-launcher", os.X_OK), "Linux: bin/jage-launcher, the engine's launcher, beside the program")
        for program in ("jage-hub", "jage-launcher"):
            needed, paths = elf_dynamic((root / "bin" / program).read_bytes())
            foreign = [n for n in needed if n not in LINUX_LIBRARIES]
            check(needed and not foreign and not paths, f"Linux: bin/{program} needs only {sorted(LINUX_LIBRARIES)} and carries no RPATH or RUNPATH (needs {needed})")
        data = root / "share" / "jage-hub"
    check(all((data / n).exists() for n in ("hub.uss", "tokens.uss", "hub.uxml", "fonts", "THIRD_PARTY_NOTICES.txt", "LICENSE.txt", "NOTICE.txt")), f"the data folder {data.relative_to(root)}")
    notices = (data / "THIRD_PARTY_NOTICES.txt").read_text(encoding="utf-8")
    check("Apache License" in (data / "LICENSE.txt").read_text(encoding="utf-8") and "SilentFuture" in (data / "NOTICE.txt").read_text(encoding="utf-8") and "Copyright" in notices and len(notices) > 10000,
          f"the licence, the notice and the notices of the libraries lie in the package ({len(notices)} characters)")
    if status["window"]:
        check((data / "shaders" / "library").is_dir(), "the compiled canvas set beside the data")


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--build", required=True)
    p.add_argument("--source", required=True)
    p.add_argument("--cmake", required=True)
    p.add_argument("--engine", required=True)
    p.add_argument("--without-graphics", action="store_true", help="this machine has no graphics device the engine takes: no page is drawn")
    a = p.parse_args()
    build, source = pathlib.Path(a.build).resolve(), pathlib.Path(a.source).resolve()
    system = "macos" if platform.system() == "Darwin" else "windows" if platform.system() == "Windows" else "linux"
    check(public_key("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60") == "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a",
          "the test's Ed25519 public key matches RFC 8032 test 1")
    work = build / f"package-test-{os.getpid()}"
    if work.exists():
        shutil.rmtree(work)
    work.mkdir()
    env = {k: v for k, v in os.environ.items() if not k.startswith(("JAGE_HUB_SIGNING", "JAGE_APPLE_", "JAGE_NOTARY", "JAGE_WINDOWS_", "JAGE_HUB_TEST_KEYS"))}
    env.update({"JAGE_EXPORT_HOME": str(work / "home"), "JAGE_HUB_STATE": str(work / "state"), "JAGE_BATCH": "1"})
    exe = ".exe" if system == "windows" else ""
    hub = build / "bin" / ("jage-hub" + exe)
    try:
        root = work / "root"
        r = run([a.cmake, "--install", build, "--component", "hub", "--prefix", root], env)
        if not check(r.returncode == 0, "cmake --install of the component hub"):
            print(r.stdout[-2000:], r.stderr[-2000:])
            return 1
        program = root / ("JAGE Hub.app/Contents/MacOS/JAGE Hub" if system == "macos" else "bin/jage-hub" + exe)
        status = last_json(run([program, "hub", "status", "--json"], env))
        if not check(status is not None and status.get("system", "").startswith(system), f"the installed program answers hub status --json ({status and status.get('version')})"):
            return 1
        check_layout(system, root, status)
        if status["window"] and a.without_graphics:
            print("left out: the page the installed program draws, for this machine has no graphics device the engine takes")
        elif status["window"]:
            shot = work / "about.png"
            r = run([program, "open", "--headless", "--page", "about", "--screenshot", shot], env)
            check(r.returncode == 0 and shot.is_file() and shot.stat().st_size > 1000, f"the installed program draws a page from its own data folder (exit {r.returncode}) {r.stdout.strip()[-300:]}")

        # the unsigned form, twice
        packs = []
        for n in (1, 2):
            r = run([hub, "hub", "pack", "--root", root, "--out", work / f"form-{n}.jageexport", "--channel", "nightly", "--json"], env)
            packs.append(last_json(r))
            check(r.returncode == 0 and packs[-1] is not None, f"hub pack of the install folder, run {n}: {r.stdout.strip()[-300:]}")
        if None in packs:
            return 1
        check((work / "form-1.jageexport").read_bytes() == (work / "form-2.jageexport").read_bytes(), "the install folder packs to the same bytes twice")
        names = source / "tools" / "package_names.py"
        if names.is_file():
            r = run([sys.executable, "-X", "utf8", names, "--engine", a.engine, work / "form-1.jageexport"], env)
            check(r.returncode == 0, f"tools/package_names.py finds nothing in the package: {(r.stdout + r.stderr).strip()[-2500:]}")
        check(packs[0]["file"] == f"hub-{status['system']}-{status['version'].split('+')[0]}+{status['commit']}.jageexport", f"the archive's name {packs[0]['file']}")
        with zipfile.ZipFile(work / "form-1.jageexport") as z:
            m = json.loads(z.read("jage-export.json"))
            sig = z.read("jage-export.sig").decode()
            names = set(z.namelist())
        hub_keys = [t["key"] for t in status["trusts"] if t["kind"] == "hub"]
        check(m.get("kind") == "hub" and m.get("version") == 2, f"the manifest's kind hub and format version 2 ({m.get('kind')}, {m.get('version')})")
        check(m.get("system") == status["system"] and m.get("channel") == "nightly" and m.get("window") == status["window"], "the manifest's system, channel and window")
        check(m.get("keys") == hub_keys and m.get("contract") == status["contract"], f"the manifest's keys and contract range {m.get('contract')}")
        check(m.get("hub_version") == status["version"] and m.get("hub_commit") == status["commit"] and m.get("engine") == status["engine"], "the manifest's version, commit and engine")
        check(sig.strip().endswith("hub:" + packs[0]["key"]) and packs[0]["development"], f"signed with the development Hub key {packs[0]['key']} in a build tree")
        prog = "hub/" + program.relative_to(root).as_posix()
        # Windows has no executable bit: a manifest marks executables on macOS and Linux only
        check(any(f["path"] == prog and bool(f.get("executable")) == (system != "windows") for f in m["files"]) and prog in names,
              f"the program {prog} is packed" + ("" if system == "windows" else " as executable"))

        # a release refuses the dry run's stand-ins before anything is signed
        bundle_seal = root / "JAGE Hub.app" / "Contents" / "_CodeSignature"
        if system == "macos":
            for name, value in (("JAGE_APPLE_SIGN_IDENTITY", "-"), ("JAGE_APPLE_SIGN_IDENTITY", "dry-run"), ("JAGE_NOTARY_KEYCHAIN_PROFILE", "dry-run")):
                e = dict(env, JAGE_APPLE_SIGN_IDENTITY="Developer ID Application: Nobody (AB12CD34EF)", JAGE_NOTARY_KEYCHAIN_PROFILE="jage-notary", **VENDOR)
                e[name] = value
                r = run([hub, "hub", "sign", root], e)
                check(r.returncode == 3 and ("stand-in" in r.stdout or "submits nothing" in r.stdout) and not bundle_seal.exists(),
                      f"hub sign without --dry-run refuses {name}={value} with exit 3 and signs nothing: {r.stdout.strip()[-200:]}")
        elif system == "windows":
            e = dict(env, JAGE_WINDOWS_SIGN="dry-run", JAGE_WINDOWS_TIMESTAMP_URL="http://timestamp.example.test", **VENDOR)
            r = run([hub, "hub", "sign", root], e)
            check(r.returncode == 3 and "self-signed certificate" in r.stdout, f"hub sign without --dry-run refuses JAGE_WINDOWS_SIGN=dry-run with exit 3: {r.stdout.strip()[-200:]}")

        # publish judges the signatures, not the name: the unsigned form under the feed's own name is refused on macOS and Windows
        feed = work / "feed"
        feed.mkdir()
        named = work / packs[0]["file"]
        shutil.copy(work / "form-1.jageexport", named)
        publish_env = dict(env, **VENDOR)
        r = run([hub, "hub", "publish", named, "--feed", feed, "--json"], publish_env)
        listing = json.loads((feed / "hub" / "hub.json").read_text()) if (feed / "hub" / "hub.json").is_file() else {}
        if system == "linux":
            check(r.returncode == 0 and [f["file"] for f in listing.get("files", [])] == [packs[0]["file"]], f"publish adds the Linux archive to hub.json {r.stdout.strip()[-200:]}")
        else:
            check(r.returncode == 3 and "signature" in r.stdout and not listing, f"publish refuses an archive with a valid Hub key signature over programs without the vendor's: {r.stdout.strip()[-300:]}")
        dry = work / packs[0]["file"].replace(".jageexport", "-unsigned.jageexport")
        shutil.copy(work / "form-1.jageexport", dry)
        r = run([hub, "hub", "publish", dry, "--feed", work / "feed-dry", "--json"], publish_env)
        check(r.returncode == 3 and "-unsigned" in r.stdout and not (work / "feed-dry" / "hub" / "hub.json").exists(), "publish refuses a name with -unsigned and writes no listing")

        # the dry-run signature with the release path's flags
        certificate = source / "tools" / "ci" / "dry_run_certificate.ps1"
        # the packaging run's certificate goes into the machine's store, which takes an elevated session (docs/development.md "Packaging")
        certified = system != "windows" or bool(ctypes.windll.shell32.IsUserAnAdmin())

        def signing_check(ok, text):
            if certified:
                check(ok, text)
            else:
                print("skipped: this Windows session is not elevated and makes no dry-run certificate: " + text.split("(")[0].strip()[:80])

        if system == "windows":
            made = run(["powershell", "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-File", certificate, "make"], env)
            signing_check(made.returncode == 0 and "dry-run certificate" in made.stdout, f"the run's dry-run certificate is made: {made.stdout.strip()[-300:]} {made.stderr.strip()[-300:]}")
        try:
            r = run([hub, "hub", "sign", root, "--dry-run", "--json"], env)
        finally:
            if system == "windows":
                gone = run(["powershell", "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-File", certificate, "remove"], env)
                check(gone.returncode == 0 and "dry-run certificates left: 0" in gone.stdout and "keys left: 0" in gone.stdout,
                      f"the run's dry-run certificate and its key are removed: {gone.stdout.strip()[-300:]}")
        signed = last_json(r)
        signing_check(r.returncode == 0 and signed is not None and signed["mode"] == "dry-run" and signed["dry_run"], f"hub sign --dry-run answers the mode dry-run {r.stdout.strip()[-300:]}")
        if system == "macos":
            check(signed and signed["signed"][0]["mode"] == "dry-run" and signed["signed"][0]["skipped"], f"hub sign --dry-run of the bundle {r.stdout.strip()[-300:]}")
            v = run(["/usr/bin/codesign", "--verify", "--deep", "--strict", root / "JAGE Hub.app"], env)
            check(v.returncode == 0, f"the dry-run bundle verifies strict and deep {v.stderr.strip()[-300:]}")
            d = run(["/usr/bin/codesign", "--display", "--verbose=4", root / "JAGE Hub.app"], env)
            flags = next((x for x in d.stderr.splitlines() if "flags=" in x), "")
            check("runtime" in flags and "Identifier=io.jage.hub" in d.stderr, f"the bundle carries the hardened runtime and its identifier ({flags.strip()})")
            nested = run(["/usr/bin/codesign", "--display", "--verbose=4", root / "JAGE Hub.app" / "Contents" / "MacOS" / "jage-launcher"], env)
            nested_flags = next((x for x in nested.stderr.splitlines() if "flags=" in x), "")
            check("runtime" in nested_flags and "linker-signed" not in nested_flags,
                  f"the nested launcher is signed as the bundle is, with the hardened runtime, not by the linker ({nested_flags.strip()})")
            ent = run(["/usr/bin/codesign", "--display", "--entitlements", "-", "--xml", root / "JAGE Hub.app"], env)
            check(ent.returncode == 0 and "<key>" not in ent.stdout, f"the bundle carries no entitlement {ent.stdout.strip()[-200:]}")
            (root / "stray").write_bytes(b"\xcf\xfa\xed\xfe" + b"\0" * 60)
            r2 = run([hub, "hub", "sign", root, "--dry-run"], env)
            check(r2.returncode == 1 and "code outside JAGE Hub.app" in r2.stdout, f"a Mach-O beside the bundle is refused: {r2.stdout.strip()[-200:]}")
            (root / "stray").unlink()
        elif system == "windows":
            names = sorted(f["path"] for f in (signed or {}).get("signed", []))
            signing_check(names == ["JAGE Hub.exe", "bin/jage-hub-launcher.exe", "bin/jage-hub.exe", "bin/jage-launcher.exe", "jage-launcher.exe"] and all(f["signer"] == "JAGE dry run" for f in signed["signed"]),
                  f"both programs and their launchers carry the dry run's signature, verified ({names})")
        else:
            check(signed and signed["signed"] == [] and "no platform signature" in signed["note"], "Linux carries no platform signature")

        # the dry-run signed bytes under the feed's own name are refused as well
        if system != "linux":
            r = run([hub, "hub", "pack", "--root", root, "--out", work / "dry-signed.jageexport", "--channel", "nightly", "--json"], env)
            check(r.returncode == 0, f"hub pack of the dry-run signed folder {r.stdout.strip()[-200:]}")
            shutil.copy(work / "dry-signed.jageexport", named)
            r = run([hub, "hub", "publish", named, "--feed", feed, "--json"], publish_env)
            check(r.returncode == 3 and "signature" in r.stdout and not (feed / "hub" / "hub.json").exists(), f"publish refuses the dry run's signature under the feed's name: {r.stdout.strip()[-300:]}")

        # a real key signs only the vendor's signature, and never a program that trusts a development key
        seed = os.urandom(32).hex()
        keyed = dict(env, JAGE_HUB_SIGNING_KEY=seed, JAGE_HUB_TEST_KEYS=public_key(seed), **VENDOR)
        if system != "linux":
            r = run([hub, "hub", "pack", "--root", root, "--out", work / "keyed.jageexport", "--channel", "nightly"], keyed)
            check(r.returncode == 3 and "a release is packed only from a folder with the vendor's release signature" in r.stdout and not (work / "keyed.jageexport").exists(),
                  f"pack with a real key refuses a folder without the vendor's signature: {r.stdout.strip()[-300:]}")
            check(seed not in r.stdout and seed not in r.stderr, "the seed appears in no output")
        # the switch for a Windows release without a publisher takes no other system's folder and no folder with a signature
        switched = [hub, "hub", "pack", "--out", work / "keyed.jageexport", "--channel", "nightly", "--without-publisher-signature"]
        r = run(switched + ["--root", root], keyed_alone := {k: v for k, v in keyed.items() if k not in VENDOR})
        expected = "is for a Windows Hub alone" if system != "windows" else "carries a signature" if certified else "trusts a development key"
        check(r.returncode == (3 if system != "windows" or certified else 1) and expected in r.stdout and not (work / "keyed.jageexport").exists(),
              f"pack without a publisher refuses this folder: {r.stdout.strip()[-300:]}")
        r = run(switched + ["--root", root], env)
        check(r.returncode == 3 and "takes the real Hub key" in r.stdout and not (work / "keyed.jageexport").exists(), f"pack without a publisher refuses the development key: {r.stdout.strip()[-300:]}")
        if system == "windows":
            fresh = work / "root-fresh"
            run([a.cmake, "--install", build, "--component", "hub", "--prefix", fresh], env)
            r = run(switched + ["--root", fresh], keyed_alone)
            check(r.returncode == 1 and "trusts a development key" in r.stdout, f"pack without a publisher takes the unsigned folder and still refuses its development keys: {r.stdout.strip()[-300:]}")
        check(seed not in r.stdout and seed not in r.stderr, "the seed appears in no output")
        if system != "windows":
            plain = work / "root-bin"
            (plain / "bin").mkdir(parents=True)
            shutil.copy2(hub, plain / "bin" / "jage-hub")
            r = run([hub, "hub", "pack", "--root", plain, "--out", work / "keyed.jageexport", "--channel", "nightly"], keyed)
            check(r.returncode == 1 and "trusts a development key (public " in r.stdout and not (work / "keyed.jageexport").exists(),
                  f"pack with a real key refuses a program whose engine classes are development keys: {r.stdout.strip()[-300:]}")
            development = next(t["key"] for t in status["trusts"] if t["kind"] == "hub" and t["development"])
            with_development = dict(keyed, JAGE_HUB_TEST_KEYS=public_key(seed) + "," + development)
            r = run([hub, "hub", "pack", "--root", plain, "--out", work / "keyed.jageexport", "--channel", "nightly"], with_development)
            check(r.returncode == 1 and "trusts a development key (hub " in r.stdout and not (work / "keyed.jageexport").exists(),
                  f"pack with a real key refuses a program that trusts the development Hub key: {r.stdout.strip()[-300:]}")
            check(seed not in r.stdout and seed not in r.stderr, "the seed appears in no output")

        # an archive without a signature: what a release's download carries, taken from no other folder than a signed one and by no feed
        bare = work / "bare.jageexport"
        r = run([hub, "hub", "pack", "--root", root, "--out", bare, "--channel", "stable", "--without-hub-signature", "--json"], keyed_alone if system == "windows" else keyed)
        packed = last_json(r)
        if system == "linux":
            check(r.returncode == 0 and packed["key"] == "" and packed["development"], f"pack without a signature reads no key and says that the program trusts a development key {r.stdout.strip()[-200:]}")
            with zipfile.ZipFile(bare) as z:
                check(z.read("jage-export.sig") == b"" and z.read("jage-export.json") != b"", "the archive's signature file is empty")
            r = run([hub, "hub", "publish", bare, "--feed", work / "feed-bare", "--json"], publish_env)
            check(r.returncode == 3 and "carries no JAGE Hub signature" in r.stdout and not (work / "feed-bare" / "hub" / "hub.json").exists(), f"publish refuses it: {r.stdout.strip()[-200:]}")
            r = run([hub, "hub", "install", "--from", bare, "--json"], dict(env, JAGE_EXPORT_HOME=str(work / "bare-home")))
            check(r.returncode == 1 and "carries no JAGE Hub signature" in r.stdout and not (work / "bare-home" / "hub" / "current").exists(), f"hub install refuses it as a file: {r.stdout.strip()[-200:]}")
        else:
            check(r.returncode == 3 and "vendor's release signature" in r.stdout and not bare.exists(), f"pack without a signature refuses this folder: {r.stdout.strip()[-300:]}")
        check(seed not in r.stdout and seed not in r.stderr, "the seed appears in no output")

        # the packaging script
        script = source / "tools" / "ci" / "hub_package.py"
        spec = importlib.util.spec_from_file_location("hub_package", script)
        hp = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(hp)
        four = {"JAGE_HUB_SIGNING_KEY": seed, "JAGE_HUB_PUBLIC_KEY": public_key(seed), "JAGE_EXPORT_PUBLIC_KEY": "a" * 64, "JAGE_EXPORT_LICENSED_KEY": "b" * 64}
        released = {**{k: v for k, v in four.items() if k != "JAGE_HUB_SIGNING_KEY"}, "JAGE_HUB_APPLE_TEAM_ID": "AB12CD34EF"}

        # the download beside the archive: Linux's install script, Windows' setup program with the archive as its resource
        downloads = work / "downloads"
        form = work / "form-1.jageexport"
        if system == "linux":
            info = hp.install_script(downloads, form, status["version"])
            script_file = downloads / "download" / "install-jage-hub.sh"
            text = script_file.read_text(encoding="utf-8")
            check(info["archive"] == form.name and sha256_of(form) in text and os.access(script_file, os.X_OK) and text.splitlines()[1] == "set -eu",
                  "Linux: install-jage-hub.sh carries the archive's name and SHA-256 and is executable")
            shutil.copy(form, downloads / form.name)
            homes = {"JAGE_EXPORT_HOME": str(work / "script-home"), "JAGE_HUB_STATE": str(work / "script-state"), "XDG_CACHE_HOME": str(work / "script-cache")}
            r = run([script_file], dict(env, **homes))
            installed = list((work / "script-home" / "hub").glob(status["version"].split("+")[0] + "+*/bin/jage-hub"))
            check(r.returncode == 0 and "is installed" in r.stdout and "damaged" not in r.stderr and len(installed) == 1 and
                  (work / "script-cache").is_dir() and not list((work / "script-cache").glob("jage-hub-install.*")),
                  f"Linux: the script unpacks the console program and runs hub install --from the archive one folder above it ({r.stdout.strip()[-200:]} {r.stderr.strip()[-200:]})")
            data = bytearray((downloads / form.name).read_bytes())
            data[len(data) // 2] ^= 0xFF
            (downloads / form.name).write_bytes(bytes(data))
            homes["JAGE_EXPORT_HOME"] = str(work / "script-home-damaged")
            r = run([script_file], dict(env, **homes))
            check(r.returncode == 1 and "is damaged" in r.stderr and not (work / "script-home-damaged").exists(), f"Linux: a damaged archive is refused before anything runs ({r.stderr.strip()[-200:]})")
            # the one file of the download page, started as a browser leaves it: without its executable bit
            info = hp.one_file(downloads, form, status["version"], status["system"], hp.UNSIGNED)
            single = downloads / info["file"]
            single.chmod(0o644)
            homes = {"JAGE_EXPORT_HOME": str(work / "one-home"), "JAGE_HUB_STATE": str(work / "one-state"), "XDG_CACHE_HOME": str(work / "one-cache")}
            r = run(["sh", single], dict(env, **homes))
            installed = list((work / "one-home" / "hub").glob(status["version"].split("+")[0] + "+*/bin/jage-hub"))
            check(r.returncode == 0 and "is installed" in r.stdout and len(installed) == 1 and not list((work / "one-cache").glob("jage-hub-install.*")) and info["size"] > form.stat().st_size,
                  f"Linux: the one file installs the archive it carries ({r.stdout.strip()[-200:]} {r.stderr.strip()[-200:]})")
            data = single.read_bytes()
            # the release's file: its archive has no signature, and the program it carries takes it
            info = hp.one_file(downloads, bare, status["version"], status["system"])
            homes["JAGE_EXPORT_HOME"] = str(work / "release-home")
            r = run(["sh", downloads / info["file"], "--json"], dict(env, **homes))
            done = last_json(r) or {}
            check(r.returncode == 0 and done.get("proof") == "setup" and done.get("current"), f"Linux: the release's file installs its archive without a signature ({r.stdout.strip()[-200:]} {r.stderr.strip()[-200:]})")
            other = work / "other" / "jage-hub"
            other.parent.mkdir()
            other.write_bytes(program.read_bytes() + b"\0")
            other.chmod(0o755)
            r = run([other, "hub", "install", "--from", downloads / info["file"], "--json"], dict(env, JAGE_EXPORT_HOME=str(work / "other-home")))
            check(r.returncode == 1 and "carries no JAGE Hub signature" in r.stdout and not (work / "other-home" / "hub" / "current").exists(),
                  f"Linux: another program than the one the file carries refuses it ({r.stdout.strip()[-200:]})")
            readme = next((work / "release-home" / "hub").glob("*/share/jage-hub/hub.uxml"), None)
            if check(readme is not None, "Linux: the installed Hub has its data"):
                readme.write_text(readme.read_text(encoding="utf-8") + "\n", encoding="utf-8")
                r = run([readme.parents[2] / "bin" / "jage-hub", "open", "--headless", "--frames", "1"], dict(env, **homes))
                check(r.returncode == 1 and "is not as it was installed" in r.stdout + r.stderr, f"Linux: an installed Hub with a changed file does not start ({(r.stdout + r.stderr).strip()[-200:]})")
            for what, broken in (("cut", data[:-1000]), ("damaged", data[:-1000] + bytes([data[-1000] ^ 0xFF]) + data[-999:])):
                single.write_bytes(broken)
                homes["JAGE_EXPORT_HOME"] = str(work / f"one-home-{what}")
                r = run(["sh", single], dict(env, **homes))
                check(r.returncode == 1 and "download it again" in r.stderr and not (work / f"one-home-{what}").exists(), f"Linux: a {what} file installs nothing ({r.stderr.strip()[-200:]})")
            # the folder a person unpacks and starts: the same bytes twice, one folder, a program that finds its data and leaves the home alone
            made = [hp.portable(root, work / f"portable-{n}", status["version"], hp.UNSIGNED) for n in (1, 2)]
            tar_file = work / "portable-1" / made[0]["file"]
            check(made[0] == made[1] and tar_file.name == f"JAGE-Hub-{status['version']}-linux-unsigned.tar.xz" and
                  tar_file.with_name(tar_file.name + ".sha256").read_text() == f"{sha256_of(tar_file)}  {tar_file.name}\n", f"Linux: the tar.xz is the same twice and its .sha256 names it ({made})")
            check(re.fullmatch(r"\d+(\.\d+)+", made[0]["glibc"]), f"Linux: the package record names the oldest glibc the program starts on ({made[0]['glibc']})")
            place = work / "F\u00fcr mich"
            place.mkdir()
            with tarfile.open(tar_file) as tar:
                tar.extractall(place, filter="data")
            folder = place / "JAGE-Hub"
            start = folder / "JAGE-Hub"
            check([p.name for p in place.iterdir()] == ["JAGE-Hub"] and sorted(p.name for p in folder.iterdir()) == ["JAGE-Hub", "bin", "share"] and os.readlink(start) == "bin/jage-hub",
                  "Linux: the tar.xz holds one folder with the program JAGE-Hub, bin/ and share/")
            alone = {"HOME": str(work / "portable-home"), "JAGE_EXPORT_HOME": str(work / "portable-home" / "engines"), "JAGE_HUB_STATE": str(work / "portable-home" / "state")}
            r = run([start, "hub", "status", "--json"], dict(env, **alone))
            check(r.returncode == 0 and json.loads(r.stdout)["version"] == status["version"] and not (work / "portable-home" / "engines").exists(),
                  f"Linux: JAGE-Hub/JAGE-Hub runs where it was unpacked and installs nothing ({r.stdout.strip()[-200:]} {r.stderr.strip()[-200:]})")
            if platform.machine() == "x86_64":
                r = run([start, "hub", "status"], dict(env, JAGE_CPU_FLOOR_TEST_LACK="1"))
                check(r.returncode != 0 and "needs an x86-64-v3 CPU" in r.stdout + r.stderr, f"Linux: an older processor gets its sentence ({r.returncode} {(r.stdout + r.stderr).strip()[-200:]})")
            picture = work / "portable.png"
            if a.without_graphics:
                print("left out: the page the unpacked program draws, for this machine has no graphics device the engine takes")
            else:
                r = run([start, "open", "--headless", "--page", "about", "--screenshot", picture], dict(env, **alone))
                check(r.returncode == 0 and picture.is_file(), f"Linux: the unpacked program draws its window from its own data ({r.stdout.strip()[-200:]} {r.stderr.strip()[-200:]})")
        if system == "windows":
            made = run(["powershell", "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-File", certificate, "make"], env)
            try:
                info = hp.setup_program(build, downloads, form, status["version"], hub, build / "bin" / "JAGE Hub.exe", hp.UNSIGNED)
            except SystemExit as e:
                info = {"error": str(e)}
            finally:
                run(["powershell", "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-File", certificate, "remove"], env)
            setup = downloads / info.get("file", "missing")
            types = pe_resource_types(setup.read_bytes()) if setup.is_file() else set()
            signing_check(made.returncode == 0 and setup.name.endswith("-unsigned.exe") and 10 in types and all(f["signer"] == "JAGE dry run" for f in info.get("signed", [{}])),
                  f"Windows: the setup program carries the archive as RCDATA and the dry run's signature ({info})")
            data = setup.read_bytes() if setup.is_file() else b""
            signing_check(24 in types and b"asInvoker" in data and b"requireAdministrator" not in data,
                  "Windows: the setup program keeps the asInvoker manifest, so Windows never elevates a program named Setup")
        # a release of a build that is not configured with the public values writes nothing
        values = {"hub": "JAGE_HUB_PUBLIC_KEY", "public": "JAGE_EXPORT_PUBLIC_KEY", "licensed": "JAGE_EXPORT_LICENSED_KEY", "team": "JAGE_HUB_APPLE_TEAM_ID"}
        identity = work / "identity.txt"
        command = [sys.executable, "-I", "-X", "utf8", script, "release", "--build", build, "--out", work / "release", "--identity", identity]
        for text, expected in (("".join(f"{k} {released[v]}\n" for k, v in values.items()), "is not configured with"), (f"hub {'a' * 64}\n", "lacks"),
                               ("".join(f"{k} {'-' if k == 'public' else released[v]}\n" for k, v in values.items()), "yet: a release needs it")):
            identity.write_text(text, encoding="utf-8")
            r = run(command, dict(env, JAGE_HUB_SIGNING_KEY=seed))
            check(r.returncode == 3 and expected in r.stderr and not (work / "release").exists() and seed not in r.stdout + r.stderr, f"release exits 3 and writes nothing: {r.stderr.strip()[-200:]}")
        # the gate on a tree configured with them
        tree = work / "configured"
        tree.mkdir()
        (tree / "CMakeCache.txt").write_text("".join(f"{k}:STRING={v}\n" for k, v in released.items()))
        # the development Hub key never passes as a compiled one, whatever the mode
        trial = work / "trial-tree"
        trial.mkdir()
        (trial / "CMakeCache.txt").write_text("JAGE_HUB_PUBLIC_KEY:STRING=" + hp.DEVELOPMENT_HUB_KEY.upper() + "\n")
        check(hp.development_gate(trial, {})[0] == 3 and hp.development_gate(tree, {"JAGE_HUB_PUBLIC_KEY": "a" * 64 + ";" + hp.DEVELOPMENT_HUB_KEY})[0] == 3, "a tree or an environment with the development Hub key exits 3")
        check(hp.development_gate(tree, four) == (0, ""), "a tree with real keys passes the development key's gate")
        plain = json.loads(run([hub, "hub", "status", "--json"], env).stdout)
        check([k["key"] for k in plain["trusts"] if k["kind"] == "hub" and k["development"]] == [hp.DEVELOPMENT_HUB_KEY], "the gate knows the development Hub key of the build")
        check(hp.release_gate(tree, released) == (0, ""), "a tree configured with the public values passes")
        for k in released:
            code, why = hp.release_gate(tree, dict(released, **{k: "e" * 64}))
            check(code == (0 if k == "JAGE_HUB_APPLE_TEAM_ID" and system != "macos" else 3) and (code == 0 or k in why), f"and exits 3 for another {k}, the team on macOS alone")
        trusted = [{"kind": "hub", "key": four["JAGE_HUB_PUBLIC_KEY"], "development": False}, {"kind": "public", "key": "a" * 64, "development": False},
                   {"kind": "licensed", "key": "b" * 64, "development": False}]
        check(hp.trusts_gate({"trusts": trusted}, released) == (0, ""), "the trusted keys of the installed program are the release's")
        check(hp.trusts_gate({"trusts": trusted[:1] + [dict(trusted[1], development=True)] + trusted[2:]}, released)[0] == 3, "a development key in the installed program exits 3")
        check(hp.trusts_gate({"trusts": trusted[:2] + [dict(trusted[2], key="d" * 64)]}, released)[0] == 3, "another licensed key in the installed program exits 3")
        check(hp.trusts_gate({"trusts": trusted + [{"kind": "hub", "key": "e" * 64, "development": False}]}, released)[0] == 3, "a Hub key the release does not name exits 3")

        # a dry run hands no seed and no identity to any child: a stand-in cmake records its environment
        standin = work / "standin"
        standin.mkdir()
        if system == "windows":
            cmake_standin = standin / "cmake.cmd"
            cmake_standin.write_text(f'@set > "{standin / "env.txt"}"\r\n@"{a.cmake}" %*\r\n@exit /b %ERRORLEVEL%\r\n')
        else:
            cmake_standin = standin / "cmake"
            cmake_standin.write_text(f'#!/bin/sh\nset -eu\nenv > "{standin / "env.txt"}"\nexec "{a.cmake}" "$@"\n')
            cmake_standin.chmod(0o755)
        loaded = dict(env, **{n: "x" + n for n in SECRET_NAMES})
        loaded["JAGE_HUB_SIGNING_KEY"] = seed
        out = work / "dry"
        r = run([sys.executable, "-I", "-X", "utf8", script, "package", "--build", build, "--out", out, "--channel", "nightly", "--dry-run", "--form-only", "--cmake", cmake_standin], loaded)
        seen = (standin / "env.txt").read_text(errors="replace") if (standin / "env.txt").is_file() else ""
        leaked = [n for n in SECRET_NAMES if n + "=" in seen.upper() or n.lower() + "=" in seen]
        check(r.returncode == 0 and seen and not leaked and seed not in seen, f"cmake --install of a dry run sees no seed and no identity (leaked {leaked}) {r.stderr.strip()[-300:]}")
        forms = sorted(p.name for p in (out / "form").glob("*")) if (out / "form").is_dir() else []
        check(len(forms) == 1 and forms[0].endswith("-unsigned-form.jageexport") and sorted(p.name for p in out.iterdir()) == ["form", "package.json"],
              f"the dry run's form carries -unsigned-form and lies in form/ ({forms})")

        # the double build's compare names the member that differs
        for n, text in ((1, b"one"), (2, b"two")):
            with zipfile.ZipFile(work / f"cmp-{n}.zip", "w") as z:
                z.writestr("hub/a.txt", b"same")
                z.writestr("hub/b.txt", text)
        r = run([sys.executable, "-I", "-X", "utf8", script, "compare", work / "cmp-1.zip", work / "cmp-2.zip"], env)
        check(r.returncode == 1 and "differ in hub/b.txt" in r.stdout, f"compare exits 1 and names the member that differs: {r.stdout.strip()}")
    finally:
        shutil.rmtree(work, ignore_errors=True)
    print(f"hub.package: {len(FAILS)} failed")
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())

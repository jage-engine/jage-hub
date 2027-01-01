#!/usr/bin/env python3
"""JAGE Hub's package step (docs/development.md "Packaging").

package --build <build dir> --out <folder> --channel stable|nightly --dry-run [--form-only] [--cmake <cmake>]
    Every child's environment is without a seed and an identity. The unsigned form goes to <out>/form/<name>-unsigned-form.jageexport (what the double
    build compares), then, unless --form-only, the dry-run signature (macOS ad hoc with the release flags, nothing submitted; Windows the run's own
    CN=JAGE dry run certificate, removed on every path) and the archive <out>/<name>-unsigned.jageexport, with -unsigned on the download too.
    <out>/package.json names every file with its SHA-256.
release --build <build dir> --out <folder> [--try] [--cmake <cmake>]
    What a release has for this system (.github/workflows/release.yml), as <out>/download/<name>, and <out>/package.json: macOS the app for the
    Mac that signs it, JAGE-Hub-<version>-macos-unsigned.zip; Windows JAGE-Hub-Setup-<version>.exe, the window program with the Hub's archive as its one
    resource more (tools/ci/windows_program.py compares it); Linux JAGE-Hub-<version>-<system>.sh, a script with the archive behind its last line,
    and beside it JAGE-Hub-<version>-linux.tar.xz, one folder to unpack and start, which carries nothing to install. The
    archive carries no signature: the file that carries it names it, and tools/ci/release_source.py signs the copy in <out>/archive for the Hubs that
    update themselves. No key and no identity is taken. It
    exits 3 unless the build is configured with the public values of tools/release-identity.txt and the installed program trusts exactly those.
    --try then installs from the finished file into a home of its own and verifies what it installed.
signed --app <zip> --image <dmg> --out <folder> [--trial] [--identity <file>]
    macOS: what .github/sign-mac.sh made of the app of `release`, judged in a job without a key: app and disk image by codesign, stapler and spctl, the app
    in the image file for file the one in the zip, and the program started. <out>/download holds the image, <out>/archive the same app for the Hubs that
    update themselves, packed without the Hub key's signature, and <out>/package.json names both. --trial: signed by nobody, so Apple's tools are not asked
    and nothing is packed.
compare <archive> <archive>
    The double build: two unsigned forms of one commit are the same bytes, else the members that differ and exit 1.
night --build <build dir> --out <folder> [--cmake <cmake>]
    The night's package step on a built tree: its unsigned form, then the same tree cleaned, configured again from its own cache and its
    shipped targets built again with no compiler cache hit (CCACHE_RECACHE=1), its dry-run package, and the two forms compared. Identical forms
    are removed, so the folder holds the dry-run archive; forms that differ both stay in it.
No command takes a key or a signing identity: the environment of every child is without them.
"""
import argparse
import hashlib
import json
import os
import pathlib
import platform
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import zipfile

SIGNING_KEY = "JAGE_HUB_SIGNING_KEY"
SEEDS = (SIGNING_KEY, "JAGE_HUB_SIGNING_KEY_PREVIOUS")
IDENTITIES = {"macos": ("JAGE_APPLE_SIGN_IDENTITY", "JAGE_NOTARY_KEYCHAIN_PROFILE", "JAGE_APPLE_TEAM_ID"),
              "windows": ("JAGE_WINDOWS_SIGN", "JAGE_WINDOWS_TIMESTAMP_URL", "JAGE_WINDOWS_SIGNER_KEY"), "linux": ()}
SECRETS = SEEDS + IDENTITIES["macos"] + IDENTITIES["windows"] + ("JAGE_APPLE_INSTALLER_IDENTITY",)
UNSIGNED = "-unsigned"
WITHOUT_HUB, WITHOUT_PUBLISHER = "--without-hub-signature", "--without-publisher-signature"
DEVELOPMENT_HUB_KEY = "44e021cf625cd3c09f433fccfaf72be6c667764486c66c55f1b954eaddbd50ec"
FORM = "-unsigned-form"


def system_name():
    s = platform.system()
    return "macos" if s == "Darwin" else "windows" if s == "Windows" else "linux"


def fail(code, text):
    print(f"hub_package: {text}", file=sys.stderr)
    sys.exit(code)


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def cache_value(build, name):
    cache = pathlib.Path(build) / "CMakeCache.txt"
    if not cache.is_file():
        return None
    for line in cache.read_text(encoding="utf-8", errors="replace").splitlines():
        if line.startswith(name + ":"):
            return line.split("=", 1)[1] if "=" in line else ""
    return None


def key_list(value):
    return sorted(k for k in re.split(r"[;,]", (value or "").lower()) if k)


def development_gate(build, env=os.environ):
    """No package job packs a Hub that trusts the development Hub key as a compiled one: its seed is published in the engine's source."""
    if DEVELOPMENT_HUB_KEY in key_list(cache_value(build, "JAGE_HUB_PUBLIC_KEY")) + key_list(env.get("JAGE_HUB_PUBLIC_KEY")):
        return 3, "JAGE_HUB_PUBLIC_KEY is the development Hub key, whose seed is published: a trial build is packed by hand and never by a package job"
    return 0, ""


def release_gate(build, identity):
    """The build is configured with the public values of tools/release-identity.txt, the names of what differs alone."""
    wrong = [k for k in identity if k != "JAGE_HUB_APPLE_TEAM_ID" and key_list(cache_value(build, k)) != key_list(identity[k])]
    if system_name() == "macos" and (cache_value(build, "JAGE_HUB_APPLE_TEAM_ID") or "") != identity["JAGE_HUB_APPLE_TEAM_ID"]:
        wrong.append("JAGE_HUB_APPLE_TEAM_ID")
    if wrong:
        return 3, f"{build} is not configured with " + ", ".join(wrong) + " as tools/release-identity.txt has it: hub_release.py identity prints the values"
    return 0, ""


def trusts_gate(status, identity):
    """The installed program trusts exactly the three public keys and no development key."""
    trusts = status.get("trusts") or []
    dev = sorted({t.get("kind", "?") for t in trusts if t.get("development")})
    if dev:
        return 3, "the installed program trusts a development key (" + ", ".join(dev) + "): a release is built with the three public keys"
    want = {"hub": identity["JAGE_HUB_PUBLIC_KEY"], "public": identity["JAGE_EXPORT_PUBLIC_KEY"], "licensed": identity["JAGE_EXPORT_LICENSED_KEY"]}
    got = {k: sorted(t.get("key", "").lower() for t in trusts if t.get("kind") == k) for k in want}
    wrong = [k for k in want if got[k] != key_list(want[k])]
    if wrong:
        return 3, "the installed program trusts other " + ", ".join(wrong) + " keys than tools/release-identity.txt: build the release from a tree configured with them"
    return 0, ""


def base_env():
    env = {k: v for k, v in os.environ.items() if k not in SECRETS}
    env["JAGE_BATCH"] = "1"
    return env


def run(args, extra=None):
    env = base_env()
    env.update(extra or {})
    return subprocess.run([str(a) for a in args], env=env, capture_output=True, text=True, encoding="utf-8", errors="replace")


def answer(r, what):
    lines = [line for line in r.stdout.splitlines() if line.strip()]
    if r.returncode != 0:
        fail(3 if r.returncode == 3 else 1, f"{what} failed (exit {r.returncode}): {r.stdout.strip()[-2000:]} {r.stderr.strip()[-1000:]}")
    try:
        return json.loads(r.stdout if r.stdout.lstrip().startswith("{") else lines[-1])
    except (ValueError, IndexError):
        fail(1, f"{what} printed no JSON: {r.stdout.strip()[-500:]}")


def hub_program(build):
    exe = ".exe" if system_name() == "windows" else ""
    p = pathlib.Path(build) / "bin" / ("jage-hub" + exe)
    if not p.is_file():
        fail(2, f"{p} is not built: build the target jage_hub first")
    return str(p)


def installed_program(root, system):
    if system == "macos":
        return root / "JAGE Hub.app" / "Contents" / "MacOS" / "JAGE Hub"
    return root / "bin" / ("jage-hub.exe" if system == "windows" else "jage-hub")


def install(cmake, build, root):
    if root.exists():
        shutil.rmtree(root)
    r = run([cmake, "--install", build, "--component", "hub", "--prefix", root])
    if r.returncode != 0:
        fail(1, f"cmake --install of {build} failed: {r.stdout[-1500:]} {r.stderr[-1500:]}")


def renamed(name, mark):
    stem, ext = os.path.splitext(name)
    return stem + mark + ext


def certificate(action):
    script = pathlib.Path(__file__).resolve().parent / "dry_run_certificate.ps1"
    r = run(["powershell", "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-File", script, action])
    print(r.stdout.strip())
    if r.returncode != 0:
        fail(1, f"the dry run's certificate ({action}) failed: {r.stdout.strip()[-800:]} {r.stderr.strip()[-800:]}")


def disk_image(build, root, out, version, hub):
    stage = pathlib.Path(build) / "package" / "image"
    if stage.exists():
        shutil.rmtree(stage)
    stage.mkdir(parents=True)
    r = run(["/usr/bin/ditto", root / "JAGE Hub.app", stage / "JAGE Hub.app"])
    if r.returncode != 0:
        fail(1, f"ditto of the bundle failed: {r.stderr[-800:]}")
    os.symlink("/Applications", stage / "Applications")
    name = f"JAGE-Hub-{version}{UNSIGNED}.dmg"
    work = pathlib.Path(build) / "package" / name
    if work.exists():
        work.unlink()
    r = run(["/usr/bin/hdiutil", "create", "-quiet", "-volname", "JAGE Hub", "-srcfolder", stage, "-fs", "HFS+", "-format", "UDZO", "-ov", work])
    if r.returncode != 0:
        fail(1, f"hdiutil create failed: {r.stdout[-800:]} {r.stderr[-800:]}")
    shutil.rmtree(stage)
    signed = answer(run([hub, "hub", "sign", work, "--json", "--dry-run"]), "hub sign of the disk image")
    image = out / "download" / name
    image.parent.mkdir(parents=True, exist_ok=True)
    os.replace(work, image)
    return {"file": name, "sha256": sha256(image), "size": image.stat().st_size, "signed": signed["signed"]}


# The Linux download beside the archive: it checks the archive's SHA-256, unpacks its console program and lets it install the archive.
INSTALL_SCRIPT = """#!/bin/sh
set -eu
# Installs JAGE Hub @VERSION@ for this user from @ARCHIVE@, beside this script or one folder above it (docs/development.md "The first install").
# The program runs from a folder below the user's cache, so a /tmp mounted noexec does not stop it.
name='@ARCHIVE@'
sha='@SHA256@'
here=$(cd "$(dirname "$0")" && pwd)
archive="$here/$name"; [ -f "$archive" ] || archive="$here/../$name"
[ -f "$archive" ] || { echo "install-jage-hub.sh: $name is neither beside this script nor one folder above it" >&2; exit 1; }
[ "$(sha256sum "$archive" | cut -d ' ' -f 1)" = "$sha" ] || { echo "install-jage-hub.sh: $archive is damaged: its SHA-256 is not $sha" >&2; exit 1; }
cache="${XDG_CACHE_HOME:-$HOME/.cache}"; mkdir -p "$cache"
tmp=$(mktemp -d "$cache/jage-hub-install.XXXXXX"); trap 'rm -rf "${tmp:?}"' EXIT
if command -v unzip >/dev/null 2>&1; then unzip -q "$archive" hub/bin/jage-hub -d "$tmp"; else python3 -I -c 'import sys, zipfile; zipfile.ZipFile(sys.argv[1]).extract("hub/bin/jage-hub", sys.argv[2])' "$archive" "$tmp"; fi
chmod 755 "$tmp/hub/bin/jage-hub"
"$tmp/hub/bin/jage-hub" hub install --from "$archive" "$@"
"""


# One file for the download page: the same steps with the archive behind the script's last line, started with `sh <file>`.
CACHE_STEP = INSTALL_SCRIPT[INSTALL_SCRIPT.index('cache="'):INSTALL_SCRIPT.index("if command -v unzip")]
INSTALL_STEP = INSTALL_SCRIPT[INSTALL_SCRIPT.index("if command -v unzip"):].replace('--from "$archive"', '--from "$0"')
ONE_FILE_SCRIPT = """#!/bin/sh
set -eu
# Installs JAGE Hub @VERSION@ for this user. Start it in a terminal with: sh @FILE@
# The archive lies behind this script's last line. The program it holds runs from a folder below the user's cache, so a /tmp mounted noexec does not stop
# it, and reads this file itself: it takes the archive whose size and SHA-256 stand here, and no other.
name='@ARCHIVE@'
sha='@SHA256@'
size='@SIZE@'
[ -f "$0" ] || { echo "@FILE@: start this file by its path: sh @FILE@" >&2; exit 1; }
""" + CACHE_STEP + """archive="$tmp/$name"
tail -c "$size" "$0" > "$archive"
[ "$(sha256sum "$archive" | cut -d ' ' -f 1)" = "$sha" ] || { echo "@FILE@ is damaged or not whole: download it again" >&2; exit 1; }
""" + INSTALL_STEP + "exit 0\n"


def one_file(out, archive, version, system, mark=""):
    """Linux: <out>/download/JAGE-Hub-<version>-<system>.sh, the script and the whole archive in one file."""
    name = f"JAGE-Hub-{version}-{system}{mark}.sh"
    path = out / "download" / name
    path.parent.mkdir(parents=True, exist_ok=True)
    data = archive.read_bytes()
    script = ONE_FILE_SCRIPT
    for key, value in (("@VERSION@", version), ("@FILE@", name), ("@ARCHIVE@", archive.name), ("@SHA256@", hashlib.sha256(data).hexdigest()), ("@SIZE@", str(len(data)))):
        script = script.replace(key, value)
    path.write_bytes(script.encode("utf-8") + data)
    path.chmod(0o755)
    return {"file": "download/" + name, "sha256": sha256(path), "size": path.stat().st_size, "archive": archive.name}


def install_script(out, archive, version):
    """Linux: install-jage-hub.sh in <out>/download, carrying the archive's name and SHA-256."""
    path = out / "download" / "install-jage-hub.sh"
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(INSTALL_SCRIPT.replace("@VERSION@", version).replace("@ARCHIVE@", archive.name).replace("@SHA256@", sha256(archive)).encode("utf-8"))
    path.chmod(0o755)
    return {"file": "download/install-jage-hub.sh", "sha256": sha256(path), "size": path.stat().st_size, "archive": archive.name}


PORTABLE = "JAGE-Hub"
PORTABLE_TIME = 315619200  # 1980-01-02, the first full day a zip can name


def glibc_floor(program):
    """The oldest glibc a Linux program starts on: the highest GLIBC_ version of the symbols it takes."""
    r = run(["readelf", "--version-info", "--wide", program])
    versions = {tuple(int(n) for n in v.split(".")) for v in re.findall(r"\bGLIBC_(\d+(?:\.\d+)+)", r.stdout)}
    return ".".join(str(n) for n in max(versions)) if versions else ""


def portable(root, out, version, mark):
    """Linux: the install folder as one tar.xz a person unpacks and starts: JAGE-Hub/JAGE-Hub is a link to bin/jage-hub, which finds its data beside bin/."""
    name = f"JAGE-Hub-{version}-linux{mark}.tar.xz"
    path = out / "download" / name
    path.parent.mkdir(parents=True, exist_ok=True)

    def fixed(info):
        info.mtime, info.uid, info.gid, info.uname, info.gname = PORTABLE_TIME, 0, 0, "", ""
        info.mode = 0o755 if info.isdir() or info.issym() or info.mode & 0o100 else 0o644
        return info

    with tarfile.open(path, "w:xz", preset=6) as tar:
        tar.add(root, arcname=PORTABLE, filter=fixed)
        start = tarfile.TarInfo(f"{PORTABLE}/{PORTABLE}")
        start.type, start.linkname = tarfile.SYMTYPE, "bin/jage-hub"
        tar.addfile(fixed(start))
    digest = sha256(path)
    path.with_name(name + ".sha256").write_text(f"{digest}  {name}\n", encoding="utf-8")
    return {"file": "download/" + name, "sha256": digest, "size": path.stat().st_size, "glibc": glibc_floor(root / "bin" / "jage-hub")}


def setup_program(build, out, archive, version, hub, window, mark):
    """Windows: the window program with the archive as its resource JAGE_HUB_ARCHIVE, in <out>/download."""
    dest = out / "download" / f"JAGE-Hub-Setup-{version}{mark}.exe"
    dest.parent.mkdir(parents=True, exist_ok=True)
    work = pathlib.Path(build) / "package" / dest.name
    if work.exists():
        work.unlink()
    answer(run([hub, "hub", "setup", "--window", window, "--archive", archive, "--out", work, "--json"]), "hub setup")
    signed = answer(run([hub, "hub", "sign", work, "--json", "--dry-run"]), "hub sign of the setup program")["signed"] if mark else []
    os.replace(work, dest)
    return {"file": "download/" + dest.name, "sha256": sha256(dest), "size": dest.stat().st_size, "signed": signed}


def mac_app(build, root, out, version):
    """The unsigned app as a zip without extended attributes, which a strict signature refuses."""
    name = f"JAGE-Hub-{version}-macos{UNSIGNED}.zip"
    dest = out / "download" / name
    dest.parent.mkdir(parents=True, exist_ok=True)
    if dest.exists():
        dest.unlink()
    r = run(["/usr/bin/ditto", "-c", "-k", "--norsrc", "--noextattr", "--noacl", "--keepParent", root / "JAGE Hub.app", dest])
    if r.returncode != 0:
        fail(1, f"the zip of the app failed: {r.stderr[-800:]}")
    return {"file": "download/" + name, "sha256": sha256(dest), "size": dest.stat().st_size}


def write_result(out, result):
    (out / "package.json").write_text(json.dumps(result, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    print(json.dumps(result, sort_keys=True))


def windows_setup(build, root, out, archive, version, hub):
    """A release's setup program, compared with the packed window program and the archive before it leaves the build folder's side."""
    sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
    import windows_program
    row = setup_program(build, out, archive, version, hub, root / "JAGE Hub.exe", "")
    file = out / row["file"]
    try:
        windows_program.compare(file.read_bytes(), (root / "JAGE Hub.exe").read_bytes(), sha256(archive))
    except windows_program.Refused as e:
        file.unlink()
        fail(3, f"{file.name}: {e}")
    row.pop("signed")
    return row


def tried(file, system, work):
    """The finished file started as a person starts it, with a home of its own; the installed Hub then verifies itself."""
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True)
    env = {"JAGE_EXPORT_HOME": str(work / "home"), "JAGE_HUB_STATE": str(work / "state"), "XDG_CACHE_HOME": str(work / "cache")}
    done = answer(run(["sh", file, "--json"] if system == "linux" else [file, "hub", "install", "--json"], env), f"the install from {file.name}")
    if done.get("proof") != "setup" or not done.get("current"):
        fail(1, f"{file.name} installed {json.dumps(done, sort_keys=True)}, not a current Hub by its setup")
    program = installed_program(pathlib.Path(done["folder"]), system)
    seen = answer(run([program, "hub", "verify", "--json"], env), "hub verify of the installed Hub")
    if seen.get("mismatches") or seen.get("version") != done["version"]:
        fail(1, f"the Hub {file.name} installed does not verify: {json.dumps(seen, sort_keys=True)}")
    print(f"tried: {file.name} installed JAGE Hub {done['version']}, and it verifies")


def release(a):
    sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
    import hub_release
    system = system_name()
    build, out = pathlib.Path(a.build).resolve(), pathlib.Path(a.out).resolve()
    try:
        identity = hub_release.identity(a.identity)
    except hub_release.Refused as e:
        fail(3, str(e))
    for code, why in (development_gate(build), release_gate(build, identity)):
        if code:
            fail(code, why)
    hub = hub_program(build)
    root = build / "package" / "root"
    install(a.cmake, build, root)
    status = answer(run([installed_program(root, system), "hub", "status", "--json"]), "hub status --json of the installed program")
    code, why = trusts_gate(status, identity)
    if code:
        fail(code, why)
    version = status["version"].split("+")[0]
    out.mkdir(parents=True, exist_ok=True)
    result = {"format": "jage-hub-package", "version": 2, "system": system, "hub_system": status["system"], "channel": "stable", "mode": "release",
              "hub_version": status["version"], "hub_commit": status["commit"]}
    if system == "macos":
        result["download"] = mac_app(build, root, out, version)
    else:
        archive = build / "package" / "archive.jageexport"
        flags = [WITHOUT_HUB] + ([WITHOUT_PUBLISHER] if system == "windows" else [])
        packed = answer(run([hub, "hub", "pack", "--root", root, "--out", archive, "--channel", "stable", "--json"] + flags), "hub pack of the install folder")
        if packed.get("key") or packed.get("development", True):
            fail(3, "hub pack answered a key or a development build: a release carries no signature of a build machine")
        result["archive"] = {"file": packed["file"], "sha256": packed["sha256"], "size": packed["size"]}
        named = archive.with_name(packed["file"])
        os.replace(archive, named)
        result["download"] = one_file(out, named, version, status["system"]) if system == "linux" else windows_setup(build, root, out, named, version, hub)
        if system == "linux":
            result["portable"] = portable(root, out, version, "")
        kept = out / "archive" / named.name
        kept.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(named, kept)
        named.unlink()
        if a.try_install:
            tried(out / result["download"]["file"], system, build / "package" / "tried")
    write_result(out, result)
    return 0


def same_files(one, other):
    """two folders with the same names, links and bytes"""
    def held(root):
        return {p.relative_to(root).as_posix(): os.readlink(p) if p.is_symlink() else sha256(p) if p.is_file() else "" for p in sorted(root.rglob("*"))}
    return held(one) == held(other)


def signed(a):
    """The Mac's signed files judged and packed; the app starts here, where no key is."""
    sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
    import hub_release
    if system_name() != "macos":
        fail(2, "signed runs on a Mac")
    try:
        team = hub_release.identity(a.identity)["JAGE_HUB_APPLE_TEAM_ID"]
    except hub_release.Refused as e:
        fail(3, str(e))
    out, image = pathlib.Path(a.out).resolve(), pathlib.Path(a.image).resolve()
    if out.exists() and any(out.iterdir()):
        fail(2, f"{out} is not empty")
    (out / "download").mkdir(parents=True)
    with tempfile.TemporaryDirectory(prefix="jage-hub-signed-") as tmp:
        root, drive = pathlib.Path(tmp) / "root", pathlib.Path(tmp) / "drive"
        drive.mkdir()
        app = root / "JAGE Hub.app"
        judged = [["/usr/bin/codesign", "--verify", "--strict", "--deep", app]]
        if not a.trial:
            developer = ('=anchor apple generic and certificate 1[field.1.2.840.113635.100.6.2.6] exists and certificate leaf[field.1.2.840.113635.100.6.1.13] exists'
                         f' and certificate leaf[subject.OU] = "{team}"')
            judged += [["/usr/bin/codesign", "--verify", "--strict", "-R" + developer, app], ["/usr/bin/codesign", "--verify", "--strict", "-R" + developer, app / "Contents/MacOS/jage-launcher"],
                       ["/usr/bin/codesign", "--verify", "--strict", "-R" + developer, image], ["/usr/bin/xcrun", "stapler", "validate", app], ["/usr/bin/xcrun", "stapler", "validate", image],
                       ["/usr/sbin/spctl", "--assess", "--type", "execute", app], ["/usr/sbin/spctl", "--assess", "--type", "open", "--context", "context:primary-signature", image]]
        for command in (["/usr/bin/ditto", "-x", "-k", a.app, root], *judged, ["/usr/bin/hdiutil", "attach", "-nobrowse", "-readonly", "-mountpoint", drive, image]):
            r = run(command)
            if r.returncode != 0:
                fail(1, f"{' '.join(map(str, command[:3]))} refuses {pathlib.Path(command[-1]).name}: {(r.stderr or r.stdout)[-400:]}")
        try:
            same = [p.name for p in root.iterdir()] == [app.name] and same_files(app, drive / app.name)
        finally:
            run(["/usr/bin/hdiutil", "detach", "-quiet", drive])
        if not same:
            fail(1, f"the app in {image.name} is not the one in {pathlib.Path(a.app).name}")
        hub = installed_program(root, "macos")
        status = answer(run([hub, "hub", "status", "--json"]), "hub status --json of the signed app")
        version = status["version"].split("+")[0]
        if image.name != f"JAGE-Hub-{version}.dmg":
            fail(1, f"{image.name} holds JAGE Hub {status['version']}")
        result = {"format": "jage-hub-package", "version": 2, "system": "macos", "hub_system": status["system"], "channel": "stable", "mode": "dry-run" if a.trial else "release",
                  "hub_version": status["version"], "hub_commit": status["commit"]}
        if not a.trial:
            archive = pathlib.Path(tmp) / "archive.jageexport"
            packed = answer(run([hub, "hub", "pack", "--root", root, "--out", archive, "--channel", "stable", "--json", WITHOUT_HUB], {"JAGE_APPLE_TEAM_ID": team}), "hub pack of the signed app")
            (out / "archive").mkdir()
            shutil.move(archive, out / "archive" / packed["file"])
            result["archive"] = {"file": packed["file"], "sha256": packed["sha256"], "size": packed["size"]}
        shutil.copyfile(image, out / "download" / image.name)
        result["download"] = {"file": "download/" + image.name, "sha256": sha256(image), "size": image.stat().st_size}
    write_result(out, result)
    return 0


def package(a):
    system = system_name()
    build = pathlib.Path(a.build).resolve()
    out = pathlib.Path(a.out).resolve()
    code, why = development_gate(build)
    if code:
        fail(code, why)
    hub = hub_program(build)
    root = build / "package" / "root"
    install(a.cmake, build, root)
    status = answer(run([installed_program(root, system), "hub", "status", "--json"]), "hub status --json of the installed program")
    result = {"format": "jage-hub-package", "version": 2, "system": system, "hub_system": status["system"], "channel": a.channel, "mode": "dry-run",
              "hub_version": status["version"], "hub_commit": status["commit"]}
    out.mkdir(parents=True, exist_ok=True)
    form_dir = out / "form"
    form_dir.mkdir(parents=True, exist_ok=True)
    tmp = form_dir / "packing.jageexport"
    form = answer(run([hub, "hub", "pack", "--root", root, "--out", tmp, "--channel", a.channel, "--json"]), "hub pack of the unsigned form")
    form_name = renamed(form["file"], FORM)
    os.replace(tmp, form_dir / form_name)
    result["form"] = {"file": "form/" + form_name, "sha256": form["sha256"], "size": form["size"]}
    if not a.form_only:
        made = system == "windows"
        try:
            if made:
                certificate("make")
            signed = answer(run([hub, "hub", "sign", root, "--json", "--dry-run"]), "hub sign of the install folder")
            work = build / "package" / "archive.jageexport"
            packed = answer(run([hub, "hub", "pack", "--root", root, "--out", work, "--channel", a.channel, "--json"]), "hub pack of the install folder")
            name = renamed(packed["file"], UNSIGNED)
            archive = out / name
            os.replace(work, archive)
            result["setup"] = setup_program(build, out, archive, status["version"], hub, build / "bin" / "JAGE Hub.exe", UNSIGNED) if system == "windows" else None
        finally:
            if made:
                certificate("remove")
        result["archive"] = {"file": name, "sha256": packed["sha256"], "size": packed["size"], "key": packed["key"], "development": packed["development"]}
        result["signed"] = signed["signed"]
        result["image"] = disk_image(build, root, out, status["version"], hub) if system == "macos" else None
        result["script"] = install_script(out, out / name, status["version"]) if system == "linux" else None
        result["one_file"] = one_file(out, out / name, status["version"], status["system"], UNSIGNED) if system == "linux" else None
        result["portable"] = portable(root, out, status["version"], UNSIGNED) if system == "linux" else None
    write_result(out, result)
    return 0


def compare(a):
    one, two = pathlib.Path(a.archives[0]), pathlib.Path(a.archives[1])
    if one.read_bytes() == two.read_bytes():
        print(f"double build: the unsigned form is identical ({sha256(one)})")
        return 0
    with zipfile.ZipFile(one) as z1, zipfile.ZipFile(two) as z2:
        m1 = {i.filename: z1.read(i) for i in z1.infolist()}
        m2 = {i.filename: z2.read(i) for i in z2.infolist()}
    differ = sorted(n for n in set(m1) | set(m2) if m1.get(n) != m2.get(n))
    print("double build: the unsigned forms differ in " + (", ".join(differ[:20]) if differ else "the archive bytes alone"))
    return 1


def night(a):
    build = pathlib.Path(a.build).resolve()
    out = pathlib.Path(a.out).resolve()
    first = out / "first"
    if out.exists():
        shutil.rmtree(out)
    package(argparse.Namespace(build=str(build), out=str(first), channel=a.channel, form_only=True, cmake=a.cmake))
    targets = ["jage_hub"] + (["jage_hub_window"] if system_name() == "windows" else [])
    for args in ([a.cmake, "--build", build, "--target", "clean"], [a.cmake, build], [a.cmake, "--build", build, "--target"] + targets):
        r = run(args, extra={"CCACHE_RECACHE": "1"})
        if r.returncode != 0:
            fail(1, f"the second build failed at {' '.join(str(x) for x in args[:4])}: {r.stdout[-2000:]} {r.stderr[-1000:]}")
    package(argparse.Namespace(build=str(build), out=str(out), channel=a.channel, form_only=False, cmake=a.cmake))
    forms = [next((d / "form").glob("*" + FORM + ".jageexport")) for d in (first, out)]
    code = compare(argparse.Namespace(archives=[str(f) for f in forms]))
    if code == 0:
        shutil.rmtree(first)
        shutil.rmtree(out / "form")
        data = json.loads((out / "package.json").read_text(encoding="utf-8"))
        data.pop("form", None)
        data["double_build"] = "identical"
        (out / "package.json").write_text(json.dumps(data, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    return code


def main(argv):
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = p.add_subparsers(dest="command", required=True)
    k = sub.add_parser("package")
    k.add_argument("--build", required=True)
    k.add_argument("--out", required=True)
    k.add_argument("--channel", required=True, choices=("stable", "nightly"))
    k.add_argument("--dry-run", action="store_true", required=True)
    k.add_argument("--form-only", action="store_true")
    k.add_argument("--cmake", default="cmake")
    r = sub.add_parser("release")
    r.add_argument("--build", required=True)
    r.add_argument("--out", required=True)
    r.add_argument("--identity", default=str(pathlib.Path(__file__).resolve().parents[1] / "release-identity.txt"))
    r.add_argument("--try", dest="try_install", action="store_true")
    r.add_argument("--cmake", default="cmake")
    s = sub.add_parser("signed")
    for name in ("--app", "--image", "--out"):
        s.add_argument(name, required=True)
    s.add_argument("--identity", default=str(pathlib.Path(__file__).resolve().parents[1] / "release-identity.txt"))
    s.add_argument("--trial", action="store_true")
    c = sub.add_parser("compare")
    c.add_argument("archives", nargs=2)
    n = sub.add_parser("night")
    n.add_argument("--build", required=True)
    n.add_argument("--out", required=True)
    n.add_argument("--channel", default="nightly", choices=("stable", "nightly"))
    n.add_argument("--cmake", default="cmake")
    a = p.parse_args(argv)
    return {"package": package, "release": release, "signed": signed, "compare": compare, "night": night}[a.command](a)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

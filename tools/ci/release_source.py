#!/usr/bin/env python3
"""The signed lists of the public source and the packages they name (docs/development.md "The public source" and "The release run").

Steps without a key:
known --out <folder> [--address <https address>]
    The newest lists of the fixed addresses as a folder feed: <out>/feed with index.json and index.sig, <out>/feed/hub with hub.json and hub.sig, and
    <out>/places.json, where each named file lies. Of two lists of engines the one with the higher generation counts. An address without a list is none yet;
    any other answer ends the run.
released --known <folder> --out <folder>
    The published releases of the engine no list names yet, each in <out>/<version> with its archives and release.json, its version and its commit. Nothing
    of them stands in this repository: GitHub's signed statement about the release names the tag and the SHA-256 of every file, the tag names the commit,
    and the engine's own statement of origin names the workflow and the commit its archives were built from. Anything that does not fit ends the run.
pack --archives <folder> --hub <jage-hub> --out <folder>
    One package for each system of each engine `released` left, each file of it compared with the archive, and rows.json, what the list will say of it.
    The program signs with the key it knows by itself; `sign` puts the real signature in its place.
The step with the keys, which starts openssl and nothing else:
sign --known <folder> --archives <folder> --packages <folder> --hubs <folder>... --version <version> --commit <commit> --identity <file> --out <folder> [--days <n>]
    Compares every package with its archive once more, signs the packages of the engines and of this Hub and writes <out>/engines/<version>, and in
    <out>/lists this Hub's packages, engines.json and hub.json. JAGE_EXPORT_SIGNING_KEY and JAGE_HUB_SIGNING_KEY leave the environment before openssl
    starts, and a key whose public half is not the one in <file> ends the run.
And after it, without a key again:
check --signed <folder> --hub <jage-hub> --work <folder>
    What `sign` made, read by the Hub of the run: both lists and every file of this run by `hub released`, and the newest engine of this system, when the run
    packed it, installed from the lists, verified and started.
--self-test (the ctest tools.release_source)
"""
import argparse
import hashlib
import json
import os
import pathlib
import posixpath
import re
import shutil
import stat
import struct
import subprocess
import sys
import tarfile
import tempfile
import time
import urllib.error
import urllib.request
import zipfile
import zlib

ADDRESS = "https://github.com/jage-engine"
ENGINE, HUB = "jage-engine", "jage-hub"
ENGINE_LIST, HUB_LIST, FORMAT = "engines.json", "hub.json", "jage-release-list"
SYSTEMS = {"macos": "JAGE-{v}-macos.zip", "windows": "JAGE-{v}-windows.zip", "linux": "JAGE-{v}-linux.tar.xz"}
IDENTITY = pathlib.PurePosixPath("share/jage/engine.json")
KEYS = ("JAGE_EXPORT_SIGNING_KEY", "JAGE_HUB_SIGNING_KEY")
MANIFEST, SIGNATURE = "jage-export.json", "jage-export.sig"
WORKFLOW = ".github/workflows/release.yml"  # of the engine, which makes its archives
LIST_BYTES = 16 << 20
DAYS = 400  # nothing renews a list between two releases


class Refused(Exception):
    pass


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def asked(program, home, *args):
    """the answer of one command of the Hub with a home of its own, which sees no key"""
    env = {k: v for k, v in os.environ.items() if k not in KEYS}
    env |= {"JAGE_EXPORT_HOME": str(pathlib.Path(home) / "home"), "JAGE_HUB_STATE": str(pathlib.Path(home) / "state"), "JAGE_BATCH": "1"}
    r = subprocess.run([str(program), *map(str, args), "--json"], env=env, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if r.returncode:
        raise Refused(f"{' '.join(map(str, args[:2]))} ended with {r.returncode}: {(r.stdout.strip() or r.stderr.strip())[-800:]}")
    return json.loads(r.stdout)


def hub(program, *args):
    with tempfile.TemporaryDirectory(prefix="jage-source-") as home:
        return asked(program, home, "hub", *args)


def fetched(url):
    """the bytes at an address, None for an address without the file"""
    try:
        with urllib.request.urlopen(urllib.request.Request(url, headers={"User-Agent": "jage-release"}), timeout=60) as answer:
            data = answer.read(LIST_BYTES + 1)
    except urllib.error.HTTPError as e:
        if e.code == 404:
            return None
        raise Refused(f"{url} answers {e.code}") from None
    except OSError as e:
        raise Refused(f"{url} does not answer: {e}") from None
    if len(data) > LIST_BYTES:
        raise Refused(f"{url} is larger than a list is")
    return data


def parsed(data, where):
    try:
        v = json.loads(data)
        if v["format"] != FORMAT or not v["signatures"] or not isinstance(v["files"], dict):
            raise ValueError("another format")
        return v, int(json.loads(v["list"])["generation"])
    except (ValueError, KeyError, TypeError) as e:
        raise Refused(f"{where} is no signed list: {e}") from None


def known(out, address):
    out = pathlib.Path(out)
    (out / "feed" / "hub").mkdir(parents=True, exist_ok=False)
    places, best = {"engines": {}, "hubs": {}}, None
    for repository in (ENGINE, HUB):
        url = f"{address}/{repository}/releases/latest/download/{ENGINE_LIST}"
        data = fetched(url)
        if data is not None:
            v, generation = parsed(data, url)
            if best is None or generation > best[1]:
                best = v, generation, url
    url = f"{address}/{HUB}/releases/latest/download/{HUB_LIST}"
    data = fetched(url)
    for v, name, signature, folder, kind in [(best and best[0], "index.json", "index.sig", out / "feed", "engines"),
                                             (data and parsed(data, url)[0], "hub.json", "hub.sig", out / "feed" / "hub", "hubs")]:
        if v:
            (folder / name).write_bytes(v["list"].encode("utf-8"))
            (folder / signature).write_bytes(v["signatures"][0].encode("utf-8"))
            places[kind] = v["files"]
    save(out, places)
    print(f"engines: {'no list yet' if best is None else f'generation {best[1]} of {best[2]}'}; Hubs: {'no list yet' if data is None else url}")


def save(folder, places):
    (pathlib.Path(folder) / "places.json").write_text(json.dumps(places, indent=1, sort_keys=True) + "\n", encoding="utf-8")


def load(folder):
    return json.loads((pathlib.Path(folder) / "places.json").read_text(encoding="utf-8"))


def inside(name):
    p = pathlib.PurePosixPath(name)
    if p.is_absolute() or ".." in p.parts or "\\" in name or ":" in name:
        raise Refused(f"the archive holds {name!r}, a path outside it")
    return p


def unpacked(archive, folder):
    """the archive with the modes and links it names"""
    folder.mkdir(parents=True)
    if archive.name.endswith(".tar.xz"):
        with tarfile.open(archive, "r:xz") as tar:
            tar.extractall(folder, filter="data")
        return
    with zipfile.ZipFile(archive) as z:
        for row in z.infolist():
            to, mode = folder / inside(row.filename), row.external_attr >> 16
            if row.is_dir():
                to.mkdir(parents=True, exist_ok=True)
                continue
            to.parent.mkdir(parents=True, exist_ok=True)
            if stat.S_ISLNK(mode):
                inside(posixpath.normpath(posixpath.join(posixpath.dirname(row.filename), z.read(row).decode("utf-8"))))
                to.symlink_to(z.read(row).decode("utf-8"))
                continue
            with z.open(row) as source, open(to, "wb") as file:
                shutil.copyfileobj(source, file, 1 << 20)
            to.chmod(0o755 if mode & 0o100 else 0o644)


def engine_folder(folder, archive):
    found = [p.parents[2] for p in folder.rglob(IDENTITY.name) if pathlib.PurePosixPath(*p.parts[-3:]) == IDENTITY and not p.is_symlink()]
    if len(found) != 1:
        raise Refused(f"{archive.name} holds {len(found)} engines, not one")
    return found[0]


def compared(package, root):
    """every file of the engine folder is in the package with its own bytes, and nothing else is"""
    there = {p.relative_to(root).as_posix() for p in root.rglob("*") if p.is_file() and p.name != ".DS_Store"}
    with zipfile.ZipFile(package) as z:
        packed = {n.removeprefix("engine/"): n for n in z.namelist() if n.startswith("engine/") and not n.endswith("/")}
        if packed.keys() != there:
            raise Refused(f"{package.name} and its archive differ in {', '.join(sorted(packed.keys() ^ there)[:5])}")
        for rel, name in packed.items():
            if hashlib.sha256(z.read(name)).hexdigest() != sha256(root / rel):
                raise Refused(f"{package.name} holds {rel} with other bytes than its archive")
    return len(packed)


def sums(archives, version):
    """the three archives of the release, each the file its SHA256SUMS names"""
    rows = dict(reversed(l.split("  ", 1)) for l in (archives / "SHA256SUMS").read_text(encoding="utf-8").splitlines() if l.strip())
    out = {}
    for system, form in SYSTEMS.items():
        file = archives / form.format(v=version)
        if file.name not in rows or not file.is_file():
            raise Refused(f"the release of the engine {version} lacks {file.name}")
        if sha256(file) != rows[file.name]:
            raise Refused(f"{file.name} is not the file its SHA256SUMS names")
        out[system] = file
    return out


def listed(feed):
    index = feed / "index.json"
    return json.loads(index.read_text(encoding="utf-8"))["packages"] if index.is_file() else []


def order(version):
    return tuple(map(int, version.split(".")))


def gh(*args):
    r = subprocess.run(["gh", *map(str, args)], capture_output=True, text=True, encoding="utf-8")
    if r.returncode:
        raise Refused(f"gh {' '.join(map(str, args[:3]))} ended with {r.returncode}: {r.stderr.strip()[-600:]}")
    return r.stdout


def said_by_github(statement, repository, tag):
    """(the hash of the tag, {file: SHA-256}) of GitHub's own statement about a release"""
    rows, about = statement.get("subject") or [], statement.get("predicate") or {}
    if not str(statement.get("predicateType", "")).startswith("https://in-toto.io/attestation/release/") or about.get("repository") != repository or about.get("tag") != tag:
        raise Refused(f"GitHub's statement is not about the release {tag} of {repository}")
    tags = [r["digest"].get("sha1", "") for r in rows if "name" not in r]
    files = {r["name"]: r["digest"].get("sha256", "") for r in rows if "name" in r}
    if len(tags) != 1 or not re.fullmatch(r"[0-9a-f]{40}", tags[0]) or not files:
        raise Refused(f"GitHub's statement about {tag} names no tag or no file")
    return tags[0], files


def commit_of(repository, tag, named):
    """the commit of a tag whose hash GitHub's statement names; an annotated tag is an object of its own that names it"""
    there = json.loads(gh("api", f"repos/{repository}/git/ref/tags/{tag}"))["object"]
    if there["sha"] != named:
        raise Refused(f"the tag {tag} of {repository} is not the one its release was published with")
    if there["type"] == "tag":
        there = json.loads(gh("api", f"repos/{repository}/git/tags/{named}"))["object"]
    if there["type"] != "commit" or not re.fullmatch(r"[0-9a-f]{40}", there["sha"]):
        raise Refused(f"the tag {tag} of {repository} names no commit")
    return there["sha"]


def released(a):
    out, repository = pathlib.Path(a.out), f"{ADDRESS.rpartition('/')[2]}/{ENGINE}"
    out.mkdir(parents=True, exist_ok=True)
    named = {}
    for p in listed(pathlib.Path(a.known) / "feed"):
        named.setdefault(p["engine"], set()).add(p["platform"])
    rows = json.loads(gh("release", "list", "--repo", repository, "--exclude-drafts", "--exclude-pre-releases", "--limit", 1000, "--json", "tagName"))
    tags = [r["tagName"] for r in rows if re.fullmatch(r"v\d+\.\d+\.\d+", r["tagName"])]
    for tag in sorted(tags, key=lambda t: order(t[1:])):
        version = tag[1:]
        if version in named:
            if len(named[version]) != len(SYSTEMS):
                raise Refused(f"the list names the engine {version} already, and not for every system")
            print(f"the list names the engine {version} already")
            continue
        folder = out / version
        statement = json.loads(gh("release", "verify", tag, "--repo", repository, "--format", "json"))["verificationResult"]["statement"]
        tag_hash, files = said_by_github(statement, repository, tag)
        commit = commit_of(repository, tag, tag_hash)
        gh("release", "download", tag, "--repo", repository, "--dir", folder, *(x for n in ("SHA256SUMS", *(f.format(v=version) for f in SYSTEMS.values())) for x in ("--pattern", n)))
        for file in sorted(folder.iterdir()):
            if files.get(file.name) != sha256(file):
                raise Refused(f"{file.name} is not the file GitHub's statement about {tag} names")
        for system, archive in sums(folder, version).items():
            if system != "macos":  # Apple's signature comes after the build, so the Mac's archive is another file than the one its statement names
                gh("attestation", "verify", archive, "--repo", repository, "--signer-workflow", f"{repository}/{WORKFLOW}", "--source-ref", f"refs/tags/{tag}", "--source-digest", commit,
                   "--deny-self-hosted-runners")
        (folder / "release.json").write_text(json.dumps({"version": version, "commit": commit}) + "\n", encoding="utf-8")
        print(f"the engine {version} of the commit {commit}: its release, its tag and the origin of its archives fit", flush=True)


def found(archives):
    """[(version, commit, {system: archive})] of what `released` left, the older engine first"""
    out = []
    for folder in sorted((p for p in pathlib.Path(archives).iterdir() if p.is_dir()), key=lambda p: order(p.name)):
        row = json.loads((folder / "release.json").read_text(encoding="utf-8"))
        if row["version"] != folder.name or not re.fullmatch(r"[0-9a-f]{40}", row["commit"]):
            raise Refused(f"{folder}/release.json is not about the engine {folder.name}")
        out.append((row["version"], row["commit"], sums(folder, row["version"])))
    return out


def engine_in(archive, system, version, commit, folder):
    """the unpacked engine of an archive, which says it is this version of this commit for this system"""
    unpacked(archive, folder)
    root = engine_folder(folder, archive)
    identity = json.loads((root / IDENTITY).read_text(encoding="utf-8"))
    own = identity.get("commit") or ""
    if identity.get("version") != version or not re.fullmatch(r"[0-9a-f]{12,40}", own) or not commit.startswith(own) or not identity.get("system", "").startswith(system):
        raise Refused(f"{archive.name} holds the engine {identity.get('version')} of {own} for {identity.get('system')}")
    return root


def pack(a):
    out, rows = pathlib.Path(a.out), {}
    out.mkdir(parents=True, exist_ok=True)
    for version, commit, archives in found(a.archives):
        with tempfile.TemporaryDirectory(prefix="jage-engines-", dir=a.work) as work:
            packages, feed = [], pathlib.Path(work) / "feed"
            for system, archive in archives.items():
                package = pathlib.Path(work) / f"{system}.jageexport"
                with tempfile.TemporaryDirectory(dir=work) as folder:
                    root = engine_in(archive, system, version, commit, pathlib.Path(folder) / "engine")
                    hub(a.hub, "engine-pack", "--root", root, "--out", package)
                    print(f"{archive.name}: {compared(package, root)} files, {package.stat().st_size} bytes", flush=True)
                packages.append(package)
            hub(a.hub, "engine-list", *packages, "--feed", feed)
            index = json.loads((feed / "index.json").read_text(encoding="utf-8"))
            (out / version).mkdir()
            for row in index["packages"]:
                shutil.move(feed / row["file"], out / version / row["file"])
            rows[version] = index
    (out / "rows.json").write_text(json.dumps(rows, indent=1) + "\n", encoding="utf-8")


def openssl(*args):
    r = subprocess.run(["openssl", *map(str, args)], capture_output=True)
    if r.returncode:
        raise Refused(f"openssl {args[0]} ended with {r.returncode}: {r.stderr.decode(errors='replace').strip()[-300:]}")
    return r.stdout


class Key:
    """An Ed25519 key for openssl: the seed stands in one file only its owner reads, for as long as the step runs."""
    PRIVATE, PUBLIC = bytes.fromhex("302e020100300506032b657004220420"), bytes.fromhex("302a300506032b6570032100")

    def __init__(self, seed, public, what, work):
        self.folder, self.public = pathlib.Path(tempfile.mkdtemp(dir=work)), public
        self.file = self.folder / "key"
        if not re.fullmatch(r"[0-9a-f]{64}", seed or ""):
            raise Refused(f"the environment holds no key for {what}: 64 hex digits")
        with open(os.open(self.file, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), "wb") as file:
            file.write(self.PRIVATE + bytes.fromhex(seed))
        if openssl("pkey", "-in", self.file, "-inform", "DER", "-pubout", "-outform", "DER") != self.PUBLIC + bytes.fromhex(public):
            raise Refused(f"the key for {what} is not the other half of the public key {public}")

    def sign(self, data):
        text, made = self.folder / "data", self.folder / "signature"
        text.write_bytes(data)
        openssl("pkeyutl", "-sign", "-rawin", "-inkey", self.file, "-keyform", "DER", "-in", text, "-out", made)
        signature = made.read_bytes().hex()
        verified(self.public, data, signature, "what was just signed", self.folder)
        return signature


def verified(public, data, signature, what, work):
    with tempfile.TemporaryDirectory(dir=work) as folder:
        key, text, line = (pathlib.Path(folder) / n for n in ("key", "data", "signature"))
        key.write_bytes(Key.PUBLIC + bytes.fromhex(public))
        text.write_bytes(data)
        line.write_bytes(bytes.fromhex(signature) if re.fullmatch(r"[0-9a-f]{128}", signature) else b"")
        try:
            openssl("pkeyutl", "-verify", "-rawin", "-pubin", "-inkey", key, "-keyform", "DER", "-in", text, "-sigfile", line)
        except Refused:
            raise Refused(f"{what} carries no signature of the key {public}") from None


def with_signature(package, text, out):
    """the package with this text as its signature, and every other byte as it was"""
    raw = package.read_bytes()
    with zipfile.ZipFile(package) as z:
        row, start = z.getinfo(SIGNATURE), z.start_dir
    at = row.header_offset + 30 + sum(struct.unpack_from("<HH", raw, row.header_offset + 26))
    if row.compress_type != zipfile.ZIP_STORED or row.flag_bits & 8 or len(raw) >= 1 << 32 or raw[start:start + 4] != b"PK\1\2":
        raise Refused(f"{package.name} has no place for a signature")
    grown, sizes = len(text) - row.file_size, (zlib.crc32(text), len(text), len(text))
    head, rest, entry = bytearray(raw[:at]), bytearray(raw[start:]), 0
    struct.pack_into("<III", head, row.header_offset + 14, *sizes)
    while rest[entry:entry + 4] == b"PK\1\2":
        place, = struct.unpack_from("<I", rest, entry + 42)
        if place == row.header_offset:
            struct.pack_into("<III", rest, entry + 16, *sizes)
        elif place > row.header_offset:
            struct.pack_into("<I", rest, entry + 42, place + grown)
        entry += 46 + sum(struct.unpack_from("<HHH", rest, entry + 28))
    if rest[entry:entry + 4] != b"PK\5\6":
        raise Refused(f"{package.name} is no archive a package can be")
    struct.pack_into("<I", rest, entry + 16, start + grown)
    with open(out, "wb") as file:
        for part in (head, text, memoryview(raw)[at + row.file_size:start], rest):
            file.write(part)


def manifest_of(package):
    """a package's manifest and its bytes, after every file it names was compared with the package"""
    with zipfile.ZipFile(package) as z:
        data = z.read(MANIFEST)
        manifest, names = json.loads(data), [n for n in z.namelist() if not n.endswith("/")]
        files = {f["path"]: f for f in manifest["files"]}
        if len(names) != len(set(names)) or len(files) != len(manifest["files"]) or set(names) - {MANIFEST, SIGNATURE} != files.keys():
            raise Refused(f"{package.name} holds other files than its manifest names")
        for name, f in files.items():
            held = z.read(name)
            if len(held) != f["size"] or hashlib.sha256(held).hexdigest() != f["sha256"]:
                raise Refused(f"{package.name} holds {name} with other bytes than its manifest names")
    return manifest, data


def carried(feed, name, signature, public, line, work):
    """the list people read now, its signature checked before a byte of it is taken over"""
    if not (feed / name).is_file():
        return None
    data = (feed / name).read_bytes()
    words = [l.split(" ") for l in (feed / signature).read_text(encoding="utf-8").splitlines()]
    verified(public, data, next((w[0] for w in words if w[1:] == [line]), ""), name, work)
    return json.loads(data)


def sign_engines(a, key, base, places, work):
    """(the list of engines, its signature): the one people read now when every engine stands in it, else the next one"""
    feed, rows = base / "feed", json.loads((pathlib.Path(a.packages) / "rows.json").read_text(encoding="utf-8"))
    old, form = carried(feed, "index.json", "index.sig", key.public, "public", work), None
    packages, generation = (old["packages"], old["generation"]) if old else ([], 0)
    for version, commit, archives in found(a.archives):
        form, out = rows[version], pathlib.Path(a.out) / "engines" / version
        by_system = {s: [r for r in form["packages"] if r["platform"].startswith(s)] for s in SYSTEMS}
        if any(p["engine"] == version for p in packages) or len(form["packages"]) != len(SYSTEMS) or any(len(r) != 1 for r in by_system.values()):
            raise Refused(f"the engine {version} stands in the list already, or has not one package for each system")
        out.mkdir(parents=True)
        top = max((p["sequence"] for p in packages), default=0)
        for number, (system, archive) in enumerate(archives.items(), 1):
            row = by_system[system][0]
            package = pathlib.Path(a.packages) / version / inside(row["file"]).name
            with tempfile.TemporaryDirectory(dir=work) as folder:
                count = compared(package, engine_in(archive, system, version, commit, pathlib.Path(folder) / "engine"))
            manifest, data = manifest_of(package)
            says = (manifest["kind"], manifest["class"], manifest["engine"]["version"], manifest["system"], row["kind"], row["class"], row["engine"], row["platform"])
            if says != ("engine", "public", version, row["platform"]) * 2 or manifest["engine"]["commit"] != row["commit"] or not commit.startswith(row["commit"]):
                raise Refused(f"{package.name} is not the engine {version} of {commit} for {system}")
            with_signature(package, f"{key.sign(data)} public\n".encode(), out / package.name)
            packages = packages + [row | {"sequence": top + number, "size": (out / package.name).stat().st_size, "sha256": sha256(out / package.name)}]
            places[package.name] = f"{HUB}/releases/download/engine-{version}/{package.name}"
            print(f"{package.name}: {count} files of {archive.name}, signed", flush=True)
    if form is None:
        if old is None:
            raise Refused("there is no engine to list")
        return (feed / "index.json").read_bytes(), (feed / "index.sig").read_text(encoding="utf-8")
    data = json.dumps(form | {"generation": generation + 1, "packages": sorted(packages, key=lambda p: -p["sequence"])}, indent=1).encode("utf-8")
    return data, f"{key.sign(data)} public\n"


def sign_hubs(a, key, base, places, work):
    """(the list of Hubs, its signature) with the packages of this Hub"""
    feed, out, line = base / "feed" / "hub", pathlib.Path(a.out) / "lists", f"hub:{key.public[:16]}"
    old, systems = carried(feed, "hub.json", "hub.sig", key.public, line, work), set()
    files = old["files"] if old else []
    for folder in map(pathlib.Path, a.hubs):
        row = json.loads((folder / "package.json").read_text(encoding="utf-8")).get("archive") or {}
        package = folder / "archive" / inside(row.get("file", "-")).name
        if not package.is_file() or sha256(package) != row["sha256"]:
            raise Refused(f"{folder} holds no archive for the Hubs that update themselves, or not the one its job wrote")
        m, data = manifest_of(package)
        own = m["hub_commit"]
        if m["kind"] != "hub" or m["channel"] != "stable" or not re.fullmatch(r"[0-9a-f]{12,40}", own) or not a.commit.startswith(own) or m["hub_version"] != f"{a.version}+{own}":
            raise Refused(f"{package.name} is the Hub {m['hub_version']}, not {a.version} of {a.commit[:12]}")
        if key.public not in m["keys"] or m["system"] in systems:
            raise Refused(f"{package.name} does not trust the key that signs it, or its system is there twice")
        systems.add(m["system"])
        name = str(inside(f"hub-{m['system']}-{a.version}+{own}.jageexport"))
        with_signature(package, f"{key.sign(data)} {line}\n".encode(), out / name)
        files = [f for f in files if f["file"] != name]
        files.append({"file": name, **{k: m[k] for k in ("system", "hub_version", "hub_commit", "channel", "window", "engine", "contract")}, "bridge": False, "key": key.public[:16],
                      "sequence": max((f["sequence"] for f in files), default=0) + 1, "size": (out / name).stat().st_size, "sha256": sha256(out / name)})
        places[name] = f"{HUB}/releases/download/v{a.version}/{name}"
        print(f"{name}: {len(m['files'])} files, signed", flush=True)
    if {s.split("-")[0] for s in systems} != set(SYSTEMS) and not a.part:
        raise Refused(f"this Hub has packages for {', '.join(sorted(systems))}, not for every system")
    data = json.dumps({"format": "jage-hub-listing", "version": 1, "generation": (old["generation"] if old else 0) + 1, "expires": int(time.time()) + a.days * 24 * 3600, "files": files}, indent=1).encode("utf-8")
    return data, f"{key.sign(data)} {line}\n"


def sign(a):
    seeds = [os.environ.pop(name, "") for name in KEYS]  # before any other program starts
    sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
    import hub_release
    try:
        identity = hub_release.identity(a.identity)
    except hub_release.Refused as stop:
        raise Refused(str(stop)) from None
    base, out = pathlib.Path(a.known), pathlib.Path(a.out)
    for name in ("lists", "engines"):
        (out / name).mkdir(parents=True)
    places = load(base)
    with tempfile.TemporaryDirectory(prefix="jage-sign-", dir=a.work) as work:
        keys = (Key(seeds[0], identity["JAGE_EXPORT_PUBLIC_KEY"], "the packages of the engine", work),
                Key(seeds[1], identity["JAGE_HUB_PUBLIC_KEY"].split(";")[0], "the packages of the Hub", work))
        for name, rows, kind, call, key in ((ENGINE_LIST, "packages", "engines", sign_engines, keys[0]), (HUB_LIST, "files", "hubs", sign_hubs, keys[1])):
            data, signature = call(a, key, base, places[kind], work)
            files = {row["file"]: places[kind].get(row["file"]) for row in json.loads(data)[rows]}
            if lost := sorted(f for f, place in files.items() if not place):
                raise Refused(f"{name} names {lost[0]}, whose place nobody knows")
            v = {"format": FORMAT, "version": 1, "list": data.decode("utf-8"), "signatures": [signature], "files": files}
            (out / "lists" / name).write_bytes((json.dumps(v, indent=1, sort_keys=True) + "\n").encode("utf-8"))
            print(f"{name}: {len(files)} files")


def check(a):
    signed, work = pathlib.Path(a.signed), pathlib.Path(a.work)
    feed = work / "feed"
    (feed / "hub").mkdir(parents=True)
    for name, to, index, signature in ((ENGINE_LIST, feed, "index.json", "index.sig"), (HUB_LIST, feed / "hub", "hub.json", "hub.sig")):
        v, _ = parsed((signed / "lists" / name).read_bytes(), name)
        (to / index).write_bytes(v["list"].encode("utf-8"))
        (to / signature).write_bytes(v["signatures"][0].encode("utf-8"))
    made = {"engines": sorted((signed / "engines").glob("*/*.jageexport")), "hubs": sorted((signed / "lists").glob("*.jageexport"))}
    for kind, packages in made.items():
        for package in packages:
            os.link(package, (feed if kind == "engines" else feed / "hub") / package.name)
    answer = hub(a.hub, "released", "--feed", feed)
    for kind, packages in made.items():
        if {r["file"] for r in answer[kind] if r["checked"]} != {p.name for p in packages}:
            raise Refused(f"the Hub did not check every package of the {kind} this run made")
    print(f"the Hub reads {len(answer['engines'])} engine packages of generation {answer['generation']} and {len(answer['hubs'])} Hubs, and checked {sum(map(len, made.values()))} files")
    system = asked(a.hub, work / "user", "hub", "status")["system"]
    mine = sorted((r for r in answer["engines"] if r["checked"] and r["system"] == system), key=lambda r: -r["sequence"])
    if mine:
        asked(a.hub, work / "user", "feed", "add", "release", feed)
        asked(a.hub, work / "user", "engine", "install", "--commit", mine[0]["commit"], "--feed", "release")
        seen = asked(a.hub, work / "user", "engine", "verify", mine[0]["commit"])
        if seen.get("mismatches"):
            raise Refused(f"the installed engine differs from its package: {seen['mismatches'][:3]}")
        said = subprocess.run([work / "user" / "home" / mine[0]["commit"] / "engine" / "bin" / "jage", "version"], capture_output=True, text=True).stdout.partition("\n")[0]
        if mine[0]["version"] not in said:
            raise Refused(f"the installed engine {mine[0]['version']} says {said!r}")
        print(f"installed, verified and started: {said}")


def self_test():
    failures = []

    def refuses(what, call, *args):
        try:
            call(*args)
        except Refused:
            return
        failures.append(what)

    with tempfile.TemporaryDirectory(prefix="jage-source-test-") as tmp:
        tmp = pathlib.Path(tmp)
        plain = tmp / "a.zip"
        with zipfile.ZipFile(plain, "w") as z:
            for name, mode, data in [("E/share/jage/engine.json", 0o100644, "{}"), ("E/bin/jage", 0o100755, "#!"), ("E/bin/link", 0o120777, "jage")]:
                row = zipfile.ZipInfo(name)
                row.external_attr = mode << 16
                z.writestr(row, data)
        unpacked(plain, tmp / "a")
        root = engine_folder(tmp / "a", plain)
        modes = os.name == "nt" or ((root / "bin/jage").stat().st_mode & 0o100 and not (root / "share/jage/engine.json").stat().st_mode & 0o100)  # Windows keeps none
        if root.name != "E" or not modes or os.readlink(root / "bin/link") != "jage":
            failures.append("an archive keeps its modes and links")
        for name, mode, data in [("../x", 0o100644, ""), ("/x", 0o100644, ""), ("E/out", 0o120777, "../../x")]:
            bad = tmp / "bad.zip"
            with zipfile.ZipFile(bad, "w") as z:
                row = zipfile.ZipInfo(name)
                row.external_attr = mode << 16
                z.writestr(row, data)
            refuses(f"a path outside the archive: {name}", unpacked, bad, tmp / f"bad-{len(list(tmp.iterdir()))}")
        package = tmp / "p.jageexport"
        for held, fine in [({"share/jage/engine.json": "{}", "bin/jage": "#!", "bin/link": "#!"}, True), ({"share/jage/engine.json": "{}", "bin/jage": "#?", "bin/link": "#!"}, False), ({"bin/jage": "#!"}, False)]:
            with zipfile.ZipFile(package, "w") as z:
                for rel, data in held.items():
                    z.writestr("engine/" + rel, data)
            if fine:
                compared(package, root)
            else:
                refuses("a package with other files than its archive", compared, package, root)
        archives = tmp / "release"
        archives.mkdir()
        rows = []
        for form in SYSTEMS.values():
            (archives / form.format(v="1.2.3")).write_text(form)
            rows.append(f"{hashlib.sha256(form.encode()).hexdigest()}  {form.format(v='1.2.3')}\n")
        (archives / "SHA256SUMS").write_text("".join(rows))
        if len(sums(archives, "1.2.3")) != 3:
            failures.append("three archives")
        (archives / SYSTEMS["linux"].format(v="1.2.3")).write_text("other")
        refuses("an archive with another checksum", sums, archives, "1.2.3")
        refuses("a version the release does not have", sums, archives, "1.2.4")
        for data in (b"", b"{}", b'{"format": "jage-release-list", "signatures": [], "files": {}, "list": "{}"}', b'{"format": "jage-release-list", "signatures": ["a"], "files": {}, "list": "x"}'):
            refuses(f"no list: {data!r}", parsed, data, "the address")
        if parsed(b'{"format": "jage-release-list", "signatures": ["a"], "files": {}, "list": "{\\"generation\\": 7}"}', "the address")[1] != 7:
            failures.append("the generation of a list")
        about = {"predicateType": "https://in-toto.io/attestation/release/v0.2", "predicate": {"repository": "a/b", "tag": "v1.2.3"},
                 "subject": [{"uri": "x", "digest": {"sha1": "a" * 40}}, {"name": "f", "digest": {"sha256": "b" * 64}}]}
        if said_by_github(about, "a/b", "v1.2.3") != ("a" * 40, {"f": "b" * 64}):
            failures.append("the tag and the files of GitHub's statement")
        for other in (("a/c", "v1.2.3"), ("a/b", "v1.2.4")):
            refuses(f"a statement about another release: {other}", said_by_github, about, *other)
        refuses("a statement without a tag", said_by_github, about | {"subject": about["subject"][1:]}, "a/b", "v1.2.3")
        for held in ("", "old signature\n"):
            with zipfile.ZipFile(package, "w") as z:
                for rel, data in ((MANIFEST, json.dumps({"files": [{"path": "engine/a", "size": 3, "sha256": hashlib.sha256(b"abc").hexdigest()}]})), (SIGNATURE, held)):
                    z.writestr(rel, data)
                z.writestr("engine/a", "abc", zipfile.ZIP_DEFLATED)
            with_signature(package, b"the new signature\n", tmp / "signed")
            with zipfile.ZipFile(tmp / "signed") as z, zipfile.ZipFile(package) as before:
                if z.testzip() or z.read(SIGNATURE) != b"the new signature\n" or z.read("engine/a") != b"abc" or z.read(MANIFEST) != before.read(MANIFEST) or z.namelist() != before.namelist():
                    failures.append("a signature in its place and nothing else changed")
            manifest_of(tmp / "signed")
        with zipfile.ZipFile(package, "a") as z:
            z.writestr("engine/b", "more")
        refuses("a package with a file its manifest does not name", manifest_of, package)
        seed, other = "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60", "00" * 32  # RFC 8032, 7.1, test 1
        public = "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a"
        if openssl("version").startswith(b"OpenSSL"):
            key = Key(seed, public, "a test", tmp)
            line = key.sign(b"a list")
            verified(public, b"a list", line, "the list", tmp)
            refuses("a list with another byte", verified, public, b"a lisT", line, "the list", tmp)
            refuses("a list without a signature", verified, public, b"a list", "", "the list", tmp)
            refuses("a key whose public half is another", Key, other, public, "a test", tmp)
            refuses("no key", Key, "", public, "a test", tmp)
            if os.name != "nt" and key.file.stat().st_mode & 0o077:
                failures.append("a key file its owner alone reads")
        else:
            print("release_source self-test: this openssl signs no Ed25519, so the signature stays untried here")
    for f in failures:
        print(f"release_source self-test: {f}", file=sys.stderr)
    print(f"release_source self-test: {'failed' if failures else 'passed'}")
    return 1 if failures else 0


def main(argv):
    if argv[:1] == ["--self-test"]:
        return self_test()
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = p.add_subparsers(dest="command", required=True)
    k = sub.add_parser("known")
    k.add_argument("--out", required=True)
    k.add_argument("--address", default=ADDRESS)
    for name, needed in (("released", ("--known", "--out")), ("pack", ("--archives", "--hub", "--out")), ("check", ("--signed", "--hub", "--work")),
                         ("sign", ("--known", "--archives", "--packages", "--version", "--commit", "--identity", "--out"))):
        c = sub.add_parser(name)
        for option in needed:
            c.add_argument(option, required=True)
        if name in ("pack", "sign"):
            c.add_argument("--work")
    c.add_argument("--hubs", required=True, nargs="+")
    c.add_argument("--days", type=int, default=DAYS)
    c.add_argument("--part", action="store_true", help="a test's: not every system has a Hub")
    a = p.parse_args(argv)
    try:
        if a.command == "known":
            known(a.out, a.address)
        else:
            {"released": released, "pack": pack, "sign": sign, "check": check}[a.command](a)
    except (Refused, OSError, ValueError, KeyError, zipfile.BadZipFile, tarfile.TarError) as stop:
        print(f"release_source: {stop}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

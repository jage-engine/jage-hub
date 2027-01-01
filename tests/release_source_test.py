#!/usr/bin/env python3
"""hub.release_source (docs/development.md "Tests"): the lists and packages tools/ci/release_source.py makes, read by JAGE Hub over https from a server that
answers as GitHub does. Made-up engines in published releases become packages and a signed list, a Hub packed from this build becomes an update, the Hub
finds both, a second run takes the lists up where the first one ended, and a release, an archive, a package or a key that does not fit ends the run.
Linux alone: there a program trusts the server's own certificate through SSL_CERT_FILE.
Usage: release_source_test.py <jage-hub> <source tree> <build tree> <cmake>"""
import hashlib
import io
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tarfile
import tempfile
import zipfile

FAILS = []
COMMIT = "abcdef012345" + "0" * 28
TAG = "1" * 40
# the two development keys, whose seeds are the SHA-256 of these published words
WORDS = {"JAGE_EXPORT_SIGNING_KEY": "JAGE development export package key of the public class; published in the engine source", "JAGE_HUB_SIGNING_KEY": "JAGE development JAGE Hub package key; published in the engine source"}
SEEDS = {name: hashlib.sha256(words.encode()).hexdigest() for name, words in WORDS.items()}

# GitHub as gh shows it, out of a folder with a release for each version; <folder>/wrong names what does not fit
GH = """#!{python}
import hashlib, json, pathlib, shutil, sys
root, a = pathlib.Path({root!r}), sys.argv[1:]
wrong = (root / "wrong").read_text()
tag = a[2] if len(a) > 2 else ""
folder = root / tag.removeprefix("v")
if a[:2] == ["release", "list"]:
    print(json.dumps([{{"tagName": "v" + p.name}} for p in root.iterdir() if p.is_dir()]))
elif a[:2] == ["release", "verify"]:
    rows = [{{"name": p.name, "digest": {{"sha256": hashlib.sha256(p.read_bytes()).hexdigest() if wrong != "file" else "0" * 64}}}} for p in folder.iterdir()]
    print(json.dumps({{"verificationResult": {{"statement": {{"predicateType": "https://in-toto.io/attestation/release/v0.2", "predicate": {{"repository": "jage-engine/jage-engine", "tag": tag}},
                                                       "subject": [{{"uri": "x", "digest": {{"sha1": {tag!r}}}}}, *rows]}}}}}}))
elif a[0] == "api":
    there = {{"sha": {tag!r} if wrong != "tag" else "2" * 40, "type": "tag"}} if "/git/ref/" in a[1] else {{"sha": {commit!r}, "type": "commit"}}
    print(json.dumps({{"object": there}}))
elif a[:2] == ["release", "download"]:
    shutil.copytree(folder, a[a.index("--dir") + 1])
elif a[:2] == ["attestation", "verify"]:
    sys.exit(0 if wrong != "origin" and a[a.index("--source-digest") + 1] == {commit!r} else 1)
else:
    sys.exit(9)
"""


def check(ok, text):
    print(("ok   " if ok else "FAIL ") + text, flush=True)
    if not ok:
        FAILS.append(text)
    return ok


def engines(folder, version):
    """the three release archives of an engine, in the forms a release has"""
    folder.mkdir(parents=True)
    rows = []
    for system, platform, name, top, program in (("macos-arm64", "macos", f"JAGE-{version}-macos.zip", "JAGE.app/Contents/Resources/engine/", "bin/jage"),
                                                 ("windows-x86_64", "windows", f"JAGE-{version}-windows.zip", "JAGE/engine/", "bin/jage.exe"),
                                                 ("linux-x86_64", "linux", f"JAGE-{version}-linux.tar.xz", "JAGE/engine/", "bin/jage")):
        identity = json.dumps({"format": "jage-engine", "version": version, "commit": COMMIT[:12], "platform": platform, "system": system})
        files = {"share/jage/engine.json": (identity, 0o644), program: (f"#!/bin/sh\nset -eu\necho JAGE {version} {system}\n", 0o755), "share/jage/large.bin": (os.urandom(1 << 16).hex(), 0o644)}
        if name.endswith(".zip"):
            with zipfile.ZipFile(folder / name, "w", zipfile.ZIP_DEFLATED) as z:
                for rel, (text, mode) in files.items():
                    row = zipfile.ZipInfo(top + rel)
                    row.external_attr = (0o100000 | mode) << 16
                    z.writestr(row, text)
        else:
            with tarfile.open(folder / name, "w:xz") as tar:
                for rel, (text, mode) in files.items():
                    row = tarfile.TarInfo(top + rel)
                    row.size, row.mode = len(text), mode
                    tar.addfile(row, io.BytesIO(text.encode()))
        rows.append(f"{hashlib.sha256((folder / name).read_bytes()).hexdigest()}  {name}\n")
    (folder / "SHA256SUMS").write_text("".join(rows), encoding="utf-8")


def main():
    hub, source, build, cmake = (pathlib.Path(x).resolve() for x in sys.argv[1:5])
    sys.path.insert(0, str(source / "tests"))
    from release_server import ReleaseServer
    tool = source / "tools" / "ci" / "release_source.py"
    with tempfile.TemporaryDirectory(prefix="hub-release-source-") as tmp:
        tmp = pathlib.Path(tmp)
        site = tmp / "site"
        server = ReleaseServer(site, tmp / "tls")
        address = server.address + "/jage"
        base = {k: v for k, v in os.environ.items() if not k.startswith("JAGE_")} | {"SSL_CERT_FILE": str(server.certificate)}

        github, tools = tmp / "github", tmp / "bin"
        for folder in (github, tools):
            folder.mkdir()
        (github / "wrong").write_text("")
        (tools / "gh").write_text(GH.format(python=sys.executable, root=str(github), tag=TAG, commit=COMMIT), encoding="utf-8")
        (tools / "gh").chmod(0o755)
        base["PATH"] = f"{tools}{os.pathsep}{base['PATH']}"

        def made(*args, **env):
            r = subprocess.run([sys.executable, "-I", "-X", "utf8", str(tool), *map(str, args)], env=base | env, capture_output=True, text=True, timeout=300)
            return r.returncode, (r.stdout + r.stderr).strip()

        def ask(home, *args):
            env = base | {"JAGE_EXPORT_HOME": str(tmp / home / "home"), "JAGE_HUB_STATE": str(tmp / home / "state"), "JAGE_BATCH": "1", "JAGE_HUB_TEST_SOURCE": address}
            r = subprocess.run([str(hub), *args, "--json"], env=env, capture_output=True, text=True, timeout=300)
            try:
                return r.returncode, json.loads(r.stdout), (r.stdout + r.stderr).strip()
            except (ValueError, IndexError):
                return r.returncode, {}, (r.stdout + r.stderr).strip()

        # one Hub package as a job of the release run hands it over
        root, job = tmp / "root", tmp / "job"
        (job / "archive").mkdir(parents=True)
        r = subprocess.run([str(cmake), "--install", str(build), "--component", "hub", "--prefix", str(root)], capture_output=True, text=True)
        check(r.returncode == 0, f"the install folder: {r.stderr[-200:]}")
        code, packed, said = ask("pack", "hub", "pack", "--root", str(root), "--out", str(job / "archive" / "one.jageexport"), "--channel", "stable", "--without-hub-signature")
        if not check(code == 0, f"the Hub of this build is packed without its key: {said[-300:]}"):
            return 1
        (job / "package.json").write_text(json.dumps({"archive": {"file": "one.jageexport", "sha256": packed["sha256"], "size": packed["size"]}}), encoding="utf-8")
        version, commit = packed["version"].split("+")[0], packed["commit"].ljust(40, "0")
        code, status, said = ask("pack", "hub", "status")
        keys = {kind: next((k["key"] for k in status.get("trusts", []) if k["kind"] == kind), "") for kind in ("hub", "public")}
        identity = tmp / "identity.txt"
        identity.write_text(f"hub {keys['hub']}\npublic {keys['public']}\nlicensed {'0' * 64}\nteam ABCDE12345\n", encoding="utf-8")

        def steps(work, packages=None, env=SEEDS, address=address):
            """every step of the release run around its lists: (the step that ended the run or an empty word, what was said)"""
            said = ""
            for step in (("known", "--out", work / "known", "--address", address), ("released", "--known", work / "known", "--out", work / "archives"),
                         ("pack", "--archives", work / "archives", "--hub", hub, "--out", work / "packages"),
                         ("sign", "--known", work / "known", "--archives", work / "archives", "--packages", packages or work / "packages", "--hubs", job, "--version", version, "--commit", commit,
                          "--identity", identity, "--out", work / "signed", "--part"),
                         ("check", "--signed", work / "signed", "--hub", hub, "--work", work / "check")):
                code, said = made(*step, **(env if step[0] == "sign" else {}))
                if code or any(seed in said for seed in SEEDS.values()):
                    return step[0], said
            return "", said

        def release(number):
            """a run of the release, and its files where GitHub has them"""
            work = tmp / f"run-{number}"
            stopped, said = steps(work)
            if not check(not stopped, f"run {number}: {stopped} {said[-500:]}"):
                return None
            pages = site / "jage" / "jage-hub" / "releases"
            for folder, to in [*((p, f"engine-{p.name}") for p in (work / "signed" / "engines").iterdir()), (work / "signed" / "lists", f"v{version}")]:
                (pages / "download" / to).mkdir(parents=True, exist_ok=True)
                for file in folder.iterdir():
                    shutil.copyfile(file, pages / "download" / to / file.name)
            (pages / "latest" / "download").mkdir(parents=True, exist_ok=True)
            for name in ("engines.json", "hub.json"):
                shutil.copyfile(work / "signed" / "lists" / name, pages / "latest" / "download" / name)
            return work

        nobody = server.address + "/nobody"
        engines(github / "1.2.3", "1.2.3")
        for wrong, word in (("file", "GitHub's statement"), ("tag", "not the one its release"), ("origin", "attestation verify")):
            (github / "wrong").write_text(wrong)
            stopped, said = steps(tmp / f"wrong-{wrong}", address=nobody)
            check(stopped == "released" and word in said, f"a release whose {wrong} does not fit ends the run: {stopped} {said[-200:]}")
        (github / "wrong").write_text("")
        first = release(1)
        if first is None:
            return 1
        names = sorted(p.name for p in (first / "signed" / "engines" / "1.2.3").iterdir())
        check(len(names) == 3, f"one package for each system: {names}")
        stopped, said = steps(tmp / "fresh", address=nobody)
        same = [{p.name: p.read_bytes() for p in (w / "signed" / "engines" / "1.2.3").iterdir()} for w in (first, tmp / "fresh")] if not stopped else [1, 2]
        check(same[0] == same[1], f"the packages of one engine are the same bytes in every run: {stopped} {said[-200:]}")
        stopped, said = steps(tmp / "again")
        check(not stopped and not list((tmp / "again" / "signed" / "engines").iterdir()) and (tmp / "again/signed/lists/engines.json").read_bytes() == (first / "signed/lists/engines.json").read_bytes(),
              f"an engine the list names is not packed again, and its list goes on as it is: {stopped} {said[-200:]}")
        stopped, said = steps(tmp / "other-key", env=SEEDS | {"JAGE_HUB_SIGNING_KEY": "1" * 64})
        check(stopped == "sign" and "other half" in said, f"a key the Hub does not trust signs nothing: {said[-200:]}")
        shown = []
        for package in sorted((first / "packages" / "1.2.3").iterdir()):
            with zipfile.ZipFile(package) as z:
                shown.append(json.loads(z.read("jage-export.json"))["display_name"])
        check(shown == ["Linux", "macOS", "Windows"], f"each package says its system in a person's word: {shown}")
        other = tmp / "other"
        shutil.copytree(first / "packages", other)
        package = next((other / "1.2.3").glob("*linux*"))
        with zipfile.ZipFile(package) as z:
            held = {n: z.read(n) for n in z.namelist()}
        manifest = json.loads(held["jage-export.json"])
        row = next(f for f in manifest["files"] if f["path"].endswith("bin/jage"))
        held[row["path"]] = b"#!/bin/sh\nset -eu\necho another\n"
        row |= {"size": len(held[row["path"]]), "sha256": hashlib.sha256(held[row["path"]]).hexdigest()}
        held["jage-export.json"] = json.dumps(manifest).encode()
        with zipfile.ZipFile(package, "w") as z:
            for name, data in held.items():
                z.writestr(name, data)
        stopped, said = steps(tmp / "swapped", packages=other, address=nobody)
        check(stopped == "sign" and "other bytes than its archive" in said, f"a package with another program than its archive is not signed: {stopped} {said[-200:]}")

        code, _, said = ask("user", "feed", "add", "--public")
        check(code == 0, f"the public source is added: {said[-200:]}")
        server.seen.clear()
        offers = lambda answer: [e.get("version") for f in answer.get("feeds", []) if f.get("public") and f.get("reachable") for e in f.get("engines", [])]
        code, answer, said = ask("user", "engine", "list", "--feeds")
        check(code == 0 and offers(answer) == ["1.2.3"], f"the Hub reads the engines over https: {said[:600]}")
        check({kind for kind, _, _ in server.seen} == {"page", "file"}, "through a second host")
        check(not any("authorization" in heads for _, _, heads in server.seen), "and sends no token to either")
        code, answer, said = ask("user", "hub", "check")
        check(code == 0 and answer.get("listed", True) and "holds no JAGE Hub" not in said, f"and the Hubs: {said[:300]}")

        code, answer, said = ask("user", "engine", "list", "--feeds")
        notes = [f.get("note", "") for f in answer.get("feeds", []) if f.get("public")]
        check(len(notes) == 1 and "/jage-engine/releases/latest/download/engines.json" in notes[0], f"the address without a list is named: {notes}")
        engines(github / "1.3.0", "1.3.0")
        if release(2) is None:
            return 1
        code, answer, said = ask("user", "engine", "list", "--feeds")
        check(code == 0 and offers(answer) == ["1.3.0", "1.2.3"], f"the second list holds both engines: {said[:600]}")

        listed = [p["engine"] for p in json.loads(json.loads((site / "jage/jage-hub/releases/latest/download/engines.json").read_text())["list"])["packages"]]
        check(listed == ["1.3.0"] * 3 + ["1.2.3"] * 3, f"and names the newer one first: {listed}")
        engines(github / "1.4.0", "1.4.0")
        with open(next((github / "1.4.0").glob("*-linux.tar.xz")), "ab") as file:
            file.write(b"x")
        stopped, said = steps(tmp / "broken")
        check(stopped == "released" and "SHA256SUMS" in said, f"an archive with another checksum ends the run: {stopped} {said[-200:]}")
        code, said = made("known", "--out", tmp / "nowhere", "--address", "https://localhost:9/jage")
        check(code == 1 and "does not answer" in said, f"an address that does not answer is no empty list: {said[-200:]}")
        server.close()
    print(f"hub.release_source: {len(FAILS)} failure(s)")
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())

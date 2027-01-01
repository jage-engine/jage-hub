"""Exercise the distribution tool with an installed stand-in and signed fixture feeds."""
import hashlib
import json
import os
import pathlib
import shutil
import stat
import subprocess
import sys
import time
import zipfile

from tempfile import TemporaryDirectory as temp_dir

tool = os.path.abspath(sys.argv[1])
standin = os.path.abspath(sys.argv[2])
recorded = pathlib.Path(sys.argv[3])
standin_shipped = os.path.abspath(sys.argv[4])
windows = os.name == "nt"
program_name = "bin/jage-hub.exe" if windows else "bin/jage-hub"
findings = []
DEV_SEED = hashlib.sha256(b"JAGE development JAGE Hub package key; published in the engine source").hexdigest()


def check(ok, what):
    if not ok:
        findings.append(what)
    return ok


def run(env, *args, code=0, timeout=120, program=None, cwd=None):
    command = [program or tool, *args]
    try:
        r = subprocess.run(command, env=env, capture_output=True, text=True, timeout=timeout, cwd=cwd)
    except subprocess.TimeoutExpired as timed_out:
        # subprocess.run has ended the child; a hang is a finding, never a traceback
        findings.append(f"{' '.join(command)}: no answer within {timeout} s")
        return subprocess.CompletedProcess(command, -1, timed_out.stdout or "", timed_out.stderr or "")
    check(code is None or r.returncode == code, f"{os.path.basename(command[0])} {' '.join(args)}: exit {r.returncode}, expected {code}\n{r.stdout}{r.stderr}")
    return r


def stop(why):
    findings.append(why)
    for f in findings:
        print(f"FAIL {f}")
    print(f"hub.distribution_cli: {len(findings)} findings, stopped: the cases after it need what failed")
    sys.exit(1)


def run_json(env, *args):
    r = run(env, *args)
    try:
        return json.loads(r.stdout)
    except json.JSONDecodeError:
        findings.append(f"jage {' '.join(args)}: no JSON: {r.stdout}")
        return {}


def wait_for(path, part, seconds=30):
    end = time.time() + seconds
    while time.time() < end:
        if path.exists() and part in path.read_text():
            return True
        time.sleep(0.05)
    return False


def make_root(folder, version, trusts, window=True, bundle=False, extra=b"JAGE Hub\n", system_name=None):
    """A Hub install folder whose program is the stand-in; trusts: (kind, key, development) rows."""
    program = folder / ("JAGE Hub.app/Contents/MacOS/JAGE Hub" if bundle else program_name)
    program.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(standin, program)
    program.chmod(program.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
    cfg = (f"version={version}\ncommit=c0ffee\nsystem={system_name or system}\nwindow={1 if window else 0}\nengine_version=0.1.0\nengine_commit=e1\n"
           f"trusts={','.join(f'{k}:{key}:{1 if dev else 0}' for k, key, dev in trusts)}\n")
    (program.parent / (program.name.removesuffix(".exe") + ".cfg")).write_text(cfg)
    if bundle:
        (folder / "bin").mkdir(parents=True, exist_ok=True)
        (folder / "bin/jage-hub.cfg").write_text(cfg)
    (folder / "share").mkdir(parents=True, exist_ok=True)
    (folder / "share/readme.txt").write_bytes(extra)
    return folder


def rewrite_zip(src, dst, change):
    """The archive with change(name, bytes) applied to every member, stored as before."""
    with zipfile.ZipFile(src) as zin, zipfile.ZipFile(dst, "w", zipfile.ZIP_STORED) as zout:
        for info in zin.infolist():
            zout.writestr(info, change(info.filename, zin.read(info.filename)))


with temp_dir(prefix="cli-hub") as work:
    work = pathlib.Path(work)
    base = {k: v for k, v in os.environ.items() if not k.startswith("JAGE_HUB") and k not in ("JAGE_EXPORT_HOME", "JAGE_BATCH")}
    home = work / "home"
    log = work / "hub.log"
    # the caches of verified files of install and verify stay in the test's folder
    env = dict(base, JAGE_EXPORT_HOME=str(home), JAGE_STANDIN_HUB_LOG=str(log), JAGE_USER_CACHE_DIR=str(work / "user-cache"), JAGE_USER_DATA_DIR=str(work / "user-data"))
    me = run_json(env, "identity")
    system, commit = me.get("system", ""), me.get("commit", "")

    # public-key: the seed only through the environment
    check("JAGE_HUB_SIGNING_KEY is not set" in run(env, "public-key", code=1).stdout, "public-key without the variable names it")
    check("64 hex digits" in run(dict(env, JAGE_HUB_SIGNING_KEY="xyz"), "public-key", code=1).stdout, "public-key refuses a seed that is no hex")
    seeds = {"dev": DEV_SEED, "a": os.urandom(32).hex(), "b": os.urandom(32).hex()}
    pub = {n: run(dict(env, JAGE_HUB_SIGNING_KEY=s), "public-key").stdout.strip() for n, s in seeds.items()}
    kid = {n: k[:16] for n, k in pub.items()}
    check(all(len(k) == 64 for k in pub.values()) and len(set(pub.values())) == 3, f"public-key prints three keys: {pub}")
    # the trust list: a build tree without a compiled key trusts the development key, or JAGE_HUB_TEST_KEYS
    check(run(env, "public-key", "--trusted").stdout == f"{pub['dev']} development\n", "a build tree trusts the development key, marked")
    trusted = run_json(env, "public-key", "--trusted", "--json")
    check(trusted.get("compiled") is False and [(k.get("key"), k.get("development")) for k in trusted.get("keys", [])] == [(pub["dev"], True)], f"public-key --trusted --json: {trusted}")
    check(run(dict(env, JAGE_HUB_TEST_KEYS=f"{pub['a']},{pub['b']}"), "public-key", "--trusted").stdout == f"{pub['a']}\n{pub['b']}\n", "JAGE_HUB_TEST_KEYS in a build tree")
    # the build-tree exception is compile-time: a non-build-tree binary below CMakeCache.txt trusts no Hub key,
    # while a build-tree binary outside any CMakeCache.txt folder still trusts the development key and JAGE_HUB_TEST_KEYS
    with temp_dir(prefix="cli-hub-outside") as outside:
        outside_path = pathlib.Path(outside)
        dev_copy = outside_path / "dev" / "bin" / os.path.basename(standin)
        dev_copy.parent.mkdir(parents=True)
        shutil.copyfile(standin, dev_copy)
        dev_copy.chmod(dev_copy.stat().st_mode | stat.S_IXUSR)
        check(run(env, "hub", "trusted", program=str(dev_copy)).stdout == f"{pub['dev']} development\n", "a build-tree program outside any CMakeCache.txt folder still trusts the development key")
        check(run(dict(env, JAGE_HUB_TEST_KEYS=pub["a"]), "hub", "trusted", program=str(dev_copy)).stdout == f"{pub['a']}\n", "a build-tree program outside any CMakeCache.txt folder reads JAGE_HUB_TEST_KEYS")
        shipped_copy = outside_path / "shipped" / "bin" / os.path.basename(standin_shipped)
        shipped_copy.parent.mkdir(parents=True)
        shutil.copyfile(standin_shipped, shipped_copy)
        shipped_copy.chmod(shipped_copy.stat().st_mode | stat.S_IXUSR)
        (outside_path / "shipped" / "CMakeCache.txt").write_text("CMAKE_BUILD_TYPE:STRING=Debug\n")
        check(run(dict(env, JAGE_HUB_TEST_KEYS=pub["a"]), "hub", "trusted", program=str(shipped_copy)).stdout == "", "a non-build-tree program below CMakeCache.txt without a compiled key trusts no Hub key, JAGE_HUB_TEST_KEYS neither")

    # pack: the program states what it is; two packs are the same bytes; a development build signs with the development key
    dev_trust = [("hub", pub["dev"], True)]
    root1 = make_root(work / "root-1.0.0", "1.0.0", dev_trust)
    a1 = run_json(env, "pack", "--root", str(root1), "--out", str(work / "out/one.jageexport"), "--channel", "stable", "--json")
    a1b = run_json(env, "pack", "--root", str(root1), "--out", str(work / "out/two.jageexport"), "--channel", "stable", "--json")
    check(a1.get("key") == kid["dev"] and a1.get("signing") == "development" and a1.get("version") == "1.0.0" and a1.get("system") == system, f"pack: {a1}")
    check(a1.get("sha256") and a1.get("sha256") == a1b.get("sha256"), "two packs of one folder are the same bytes")
    check(a1.get("engine") == {"version": "0.1.0", "commit": "e1"} and a1.get("contract") == {"min": 1, "max": 1} and a1.get("window") is True, f"pack takes the status: {a1}")
    if not a1.get("archive"):
        stop(f"pack wrote no archive: {a1}")
    archive1 = pathlib.Path(a1["archive"])
    with zipfile.ZipFile(archive1) as z:
        names = z.namelist()
        manifest = json.loads(z.read("jage-export.json"))
        sig = z.read("jage-export.sig").decode()
    check(names[:2] == ["jage-export.json", "jage-export.sig"] and f"hub/{program_name}" in names and "hub/share/readme.txt" in names, f"archive members: {names}")
    check(manifest.get("kind") == "hub" and manifest.get("version") == 2 and manifest.get("keys") == [pub["dev"]], f"manifest: {manifest}")
    check(sig.strip().endswith(f" hub:{kid['dev']}"), f"signature line: {sig}")
    # the key rules: the signer is trusted by the engine and the program, a real key carries no development key
    trust_a = dict(env, JAGE_HUB_TEST_KEYS=f"{pub['a']},{pub['b']}")
    r = run(dict(trust_a, JAGE_HUB_SIGNING_KEY=seeds["a"]), "pack", "--root", str(root1), "--out", str(work / "out/x.jageexport"), "--channel", "stable", code=1)
    check("carries no development key" in r.stdout, f"a real key refuses a development trust: {r.stdout}")
    root_a = make_root(work / "root-a", "2.0.0", [("hub", pub["a"], False), ("hub", pub["b"], False)])
    r = run(dict(env, JAGE_HUB_SIGNING_KEY=seeds["a"]), "pack", "--root", str(root_a), "--out", str(work / "out/x.jageexport"), "--channel", "stable", code=1)
    check("would not install a package signed with" in r.stdout, f"a key the engine does not trust is refused: {r.stdout}")
    r = run(trust_a, "pack", "--root", str(make_root(work / "root-dev-untrusted", "2.0.1", [("hub", pub["a"], False)])), "--out", str(work / "out/x.jageexport"), "--channel", "stable", code=1)
    check("trusts no development key" in r.stdout, f"no development key where the engine trusts real keys: {r.stdout}")
    r = run(dict(env, JAGE_HUB_SIGNING_KEY=seeds["dev"]), "pack", "--root", str(root_a), "--out", str(work / "out/x.jageexport"), "--channel", "stable", code=1)
    check("does not trust the Hub key" in r.stdout, f"a program that does not trust its signer is refused: {r.stdout}")
    if not windows:
        linked = make_root(work / "root-link", "2.0.2", dev_trust)
        os.symlink("readme.txt", linked / "share/other.txt")
        r = run(env, "pack", "--root", str(linked), "--out", str(work / "out/x.jageexport"), "--channel", "stable", code=1)
        check("holds the link share/other.txt" in r.stdout, f"a link in the folder is refused: {r.stdout}")
    a_signed = run_json(dict(trust_a, JAGE_HUB_SIGNING_KEY=seeds["a"]), "pack", "--root", str(root_a), "--out", str(work / "out/a.jageexport"), "--channel", "stable", "--json")
    check(a_signed.get("key") == kid["a"] and a_signed.get("signing") == "release", f"pack with a trusted real key: {a_signed}")

    # verify: the signature before anything else, then every file; the kinds stay apart
    check("verifies" in run(env, "verify", str(archive1)).stdout, "a packed archive verifies")
    tampered = work / "out/tampered.jageexport"
    rewrite_zip(archive1, tampered, lambda n, b: b"JAGE Hux\n" if n == "hub/share/readme.txt" else b)
    check("readme.txt" in run(env, "verify", str(tampered), code=1).stdout, "a changed file is a mismatch")
    answered = run_json(env, "verify", str(tampered), "--json")
    check(any("readme.txt" in m for m in answered.get("mismatches", [])), f"verify --json answers with the mismatch at exit 0: {answered}")
    rewrite_zip(archive1, tampered, lambda n, b: b.replace(b'"1.0.0"', b'"1.0.1"') if n == "jage-export.json" else b)
    check("changed after signing" in run(env, "verify", str(tampered), code=1).stdout, "a changed manifest does not verify")
    r = run(env, "verify", str(work / "out/a.jageexport"), code=1)
    check("does not trust" in r.stdout, f"a key the engine does not trust is refused at verify: {r.stdout}")
    other = work / "out/export-kind.jageexport"
    with zipfile.ZipFile(other, "w", zipfile.ZIP_STORED) as z:
        z.writestr("jage-export.json", json.dumps({"format": "jage-export-package", "version": 1, "kind": "export"}))
        z.writestr("jage-export.sig", "ab" * 64 + " public\n")
    check("not with a JAGE Hub key" in run(env, "verify", str(other), code=1).stdout, "jage-hub-package refuses a package of the export class")

    # publish: the sequence, the generation, --keep for nightlies, --bridge, the public class only
    feed = work / "feed"
    p1 = run_json(env, "publish", str(archive1), "--feed", str(feed), "--json")
    check([e["sequence"] for e in p1.get("added", [])] == [1], f"the first release is number 1: {p1}")
    listing = json.loads((feed / "hub/hub.json").read_text())
    stable_name = f"hub-{system}-1.0.0+c0ffee.jageexport"
    check([e.get("file") for e in p1.get("added", [])] == [stable_name], f"the feed names the archive by its release: {p1}")
    check(listing.get("format") == "jage-hub-listing" and listing.get("generation") == 1 and (feed / "hub" / stable_name).exists(), f"listing: {listing}")
    check(abs(listing.get("expires", 0) - time.time() - 30 * 86400) < 600, f"a listing is signed valid for 30 days: {listing.get('expires')}")
    check("--keep is a number" in run(env, "publish", str(archive1), "--feed", str(feed), "--keep", "0", code=2).stdout, "--keep 0 names the option")
    first_listing, first_sig = (feed / "hub/hub.json").read_bytes(), (feed / "hub/hub.sig").read_bytes()
    nightly, nv = [], "1.1.0-nightly.1"
    for n in (1, 2):
        out = run_json(env, "pack", "--root", str(make_root(work / f"root-n{n}", f"1.1.0-nightly.{n}", dev_trust, extra=f"night {n}\n".encode())),
                       "--out", str(work / f"out/n{n}.jageexport"), "--channel", "nightly", "--json")
        nightly.append(out)
        run(env, "publish", out.get("archive", ""), "--feed", str(feed), "--keep", "1")
    listing = json.loads((feed / "hub/hub.json").read_text())
    files = {e["file"]: e for e in listing.get("files", [])}
    n1, n2 = (f"hub-{system}-1.1.0-nightly.{n}+c0ffee.jageexport" for n in (1, 2))
    check(listing.get("generation") == 3 and set(files) == {stable_name, n2} and not (feed / "hub" / n1).exists(), f"--keep 1 keeps the newest nightly and the stable: {listing}")
    check(files.get(n2, {}).get("sequence") == 3 and not (feed / "hub/hub.sig.next").exists(), f"sequences rise: {listing}")
    check("a bridge release trusts the old key and the new one" in run(env, "publish", str(work / "out/n1.jageexport"), "--feed", str(feed), "--bridge", code=1).stdout,
          "--bridge refuses a release that trusts one key")
    bridge_out = run_json(env, "pack", "--root", str(make_root(work / "root-bridge", nv, dev_trust + [("hub", pub["a"], False)], extra=b"night 1\n")),
                          "--out", str(work / "out/bridge.jageexport"), "--channel", "nightly", "--json")
    bridged = run_json(env, "publish", bridge_out.get("archive", ""), "--feed", str(feed), "--bridge", "--json")
    check([e.get("bridge") for e in bridged.get("added", [])] == [True], f"--bridge marks the entry: {bridged}")
    # --keep leaves a bridge entry: a feed of its own with the bridge and two later nightlies kept to one
    kept = work / "feed-kept"
    run(env, "publish", bridge_out.get("archive", ""), "--feed", str(kept), "--bridge")
    n3 = run_json(env, "pack", "--root", str(make_root(work / "root-n3", "1.1.0-nightly.3", dev_trust, extra=b"night 3\n")), "--out", str(work / "out/n3.jageexport"),
                  "--channel", "nightly", "--json")
    for archive in (str(work / "out/n2.jageexport"), n3.get("archive", "")):
        run(env, "publish", archive, "--feed", str(kept), "--keep", "1")
    kept_files = sorted(e["file"] for e in json.loads((kept / "hub/hub.json").read_text()).get("files", []))
    check(kept_files == sorted([n1, f"hub-{system}-1.1.0-nightly.3+c0ffee.jageexport"]), f"--keep 1 keeps the bridge and the newest nightly: {kept_files}")
    # no archive renews the listing: the next generation, signed valid again
    before_renew = json.loads((kept / "hub/hub.json").read_text())
    run(env, "publish", "--feed", str(kept))
    renewed = json.loads((kept / "hub/hub.json").read_text())
    check(renewed.get("generation") == before_renew.get("generation", 0) + 1 and renewed.get("files") == before_renew.get("files"), f"publish without an archive renews: {renewed}")
    classed = work / "feed-licensed"
    classed.mkdir()
    (classed / "index.sig").write_text("ab" * 64 + " licensed\n")
    check("class public" in run(env, "publish", str(archive1), "--feed", str(classed), code=1).stdout, "a feed of another class is refused")
    # a rollover: the new key and the previous one sign the listing, an engine that trusts only the previous one still reads it
    roll = work / "feed-roll"
    run(dict(trust_a, JAGE_HUB_SIGNING_KEY=seeds["b"], JAGE_HUB_SIGNING_KEY_PREVIOUS=seeds["a"]), "publish", str(work / "out/a.jageexport"), "--feed", str(roll))
    sig_lines = (roll / "hub/hub.sig").read_text().splitlines()
    check([line.split(" ")[1] for line in sig_lines] == [f"hub:{kid['b']}", f"hub:{kid['a']}"], f"two signature lines: {sig_lines}")
    only_a = run_json(dict(env, JAGE_HUB_TEST_KEYS=pub["a"]), "list", "--from", str(roll), "--json")
    check(only_a.get("listed") is True and len(only_a.get("hubs", [])) == 1, f"the previous key reads a rolled listing: {only_a}")
    check(run(dict(env, JAGE_HUB_TEST_KEYS=pub["dev"]), "list", "--from", str(roll), code=1).returncode == 1, "a listing no trusted key signed is refused")
    # after the rollover the newest entry is signed with the new key: a home that trusts only the old key installs the highest entry it verifies
    b_signed = run_json(dict(trust_a, JAGE_HUB_SIGNING_KEY=seeds["b"]), "pack", "--root", str(make_root(work / "root-b", "2.1.0", [("hub", pub["a"], False), ("hub", pub["b"], False)])),
                        "--out", str(work / "out/b.jageexport"), "--channel", "stable", "--json")
    run(dict(trust_a, JAGE_HUB_SIGNING_KEY=seeds["b"], JAGE_HUB_SIGNING_KEY_PREVIOUS=seeds["a"]), "publish", b_signed.get("archive", ""), "--feed", str(roll))
    for keys, version in ((pub["a"], "2.0.0"), (f"{pub['a']},{pub['b']}", "2.1.0")):
        got = run_json(dict(env, JAGE_HUB_TEST_KEYS=keys, JAGE_EXPORT_HOME=str(work / f"home-roll-{version}")), "install", "--from", str(roll), "--json")
        check(got.get("version") == version, f"a home trusting {keys[:16]}... installs {version} from the rolled feed: {got}")

    # install: from an archive (current, since none is), from a folder feed (beside it), the replay guard
    i1 = run_json(env, "install", "--from", str(archive1), "--json")
    check(i1.get("current") is True and i1.get("version") == "1.0.0" and i1.get("proof") == "manifest", f"install from an archive: {i1}")
    current = home / "hub/current"
    check(current.is_dir() and not current.is_symlink() and (current / "selected").read_bytes() == b"1.0.0\n", "hub/current is a folder with the selection")
    check((home / "hub/1.0.0/share/readme.txt").read_bytes() == b"JAGE Hub\n", "the files are below hub/1.0.0")
    # the highest sequence wins: the bridge entry of the first nightly
    i2 = run_json(env, "install", "--from", str(feed), "--channel", "nightly", "--json")
    check(i2.get("version") == nv and i2.get("current") is False and i2.get("sequence") == 4, f"install from a feed: {i2}")
    seen = json.loads((home / "hub-feeds-seen.json").read_text())
    check(seen.get("format") == "jage-hub-feeds-seen" and [s.get("generation") for s in seen.get("seen", [])] == [4], f"the generation is remembered: {seen}")
    state = json.loads((home / "hub/state.json").read_text())
    check(state.get("format") == "jage-hub-state" and [r["version"] for r in state.get("installed", [])] == ["1.0.0", nv], f"state: {state}")
    newer = ((feed / "hub/hub.json").read_bytes(), (feed / "hub/hub.sig").read_bytes())
    (feed / "hub/hub.json").write_bytes(first_listing)
    (feed / "hub/hub.sig").write_bytes(first_sig)
    check("older JAGE Hub listing" in run(env, "install", "--from", str(feed), code=1).stdout, "an older listing is refused")
    (feed / "hub/hub.json").write_bytes(newer[0])
    (feed / "hub/hub.sig").write_bytes(newer[1])
    check("not trust" in run(env, "install", "--from", str(work / "out/a.jageexport"), code=1).stdout, "an install refuses a key the engine does not trust")

    # list, use, verify, remove, path
    listed = run_json(env, "list", "--json")
    check(sorted((h["version"], h["current"]) for h in listed.get("hubs", [])) == [("1.0.0", True), (nv, False)], f"list: {listed}")
    (home / "hub/0.0.1").mkdir()
    refused = run_json(env, "list", "--json")
    check(any(r.startswith("0.0.1:") for r in refused.get("refused", [])), f"list --json answers with a refused folder at exit 0: {refused}")
    (home / "hub/0.0.1").rmdir()
    check(run_json(env, "use", nv, "--json").get("current") is True, "use makes a version current")
    check((current / "selected").read_bytes() == f"{nv}\n".encode(), "the selection follows use")
    check(run(env, "verify").returncode == 0, "the current Hub verifies")
    counted = run_json(env, "verify", "--json")
    check(counted.get("checked", 0) > 0 and counted.get("hashed") == counted.get("checked") and counted.get("skipped") == 0, f"verify hashes every file: {counted}")
    check(any((work / "user-cache").glob("*/hub-verified/*.json")), "install and verify write the cache of verified files in the user cache")
    (home / "hub" / nv / "share/readme.txt").write_bytes(b"night X\n")
    check("readme.txt" in run(env, "verify", nv, code=1).stdout, "a changed installed file is a mismatch")
    (home / "hub" / nv / "share/readme.txt").write_bytes(b"night 1\n")
    removed = run_json(env, "remove", "1.0.0", "--json")
    check(removed.get("was_current") is False and not (home / "hub/1.0.0").exists(), f"remove: {removed}")
    path = run_json(env, "path", "--json")
    check(pathlib.Path(path.get("program", "")) == home / "hub" / nv / program_name and path.get("window") is True, f"path: {path}")

    # run passes the program's output and exit code; open starts its window with the recorded command line
    check(run(env, "run", "project", "list").stdout == "stand-in hub: project list\n", "run passes the output on")
    r = run(env, "run", "fail", code=3)
    check(r.stdout == "refused by the stand-in\n" and "the stand-in refuses" in r.stderr, f"run passes the exit code and turns stderr into warnings: {r.stdout!r} {r.stderr!r}")
    check("jage-hub-package open starts it detached" in run(env, "run", "open", code=2).stdout, "run open is refused with the way to open")
    log.unlink(missing_ok=True)
    project = work / "Game"
    project.mkdir()
    # a folder as typed from a terminal goes to the Hub resolved
    run(env, "open", "--page", "projects", "--project", "Game", cwd=str(work))
    resolved = pathlib.Path(os.path.realpath(project)).as_posix()
    expect = f"open\t--page\tprojects\t--project\t{resolved}\t--engine\t{commit}\n"
    check(wait_for(log, "open\t"), "open starts the Hub")
    words = log.read_text().strip().split("\t") if log.exists() else []
    side = json.loads((recorded / "open.json").read_text())
    check(words[:len(side["command"])] == side["command"] and all(w in side["options"] for w in words[1::2]), f"open's line is the recorded one: {words} against {side}")
    check(windows or (log.exists() and log.read_text() == expect), f"open's line: {log.read_text() if log.exists() else ''!r}")
    add = json.loads((recorded / "project-add.json").read_text())
    check(add["command"] == ["project", "add"] and add["flags"] == ["--opened"] and add["options"] == ["--engine"] and add["positionals"] == 1, f"project-add record: {add}")
    windowless = run_json(env, "pack", "--root", str(make_root(work / "root-console", "1.2.0", dev_trust, window=False)), "--out", str(work / "out/c.jageexport"),
                          "--channel", "stable", "--json")
    run(env, "install", "--from", windowless.get("archive", ""), "--use")
    check("no window" in run(env, "open", code=1).stdout, "open refuses a Hub without a window")
    run(env, "use", nv)

    # without --version a feed's entry below the Hub in use is refused; with it, installed on purpose
    low = work / "feed-low"
    low_out = run_json(env, "pack", "--root", str(make_root(work / "root-low", "0.9.0", dev_trust)), "--out", str(work / "out/low.jageexport"), "--channel", "stable", "--json")
    run(env, "publish", low_out.get("archive", ""), "--feed", str(low))
    r = run(env, "install", "--from", str(low), "--use", code=1)
    check(f"--version 0.9.0" in r.stdout and nv in r.stdout, f"a lower version from a feed is refused naming --version: {r.stdout}")
    check(run_json(env, "install", "--from", str(low), "--version", "0.9.0", "--json").get("version") == "0.9.0", "--version installs a lower version on purpose")
    run(env, "remove", "0.9.0")

    # a running Hub neither removes nor replaces the version it runs from
    running = home / "hub" / nv / program_name
    r = run(env, "hub", "remove", nv, program=str(running), code=1)
    check("this program runs from" in r.stdout and (home / "hub" / nv).exists(), f"the Hub in use does not remove itself: {r.stdout}")

    # a macOS Hub: the bundle's program, bin/jage-hub the link install makes and verify exempts
    if system.startswith("macos"):
        bundle = run_json(env, "pack", "--root", str(make_root(work / "root-bundle", "1.3.0", dev_trust, bundle=True)), "--out", str(work / "out/bundle.jageexport"),
                          "--channel", "stable", "--json")
        run(env, "install", "--from", bundle.get("archive", ""), "--use")
        link = home / "hub/1.3.0/bin/jage-hub"
        check(link.is_symlink() and os.readlink(link) == "../JAGE Hub.app/Contents/MacOS/JAGE Hub", "install links bin/jage-hub to the bundle's program")
        check(run(env, "verify", "1.3.0").returncode == 0, "the link verifies")
        check(run(env, "run", "x").stdout == "stand-in hub: x\n", "run goes through the link")
        # the window's program runs from the bundle: it neither installs its own version again nor removes it
        bundled = home / "hub/1.3.0/bin/jage-hub"
        r = run(env, "hub", "install", "--from", bundle.get("archive", ""), program=str(bundled), code=1)
        check("this program runs from" in r.stdout, f"the bundle's program does not replace its own folder: {r.stdout}")
        r = run(env, "hub", "remove", "1.3.0", program=str(bundled), code=1)
        check("this program runs from" in r.stdout and (home / "hub/1.3.0/JAGE Hub.app").exists(), f"the bundle's program does not remove its own folder: {r.stdout}")

    # a feed that only showed a Hub listing is forgotten like any other
    r = run(env, "forget", str(feed))
    check("forgot 1 listing generations" in r.stdout, f"export feeds forget of a Hub feed: {r.stdout}")

for f in findings:
    print(f"FAIL {f}")
print(f"hub.distribution_cli: {len(findings)} findings")
sys.exit(1 if findings else 0)

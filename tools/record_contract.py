#!/usr/bin/env python3
"""Records what a real engine answers to the Hub's command lines (docs/development.md "Contract recordings").

  record_contract.py <jage> [--out <folder>]
      Runs every command line the Hub's adapter builds against a fixture home and project, with the engine's jage, and writes
      <folder>/<major>.<minor>/ (an engine with the contract) or <folder>/before/ (an engine built before it: jage contract and jage version).
      <folder> defaults to tests/contract/recorded. Then writes hub/src/first_versions.inc, the first engine version and contract number of
      each feature id over the recordings of tests/contract/recorded, whatever <folder> is.
  record_contract.py --hub-side <jage-hub> --out tests/contract/hub
      Writes the Hub's side of the contract, the two command lines an engine starts the Hub with, as the files open.json and
      project-add.json of the format jage-hub-side that the distribution tool's tests read.

A recording holds no value of the recording machine or of the run's timing, so two runs against the same engine on the same machine write
the same bytes: the fixture's folders read {work}, the engine's tree {engine} and the user's home {user}; every "seconds" of a record reads 0;
the summary of the doctor findings disk.home, disk.project, cache.derived, graphics.device and install.path, the detail of install.path, and summary and
detail of platform.ios.signing-identity and every signing.* finding read {machine}; the line "build <target> <compiler>" of jage version
reads "build {build}"; the iOS device list comes from an xcrun of the recording's own. A stand-in replays a recording in any folder."""
import functools
import gzip
import hashlib
import http.server
import io
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import threading
import zipfile

hub_root = pathlib.Path(__file__).resolve().parents[1]
FORMAT = "jage-contract-recording"
MACHINE_FINDINGS = {"disk.home": ("summary",), "disk.project": ("summary",), "cache.derived": ("summary",), "graphics.device": ("summary",), "install.path": ("summary", "detail"),
                    "platform.ios.signing-identity": ("summary", "detail")}
# the signing identities of the recording machine's keychain or certificate store, which name people and teams
MACHINE_PREFIXES = {"signing.": ("summary", "detail")}


def fail(text):
    print(f"record_contract: {text}")
    sys.exit(1)


def hub_side(argv):
    if len(argv) != 4 or argv[2] != "--out":
        fail("usage: record_contract.py --hub-side <jage-hub> --out tests/contract/hub")
    program, out = argv[1], pathlib.Path(argv[3])
    p = subprocess.run([program, "--hub-side"], capture_output=True, text=True, encoding="utf-8", timeout=60)
    if p.returncode != 0:
        fail(f"{program} --hub-side exits {p.returncode}: {p.stdout.strip()[-400:]}")
    lines = json.loads(p.stdout)
    names = {("open",): "open.json", ("project", "add"): "project-add.json"}
    written = []
    for line in lines:
        name = names.get(tuple(line["command"]))
        if name is None:
            fail(f"{program} --hub-side names a line the app does not record: {line['command']}")
        text = "{\n" + ",\n".join(f'  "{k}": {json.dumps(v)}' for k, v in (
            ("format", "jage-hub-side"), ("version", 1), ("command", line["command"]), ("positionals", line["positionals"]),
            ("options", line["options"]), ("flags", line["flags"]))) + "\n}\n"
        out.mkdir(parents=True, exist_ok=True)
        (out / name).write_text(text, encoding="utf-8", newline="\n")
        written.append(name)
    if sorted(written) != sorted(names.values()):
        fail(f"{program} --hub-side gave {written}, the app records {sorted(names.values())}")
    print(f"record_contract: the Hub side written to {out}: {', '.join(sorted(written))}")


def machine_masked(feature, text):
    """The values of the recording machine and of the run's timing in one run's output, masked (the module's docstring names them)."""
    text = re.sub(r'("seconds":\s*)-?[0-9][0-9.eE+-]*', r"\g<1>0", text)
    if feature == "version":
        text = re.sub(r"(?m)^build .*$", "build {build}", text)
    if feature == "doctor" and text.lstrip().startswith("{"):
        answer = json.loads(text)
        if json.dumps(answer, indent=2, ensure_ascii=False) + "\n" != text:
            fail("doctor: its answer is not the JSON form this recorder writes back, so its machine values cannot be masked")
        for finding in answer.get("findings", []):
            members = MACHINE_FINDINGS.get(finding.get("id"), ())
            for prefix, masked in MACHINE_PREFIXES.items():
                if str(finding.get("id", "")).startswith(prefix):
                    members = masked
            for member in members:
                finding[member] = "{machine}"
        text = json.dumps(answer, indent=2, ensure_ascii=False) + "\n"
    return text


# A positional word of a line: one that begins with - the adapter refuses, so the recorder never runs it.
def word(value):
    if value.startswith("-"):
        fail(f"the adapter refuses the positional {value}: it begins with -")
    return value


# The folder relative to the project as the adapter writes it: ./<name> inside it, since a word without a slash is a package name.
def relative_folder(folder, project):
    relative = os.path.relpath(folder, project).replace("\\", "/")
    if relative == ".":
        return relative
    return relative if relative.startswith("../") else "./" + relative


# The Hub's command line of each feature from its parameters: the same lines as the adapter of contract 1 (hub/src/contract_v1.cpp).
# hub.contract_recorded replays each run through EngineClient with these parameters, so a line built otherwise there finds no answer.
def line(feature, p):
    def opt(a, option, value):
        if value:
            a += [option, value]

    def opts(a, option, values):
        for v in values or []:
            opt(a, option, v)

    feeds = p.get("feeds", [])
    if feature == "contract":
        return ["contract", "--json"]
    if feature == "version":
        return ["version"]
    if feature == "editor":
        return ["editor", word(p["folder"])]
    if feature == "editor.started-at":
        return ["editor", word(p["folder"]), "--started-at", str(p["started_at_ms"])]
    if feature == "editor.created-from":
        return ["editor", word(p["folder"]), "--created-from", p["created_from"], "--started-at", str(p["started_at_ms"])]
    if feature == "project.info":
        return ["project", "info", word(p["folder"]), "--json"]
    if feature == "export.available":
        a = ["export", "available"]
        opt(a, "--from", feeds[0] if feeds else "")
        return a + ["--json"]
    if feature == "export.install.progress":
        a = ["export", "install", word(p["platform"])]
        opt(a, "--from", feeds[0] if feeds else "")
        return a + ["--progress"]
    if feature in ("export.verify", "export.remove"):
        return ["export", feature.split(".")[1], word(p["platform"]), "--json"]
    if feature == "templates":
        return ["project", "templates", "--json"]
    if feature == "manual":
        return ["manual", "list", "--json"]
    if feature == "new":
        return ["new", word(p["name"]), "--folder", p["folder"], "--template", p["template_id"]]
    if feature == "new.check":
        return ["new", "--folder", p["folder"], "--template", p["template_id"], "--check", "--", p["name"]]
    if feature == "doctor":
        a = ["doctor"]
        opt(a, "--fix", p.get("finding", ""))
        opts(a, "--platform", p.get("platforms"))
        opt(a, "--project", p.get("project", ""))
        if p.get("offline") and not p.get("finding"):
            a.append("--offline")
        return a + ["--json"]
    if feature == "package.list":
        return ["package", "list", "--project", p["project"], "--json"]
    keys = p.get("key_files", [])
    named = lambda: word(p["name"] + ("@" + p["version"] if p.get("version") else ""))
    if feature == "package.add":
        if p.get("folder"):
            return ["package", "add", word(relative_folder(p["folder"], p["project"])), "--project", p["project"], "--progress"]
        a = ["package", "add", named()]
        opts(a, "--from", feeds)
        opts(a, "--key-file", keys)
        return a + ["--project", p["project"], "--progress"]
    if feature == "package.remove":
        return ["package", "remove", word(p["name"]), "--project", p["project"], "--json"]
    if feature == "package.update":
        a = ["package", "update", *[word(n) for n in p.get("names", [])]]
        opt(a, "--to", p.get("to", ""))
        a += ["--project", p["project"]]
        opt(a, "--from", feeds[0] if feeds else "")
        opts(a, "--key-file", keys)
        return a + ["--progress"]
    if feature == "package.resolve":
        a = ["package", "resolve", "--project", p["project"]]
        opts(a, "--from", feeds)
        opts(a, "--key-file", keys)
        return a + ["--progress"]
    if feature == "package.restore":
        a = ["package", "restore", "--project", p["project"]]
        opt(a, "--from", feeds[0] if feeds else "")
        opts(a, "--key-file", keys)
        if p.get("offline"):
            a.append("--offline")
        return a + ["--progress"]
    if feature in ("package.outdated", "package.search", "package.info.name"):
        a = ["package", feature.split(".")[1]]
        if feature == "package.search" and p.get("text"):
            a.append(word(p["text"]))
        if feature == "package.info.name":
            a.append(named())
        opts(a, "--from", feeds)
        opts(a, "--key-file", keys)
        return a + ["--project", p["project"], "--json"]
    if feature == "package.cache":
        return ["package", "cache", "remove", named(), "--json"] if p.get("name") else ["package", "cache", "list", "--json"]
    if feature == "module.list":
        a = ["engine", "module", "list"]
        opt(a, "--project", p.get("project", ""))
        return a + ["--json"]
    if feature in ("module.plan", "module.licence", "module.verify"):
        a = ["engine", "module", feature.split(".")[1], word(p["platform"])]
        if feature == "module.licence":
            opt(a, "--archives", p.get("archives", ""))
        return a + ["--json"]
    if feature == "module.install":
        a = ["engine", "module", "install", word(p["platform"])]
        opts(a, "--part", p.get("parts"))
        opt(a, "--archives", p.get("archives", ""))
        opts(a, "--accept-licence", p.get("accept"))
        return a + ["--progress"]
    if feature == "module.remove":
        a = ["engine", "module", "remove", word(p["platform"])]
        opts(a, "--part", p.get("parts"))
        return a + ["--json"]
    if feature == "module.prune":
        return ["engine", "module", "prune"] + (["--dry-run"] if p.get("dry_run") else []) + ["--json"]
    if feature == "module.fix":
        a = ["engine", "module", "fix", word(p["platform"]), "--finding", p["finding"]]
        opt(a, "--project", p.get("project", ""))
        opt(a, "--archives", p.get("archives", ""))
        return a + ["--progress"]
    if feature == "devices":
        a = ["engine", "devices"]
        opt(a, "--platform", p.get("platform", ""))
        opt(a, "--project", p.get("project", ""))
        opt(a, "--device", p.get("device", ""))
        return a + ["--json"]
    fail(f"no line for the feature {feature}")


def record(argv):
    out_root = hub_root / "tests" / "contract" / "recorded"
    if len(argv) == 4 and argv[2] == "--out":
        out_root = pathlib.Path(argv[3]).resolve()
    elif len(argv) != 2:
        fail("usage: record_contract.py <jage> [--out <folder>]")
    jage = os.path.abspath(argv[1])
    engine_root = pathlib.Path(jage).resolve().parent
    while engine_root != engine_root.parent and not (engine_root / "cmake" / "JageWarnings.cmake").is_file() and not (engine_root / "share" / "jage" / "engine.json").is_file():
        engine_root = engine_root.parent
    if engine_root == engine_root.parent:
        fail(f"{jage} lies in no engine tree and no installed engine")
    user = pathlib.Path.home()
    env = dict(os.environ, JAGE_BATCH="1")
    env.pop("ANDROID_SERIAL", None)
    # a build tree's data lies in its build folder, an installed engine's at its root: both read {engine}
    built = pathlib.Path(jage).resolve().parent.parent

    with tempfile.TemporaryDirectory(prefix="jage-record-") as tmp:
        work = pathlib.Path(tmp) / "w"
        work.mkdir()
        # the engine runs in an empty folder, as EngineClient's children do: a bare name never names a folder there
        cwd = work / "cwd"
        cwd.mkdir()
        marks = sorted({(str(work.resolve()), "{work}"), (str(work), "{work}"), (str(engine_root.resolve()), "{engine}"), (str(engine_root), "{engine}"),
                        (str(built), "{engine}"),
                        (str(user.resolve()), "{user}"), (str(user), "{user}")}, key=lambda m: -len(m[0]))
        # the loopback port of the module fixture's server, which differs per run
        marks.insert(0, ("", ""))

        def marked(text):
            for path, mark in marks:
                if path:
                    text = text.replace(path, mark).replace(json.dumps(path)[1:-1], mark)
            return text

        def fill(value):
            if isinstance(value, str):
                return value.replace("{work}", str(work))
            if isinstance(value, list):
                return [fill(v) for v in value]
            if isinstance(value, dict):
                return {k: fill(v) for k, v in value.items()}
            return value

        def run(args, extra=(), home=None):
            return subprocess.run([jage, *args, *extra], capture_output=True, text=True, encoding="utf-8", errors="replace", cwd=cwd, env=dict(env, **(home or {})), timeout=900)

        def entry(feature, params, home, extra=()):
            args = line(feature, fill(params))
            p = run(args, extra, home)
            return {"params": params, "args": [marked(a) for a in args], "ran": list(extra), "exit": p.returncode,
                    "stdout": machine_masked(feature, marked(p.stdout)), "stderr": machine_masked(feature, marked(p.stderr))}

        contract = run(["contract", "--json"])
        version = run(["version"])
        if version.returncode != 0:
            fail(f"jage version exits {version.returncode}: {version.stdout.strip()[-400:]}")
        runs = {"contract": [entry("contract", {}, None)], "version": [entry("version", {}, None)]}
        if contract.returncode == 2:
            # such an engine prints its whole help; its first line is what the Hub sees of it
            runs["contract"][0]["stdout"] = runs["contract"][0]["stdout"].split("\n")[0] + "\n"
            folder, identity = "before", {"contract": None, "engine": {"version_text": machine_masked("version", marked(version.stdout)).strip()}, "features": []}
        elif contract.returncode == 0:
            answer = json.loads(contract.stdout)
            c = answer["contract"]
            folder = f"{c['major']}.{c['minor']}"
            identity = {"contract": c, "engine": {"version": answer["engine"]["version"], "commit": answer["engine"]["commit"]}, "features": answer["features"]}
            record_features(work, run, entry, runs, answer)
            record_platforms(work, run, entry, runs, answer, marks, pathlib.Path(jage))
        else:
            fail(f"jage contract --json exits {contract.returncode}: {contract.stdout.strip()[-400:]}")

    dest = out_root / folder
    if dest.exists():
        shutil.rmtree(dest)
    dest.mkdir(parents=True)
    (dest / "recording.json").write_text(json.dumps({"format": "jage-contract-recordings", "version": 1, **identity}, indent=2) + "\n", encoding="utf-8", newline="\n")
    for feature, entries in runs.items():
        doc = {"format": FORMAT, "version": 1, "feature": feature, "engine": identity["engine"], "contract": identity["contract"], "runs": entries}
        (dest / f"{feature}.json").write_text(json.dumps(doc, indent=2) + "\n", encoding="utf-8", newline="\n")
    print(f"record_contract: {dest}: {len(runs)} features, {sum(len(e) for e in runs.values())} runs")
    write_first_versions(hub_root / "tests" / "contract" / "recorded")


def record_features(work, run, entry, runs, answer):
    listed = set(answer["features"])
    home = {"JAGE_EXPORT_HOME": str(work / "home"), "JAGE_PACKAGES_DIR": str(work / "store"), "JAGE_USER_CACHE_DIR": str(work / "cache")}
    runtime, feed = work / "runtime", work / "feed"
    runtime.mkdir()
    (runtime / "runtime.json").write_text(json.dumps({"platform": "linux", "commit": answer["engine"]["commit"], "shaders": "precompiled", "graphics": "none"}) + "\n", encoding="utf-8")
    (runtime / "jage-player").write_text("stand-in player", encoding="utf-8")

    def must(args):
        p = run(args, home=home)
        if p.returncode != 0:
            fail(f"fixture: jage {' '.join(args)} exits {p.returncode}: {p.stdout.strip()[-400:]}")

    must(["export", "pack", "--runtime", str(runtime), "--feed", str(feed)])
    kit_range = {"from": "1.0.0", "below": "2.0.0"}
    for name, version, requires in (("kit", "1.4.0", []), ("sf-audio", "1.2.0", [{"name": "kit", "range": kit_range}]), ("sf-ui", "1.0.0", [])):
        (work / name / "assets").mkdir(parents=True)
        (work / name / "assets" / "note.txt").write_text(name, encoding="utf-8")
        (work / name / "package.json").write_text(json.dumps({"name": name, "version": version, "display_name": name, "assets": "assets", "licence": "MIT",
                                                              "dependencies": requires}), encoding="utf-8")
    tone, package_feed, published = work / "tone", work / "package-feed", work / "published"
    (tone / "assets").mkdir(parents=True)
    (tone / "assets" / "note.txt").write_text("tone", encoding="utf-8")
    (tone / "package.json").write_text(json.dumps({"name": "tone", "version": "1.0.0", "licence": "MIT", "assets": "assets",
                                                   "engine": {"compatible": {"from": "0.0.0-0", "below": "999.0.0"}},
                                                   "dependencies": [{"name": "kit", "range": kit_range}]}), encoding="utf-8")
    must(["package", "pack", str(tone), "--out", str(work / "tone-1.0.0.jagepackage")])
    must(["package", "publish", str(work / "tone-1.0.0.jagepackage"), "--feed", str(package_feed)])
    must(["package", "publish", str(work / "tone-1.0.0.jagepackage"), "--feed", str(published)])
    vendor_feed = work / "vendor-feed"
    vendor_feed.mkdir()
    (vendor_feed / "packages.sig").write_text("0" * 128 + " nda:acme\n", encoding="utf-8")
    rows_of = lambda *names: [{"name": n, "path": f"../{n}"} for n in names]
    for folder, rows in (("Resolved", rows_of("kit", "sf-audio")), ("Fed", [{"name": "tone", "range": {"from": "1.0.0", "below": "2.0.0"}}] + rows_of("kit")),
                         ("Unlocked", rows_of("kit", "sf-audio", "sf-ui")), ("Named", rows_of("kit"))):
        must(["new", folder, "--folder", str(work / folder), "--template", "empty"])
        doc = json.loads((work / folder / "project.json").read_text(encoding="utf-8"))
        doc["dependencies"] = rows
        (work / folder / "project.json").write_text(json.dumps(doc), encoding="utf-8")

    def make_inner_package():
        inner = work / "Fixture" / "glow"
        (inner / "assets").mkdir(parents=True)
        (inner / "assets" / "note.txt").write_text("glow", encoding="utf-8")
        (inner / "package.json").write_text(json.dumps({"name": "glow", "version": "1.0.0", "display_name": "glow", "assets": "assets", "licence": "MIT",
                                                         "dependencies": []}), encoding="utf-8")

    def change_installed_file():
        for f in sorted((work / "home").rglob("jage-player")):
            f.write_text("a changed stand-in player", encoding="utf-8")

    fixture = "{work}/Fixture"
    plan = [
        ("new", {"name": "Fixture", "folder": fixture, "template_id": "empty"}, None),
        ("new", {"name": "Created", "folder": "{work}/Created", "template_id": "game"}, None),
        ("new", {"name": "2 fast", "folder": "{work}/Refused", "template_id": "game"}, None),
        ("new.check", {"name": "Checked", "folder": "{work}/Checked", "template_id": "game"}, None),
        ("new.check", {"name": "Fixture", "folder": fixture, "template_id": "empty"}, None),
        ("new.check", {"name": "--odd", "folder": "{work}/Odd", "template_id": "game"}, None),
        ("templates", {}, None),
        ("manual", {}, None),
        ("editor", {"folder": fixture}, None),
        ("editor.started-at", {"folder": fixture, "started_at_ms": 1}, None),
        ("editor.created-from", {"folder": fixture, "created_from": "game", "started_at_ms": 1}, None),
        ("project.info", {"folder": fixture}, None),
        ("project.info", {"folder": "{work}/Created"}, None),
        ("export.available", {"feeds": ["{work}/feed"]}, None),
        ("export.install.progress", {"platform": "linux", "feeds": ["{work}/feed"]}, None),
        ("export.verify", {"platform": "linux"}, None),
        ("export.verify", {"platform": "linux"}, change_installed_file),
        ("export.remove", {"platform": "linux"}, None),
        ("export.remove", {"platform": "linux"}, None),
        ("doctor", {"platforms": ["linux"], "project": fixture}, lambda: must(["export", "feeds", "add", "fixture", str(feed)])),
        ("doctor", {"finding": "exports.linux", "platforms": ["linux"]}, None),
        ("export.available", {}, None),
        ("package.list", {"project": fixture}, None),
        ("package.add", {"folder": "{work}/kit", "project": fixture}, None),
        ("package.add", {"folder": "{work}/sf-audio", "project": fixture}, None),
        ("package.add", {"folder": "{work}/no-such-package", "project": fixture}, None),
        ("package.add", {"folder": fixture + "/glow", "project": fixture}, make_inner_package),
        ("package.list", {"project": fixture}, None),
        ("package.resolve", {"project": "{work}/Resolved"}, None),
        ("package.remove", {"name": "sf-ui", "project": "{work}/Unlocked"}, None),
        ("package.update", {"project": "{work}/Fed", "feeds": ["{work}/package-feed"]}, None),
        ("package.update", {"names": ["tone"], "project": "{work}/Fed", "feeds": ["{work}/published"]}, None),
        ("package.restore", {"project": "{work}/Fed", "feeds": ["{work}/package-feed"]}, lambda: shutil.rmtree(work / "store" / "tone", ignore_errors=True)),
        ("package.outdated", {"project": "{work}/Fed", "feeds": ["{work}/package-feed"]}, None),
        ("package.search", {"project": "{work}/Fed", "feeds": ["{work}/package-feed", "{work}/vendor-feed"]}, None),
        ("package.search", {"text": "tone", "project": "{work}/Fed", "feeds": ["{work}/published"]}, None),
        ("package.info.name", {"name": "tone", "version": "1.0.0", "project": "{work}/Fed", "feeds": ["{work}/package-feed"]}, None),
        ("package.info.name", {"name": "tone", "project": "{work}/Fed", "feeds": ["{work}/package-feed"]}, None),
        # the runs the Packages page adds stand last, so every run above reads as before
        ("package.add", {"name": "tone", "project": "{work}/Named", "feeds": ["{work}/package-feed"]}, None),
        ("package.add", {"name": "tone", "version": "1.0.0", "project": "{work}/Named", "feeds": ["{work}/package-feed"]}, None),
        ("package.add", {"name": "no-such-name", "project": "{work}/Named", "feeds": ["{work}/package-feed"]}, None),
        ("package.update", {"names": ["tone"], "to": "1.0.0", "project": "{work}/Named", "feeds": ["{work}/package-feed"]}, None),
        ("package.cache", {}, None),
        ("package.cache", {"name": "tone", "version": "1.0.0"}, None),
        ("package.cache", {"name": "tone", "version": "1.0.0"}, None),
        ("package.cache", {}, None),
    ]
    for feature, params, before in plan + walk_plan(work, must) + new_project_plan():
        if feature not in listed:
            continue
        if before is not None:
            before()
        extra = ("--headless", "--frames", "1") if feature.startswith("editor") else ()
        e = entry(feature, params, home, extra)
        if feature == "new" and params.get("new_project"):
            e["files"] = written_files(work, params["folder"])
        runs.setdefault(feature, []).append(e)
        if e["exit"] not in (0, 1):
            fail(f"{feature}: jage {' '.join(e['args'])} exits {e['exit']}: {e['stdout'].strip()[-400:]}")


def written_files(work, folder):
    """The files a run of jage new wrote below its folder, as {work}/... paths: the stand-in writes them (empty) when it answers the run."""
    root = pathlib.Path(folder.replace("{work}", str(work)))
    files = sorted(p.relative_to(root).as_posix() for p in root.rglob("*") if p.is_file())
    return [folder + "/" + f for f in files]


def new_project_plan():
    """The New project page's walk of hub.window, in the order the page asks: the runs carry "new_project".
    The location holds a space and a character outside ASCII; a refused name, the name that passes, Create, then the same name again."""
    location = "{work}/Meine Spiele \u00dc"
    runs = [
        ("new.check", {"name": "9Lives", "folder": location + "/9Lives", "template_id": "2d"}, None),
        ("new.check", {"name": "Pocket", "folder": location + "/Pocket", "template_id": "2d"}, None),
        ("new", {"name": "Pocket", "folder": location + "/Pocket", "template_id": "2d"}, None),
        ("new.check", {"name": "Pocket", "folder": location + "/Pocket", "template_id": "2d"}, None),
    ]
    return [(feature, dict(params, new_project=True), before) for feature, params, before in runs]


def walk_plan(work, must):
    """The Packages page's walk of hub.window, in the order the page asks: the runs carry "walk" in their parameters.
    Walk lists kit by path and has no lock; Shared resolved tone 1.0.0 into the store first, so the store holds a package Walk does not list."""
    walk_feed, walk, shared = work / "walk-feed", "{work}/Walk", "{work}/Shared"
    saved = {}

    def tone_at(version):
        folder = work / f"tone-{version}"
        (folder / "assets").mkdir(parents=True, exist_ok=True)
        (folder / "assets" / "note.txt").write_text("tone " + version, encoding="utf-8")
        (folder / "package.json").write_text(json.dumps({"name": "tone", "version": version, "licence": "MIT", "assets": "assets",
                                                         "description": "Notes and chords.", "engine": {"compatible": {"from": "0.0.0-0", "below": "999.0.0"}},
                                                         "dependencies": [{"name": "kit", "range": {"from": "1.0.0", "below": "2.0.0"}}]}), encoding="utf-8")
        archive = work / f"walk-tone-{version}.jagepackage"
        must(["package", "pack", str(folder), "--out", str(archive)])
        must(["package", "publish", str(archive), "--feed", str(walk_feed)])

    def project(name, rows):
        must(["new", name, "--folder", str(work / name), "--template", "empty"])
        doc = json.loads((work / name / "project.json").read_text(encoding="utf-8"))
        doc["dependencies"] = rows
        (work / name / "project.json").write_text(json.dumps(doc), encoding="utf-8")

    def setup():
        tone_at("1.0.0")
        must(["export", "feeds", "add", "walk", str(walk_feed)])
        # a token file others may read is refused by the engine: made owner-only, never readable by others for a moment
        with os.fdopen(os.open(work / "gone.token", os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600), "w", encoding="utf-8") as token:
            token.write("fixture-token-of-a-silent-feed")
        os.chmod(work / "gone.token", 0o600)
        must(["export", "feeds", "add", "gone", "http://127.0.0.1:9/jage", "--token-file", str(work / "gone.token")])
        project("Walk", [{"name": "kit", "path": "../kit"}])
        project("Shared", [{"name": "tone", "range": {"from": "1.0.0", "below": "2.0.0"}}, {"name": "kit", "path": "../kit"}])
        must(["package", "resolve", "--project", str(work / "Shared")])
        must(["package", "restore", "--project", str(work / "Shared")])

    def keep_walk():
        for f in ("project.json", "packages.lock.json"):
            saved[f] = (work / "Walk" / f).read_bytes()

    def cancelled_walk():
        # the window cancels this update: the project is put back as a cancel leaves it
        for f, data in saved.items():
            (work / "Walk" / f).write_bytes(data)

    def runs(*steps):
        return [(feature, dict(params, walk=True), before) for feature, params, before in steps]

    listed, store = ("package.list", {"project": walk}, None), ("package.cache", {}, None)
    return runs(
        ("package.list", {"project": walk}, setup), store,
        ("package.resolve", {"project": walk}, None), listed, store,
        ("package.search", {"text": "tone", "project": walk}, None),
        ("package.info.name", {"name": "tone", "project": walk}, None),
        ("package.add", {"name": "tone", "project": walk}, None), listed, store,
        ("package.info.name", {"name": "tone", "project": walk}, lambda: tone_at("1.1.0")),
        ("package.update", {"names": ["tone"], "to": "1.1.0", "project": walk}, keep_walk),
        ("package.list", {"project": walk}, cancelled_walk), store,
        ("package.outdated", {"project": walk}, None),
        ("package.outdated", {"project": walk}, None),
        ("package.update", {"project": walk}, None), listed, store,
        ("package.remove", {"name": "tone", "project": walk}, None), listed, store,
        listed, ("package.list", {"project": shared}, None), store,
        ("package.cache", {"name": "tone", "version": "1.1.0"}, None), listed, store,
        ("package.list", {"project": shared}, None), store,
        ("project.info", {"folder": walk}, None), ("project.info", {"folder": shared}, None),
    )


def deterministic_zip(path, members):
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
        for name, text in members:
            info = zipfile.ZipInfo(name, date_time=(2026, 1, 1, 0, 0, 0))
            info.external_attr = 0o644 << 16
            z.writestr(info, text)


def deterministic_tar_gz(path, members):
    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode="w", format=tarfile.USTAR_FORMAT) as t:
        for name, text in members:
            data = text.encode("utf-8")
            info = tarfile.TarInfo(name)
            info.size, info.mtime, info.mode = len(data), 0, 0o644
            t.addfile(info, io.BytesIO(data))
    with open(path, "wb") as f, gzip.GzipFile(fileobj=f, mode="wb", mtime=0, filename="") as g:
        g.write(raw.getvalue())


def licence_xml(text):
    return ('<?xml version="1.0"?>\n<sdk:repository xmlns:sdk="http://example.invalid/sdk"><license id="fixture-licence" type="text">'
            + text.replace("&", "&amp;").replace("<", "&lt;") + "</license></sdk:repository>\n")


# The Xcode of the recording, reached through DEVELOPER_DIR, so the iOS device list is never the recording machine's: devicectl lists no device.
STANDIN_XCRUN = """#!/bin/sh
set -eu
list='{"info":{"outcome":"success","version":"recorder"},"result":{"devices":[]}}'
out=""
prev=""
for a in "$@"; do
  [ "$prev" = "--json-output" ] && out="$a"
  prev="$a"
done
if [ "${1:-}" != "devicectl" ] || [ "${2:-}" != "list" ] || [ "${3:-}" != "devices" ]; then
  echo "the recorder's xcrun answers devicectl list devices only: $*" >&2
  exit 9
fi
if [ -z "$out" ] || [ "$out" = "-" ]; then printf '%s\\n' "$list"; else printf '%s\\n' "$list" > "$out"; fi
"""


class QuietHandler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass


def standin_adb(jage):
    """The engine build tree's jage_standin_adb, which replays tools/android/adb_transcript.json."""
    root = jage.resolve().parent
    while root != root.parent and not (root / "CMakeCache.txt").is_file():
        root = root.parent
    found = sorted(root.glob("**/jage_standin_adb" + (".exe" if os.name == "nt" else "")))
    return found[0] if found else None


def record_platforms(work, run, entry, runs, answer, marks, jage):
    """The Platforms page's walk, in the order the page asks, its runs carrying "page": "platforms", then the
    runs of the module commands the page does not start. The android module's pins are two small fixture parts on a loopback server of this run
    with a fixture licence (JAGE_TOOL_PINS, read by an engine in its build tree only); no Google part is downloaded and no real licence accepted.
    The fixture feed offers the linux runtime again and an android runtime, so the page installs a runtime a feed offers, by its row and by doctor's fix."""
    listed = set(answer["features"])
    if not any(f.startswith("module.") or f == "devices" for f in listed):
        return
    archives, sdk = work / "archives", work / "sdk"
    archives.mkdir()
    texts = ["Fixture terms \u00a9 2026 & conditions.\nAccept them for yourself, nobody else does.\n\nThe fixture's own paragraph.\n",
             "Fixture terms \u00a9 2026 & conditions, second edition.\nAccept them for yourself, nobody else does.\n\nThe fixture's own paragraph.\n"]
    (archives / "repository.xml").write_text(licence_xml(texts[0]), encoding="utf-8", newline="\n")
    deterministic_zip(archives / "tool-1.0.zip", [("pkg/source.properties", "Pkg.Revision=1.0\n"), ("pkg/bin/run", "#!/bin/sh\nset -eu\n")])
    deterministic_tar_gz(archives / "kit-2.1.tar.gz", [("jdk/release", 'JAVA_VERSION="2.1"\n'), ("jdk/bin/java", "java stand-in\n")])
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(QuietHandler, directory=str(archives)))
    port = server.server_address[1]
    marks[0] = (f"127.0.0.1:{port}", "127.0.0.1:{port}")
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        def pinned(file, fmt, tool):
            data = (archives / file).read_bytes()
            return {"host": "", "url": f"http://127.0.0.1:{port}/{file}", "file": file, "sha256": hashlib.sha256(data).hexdigest(), "size": len(data), "unpacked": 64,
                    "format": fmt, "strip": 1, "home_subpath": "", "tools": [tool]}
        parts = [{"id": "tool", "title": "Fixture tool", "version": "1.0", "licence": "fixture-licence", "folder": "fx/tool/1.0",
                  "archives": [pinned("tool-1.0.zip", "zip", "bin/run")], "version_keys": [{"file": "source.properties", "key": "Pkg.Revision", "value": "1.0"}]},
                 {"id": "kit", "title": "Fixture kit", "version": "2.1", "licence": "fixture-free", "folder": "fx/kit-2.1",
                  "archives": [pinned("kit-2.1.tar.gz", "tar.gz", "bin/java")], "version_keys": [{"file": "release", "key": "JAVA_VERSION", "value": "2.1"}]}]
        licences = [{"id": "fixture-licence", "title": "Fixture licence", "terms_url": "https://example.invalid/terms", "accept": True},
                    {"id": "fixture-free", "title": "Fixture free licence", "terms_url": "https://example.invalid/free", "accept": False}]
        (work / "tool-pins.json").write_text(json.dumps({"format": "jage-tool-pins", "version": 1, "modules": [
            {"platform": "android", "licence_source": f"http://127.0.0.1:{port}/repository.xml", "licences": licences, "parts": parts}]}), encoding="utf-8")
        adb = standin_adb(jage)
        transcript = next((d / "tools" / "android" / "adb_transcript.json" for d in jage.resolve().parents if (d / "tools" / "android" / "adb_transcript.json").is_file()), None)
        if "devices" in listed:
            if adb is None or transcript is None:
                fail(f"no jage_standin_adb or tools/android/adb_transcript.json in the build tree of {jage}: build its target, then record again")
            (sdk / "platform-tools").mkdir(parents=True)
            shutil.copy2(adb, sdk / "platform-tools" / ("adb.exe" if os.name == "nt" else "adb"))
        accept = lambda text: "fixture-licence=" + hashlib.sha256(text.encode("utf-8")).hexdigest()[:12]
        env = {"JAGE_EXPORT_HOME": str(work / "home"), "JAGE_PACKAGES_DIR": str(work / "store"), "JAGE_USER_CACHE_DIR": str(work / "cache"),
               "JAGE_TOOL_PINS": str(work / "tool-pins.json"), "ANDROID_HOME": str(sdk), "JAVA_HOME": "", "ANDROID_NDK_ROOT": "", "ANDROID_NDK_HOME": "",
               "JAGE_STANDIN_ADB_TRANSCRIPT": str(transcript), "JAGE_STANDIN_ADB_SCENARIO": "devices",
               "JAGE_STANDIN_ADB_CALLS": str(work / "adb-calls.txt")}
        if sys.platform == "darwin":
            xcrun = work / "Xcode.app" / "Contents" / "Developer" / "usr" / "bin" / "xcrun"
            xcrun.parent.mkdir(parents=True)
            xcrun.write_text(STANDIN_XCRUN, encoding="utf-8", newline="\n")
            xcrun.chmod(0o755)
            (xcrun.parent / "devicectl").write_text("", encoding="utf-8")  # the engine looks for the tool before it runs xcrun
            env["DEVELOPER_DIR"] = str(work / "Xcode.app" / "Contents" / "Developer")

        def must(args):
            p = run(args, home=env)
            if p.returncode != 0:
                fail(f"fixture: jage {' '.join(args)} exits {p.returncode}: {p.stdout.strip()[-400:]}")

        # the feed offers linux again and an android runtime: the page installs both, by doctor's fix and by the row's Install
        if run(["export", "remove", "linux"], home=env).returncode not in (0, 1):
            fail("fixture: jage export remove linux did not answer")
        android = work / "runtime-android"
        android.mkdir()
        (android / "runtime.json").write_text(json.dumps({"platform": "android", "commit": answer["engine"]["commit"], "shaders": "precompiled", "graphics": "none"}) + "\n",
                                              encoding="utf-8")
        (android / "jage-player").write_text("stand-in player", encoding="utf-8")
        must(["export", "pack", "--runtime", str(android), "--feed", str(work / "feed")])

        def ran(feature, params, extra_env=None):
            if feature not in listed:
                return None
            e = entry(feature, params, dict(env, **(extra_env or {})))
            runs.setdefault(feature, []).append(e)
            if e["exit"] not in (0, 1):
                fail(f"{feature}: jage {' '.join(e['args'])} exits {e['exit']}: {e['stdout'].strip()[-400:]}")
            return e

        def page(feature, **params):
            return ran(feature, dict(params, page="platforms"))

        def read_page():
            # the rows from the module list and the runtimes, the plan of each module whose tools are missing, then doctor with the feeds read
            modules, available = page("module.list"), page("export.available")
            platforms, missing = set(), []
            if modules is not None and modules["exit"] == 0:
                for m in json.loads(modules["stdout"])["modules"]:
                    platforms.add(m["platform"])
                    if m["parts"] and m["state"] in ("missing", "update"):
                        missing.append(m["platform"])
            if available is not None and available["exit"] == 0:
                platforms.update(m["platform"] for m in json.loads(available["stdout"])["platforms"])
            if "module.plan" in listed:
                for platform in missing:
                    page("module.plan", platform=platform)
            if "doctor" in listed and platforms:
                page("doctor", platforms=sorted(platforms))

        def licence_read():
            page("module.plan", platform="android")
            page("module.licence", platform="android")

        read_page()
        page("devices", platform="android")
        page("devices", platform="ios")
        # "Check this device" on an engine that asks no device by itself (contract 1.20)
        contract = answer["contract"]
        if (contract["major"], contract["minor"]) >= (1, 20):
            page("devices", platform="android", device="R5CX")
        # Install Android: the dialog, declined once, then accepted: the runtime the feed offers, then the tools with that acceptance
        licence_read()
        licence_read()
        page("export.install.progress", platform="android")
        page("module.install", platform="android", accept=[accept(texts[0])])
        read_page()
        page("module.verify", platform="android")
        page("module.remove", platform="android")
        read_page()
        # the text was accepted before: the install asks nothing and passes no acceptance
        licence_read()
        page("module.install", platform="android")
        read_page()
        page("module.remove", platform="android")
        read_page()
        if "module.fix" in listed:
            page("module.fix", platform="android", finding="platform.android.tools")
            read_page()
            page("module.remove", platform="android")
            read_page()
        # doctor's finding of the linux runtime the feed offers is runnable: its Fix installs the runtime
        page("export.install.progress", platform="linux")
        read_page()
        # the publisher changes the text: the next install asks again, left by Escape once, then accepted
        (archives / "repository.xml").write_text(licence_xml(texts[1]), encoding="utf-8", newline="\n")
        licence_read()
        licence_read()
        page("module.install", platform="android", accept=[accept(texts[1])])
        read_page()
        # the module commands the page does not start
        ran("module.install", {"platform": "android"}, {"JAGE_EXPORT_HOME": str(work / "home-without")})
        ran("module.licence", {"platform": "android", "archives": "{work}/archives"})
        ran("module.list", {"project": "{work}/Fixture"})
        ran("module.remove", {"platform": "android", "parts": ["kit"]})
        ran("module.prune", {"dry_run": True})
        ran("module.prune", {})
        if "module.fix" in listed:
            ran("module.fix", {"platform": "android", "finding": "platform.android.tools", "archives": "{work}/archives"})
        ran("devices", {"platform": "android"}, {"JAGE_STANDIN_ADB_SCENARIO": "empty"})
        ran("devices", {"platform": "android"}, {"ANDROID_HOME": ""})
    finally:
        server.shutdown()
        server.server_close()


def version_key(folder):
    major, minor = folder.split(".")
    return (int(major), int(minor))


def write_first_versions(out_root):
    first = {}
    for folder in sorted((f.name for f in out_root.iterdir() if f.is_dir() and f.name != "before"), key=version_key):
        recording = json.loads((out_root / folder / "recording.json").read_text(encoding="utf-8"))
        for feature in recording["features"]:
            if (out_root / folder / f"{feature}.json").is_file():
                first.setdefault(feature, (recording["engine"]["version"], folder))
    lines = "".join(f'{{"{f}", "{v}", "{c}"}},\n' for f, (v, c) in sorted(first.items()))
    target = hub_root / "hub" / "src" / "first_versions.inc"
    target.write_text(lines, encoding="utf-8", newline="\n")
    print(f"record_contract: {target.relative_to(hub_root)}: {len(first)} feature ids")


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1] == "--hub-side":
        hub_side(sys.argv[1:])
    else:
        record(sys.argv)

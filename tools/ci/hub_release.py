#!/usr/bin/env python3
"""The release run's steps around its system jobs (.github/workflows/release.yml, docs/development.md "Packaging", "The release run").

tag [--ref <ref>] [--main <ref>] [--started <commit>]
    The tag the run packs: --ref (default GITHUB_REF) is refs/tags/v<major>.<minor>.<patch>, an annotated tag on a commit that <ref> (default
    refs/remotes/origin/main) holds and that this run was started with (--started, default GITHUB_SHA). Prints version=<version> and
    commit=<40 digits>, the lines of a step's output file. Anything else exits 2.
identity [--file <file>]
    The public values of a released Hub from tools/release-identity.txt, as NAME=value lines for the environment of the steps that follow: the three
    public keys and the vendor's team. A value that is missing exits 2 with a sentence.
engine --out <folder> [--file <file>]
    The engine the Hub is built against, from the repository, the release tag and the commit that engine-release names, with its history and without a
    login; a tag that names another commit exits 1.
files --commit <commit> --version <version> --out <folder> [--source <folder>] <package folder>...
    What the system jobs packed, one folder each with its package.json (tools/ci/hub_package.py release): the same version and commit in every one, each
    file with the size and the SHA-256 its job wrote. Copies the files, and those of --source (tools/ci/release_source.py), into <folder> and writes
    SHA256SUMS beside them. Anything else exits 1.
engines --folder <folder> --out <file>
    The engine packages of the run, a folder for each version: SHA256SUMS into each, the rows of all into <file>, and the line ENGINES=<versions> for the
    steps that follow, the older version first. Without a package it writes and prints nothing.
notes --version <version> --out <file> [--file <file>]
    The release's text: release-notes.md, whose first line is `# JAGE Hub <version>`, without that line.
draft --tag <tag> --files <folder> --title <title> --notes <file> --statement <file> [--target <commit>]
    The draft of a release on GitHub with the files of <folder> and GitHub's statement, made or filled again. --target: the tag does not exist yet and
    GitHub makes it on that commit. A published release with the same files is left alone, one with other files ends the run.
publish --tag <tag> --files <folder> [--beside]
    The draft is public once GitHub holds exactly the files of <folder>, each with its SHA-256. --beside: it does not become the newest release.
--self-test (the ctest tools.hub_release)
"""
import argparse
import contextlib
import hashlib
import io
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

TAG = re.compile(r"refs/tags/v((?:0|[1-9]\d*)\.(?:0|[1-9]\d*)\.(?:0|[1-9]\d*))")
ROOT = pathlib.Path(__file__).resolve().parents[2]
MAIN = "refs/heads/main"
LIST, STATEMENT = "SHA256SUMS", "attestation.json"
SYSTEMS = {"macos": "JAGE-Hub-{v}.dmg", "windows": "JAGE-Hub-Setup-{v}.exe", "linux": "JAGE-Hub-{v}-linux-x86_64.sh"}
PORTABLE = "JAGE-Hub-{v}-linux.tar.xz"  # the second file of Linux: one folder to unpack and start
GLIBC = (2, 31)  # the newest C library a Linux file of a release may ask for: the one of the engine's image (tools/ci/steam-runtime)
IDENTITY = {"hub": ("JAGE_HUB_PUBLIC_KEY", r"[0-9a-f]{64}(,[0-9a-f]{64}){0,2}", "the Hub's public key"),
            "public": ("JAGE_EXPORT_PUBLIC_KEY", r"[0-9a-f]{64}", "the public key of the packages everybody may take"),
            "licensed": ("JAGE_EXPORT_LICENSED_KEY", r"[0-9a-f]{64}", "the public key of the licensed packages"),
            "team": ("JAGE_HUB_APPLE_TEAM_ID", r"[A-Z0-9]{10}", "the team that signs the macOS app")}


class Refused(Exception):
    pass


def git(*args, cwd=None):
    r = subprocess.run(["git", *args], cwd=cwd, capture_output=True, text=True)
    return r.returncode, r.stdout.strip()


def tag(ref, main_ref, started, cwd=None, notes_file=ROOT / "release-notes.md"):
    if ref == MAIN:  # the rehearsal
        head = pathlib.Path(notes_file).read_text(encoding="utf-8").partition("\n")[0]
        named = re.fullmatch(r"# JAGE Hub (\d+\.\d+\.\d+)", head.strip())
        if not named or not re.fullmatch(r"[0-9a-f]{40}", started or ""):
            raise Refused(f"a rehearsal takes its version from the first line of {pathlib.Path(notes_file).name}, which is {head!r}")
        return named.group(1), started
    m = TAG.fullmatch(ref or "")
    if not m:
        raise Refused(f"{ref or 'no ref'} is no release tag refs/tags/v<major>.<minor>.<patch>")
    if git("cat-file", "-t", ref, cwd=cwd) != (0, "tag"):
        raise Refused(f"{ref} is no annotated tag of this checkout")
    code, commit = git("rev-parse", "--verify", ref + "^{commit}", cwd=cwd)
    if code or not re.fullmatch(r"[0-9a-f]{40}", commit):
        raise Refused(f"{ref} names no commit")
    if git("merge-base", "--is-ancestor", commit, main_ref, cwd=cwd)[0]:
        raise Refused(f"the commit {commit[:12]} of {ref} is not on {main_ref}")
    first = git("rev-parse", "--verify", "-q", started + "^{commit}", cwd=cwd)[1] if re.fullmatch(r"[0-9a-f]{40}", started or "") else ""
    if first != commit:
        raise Refused(f"{ref} names the commit {commit[:12]}, and this run was started with {(started or 'none')[:12]}: a version is packed from the commit its run was started with")
    return m.group(1), commit


def identity(file):
    """{name of the CMake variable: value} of the four public values a released Hub is compiled with."""
    values = {}
    for number, line in enumerate(pathlib.Path(file).read_text(encoding="utf-8").splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        words = line.split()
        if len(words) != 2 or words[0] not in IDENTITY or IDENTITY[words[0]][0] in values:
            raise Refused(f"{pathlib.Path(file).name}:{number} is not one of the four values, once each: " + ", ".join(IDENTITY))
        name, form, what = IDENTITY[words[0]]
        if words[1] == "-":
            raise Refused(f"{what} is not in {pathlib.Path(file).name} yet: a release needs it in the line `{words[0]}`")
        if not re.fullmatch(form, words[1]):
            raise Refused(f"{pathlib.Path(file).name}:{number} holds no value for {what}")
        values[name] = words[1].replace(",", ";")
    missing = [what for name, _, what in IDENTITY.values() if name not in values]
    if missing:
        raise Refused(f"{pathlib.Path(file).name} lacks " + ", ".join(missing))
    return values


def engine(file, out):
    """The engine's checkout at its release tag, whose commit is the one the file names."""
    if not pathlib.Path(file).is_file():
        raise Refused("engine-release is not in this tree: only the public Hub names its engine by a release")
    lines = [l for l in pathlib.Path(file).read_text(encoding="utf-8").splitlines() if l.strip() and not l.startswith("#")]
    words = lines[0].split() if len(lines) == 1 else []
    if len(words) != 3 or not re.fullmatch(r"v\d+\.\d+\.\d+", words[1]) or not re.fullmatch(r"[0-9a-f]{40}", words[2]):
        raise Refused("engine-release is not one line of a repository, a release tag and its full commit")
    repository, name, commit = words
    out = pathlib.Path(out)
    if out.exists():
        raise Refused(f"{out} exists already")
    # the engine reads its version from its own tags, so the history comes along, without the contents of old files
    r = subprocess.run(["git", "-c", "advice.detachedHead=false", "clone", "-q", "--filter=blob:none", "--branch", name, repository, str(out)], capture_output=True, text=True)
    if r.returncode:
        raise Refused(f"the engine's release {name} cannot be fetched from {repository}: {r.stderr.strip()[-400:]}")
    if git("rev-parse", "--verify", f"refs/tags/{name}^{{commit}}", cwd=out) != (0, commit) or git("rev-parse", "HEAD", cwd=out) != (0, commit):
        raise Refused(f"the tag {name} of {repository} is another commit than {commit}, which engine-release names")
    return name, commit


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def collect(folders, version, commit, out, lists=None):
    files, seen = [], {}
    out = pathlib.Path(out)
    if out.exists() and any(out.iterdir()):
        raise Refused(f"{out} is not empty")
    out.mkdir(parents=True, exist_ok=True)
    for folder in map(pathlib.Path, folders):
        package = json.loads((folder / "package.json").read_text(encoding="utf-8"))
        system = package.get("system")
        if system not in SYSTEMS or system in seen:
            raise Refused(f"two packages of {system}" if system in seen else f"a package of the system {system} is not part of the run")
        own = package.get("hub_commit") or ""
        if package.get("mode") != "release":
            raise Refused(f"the package of {system} has the mode {package.get('mode')}, not release")
        if not re.fullmatch(r"[0-9a-f]{12,40}", own) or not commit.startswith(own) or package.get("hub_version") != f"{version}+{own}":
            raise Refused(f"the package of {system} is {package.get('hub_version')} of commit {own}, not {version} of {commit[:12]}")
        seen[system] = []
        for key, name in [("download", SYSTEMS[system])] + ([("portable", PORTABLE)] if system == "linux" else []):
            row, name = package.get(key), name.format(v=version)
            if not row:
                raise Refused(f"the package of {system} lacks {name}")
            source = folder / row["file"]
            if source.name != name:
                raise Refused(f"the file of {system} is named {source.name}, not {name}")
            if source.stat().st_size != row["size"] or sha256(source) != row["sha256"]:
                raise Refused(f"{source.name} is not the file its job wrote: its size or SHA-256 differs from package.json")
            shutil.copyfile(source, out / source.name)
            if key == "portable" and not (0,) < tuple(int(n) for n in re.findall(r"\d+", row.get("glibc") or "0")) <= GLIBC:
                raise Refused(f"{source.name} asks for glibc {row.get('glibc')}, a release for {'.'.join(map(str, GLIBC))} at most: it is built in the engine's image")
            seen[system].append({"file": source.name, "size": row["size"], "sha256": row["sha256"]})
    missing = [s for s in SYSTEMS if s not in seen]
    if missing:
        raise Refused("no package of " + ", ".join(missing))
    files = [f for s in SYSTEMS for f in seen[s]]
    for file in sorted(pathlib.Path(lists).iterdir()) if lists else []:
        shutil.copyfile(file, out / file.name)
        files.append({"file": file.name, "size": file.stat().st_size, "sha256": sha256(file)})
    (out / "SHA256SUMS").write_bytes("".join(f"{f['sha256']}  {f['file']}\n" for f in files).encode("utf-8"))
    return files


def engines(folder, out):
    folder, rows = pathlib.Path(folder), []
    versions = sorted((p for p in folder.iterdir() if p.is_dir()), key=lambda p: tuple(map(int, p.name.split(".")))) if folder.is_dir() else []
    for version in versions:
        own = [f"{sha256(p)}  {p.name}\n" for p in sorted(version.iterdir()) if p.name != LIST]
        (version / LIST).write_bytes("".join(own).encode("utf-8"))
        rows += own
    if rows:
        pathlib.Path(out).write_bytes("".join(rows).encode("utf-8"))
        print("ENGINES=" + " ".join(v.name for v in versions))


def notes(file, version):
    text = pathlib.Path(file).read_text(encoding="utf-8")
    head, _, body = text.partition("\n")
    if head.strip() != f"# JAGE Hub {version}":
        raise Refused(f"{pathlib.Path(file).name} begins with {head.strip()!r}, not with `# JAGE Hub {version}`: the text of a release is written before its tag")
    if not body.strip():
        raise Refused(f"{pathlib.Path(file).name} says nothing about {version}")
    return body.strip() + "\n"


def gh(*args):
    r = subprocess.run(["gh", "release", args[0], args[1], "--repo", os.environ.get("GITHUB_REPOSITORY", ""), *map(str, args[2:])], capture_output=True, text=True)
    return r.returncode, r.stdout.strip(), r.stderr.strip()


def told(*args):
    code, _, err = gh(*args)
    if code:
        raise Refused(f"gh release {args[0]} {args[1]} ended with {code}: {err[-600:]}")


def on_github(tag):
    """(whether it is a draft, its files with their SHA-256) of the release of this tag, None when there is none"""
    code, out, err = gh("view", tag, "--json", "isDraft,assets")
    if code and "release not found" in err:
        return None
    if code:
        raise Refused(f"GitHub does not say whether {tag} has a release: {err[-600:]}")
    there = json.loads(out)
    return there["isDraft"], {x["name"]: (x.get("digest") or "no checksum").removeprefix("sha256:") for x in there["assets"]}


def goods(folder):
    return {p.name: sha256(p) for p in sorted(pathlib.Path(folder).iterdir())}


def draft(tag, folder, title, text, statement, target):
    there, made = on_github(tag), goods(folder)
    if there and not there[0]:
        if {n: d for n, d in there[1].items() if n != STATEMENT} != {n: d for n, d in made.items() if n != STATEMENT}:
            raise Refused(f"{tag} is public with other files than this run made, and a public release keeps its files")
        print(f"{title} is public already, with the same files")
        return
    shutil.copyfile(statement, pathlib.Path(folder) / STATEMENT)
    if there is None:
        told("create", tag, "--draft", "--title", title, "--notes-file", text, *(["--target", target] if target else ["--verify-tag"]))
    else:
        told("edit", tag, "--draft", "--title", title, "--notes-file", text)
        for name in there[1]:  # a run that broke off may have left a file this one does not make
            told("delete-asset", tag, name, "--yes")
    told("upload", tag, *sorted(pathlib.Path(folder).iterdir()))
    print(f"the draft of {title} holds {len(goods(folder))} files")


def publish(tag, folder, beside):
    there, made = on_github(tag), goods(folder)
    if there is None:
        raise Refused(f"{tag} has no draft to publish")
    if not there[0]:
        print(f"{tag} is public already")
        return
    if wrong := sorted({name for name, _ in there[1].items() ^ made.items()}):
        raise Refused(f"{tag} stays a draft: what GitHub holds is not what this run made: {', '.join(wrong)}")
    told("edit", tag, "--draft=false", "--tag", tag, f"--latest={'false' if beside else 'true'}")
    there = on_github(tag)
    if there is None or there[0]:
        raise Refused(f"GitHub took the order to publish {tag}, and it is still a draft")
    print(f"{tag} is public")


class FakeGitHub:
    """releases as gh shows them: tag -> [draft, files with their SHA-256, newest]"""

    def __init__(self):
        self.releases, self.cut, self.order = {}, None, []

    def __call__(self, *args):
        what, tag, rest = args[0], args[1], [str(x) for x in args[2:]]
        self.order.append(what)
        if what == "view":
            if tag not in self.releases:
                return 1, "", "release not found"
            is_draft, files, _ = self.releases[tag]
            return 0, json.dumps({"isDraft": is_draft, "assets": [{"name": n, "digest": "sha256:" + d} for n, d in files.items()]}), ""
        if what == "create":
            self.releases[tag] = [True, {}, False]
        elif what == "delete-asset":
            del self.releases[tag][1][rest[0]]
        elif what == "upload":
            for n, file in enumerate(rest):
                if self.cut == n:
                    return 1, "", "the connection broke"
                self.releases[tag][1][pathlib.Path(file).name] = sha256(file)
        elif "--draft=false" in rest:
            self.releases[tag][0], self.releases[tag][2] = False, "--latest=true" in rest
        return 0, "", ""


def test_github(tmp, expect, refused):
    """a run that breaks off changes nothing public, and the next one finishes it"""
    global gh
    real, gh = gh, FakeGitHub()
    try:
        folder, statement, text = tmp / "gh-files", tmp / "gh-statement", tmp / "gh-notes"
        folder.mkdir()
        statement.write_text("signed")
        text.write_text("text")
        for name in ("a.json", "b.dmg", "c.exe"):
            (folder / name).write_text(name)
        refused(lambda: publish("v1", folder, False), "no draft", "nothing is published without a draft")
        gh.cut = 2
        refused(lambda: draft("v1", folder, "One", text, statement, None), "the connection broke", "an upload that breaks off")
        refused(lambda: publish("v1", folder, False), "stays a draft", "a half upload is never published")
        expect(gh.releases["v1"][0], "what a broken upload leaves is a draft")
        gh.cut = None
        gh.releases["v1"][1]["old.bin"] = "0"
        draft("v1", folder, "One", text, statement, None)
        publish("v1", folder, False)
        expect(gh.releases["v1"] == [False, goods(folder), True], "the next run fills the same draft, drops what it does not make and publishes it as the newest")
        gh.order.clear()
        statement.write_text("signed again")
        draft("v1", folder, "One", text, statement, None)
        publish("v1", folder, False)
        expect(set(gh.order) == {"view"}, "a public release with the same files is left alone")
        (folder / "b.dmg").write_text("other")
        refused(lambda: draft("v1", folder, "One", text, statement, None), "keeps its files", "a public release never gets other files")
        for version in ("0.10.0", "0.9.0"):
            (tmp / "gh-engines" / version).mkdir(parents=True)
            (tmp / "gh-engines" / version / "a.jageexport").write_text(version)
        with contextlib.redirect_stdout(io.StringIO()) as said:
            engines(tmp / "gh-engines", tmp / "gh-sums")
        rows = (tmp / "gh-sums").read_text().splitlines()
        expect(said.getvalue() == "ENGINES=0.9.0 0.10.0\n" and len(rows) == 2 and (tmp / "gh-engines/0.9.0" / LIST).read_text() == rows[0] + "\n", "the engines of a run, the older one first, each with its checksums")
        with contextlib.redirect_stdout(io.StringIO()) as said:
            engines(tmp / "nowhere", tmp / "no-sums")
        expect(not said.getvalue() and not (tmp / "no-sums").exists(), "a run without an engine names none")
        draft("engine-1", folder, "Engine", text, statement, "c" * 40)
        publish("engine-1", folder, True)
        expect(gh.releases["engine-1"][::2] == [False, False], "the engine packages never become the newest release")
    finally:
        gh = real


def first_job(workflow, checkout, ref, started, output):
    """Runs the commands of the workflow's job `tag` in a checkout: (exit code, the step's output values, what was printed)."""
    lines = workflow[workflow.index("\n  tag:\n") + 1:workflow.index("\n  linux:\n")].splitlines()
    commands, at = [], 0
    while at < len(lines):
        line = lines[at]
        at += 1
        if line.startswith("        run: |"):
            commands.append("")
            while at < len(lines) and lines[at].startswith("          "):
                commands[-1] += lines[at][10:] + "\n"
                at += 1
        elif line.startswith("        run: "):
            commands.append(line[13:])
    values, printed = {}, ""
    output.write_text("")
    for command in commands:
        env = dict(os.environ, GITHUB_REF=ref, GITHUB_SHA=started, GITHUB_OUTPUT=str(output), VERSION=values.get("version", ""), COMMIT=values.get("commit", ""))
        r = subprocess.run(["bash", "-e", "-o", "pipefail", "-c", command], cwd=checkout, env=env, capture_output=True, text=True)
        printed += r.stdout + r.stderr
        if r.returncode:
            return r.returncode, values, printed
        values = dict(line.split("=", 1) for line in output.read_text().splitlines())
    return (0 if len(commands) == 2 else 99), values, printed


@contextlib.contextmanager
def isolated_git(home):
    """git without the caller's GIT_ variables and configuration, as the engine's tools/ci/test_git.py has it"""
    saved = dict(os.environ)
    for name in [n for n in os.environ if n.upper().startswith("GIT_")]:
        del os.environ[name]
    config = home / ".gitconfig"
    config.write_text("[maintenance]\n\tauto = false\n[gc]\n\tauto = 0\n", encoding="utf-8")
    os.environ.update(HOME=str(home), GIT_CONFIG_GLOBAL=str(config), GIT_CONFIG_NOSYSTEM="1")
    try:
        yield
    finally:
        os.environ.clear()
        os.environ.update(saved)


def self_test():
    failures = []

    def expect(ok, what):
        print(("ok   " if ok else "FAIL ") + what)
        if not ok:
            failures.append(what)

    def refused(call, word, what):
        try:
            call()
            expect(False, what + " (passed)")
        except Refused as e:
            expect(word in str(e), f"{what}: {e}")

    with tempfile.TemporaryDirectory(prefix="hub-release-") as tmp, isolated_git(pathlib.Path(tmp)):
        tmp = pathlib.Path(tmp)
        repo = tmp / "repo"
        repo.mkdir()
        env = ["-c", "user.name=test", "-c", "user.email=test@example.test", "-c", "init.defaultBranch=main", "-c", "tag.gpgSign=false", "-c", "commit.gpgSign=false", "-c", "core.hooksPath=/dev/null"]

        def do(*args, cwd=repo):
            code, out = git(*env, *args, cwd=cwd)
            expect(code == 0, "git " + " ".join(args)[:60]) if code else None
            return out

        do("init", "-q")
        do("commit", "-q", "--allow-empty", "-m", "one")
        one = do("rev-parse", "HEAD")
        do("tag", "-a", "v1.2.3", "-m", "v1.2.3")
        do("tag", "v1.2.4")
        do("tag", "-a", "v1.2.5-rc.1", "-m", "x")
        do("checkout", "-q", "-b", "side")
        do("commit", "-q", "--allow-empty", "-m", "two")
        two = do("rev-parse", "HEAD")
        do("tag", "-a", "v2.0.0", "-m", "v2.0.0")
        main_ref = "refs/heads/main"
        for started in (one, do("rev-parse", "refs/tags/v1.2.3")):
            expect(tag("refs/tags/v1.2.3", main_ref, started, repo) == ("1.2.3", one), "an annotated tag on main answers its version and commit")
        refused(lambda: tag("refs/tags/v1.2.4", main_ref, one, repo), "no annotated tag", "a tag without a message of its own")
        refused(lambda: tag("refs/tags/v2.0.0", main_ref, two, repo), "is not on", "a tag on a commit main does not hold")
        for ref in ("refs/tags/v1.2.5-rc.1", "refs/tags/v01.2.3", "refs/heads/other", "refs/tags/v1.2", "refs/tags/v1.2.3\n", "", None):
            refused(lambda ref=ref: tag(ref, main_ref, one, repo), "is no release tag", f"the ref {ref!r}")
        said = tmp / "rehearsal.md"
        said.write_text("# JAGE Hub 1.3.0\n\nText.\n")
        expect(tag(MAIN, main_ref, one, repo, said) == ("1.3.0", one), "a rehearsal on main has the version of the text")
        said.write_text("# JAGE Hub\n")
        refused(lambda: tag(MAIN, main_ref, one, repo, said), "a rehearsal takes its version", "a rehearsal without a version")
        do("checkout", "-q", "main")
        do("commit", "-q", "--allow-empty", "-m", "three")
        was = do("rev-parse", "refs/tags/v1.2.3")
        do("tag", "-f", "-a", "v1.2.3", "-m", "again")
        for started, what in ((one, "a tag that names another commit than at the run's start"), (was, "the same with the tag's own object"), ("d" * 40, "a commit this checkout lacks"),
                              ("main", "a branch in the place of the commit"), ("", "no commit"), (None, "no value")):
            refused(lambda started=started: tag("refs/tags/v1.2.3", main_ref, started, repo), "was started with", what)
        do("tag", "-f", "-a", "v1.2.3", "-m", "v1.2.3", one)

        commit = "c0ffee" * 6 + "abcd"

        # the engine by its release tag
        pin = tmp / "engine-release"
        for text, word, what in ((f"{repo} v1.2.3 {one}\n", None, "the release tag and its commit"), (f"{repo} v1.2.3 {'d' * 40}\n", "another commit", "a tag of another commit"),
                                 (f"{repo} v9.9.9 {one}\n", "cannot be fetched", "a tag that is not there"), (f"{repo} main {one}\n", "is not one line", "a branch"), ("", "is not one line", "an empty file")):
            pin.write_text("# the engine\n" + text)
            target = tmp / ("engine-" + str(len(list(tmp.iterdir()))))
            if word is None:
                expect(engine(pin, target) == ("v1.2.3", one) and (target / ".git").is_dir(), "the engine at " + what)
            else:
                refused(lambda: engine(pin, target), word, "the engine at " + what)
        refused(lambda: engine(tmp / "none", tmp / "engine-none"), "is not in this tree", "a tree without engine-release")

        # the public values
        values = tmp / "release-identity.txt"
        lines = {"hub": "a" * 64, "public": "b" * 64, "licensed": "c" * 64, "team": "ABCDE12345"}
        write = lambda **changes: values.write_text("# values\n" + "".join(f"{k} {v}\n" for k, v in {**lines, **changes}.items() if v is not None))
        write()
        expect(identity(values) == {"JAGE_HUB_PUBLIC_KEY": "a" * 64, "JAGE_EXPORT_PUBLIC_KEY": "b" * 64, "JAGE_EXPORT_LICENSED_KEY": "c" * 64, "JAGE_HUB_APPLE_TEAM_ID": "ABCDE12345"}, "the four public values")
        for changes, word, what in (({"public": "-"}, "is not in release-identity.txt yet", "a key that nobody named yet"), ({"public": None}, "lacks the public key", "a missing line"),
                                    ({"hub": "a" * 63}, "holds no value", "a short key"), ({"other": "x"}, "not one of the four", "a line of another name")):
            write(**changes)
            refused(lambda: identity(values), word, what)
        own = pathlib.Path(__file__).resolve().parents[1] / "release-identity.txt"
        try:
            identity(own)
        except Refused as e:
            expect("yet" in str(e), f"release-identity.txt of this tree: {e}")

        def package(system, **changes):
            folder = tmp / f"package-{system}-{len(list(tmp.iterdir()))}"
            (folder / "download").mkdir(parents=True)
            name = "download/" + changes.pop("name", SYSTEMS[system].format(v="1.2.3"))
            (folder / name).write_bytes(name.encode() * 100)
            other = "download/" + PORTABLE.format(v="1.2.3")
            (folder / other).write_bytes(b"folder")
            p = {"format": "jage-hub-package", "version": 2, "system": system, "mode": "release", "hub_version": "1.2.3+" + commit[:12], "hub_commit": commit[:12],
                 "download": {"file": name, "size": (folder / name).stat().st_size, "sha256": sha256(folder / name)},
                 "portable": {"file": other, "size": 6, "sha256": sha256(folder / other), "glibc": "2.31"} if system == "linux" else None}
            p.update(changes)
            (folder / "package.json").write_text(json.dumps(p))
            return folder

        good = [package(s) for s in ("linux", "macos", "windows")]
        out = tmp / "out"
        files = collect(good, "1.2.3", commit, out)
        expect([f["file"] for f in files] == ["JAGE-Hub-1.2.3.dmg", "JAGE-Hub-Setup-1.2.3.exe", "JAGE-Hub-1.2.3-linux-x86_64.sh", "JAGE-Hub-1.2.3-linux.tar.xz"], "one file for each system, two for Linux")
        expect((out / "SHA256SUMS").read_text() == "".join(f"{sha256(out / f['file'])}  {f['file']}\n" for f in files) and len(list(out.iterdir())) == 5, "SHA256SUMS is what sha256sum -c reads, of the files beside it")
        n = iter(range(100))
        fresh = lambda: tmp / f"out-{next(n)}"
        refused(lambda: collect(good, "1.2.3", commit, out), "is not empty", "a folder that holds files")
        refused(lambda: collect(good[:2], "1.2.3", commit, fresh()), "no package of windows", "a run without one system")
        refused(lambda: collect(good + good[:1], "1.2.3", commit, fresh()), "two packages of linux", "one system twice")
        refused(lambda: collect(good, "1.2.4", commit, fresh()), "not 1.2.4", "another version")
        refused(lambda: collect(good, "1.2.3", "d" * 40, fresh()), "of commit", "another commit")
        refused(lambda: collect(good[1:] + [package("linux", mode="dry-run")], "1.2.3", commit, fresh()), "not release", "a dry run")
        refused(lambda: collect(good[1:] + [package("linux", name="JAGE-Hub.sh")], "1.2.3", commit, fresh()), "is named JAGE-Hub.sh", "a file of another name")
        refused(lambda: collect(good[1:] + [package("linux", portable=None)], "1.2.3", commit, fresh()), "lacks JAGE-Hub-1.2.3-linux.tar.xz", "a Linux package without its folder")
        for floor in ("2.38", "", "2.31.1"):
            newer = package("linux")
            row = json.loads((newer / "package.json").read_text())
            row["portable"]["glibc"] = floor
            (newer / "package.json").write_text(json.dumps(row))
            refused(lambda: collect(good[1:] + [newer], "1.2.3", commit, fresh()), "asks for glibc", f"a Linux folder built for glibc {floor!r}")
        damaged = package("linux")
        (damaged / "download" / "JAGE-Hub-1.2.3-linux-x86_64.sh").write_bytes(b"other")
        refused(lambda: collect(good[1:] + [damaged], "1.2.3", commit, fresh()), "size or SHA-256 differs", "a file that changed on its way")

        # the first job of the workflow, its commands as they stand there, in a checkout as GitHub makes it
        workflow = ROOT / ".github" / "workflows" / "release.yml"
        if os.name == "posix" and shutil.which("bash") and workflow.is_file():
            halves = {"hub": os.urandom(32).hex(), "public": os.urandom(32).hex(), "licensed": os.urandom(32).hex(), "team": "ABCDE12345"}
            for what, given, title, ref, word in (("a release tag", halves, "1.2.3", "refs/tags/v1.2.3", None), ("a public key nobody named", {**halves, "public": "-"}, "1.2.3", "refs/tags/v1.2.3", "yet: a release needs it"),
                                                  ("the text of another version", halves, "1.2.2", "refs/tags/v1.2.3", "written before its tag"), ("a branch", halves, "1.2.3", "refs/heads/other", "no release tag"), ("a rehearsal on main", halves, "1.2.3", "refs/heads/main", None),
                                                  ("a tag moved since the run began", halves, "1.2.3", "refs/tags/v1.2.3", "was started with")):
                base = tmp / f"job-{len(list(tmp.iterdir()))}"
                source, checkout = base / "source", base / "checkout"
                (source / "tools" / "ci").mkdir(parents=True)
                shutil.copyfile(__file__, source / "tools" / "ci" / "hub_release.py")
                (source / "tools" / "release-identity.txt").write_text("".join(f"{k} {v}\n" for k, v in given.items()))
                (source / "release-notes.md").write_text(f"# JAGE Hub {title}\n\nThe first one.\n")
                do("init", "-q", "-b", "main", cwd=source)
                do("add", ".", cwd=source)
                do("commit", "-q", "-m", "one", cwd=source)
                started = do("rev-parse", "HEAD", cwd=source)
                if "moved" in what:
                    do("commit", "-q", "--allow-empty", "-m", "two", cwd=source)
                do("tag", "-a", "v1.2.3", "-m", "1.2.3", cwd=source)
                do("clone", "-q", str(source), str(checkout), cwd=base)
                code, output, printed = first_job(workflow.read_text(encoding="utf-8"), checkout, ref, started, base / "output")
                if word is None:
                    expect(code == 0 and output == {"version": "1.2.3", "commit": do("rev-parse", "HEAD", cwd=source)}, f"the workflow's first job passes {what}: {printed[-300:]}")
                    expect(all(halves[k] in printed for k in ("hub", "public", "licensed")), "and shows the public values it found")
                else:
                    expect(code != 0 and word in printed, f"the workflow's first job stops at {what}: {printed[-200:]}")

        # the text of the release
        said = tmp / "release-notes.md"
        said.write_text("# JAGE Hub 1.2.3\n\nThe first one.\n")
        lists = fresh()
        pathlib.Path(lists).mkdir()
        (pathlib.Path(lists) / "hub.json").write_text("{}")
        both = fresh()
        expect(collect(good, "1.2.3", commit, both, lists)[-1]["file"] == "hub.json" and "  hub.json\n" in (pathlib.Path(both) / LIST).read_text(), "the lists go out with their checksums")
        expect(notes(said, "1.2.3") == "The first one.\n", "the text without its first line")
        test_github(pathlib.Path(tmp), expect, refused)
        refused(lambda: notes(said, "1.2.4"), "written before its tag", "the text of another version")
        said.write_text("# JAGE Hub 1.2.3\n\n")
        refused(lambda: notes(said, "1.2.3"), "says nothing", "an empty text")
    print(f"hub_release self-test: {len(failures)} failure(s)")
    return 1 if failures else 0


def main(argv):
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = p.add_subparsers(dest="command", required=True)
    t = sub.add_parser("tag")
    t.add_argument("--ref", default=os.environ.get("GITHUB_REF"))
    t.add_argument("--main", default="refs/remotes/origin/main")
    t.add_argument("--started", default=os.environ.get("GITHUB_SHA"))
    i = sub.add_parser("identity")
    i.add_argument("--file", default=str(ROOT / "tools" / "release-identity.txt"))
    e = sub.add_parser("engine")
    e.add_argument("--out", required=True)
    e.add_argument("--file", default=str(ROOT / "engine-release"))
    f = sub.add_parser("files")
    f.add_argument("--commit", required=True)
    f.add_argument("--version", required=True)
    f.add_argument("--out", required=True)
    f.add_argument("--source")
    f.add_argument("folders", nargs="+")
    x = sub.add_parser("engines")
    x.add_argument("--folder", required=True)
    x.add_argument("--out", required=True)
    n = sub.add_parser("notes")
    n.add_argument("--version", required=True)
    n.add_argument("--out")
    n.add_argument("--file", default=str(ROOT / "release-notes.md"))
    d, u = sub.add_parser("draft"), sub.add_parser("publish")
    for c in (d, u):
        c.add_argument("--tag", required=True)
        c.add_argument("--files", required=True)
    for name in ("--title", "--notes", "--statement"):
        d.add_argument(name, required=True)
    d.add_argument("--target")
    u.add_argument("--beside", action="store_true")
    if argv[:1] == ["--self-test"]:
        return self_test()
    a = p.parse_args(argv)
    try:
        if a.command == "tag":
            print("version={}\ncommit={}".format(*tag(a.ref, a.main, a.started)))
        elif a.command == "identity":
            print("\n".join(f"{k}={v}" for k, v in identity(a.file).items()))
        elif a.command == "engine":
            print("the engine {} of commit {}".format(*engine(a.file, a.out)))
        elif a.command == "files":
            for row in collect(a.folders, a.version, a.commit, a.out, a.source):
                print(f"{row['file']}  {row['size']} bytes  sha256 {row['sha256']}")
        elif a.command == "engines":
            engines(a.folder, a.out)
        elif a.command == "draft":
            draft(a.tag, a.files, a.title, a.notes, a.statement, a.target)
        elif a.command == "publish":
            publish(a.tag, a.files, a.beside)
        else:
            text = notes(a.file, a.version)
            if a.out:
                pathlib.Path(a.out).write_bytes(text.encode("utf-8"))
            print(f"the text of JAGE Hub {a.version}: {len(text.split())} words")
    except Refused as e:
        print(f"hub_release: {e}", file=sys.stderr)
        return 2 if a.command in ("tag", "identity") else 1
    except (OSError, ValueError, KeyError) as e:
        print(f"hub_release: a package that cannot be read: {type(e).__name__} {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

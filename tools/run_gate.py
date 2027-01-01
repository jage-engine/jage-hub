#!/usr/bin/env python3
"""Runs one of the engine's gates on the Hub's own sources: `run_gate.py --engine <engine dir> --root <hub tree> [--mirror] -- <gate script> <args>` (docs/development.md "Tests").
In the arguments {root} is the checked tree and {paths} the Hub's own files and folders, so a gate that takes paths reads nothing else and --mirror
copies them into a scratch tree for a gate that takes only a root. Left out: the engine folder, a build tree, a nested checkout and the tool folders."""
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

SKIP_NAMES = {".git", "cache", ".claude", "node_modules", "__pycache__", ".DS_Store"}


def own_paths(root, engine):
    root, engine = pathlib.Path(root).resolve(), pathlib.Path(engine).resolve()
    found = []

    def walk(folder):
        for child in sorted(folder.iterdir()):
            real = child.resolve()
            if child.name in SKIP_NAMES or real == engine or (folder == root and child.name == "build"):
                continue
            if child.is_dir() and ((child / ".git").exists() or (child / "cmake" / "JageWarnings.cmake").exists()):
                continue
            if child.is_dir() and engine.is_relative_to(real):
                walk(child)
            else:
                found.append(child.relative_to(root).as_posix())

    walk(root)
    return found


def mirror(root, paths, target):
    def link_or_copy(src, dst):
        try:
            os.link(src, dst)
        except OSError:
            shutil.copy2(src, dst)

    for rel in paths:
        src, dst = pathlib.Path(root) / rel, pathlib.Path(target) / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        if src.is_dir():
            shutil.copytree(src, dst, copy_function=link_or_copy, ignore=shutil.ignore_patterns(*SKIP_NAMES))
        else:
            link_or_copy(src, dst)


def run(engine, root, use_mirror, command):
    paths = own_paths(root, engine)
    if not paths:
        print("run_gate: the Hub tree holds no sources of its own", file=sys.stderr)
        return 2
    with tempfile.TemporaryDirectory(prefix="hub-gate-") as scratch:
        tree = pathlib.Path(root).resolve()
        if use_mirror:
            mirror(tree, paths, scratch)
            tree = pathlib.Path(scratch)
        args = []
        for a in command[1:]:
            args.extend(paths if a == "{paths}" else [a.replace("{root}", str(tree))])
        return subprocess.run([sys.executable, command[0]] + args, cwd=tree).returncode


def main():
    argv = sys.argv[1:]
    if "--" not in argv:
        print(__doc__, file=sys.stderr)
        return 2
    head, command = argv[:argv.index("--")], argv[argv.index("--") + 1:]
    options = {}
    for i, a in enumerate(head):
        if a in ("--engine", "--root"):
            options[a] = head[i + 1]
    if "--engine" not in options or "--root" not in options or not command:
        print(__doc__, file=sys.stderr)
        return 2
    return run(options["--engine"], options["--root"], "--mirror" in head, command)


if __name__ == "__main__":
    sys.exit(main())

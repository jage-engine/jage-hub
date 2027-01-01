#!/usr/bin/env python3
"""hub.asset_licences: every binary file of this repository has its row in docs/licensing/assets.tsv, with the file's git blob, its licence and its source,
by the rules of the engine's gate asset_licences.py. Usage: check_asset_licences.py --engine <engine dir> --root <hub tree>"""
import argparse
import pathlib
import subprocess
import sys

DRAFTS = "design/"  # drawings no build and no package reads


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--engine", required=True)
    p.add_argument("--root", required=True)
    a = p.parse_args()
    sys.path.insert(0, str(pathlib.Path(a.engine).resolve() / "tools" / "gates"))
    import asset_licences as gate

    def git(folder, *args, data=None):
        return subprocess.run(["git", *args], cwd=folder, input=data, stdout=subprocess.PIPE, check=True).stdout

    entries = {}
    for row in git(a.root, "ls-files", "-s", "-z").decode("utf-8").split("\0")[:-1]:
        fields, path = row.split("\t", 1)
        if not path.startswith(DRAFTS):
            entries[path] = fields.split()[1]
    if gate.TABLE not in entries:
        print(f"{gate.TABLE} is missing")
        return 1
    read = lambda blobs: gate.contents(git, a.root, blobs)
    assets = gate.inventory(entries, read)
    bad, blocked = gate.check(assets, entries, read([entries[gate.TABLE]])[entries[gate.TABLE]])
    for problem in bad + blocked:
        print(problem)
    print(f"asset licences: {len(assets)} assets, {len(bad)} findings, {len(blocked)} without a release grant")
    return int(bool(bad or blocked))


if __name__ == "__main__":
    sys.exit(main())

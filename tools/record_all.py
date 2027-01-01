#!/usr/bin/env python3
"""Records in one go everything the Hub's tests read from an engine and from the Hub (docs/development.md "Contract recordings"):

  record_all.py <jage> <jage-hub>

<jage> is the program of an engine's build tree with the targets jage, jage_standin_adb and jage_manual_html built, <jage-hub> a built Hub. It writes
  tests/contract/recorded/<major>.<minor>/ and hub/src/first_versions.inc   (record_contract.py <jage>)
  tests/contract/hub/                                                       (record_contract.py --hub-side <jage-hub>)
  tests/contract/engine_pin_cases.json                                      (the engine's case file, copied)
and names each file that changed. The folders of other contract numbers stay as they are: only an engine of that number answers for them.
Both programs, the engine's targets and its case file are checked before the first file is written."""
import json
import pathlib
import subprocess
import sys

import record_contract

hub_root = pathlib.Path(__file__).resolve().parents[1]
contract = hub_root / "tests" / "contract"
CASES = pathlib.Path("engine/core/tests/engine_pin_cases.json")


def fail(text):
    print(f"record_all: {text}")
    sys.exit(1)


def answer(program, *args, hint=""):
    p = subprocess.run([str(program), *args], capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=300)
    if p.returncode != 0:
        fail(f"{program} {' '.join(args)} exits {p.returncode}: {(p.stdout + p.stderr).strip()[-400:]}{hint}")
    try:
        return json.loads(p.stdout)
    except ValueError:
        fail(f"{program} {' '.join(args)} prints no JSON: {p.stdout.strip()[:200]}")


def engine_checkout(jage):
    for folder in jage.parents:
        if (folder / "cmake" / "JageWarnings.cmake").is_file():
            return folder
    fail(f"{jage} lies in no build tree of an engine checkout: the module runs read their pins in one only")


def contents():
    files = [f for f in contract.rglob("*") if f.is_file()] + [hub_root / "hub" / "src" / "first_versions.inc"]
    return {f: f.read_bytes() for f in files if f.is_file()}


def main():
    if len(sys.argv) != 3 or sys.argv[1].startswith("-"):
        print(__doc__)
        return 2
    jage, hub = (pathlib.Path(a).resolve() for a in sys.argv[1:])
    for program in (jage, hub):
        if not program.is_file():
            fail(f"{program} is missing: build it first")
    cases = engine_checkout(jage) / CASES
    if not cases.is_file():
        fail(f"{cases} is missing")
    if record_contract.standin_adb(jage) is None:
        fail(f"the build tree of {jage} holds no jage_standin_adb: build its target first")
    number = answer(jage, "contract", "--json")["contract"]
    answer(jage, "manual", "list", "--json", hint="; build its target jage_manual_html first")
    answer(hub, "--hub-side")

    before = contents()
    record_contract.record(["record_contract.py", str(jage)])
    record_contract.hub_side(["--hub-side", str(hub), "--out", str(contract / "hub")])
    (contract / "engine_pin_cases.json").write_bytes(cases.read_bytes())
    after = contents()
    changed = sorted(f for f in before.keys() | after.keys() if before.get(f) != after.get(f))
    for f in changed:
        print(f"record_all: {'new' if f not in before else 'gone' if f not in after else 'changed'} {f.relative_to(hub_root).as_posix()}")
    print(f"record_all: contract {number['major']}.{number['minor']}, {len(changed)} files differ; build the Hub again and run its tests")
    return 0


if __name__ == "__main__":
    sys.exit(main())

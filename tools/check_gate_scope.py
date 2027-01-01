#!/usr/bin/env python3
"""Self-test of tools/run_gate.py: `check_gate_scope.py <engine dir>`. An engine-like folder inside a Hub-like tree, with and without its own .git,
never reaches style_lint, console_terms or check_references, and the same violation in the Hub's own folder still fails."""
import os
import pathlib
import subprocess
import sys
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
EM_DASH = chr(0x2014)
CONSOLE_MAKER = "Nin" + "tendo"
COMMENT_BLOCK = "// one\n// two\n// three\nint main() { return 0; }\n"


def write(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")


def gate(engine, tree, mirror, script, *args):
    command = [sys.executable, str(HERE / "run_gate.py"), "--engine", str(engine), "--root", str(tree)] + (["--mirror"] if mirror else []) + ["--", str(script)] + list(args)
    return subprocess.run(command, capture_output=True, text=True)


def main():
    if len(sys.argv) != 2:
        print(__doc__, file=sys.stderr)
        return 2
    engine = pathlib.Path(sys.argv[1]).resolve()
    gates = engine / "tools" / "gates"
    refs = engine / "tools" / "ci" / "check_references.py"
    failures = []
    with tempfile.TemporaryDirectory(prefix="hub-scope-") as scratch:
        for git_marker in (True, False):
            tree = pathlib.Path(scratch) / ("with-git" if git_marker else "without-git")
            write(tree / "hub" / "src" / "clean.cpp", "int clean() { return 0; }\n")
            write(tree / "tests" / "ref" / "x.rgba", "")
            groups = tree / "tools" / "groups.json"
            write(groups, '[{"dir": "tests/ref", "ext": ".rgba", "tests": ["hub.window"], "shared": {"x": "drawn on Metal, compared inside two levels on Direct3D 12"}}]\n')
            for rel, text in (("engine/engine/ar/tests/test_ar.cpp", COMMENT_BLOCK), ("engine/tools/fuzz/fuzz.hpp", COMMENT_BLOCK),
                              ("engine/docs/note.md", "a " + EM_DASH + " b\n"), ("engine/docs/maker.md", CONSOLE_MAKER + "\n"),
                              ("engine/engine/ar/tests/ref/stray.rgba", "")):
                write(tree / rel, text)
            if git_marker:
                (tree / "engine" / ".git").mkdir()
            label = "engine with .git" if git_marker else "engine without .git"
            checks = [("style_lint", False, gates / "style_lint.py", "--root", "{root}", "{paths}"),
                      ("console_terms", False, gates / "console_terms.py", "--root", "{root}", "{paths}"),
                      ("references", True, refs, "--groups", str(groups), "{root}")]
            for name, mirror, script, *args in checks:
                done = gate(tree / "engine", tree, mirror, script, *args)
                if done.returncode != 0:
                    failures.append(f"{label}: {name} reads the engine folder:\n{done.stdout}{done.stderr}")
            write(tree / "hub" / "note.md", "a " + EM_DASH + " b\n")
            done = gate(tree / "engine", tree, False, gates / "style_lint.py", "--root", "{root}", "{paths}")
            if done.returncode == 0 or "hub/note.md" not in done.stdout:
                failures.append(f"{label}: style_lint misses a violation in hub/:\n{done.stdout}{done.stderr}")
            os.remove(tree / "hub" / "note.md")
            write(tree / "hub" / "maker.md", CONSOLE_MAKER + "\n")
            done = gate(tree / "engine", tree, False, gates / "console_terms.py", "--root", "{root}", "{paths}")
            if done.returncode == 0 or "hub/maker.md" not in done.stdout:
                failures.append(f"{label}: console_terms misses a violation in hub/:\n{done.stdout}{done.stderr}")
            os.remove(tree / "hub" / "maker.md")
            write(tree / "tests" / "ref" / "stray.rgba", "")
            done = gate(tree / "engine", tree, True, refs, "--groups", str(groups), "{root}")
            if done.returncode == 0:
                failures.append(f"{label}: references misses an ungrouped reference file in tests/ref:\n{done.stdout}{done.stderr}")
    if failures:
        print("\n".join(failures))
        return 1
    print("gate scope: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())

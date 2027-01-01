#!/usr/bin/env python3
"""hub.native_ui: JAGE Hub is a native app on the engine's toolkit, never a web view.

Checks, exit 1 with one line per finding:
  - the libraries on the link line of each named program in build.ninja are exactly the set tools/native_ui_links.json lists for this
    system (the engine targets of docs/development.md "The program" and the dependencies they bring), and none is a web view library; an
    engine whose toolkit plays interface sounds brings jage_audio and with it exactly the set `with_jage_audio`;
  - the libraries and frameworks each built program loads, read with the system's tool (otool -L, readelf -d, dumpbin /dependents),
    name no web view framework or library (WebKit, JavaScriptCore, WebView2, CEF, Electron);
  - the data folder holds no .html and no .js file.
Usage: check_native_ui.py --ninja <build.ninja> --system <macos|windows|linux> --data <share/jage-hub> --program <relative output> <file>...
"""
import json
import pathlib
import re
import shutil
import subprocess
import sys

WEB = re.compile(r"webkit|javascriptcore|webview2|libcef|chromium embedded|electron|\bcef\b", re.I)
LINKS = pathlib.Path(__file__).resolve().parent / "native_ui_links.json"


def link_line(ninja_text, output):
    """The LINK_LIBRARIES and LINK_PATH of the build statement whose outputs hold `output`, as one string."""
    lines = ninja_text.splitlines()
    for i, line in enumerate(lines):
        if not line.startswith("build "):
            continue
        head = re.split(r"(?<!\$):", line[len("build "):], maxsplit=1)[0]
        outputs = head.replace("$ ", "\0").split()
        outputs = [o.replace("\0", " ").replace("$:", ":").replace("\\", "/").lower() for o in outputs]
        wanted = output.replace("\\", "/").lower()
        if not any(o == wanted or o.endswith("/" + wanted) for o in outputs):
            continue
        text = []
        for var in lines[i + 1:]:
            if not var.startswith("  "):
                break
            name, _, value = var.strip().partition(" = ")
            if name in ("LINK_LIBRARIES", "LINK_PATH", "LINK_FLAGS"):
                text.append(value)
        return " ".join(text)
    return None


def libraries(line):
    """The static libraries a link line names, by target name: libjage_ui.a and jage_ui.lib give jage_ui."""
    out = set()
    for token in re.split(r"\s+", line.replace("$ ", " ")):
        name = pathlib.PurePosixPath(token.strip('"').replace("\\", "/")).name
        m = re.fullmatch(r"(?:lib)?(.+)\.(?:a|lib)", name)
        if m and not name.lower() in {"kernel32.lib", "user32.lib", "gdi32.lib", "winspool.lib", "shell32.lib", "ole32.lib", "oleaut32.lib", "uuid.lib", "comdlg32.lib", "advapi32.lib"}:
            out.add(m.group(1))
    return out


def loaded(program, system):
    """What the program loads, as the system's own tool lists it; None when the tool is missing."""
    if system == "macos":
        cmd = ["otool", "-L", program]
    elif system == "linux":
        cmd = ["readelf", "-d", program]
    else:
        tool = shutil.which("dumpbin")
        cmd = [tool, "/dependents", program] if tool else None
        if cmd is None and shutil.which("llvm-readobj"):
            cmd = [shutil.which("llvm-readobj"), "--coff-imports", program]
    if cmd is None or shutil.which(cmd[0]) is None and not pathlib.Path(cmd[0]).exists():
        return None
    return subprocess.run(cmd, capture_output=True, text=True).stdout


def main(argv):
    args = {"--program": []}
    i = 0
    while i < len(argv):
        if argv[i] == "--program":
            args["--program"].append((argv[i + 1], argv[i + 2]))
            i += 3
        else:
            args[argv[i]] = argv[i + 1]
            i += 2
    system = args["--system"]
    links = json.loads(LINKS.read_text(encoding="utf-8"))
    sounds = links["with_jage_audio"]
    ninja = pathlib.Path(args["--ninja"]).read_text(encoding="utf-8", errors="replace")
    findings = []
    for output, file in args["--program"]:
        line = link_line(ninja, output)
        if line is None:
            near = [ln[:160] for ln in ninja.splitlines() if ln.startswith("build ") and pathlib.PurePath(output).name.lower() in ln.lower()][:3]
            findings.append(f"{output}: no link statement in {args['--ninja']} (build lines naming it: {near})")
            continue
        libs = libraries(line)
        expected = set(links[system])
        if "jage_audio" in libs:
            expected |= {*sounds["every"], *sounds.get(system, [])}
        for lib in sorted(libs - expected):
            findings.append(f"{output}: links {lib}, which is not in the Hub's link set ({LINKS.name}, {system})")
        for lib in sorted(expected - libs):
            findings.append(f"{output}: does not link {lib} of the Hub's link set ({LINKS.name}, {system})")
        for lib in sorted(libs):
            if WEB.search(lib):
                findings.append(f"{output}: links the web view library {lib}")
        text = loaded(file, system)
        if text is None:
            findings.append(f"{file}: the system's tool that lists what a program loads is not here")
            continue
        for row in text.splitlines():
            if WEB.search(row):
                findings.append(f"{file}: loads {row.strip()}")
        print(f"{output}: {len(libs)} libraries on the link line, {len(text.splitlines())} lines of what it loads")
    for f in sorted(pathlib.Path(args["--data"]).rglob("*")):
        if f.suffix.lower() in (".html", ".htm", ".js"):
            findings.append(f"{f}: the Hub's data holds a web page or script")
    for f in findings:
        print(f)
    return 1 if findings else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

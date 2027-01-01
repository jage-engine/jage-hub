#!/usr/bin/env python3
"""What Windows' resource update may change in JAGE Hub.exe when it becomes the setup program, read on any system (docs/development.md "The release run").

compare(setup, program, archive_sha256) refuses unless `setup` is `program` with one resource more: the RCDATA resource JAGE_HUB_ARCHIVE, whose bytes
have that SHA-256. The section .rsrc alone is written anew, with every other resource as it was; every other section has the same bytes, the
relocations behind .rsrc may have moved with its size, and of the headers only the sizes, the checksum and that one address differ. Neither
file carries a certificate table or bytes behind its last section.
--self-test (the ctest tools.windows_program) reads files made by hand.
"""
import hashlib
import struct
import sys

ARCHIVE_RESOURCE = (10, "JAGE_HUB_ARCHIVE", 0)  # RCDATA, the name hub/src/first_install.cpp gives it, the neutral language
RESOURCES, CERTIFICATES, RELOCATIONS = 2, 4, 5  # the data directories by their number
MAX_ENTRIES = 4096


class Refused(Exception):
    pass


class Program:
    """A 64-bit Windows program: its headers, its sections and its resources by (type, name, language)."""

    def __init__(self, data, what):
        self.data, self.what = data, what
        try:
            self._headers()
            self.resources = {}
            self._entries(0, ())
        except (struct.error, UnicodeDecodeError) as e:
            raise Refused(f"{what} is cut or damaged: {e}") from None

    def _headers(self):
        d = self.data
        self.pe = struct.unpack_from("<I", d, 0x3C)[0] if d[:2] == b"MZ" else 0
        if not self.pe or d[self.pe:self.pe + 4] != b"PE\0\0":
            raise Refused(f"{self.what} is no Windows program")
        count, optional_size = struct.unpack_from("<H12xH", d, self.pe + 6)
        self.optional = self.pe + 24
        if struct.unpack_from("<H", d, self.optional)[0] != 0x20B or struct.unpack_from("<I", d, self.optional + 108)[0] != 16 or optional_size != 240:
            raise Refused(f"{self.what} is no 64-bit Windows program with its 16 data directories")
        self.directories = [struct.unpack_from("<II", d, self.optional + 112 + 8 * i) for i in range(16)]
        self.headers_size = struct.unpack_from("<I", d, self.optional + 60)[0]
        self.table = self.optional + optional_size
        self.sections, end = [], self.headers_size
        for i in range(count):
            name, size, address, raw_size, raw = struct.unpack_from("<8sIIII", d, self.table + 40 * i)
            if raw_size and (raw < end or raw + raw_size > len(d)):
                raise Refused(f"{self.what}: section {i + 1} lies outside the file or over another one")
            end = max(end, raw + raw_size) if raw_size else end
            self.sections.append({"name": name.rstrip(b"\0").decode("ascii"), "size": size, "address": address, "raw_size": raw_size, "raw": raw, "at": self.table + 40 * i,
                                  "bytes": d[raw:raw + raw_size] if raw_size else b""})
        if self.table + 40 * count > self.headers_size or self.headers_size > len(d):
            raise Refused(f"{self.what}: its section table lies outside its headers")
        if self.directories[CERTIFICATES] != (0, 0):
            raise Refused(f"{self.what} carries a certificate table")
        if len(d) != end:
            raise Refused(f"{self.what} carries {len(d) - end} bytes behind its last section")
        found = [s for s in self.sections if s["name"] == ".rsrc"]
        if len(found) != 1 or self.directories[RESOURCES][0] != found[0]["address"]:
            raise Refused(f"{self.what} has no section .rsrc that its resource directory names")
        self.rsrc = found[0]

    def _entries(self, at, path):
        r = self.rsrc["bytes"]
        named, numbered = struct.unpack_from("<HH", r, at + 12)
        for i in range(named + numbered):
            name, target = struct.unpack_from("<II", r, at + 16 + 8 * i)
            if name & 0x80000000:
                where = name & 0x7FFFFFFF
                length = struct.unpack_from("<H", r, where)[0]
                name = struct.unpack_from(f"<{2 * length}s", r, where + 2)[0].decode("utf-16-le")
            key = path + (name,)
            if (target & 0x80000000 != 0) != (len(key) < 3) or len(self.resources) >= MAX_ENTRIES:
                raise Refused(f"{self.what}: its resources are no tree of type, name and language")
            if len(key) < 3:
                self._entries(target & 0x7FFFFFFF, key)
                continue
            address, size = struct.unpack_from("<II", r, target)
            start = address - self.rsrc["address"]
            if start < 0 or start + size > len(r) or key in self.resources:
                raise Refused(f"{self.what}: the resource {key} lies outside .rsrc or stands twice")
            self.resources[key] = r[start:start + size]

    def header_bytes(self):
        """The headers with every field blank that the resource update may write."""
        h = bytearray(self.data[:self.headers_size])
        moved = self.sections[self.sections.index(self.rsrc) + 1:]
        blank = [(self.optional + 8, 4), (self.optional + 56, 4), (self.optional + 64, 4), (self.optional + 112 + 8 * RESOURCES + 4, 4)]
        blank += [(self.rsrc["at"] + 8, 4), (self.rsrc["at"] + 16, 4)]
        for s in moved:
            if s["name"] != ".reloc" or self.directories[RELOCATIONS][0] != s["address"]:
                raise Refused(f"{self.what}: behind .rsrc lies {s['name']}, not the relocations alone")
            blank += [(s["at"] + 12, 4), (s["at"] + 20, 4), (self.optional + 112 + 8 * RELOCATIONS, 4)]
        for at, n in blank:
            h[at:at + n] = bytes(n)
        return bytes(h)


def compare(setup, program, archive_sha256):
    was, now = Program(program, "the program"), Program(setup, "the setup program")
    if [s["name"] for s in was.sections] != [s["name"] for s in now.sections]:
        raise Refused("the setup program has other sections than the program: " + " ".join(s["name"] for s in now.sections))
    for a, b in zip(was.sections, now.sections):
        if a["name"] != ".rsrc" and a["bytes"] != b["bytes"]:
            raise Refused(f"the section {a['name']} of the setup program differs from the program's")
    one, two = was.header_bytes(), now.header_bytes()
    if one != two:
        at = next((i for i, (x, y) in enumerate(zip(one, two)) if x != y), min(len(one), len(two)))
        raise Refused(f"the headers of the setup program differ from the program's at byte {at} ({at - was.optional} of the optional header)")
    added = sorted(map(str, set(now.resources) - set(was.resources)))
    if added != [str(ARCHIVE_RESOURCE)]:
        raise Refused("the setup program adds the resources " + (", ".join(added) or "none") + f", not {ARCHIVE_RESOURCE} alone")
    changed = sorted(str(k) for k, v in was.resources.items() if now.resources.get(k) != v)
    if changed:
        raise Refused("the setup program changes the resources " + ", ".join(changed))
    got = hashlib.sha256(now.resources[ARCHIVE_RESOURCE]).hexdigest()
    if got != archive_sha256:
        raise Refused(f"the archive in the setup program has the SHA-256 {got}, the signed one {archive_sha256}")


def rsrc_bytes(resources, address):
    """A .rsrc section of (type, name, language) -> bytes, as a linker lays it out: directories, strings, data entries, data."""
    tree = {}
    for (kind, name, language), data in resources.items():
        tree.setdefault(kind, {}).setdefault(name, {})[language] = data
    order = lambda keys: sorted((k for k in keys if isinstance(k, str))) + sorted(k for k in keys if not isinstance(k, str))
    tables, strings, leaves = [], {}, []

    def table(node, depth):
        me = {"keys": order(node), "to": []}
        tables.append(me)
        for k in me["keys"]:
            if isinstance(k, str):
                strings.setdefault(k, None)
            if depth < 2:
                me["to"].append(table(node[k], depth + 1))
            else:
                leaves.append(node[k])
                me["to"].append(len(leaves) - 1)
        me["leaf"] = depth == 2
        return me

    table(tree, 0)
    at = 0
    for t in tables:
        t["at"], at = at, at + 16 + 8 * len(t["keys"])
    for s in strings:
        strings[s], at = at, at + 2 + 2 * len(s)
    at = (at + 7) & ~7
    entries, at = at, at + 16 * len(leaves)
    places = []
    for leaf in leaves:
        places.append(at)
        at = (at + len(leaf) + 7) & ~7
    out = bytearray(at)
    for t in tables:
        named = sum(isinstance(k, str) for k in t["keys"])
        struct.pack_into("<HH", out, t["at"] + 12, named, len(t["keys"]) - named)
        for i, (k, to) in enumerate(zip(t["keys"], t["to"])):
            struct.pack_into("<II", out, t["at"] + 16 + 8 * i, 0x80000000 | strings[k] if isinstance(k, str) else k, entries + 16 * to if t["leaf"] else 0x80000000 | to["at"])
    for s, where in strings.items():
        struct.pack_into(f"<H{2 * len(s)}s", out, where, len(s), s.encode("utf-16-le"))
    for i, (leaf, place) in enumerate(zip(leaves, places)):
        struct.pack_into("<III", out, entries + 16 * i, address + place, len(leaf), 0)
        out[place:place + len(leaf)] = leaf
    return bytes(out)


def made(resources, text=b"code", relocations=b"moves", names=(".text", ".rsrc", ".reloc"), entry=0x1000):
    """A program by hand with those sections, for the tests."""
    up = lambda n, to: (n + to - 1) // to * to
    contents, address, raw, rows = [], 0x1000, 0x400, []
    for name in names:
        body = rsrc_bytes(resources, address) if name == ".rsrc" else relocations if name == ".reloc" else text
        rows.append((name.encode(), len(body), address, up(len(body), 0x200), raw))
        contents.append(body.ljust(up(len(body), 0x200), b"\0"))
        address, raw = address + up(len(body), 0x1000), raw + up(len(body), 0x200)
    head = bytearray(0x400)
    head[:2] = b"MZ"
    struct.pack_into("<I", head, 0x3C, 0x80)
    struct.pack_into("<4sHHIIIHH", head, 0x80, b"PE\0\0", 0x8664, len(names), 0, 0, 0, 240, 0x22)
    optional = 0x80 + 24
    struct.pack_into("<H", head, optional, 0x20B)
    struct.pack_into("<II", head, optional + 16, entry, 0x1000)
    struct.pack_into("<II", head, optional + 32, 0x1000, 0x200)
    struct.pack_into("<II", head, optional + 56, address, 0x400)
    struct.pack_into("<I", head, optional + 108, 16)
    for name, size, where, raw_size, raw in rows:
        for directory, of in ((RESOURCES, b".rsrc"), (RELOCATIONS, b".reloc")):
            if name == of:
                struct.pack_into("<II", head, optional + 112 + 8 * directory, where, size)
    for i, (name, size, where, raw_size, raw) in enumerate(rows):
        struct.pack_into("<8sIIII", head, optional + 240 + 40 * i, name, size, where, raw_size, raw)
    return bytes(head) + b"".join(contents)


def self_test():
    failures = []

    def expect(ok, what):
        print(("ok   " if ok else "FAIL ") + what)
        if not ok:
            failures.append(what)

    def refused(setup, program, digest, word, what):
        try:
            compare(setup, program, digest)
            expect(False, what + " (passed)")
        except Refused as e:
            expect(word in str(e), f"{what}: {e}")

    archive = bytes(range(256)) * 40
    digest = hashlib.sha256(archive).hexdigest()
    own = {(24, 1, 1033): b"<assembly/>", (3, 1, 1033): b"icon" * 300, ("DATA", "Name", 0): b"\1\2\3"}
    full = {**own, ARCHIVE_RESOURCE: archive}
    program, setup = made(own), made(full)
    read = Program(setup, "x")
    expect(read.resources == full and [s["name"] for s in read.sections] == [".text", ".rsrc", ".reloc"], "a program made by hand is read with its sections and resources")
    try:
        compare(setup, program, digest)
        expect(read.sections[2]["address"] != Program(program, "x").sections[2]["address"], "the program with the archive passes, its relocations moved behind it")
    except Refused as e:
        expect(False, f"the program with the archive passes: {e}")
    refused(setup, program, "0" * 64, "the signed one", "another archive than the signed one")
    refused(program, program, digest, "adds the resources none", "a program without the archive")
    refused(made({**full, (10, "OTHER", 0): b"x"}), program, digest, "OTHER", "a second resource")
    refused(made({**full, (24, 1, 1033): b"<other/>"}), program, digest, "changes the resources (24, 1, 1033)", "a changed manifest")
    refused(made({k: v for k, v in full.items() if k != (3, 1, 1033)}), program, digest, "changes the resources (3, 1, 1033)", "a resource left out")
    refused(made(full, text=b"cod3"), program, digest, "the section .text", "other code")
    refused(made(full, relocations=b"other"), program, digest, "the section .reloc", "other relocations")
    refused(made(full, entry=0x1010), program, digest, "the headers", "another entry point")
    refused(made(full, names=(".text", ".more", ".rsrc", ".reloc")), program, digest, "other sections", "a section more")
    refused(setup + b"x", program, digest, "behind its last section", "bytes behind the last section")
    signed = bytearray(setup)
    struct.pack_into("<II", signed, 0x80 + 24 + 112 + 8 * CERTIFICATES, len(setup), 8)
    refused(bytes(signed) + b"8 bytes.", program, digest, "certificate table", "a signature of any kind")
    refused(setup[:-0x300], program, digest, "outside the file", "a cut file")
    refused(b"MZ" + bytes(200), program, digest, "no Windows program", "a file that is no program")
    refused(made(full, names=(".text", ".rsrc", ".data")), made(own, names=(".text", ".rsrc", ".data")), digest, "not the relocations alone", "another section behind the resources")
    print(f"windows_program self-test: {len(failures)} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(self_test())

#!/usr/bin/env python3
"""hub.https_source (docs/development.md "Tests"): JAGE Hub reads its source from an https server of this test. The server's certificate is made for the run;
the Hub asks for the listing where the source's pin names that certificate, and sends no request where another one is named or none, since the system does
not know its issuer.
Usage: https_source.py <jage-hub>"""
import hashlib
import http.server
import json
import os
import pathlib
import shutil
import ssl
import subprocess
import sys
import tempfile
import threading

FAILS = []


def check(ok, text):
    print(("ok   " if ok else "FAIL ") + text)
    if not ok:
        FAILS.append(text)


def main():
    hub = str(pathlib.Path(sys.argv[1]).resolve())
    tool = shutil.which("openssl")
    if not tool:
        print("FAIL this test makes its certificate with openssl, which is not on the PATH")
        return 1
    seen = []

    class Source(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            seen.append(self.path)
            self.send_error(404)

        def log_message(self, *_):
            pass

    with tempfile.TemporaryDirectory(prefix="hub-https-") as tmp:
        tmp = pathlib.Path(tmp)
        made = subprocess.run([tool, "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2", "-subj", "/CN=localhost", "-addext", "subjectAltName=DNS:localhost,IP:127.0.0.1",
                               "-keyout", str(tmp / "server.pem"), "-out", str(tmp / "certificate.pem")], capture_output=True, text=True)
        if made.returncode:
            print(f"FAIL openssl made no certificate: {made.stderr.strip()[-300:]}")
            return 1
        pin = hashlib.sha256(ssl.PEM_cert_to_DER_cert((tmp / "certificate.pem").read_text())).hexdigest()
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(tmp / "certificate.pem", tmp / "server.pem")
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Source)
        server.handle_error = lambda *_: None
        server.socket = context.wrap_socket(server.socket, server_side=True, do_handshake_on_connect=False)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        address = f"https://127.0.0.1:{server.server_address[1]}"

        access = tmp / "access.txt"
        with open(os.open(access, os.O_WRONLY | os.O_CREAT, 0o600), "w", encoding="utf-8") as out:
            out.write(os.urandom(32).hex() + "\n")

        def ask(name, *pinned):
            env = dict(os.environ, JAGE_HUB_STATE=str(tmp / name / "state"), JAGE_EXPORT_HOME=str(tmp / name / "home"), JAGE_BATCH="1")
            run = lambda *args: subprocess.run([hub, *args], env=env, capture_output=True, text=True, timeout=120)
            seen.clear()
            for args in (("feed", "add", "own", address, "--token-file", str(access), *pinned), ("hub", "settings", "source=own")):
                r = run(*args)
                check(r.returncode == 0, f"{name}: {args[0]} {args[1]} ({(r.stdout + r.stderr).strip()[-200:]})")
            r = run("hub", "check", "--json")
            return r.returncode, (r.stdout + r.stderr).strip(), list(seen)

        code, said, asked = ask("pinned", "--pin", pin)
        check(code == 0 and asked == ["/v1/hub"], f"the source behind https is asked for its listing: exit {code}, {asked}, {said[-300:]}")
        check(code == 0 and "holds no JAGE Hub listing" in json.loads(said).get("reason", ""), "and its answer, that it has none, is what the check says")
        for name, pinned in (("another-pin", ("--pin", "0" * 64)), ("unknown-issuer", ())):
            code, said, asked = ask(name, *pinned)
            check(code == 1 and not asked and "certificate" in said, f"{name}: refused before a request: exit {code}, {asked}, {said[-300:]}")
        server.shutdown()
        server.server_close()
    print(f"hub.https_source: {len(FAILS)} failure(s)")
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())

"""A folder served over https on this machine as GitHub serves the files of releases: the newest release sends on to its tag, the tag to another host, and
that one answers 200, 206 or 404 with a strong ETag. The certificate is made for the run; a program trusts it through SSL_CERT_FILE. secure=False serves
the same over http, which the Hub takes from this machine alone.

<root>/<owner>/<repository>/releases/latest/download/<file> and .../releases/download/<tag>/<file> are the files."""
import hashlib
import http.server
import pathlib
import shutil
import ssl
import subprocess
import threading
import urllib.parse


class ReleaseServer:
    def __init__(self, root, work, secure=True, port=0):
        self.root, self.seen, self.cut, self.lock = pathlib.Path(root), [], None, threading.Lock()
        if not secure:
            self.certificate = None
            self.files, self.pages = self._server(None, self._file), self._server(None, self._page, port)
            self.address = f"http://127.0.0.1:{self.pages.server_address[1]}"
            return
        work = pathlib.Path(work)
        work.mkdir(parents=True, exist_ok=True)
        self.certificate = work / "certificate.pem"
        made = subprocess.run([shutil.which("openssl") or "openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2", "-subj", "/CN=localhost", "-addext",
                               "subjectAltName=DNS:localhost,IP:127.0.0.1", "-keyout", str(work / "server.pem"), "-out", str(self.certificate)], capture_output=True, text=True)
        if made.returncode:
            raise RuntimeError(f"openssl made no certificate: {made.stderr.strip()[-300:]}")
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(self.certificate, work / "server.pem")
        self.files = self._server(context, self._file)
        self.pages = self._server(context, self._page, port)
        self.address = f"https://localhost:{self.pages.server_address[1]}"

    def _server(self, context, answer, port=0):
        class Handler(http.server.BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def do_GET(self):
                answer(self)

            def log_message(self, *_):
                pass

        server = http.server.ThreadingHTTPServer(("127.0.0.1", port), Handler)
        server.handle_error = lambda *_: None
        if context:
            server.socket = context.wrap_socket(server.socket, server_side=True, do_handshake_on_connect=False)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        return server

    def _page(self, request):
        self.seen.append(("page", request.path, {k.lower(): v for k, v in request.headers.items()}))
        self._send_on(request, f"{self.address.split(':')[0]}://127.0.0.1:{self.files.server_address[1]}{request.path}?signed=for-a-minute")

    @staticmethod
    def _send_on(request, address):
        request.send_response(302)
        request.send_header("Location", address)
        request.send_header("Content-Length", "0")
        request.end_headers()

    def _file(self, request):
        self.seen.append(("file", request.path, {k.lower(): v for k, v in request.headers.items()}))
        path = self.root / urllib.parse.unquote(urllib.parse.urlsplit(request.path).path).lstrip("/")
        if ".." in path.parts or not path.is_file():
            request.send_error(404)
            return
        size, at = path.stat().st_size, 0
        etag = '"' + hashlib.sha256(f"{path}{size}{path.stat().st_mtime_ns}".encode()).hexdigest()[:32] + '"'
        asked = request.headers.get("Range", "")
        if asked.startswith("bytes=") and request.headers.get("If-Range", etag) == etag:
            at = int(asked[6:].partition("-")[0])
        with self.lock:
            stop, self.cut = self.cut if self.cut and self.cut < size - at else None, None if self.cut and self.cut < size - at else self.cut
        request.send_response(206 if at else 200)
        if at:
            request.send_header("Content-Range", f"bytes {at}-{size - 1}/{size}")
        request.send_header("ETag", etag)
        request.send_header("Accept-Ranges", "bytes")
        request.send_header("Content-Length", str(size - at))
        request.end_headers()
        left = stop if stop else size - at
        with open(path, "rb") as file:
            file.seek(at)
            while left > 0 and (block := file.read(min(left, 1 << 20))):
                request.wfile.write(block)
                left -= len(block)
        if stop:
            request.close_connection = True
            request.connection.close()

    def close(self):
        for server in (self.pages, self.files):
            server.shutdown()
            server.server_close()

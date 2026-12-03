"""Local static host with bounded diagnostic logs; loopback by default.

BLACK_WEB_BIND=0.0.0.0 opens it to the local network (phone testing). Browsers only
allow WebGPU/SharedArrayBuffer on a secure origin, so a phone needs the LAN URL in
chrome://flags/#unsafely-treat-insecure-origin-as-secure (or adb reverse + localhost).
"""
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import os
import json
import re
import threading
from datetime import datetime, timezone



repo_root = Path(__file__).resolve().parent.parent
default_dir = repo_root / "out" / "web-dist"
if not default_dir.exists():
    default_dir = repo_root / "out" / "web64"
if not default_dir.exists():
    default_dir = repo_root / "out" / "web"
if not default_dir.exists():
    default_dir = repo_root / "web"

ROOT = Path(os.environ.get('BLACK_WEB_SERVE_DIR', str(default_dir))).resolve()
PORT = int(os.environ.get('BLACK_WEB_PORT', '8080'))
BIND = os.environ.get('BLACK_WEB_BIND', '127.0.0.1')
LOG_ROOT = repo_root / 'out' / 'web-logs'
LOG_LOCK = threading.Lock()
DISC_PATH = Path(os.environ['BLACK_WEB_DISC_PATH']).resolve() if os.environ.get('BLACK_WEB_DISC_PATH') else None


class Handler(SimpleHTTPRequestHandler):
    def __init__(self, *args, **kwargs):
        super().__init__(*args, directory=str(ROOT), **kwargs)

    def disc(self, head=False):
        if self.path.split('?', 1)[0] != '/disc/Black.iso' or DISC_PATH is None:
            return False
        stat = DISC_PATH.stat()
        size = stat.st_size
        start, end = 0, size - 1
        if not head:
            match = re.fullmatch(r'bytes=(\d+)-(\d+)', self.headers.get('Range', ''))
            if not match:
                self.send_error(416, 'A bounded byte range is required')
                return True
            start, end = map(int, match.groups())
            if not 0 <= start <= end < size or end - start + 1 > 8 * 1024 * 1024:
                self.send_error(416, 'Invalid or oversized byte range')
                return True
        self.send_response(200 if head else 206)
        self.send_header('Content-Type', 'application/octet-stream')
        self.send_header('Content-Length', str(size if head else end - start + 1))
        self.send_header('ETag', f'"{size:x}-{stat.st_mtime_ns:x}"')
        self.send_header('Accept-Ranges', 'bytes')
        if not head:
            self.send_header('Content-Range', f'bytes {start}-{end}/{size}')
        self.end_headers()
        if not head:
            with DISC_PATH.open('rb') as source:
                source.seek(start)
                self.wfile.write(source.read(end - start + 1))
        return True

    def do_HEAD(self):
        if self.path.split('?', 1)[0] == '/favicon.ico':
            self.send_response(204)
            self.send_header('Content-Length', '0')
            self.end_headers()
            return
        if not self.disc(head=True):
            super().do_HEAD()

    def do_GET(self):
        if self.path.split('?', 1)[0] == '/favicon.ico':
            self.send_response(204)
            self.send_header('Content-Length', '0')
            self.end_headers()
            return
        if not self.disc():
            super().do_GET()

    def do_POST(self):
        if self.path != '/__black_log':
            self.send_error(404)
            return
        origin = self.headers.get('Origin')
        if origin and not re.fullmatch(r'https?://(localhost|127\.0\.0\.1|\[::1\])(:\d+)?', origin):
            self.send_error(403)
            return
        try:
            length = int(self.headers.get('Content-Length', '0'))
            if not 0 < length <= 65536:
                self.send_error(413)
                return
            data = json.loads(self.rfile.read(length))
            session = data['session']
            records = data['records']
            if not isinstance(session, str) or not re.fullmatch(r'[a-f0-9-]{36}', session):
                raise ValueError('Invalid session')
            if not isinstance(records, list) or not 0 < len(records) <= 100:
                raise ValueError('Invalid records')
            stamp = datetime.now(timezone.utc).isoformat()
            lines = ''.join(json.dumps({'received': stamp, 'record': record}, ensure_ascii=False) + '\n'
                            for record in records)
            with LOG_LOCK:
                LOG_ROOT.mkdir(parents=True, exist_ok=True)
                target = LOG_ROOT / (session + '.jsonl')
                if target.exists() and target.stat().st_size + len(lines.encode()) > 64 * 1024 * 1024:
                    self.send_error(507, 'Diagnostic log size limit reached')
                    return
                with target.open('a') as output:
                    output.write(lines)
            self.send_response(204)
            self.send_header('Content-Length', '0')
            self.end_headers()
        except (ValueError, KeyError, TypeError):
            self.send_error(400)

    def end_headers(self):
        self.send_header('Cross-Origin-Opener-Policy', 'same-origin')
        self.send_header('Cross-Origin-Embedder-Policy', 'require-corp')
        self.send_header('X-Content-Type-Options', 'nosniff')
        self.send_header('Cache-Control', 'no-cache, no-store, must-revalidate')
        self.send_header('Pragma', 'no-cache')
        self.send_header('Expires', '0')
        super().end_headers()


if __name__ == '__main__':
    print(f'BLACK web: http://{"localhost" if BIND == "127.0.0.1" else BIND}:{PORT} (serving {ROOT})', flush=True)
    if BIND != '127.0.0.1' and DISC_PATH is not None:
        print('Warning: the ISO at /disc/Black.iso is reachable from this network while the server runs.', flush=True)
    ThreadingHTTPServer((BIND, PORT), Handler).serve_forever()

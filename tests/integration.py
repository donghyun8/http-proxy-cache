#!/usr/bin/env python3
"""Exercise the compiled proxy against a local origin, using only the standard library."""

from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import hashlib
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest

BINARY = Path(sys.argv.pop(1)).resolve() if len(sys.argv) > 1 else Path('build/proxy_cache').resolve()
HTML = b'<html>' + b'cache proxy ' * 30000 + b'</html>'
BLOB = bytes(range(256)) * 4096


class Origin(BaseHTTPRequestHandler):
    counts = {}
    lock = threading.Lock()

    def log_message(self, *_):
        pass

    def do_GET(self):
        with self.lock:
            self.counts[self.path] = self.counts.get(self.path, 0) + 1
        if self.path == '/slow':
            time.sleep(2)
        if self.path.startswith('/parallel/'):
            time.sleep(0.03)
        status = 404 if self.path == '/missing' else 200
        body = HTML if self.path == '/html' else BLOB if self.path == '/binary' else self.path.encode()
        self.send_response(status)
        self.send_header('Content-Type', 'text/html' if self.path == '/html' else 'application/octet-stream')
        if self.path != '/no-length':
            self.send_header('Content-Length', '10000' if self.path == '/truncated' else str(len(body)))
        self.end_headers()
        try:
            # Separate headers and body: logging must not interrupt response streaming.
            if self.path == '/html':
                time.sleep(0.03)
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass


@contextmanager
def origin_server():
    server = ThreadingHTTPServer(('127.0.0.1', 0), Origin)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        yield server
    finally:
        server.shutdown()
        server.server_close()
        thread.join()


def free_port():
    with socket.socket() as sock:
        sock.bind(('127.0.0.1', 0))
        return sock.getsockname()[1]


def exchange(port, request, fragmented=False):
    with socket.create_connection(('127.0.0.1', port), timeout=5) as sock:
        if fragmented:
            for part in [request[:8], request[8:-2], request[-2:]]:
                sock.sendall(part)
                time.sleep(0.01)
        else:
            sock.sendall(request)
        parts = []
        while True:
            part = sock.recv(65536)
            if not part:
                return b''.join(parts)
            parts.append(part)


class ProxyTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory(prefix='http-proxy-test-')
        self.data = Path(self.directory.name)
        self.port = free_port()
        self.output = (self.data / 'stdout.txt').open('w+')
        self.error = (self.data / 'stderr.txt').open('w+')
        self.start_proxy()

    def start_proxy(self):
        self.process = subprocess.Popen(
            [str(BINARY), '--port', str(self.port), '--data-dir', str(self.data), '--timeout', '1'],
            stdout=self.output, stderr=self.error,
        )
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            if self.process.poll() is not None:
                self.error.seek(0)
                self.fail('proxy failed to start: ' + self.error.read())
            try:
                with socket.create_connection(('127.0.0.1', self.port), timeout=0.1):
                    return
            except OSError:
                time.sleep(0.02)
        self.fail('proxy did not listen')

    def stop_proxy(self):
        if self.process.poll() is None:
            self.process.send_signal(signal.SIGINT)
            try:
                self.process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
                self.fail('proxy did not stop')
        self.assertEqual(self.process.returncode, 0)

    def tearDown(self):
        try:
            self.stop_proxy()
        finally:
            self.output.close()
            self.error.close()
            self.directory.cleanup()

    def get(self, origin_port, path, **options):
        url = f'http://127.0.0.1:{origin_port}{path}'
        request = f'GET {url} HTTP/1.1\r\nHost: ignored-by-proxy\r\n\r\n'.encode()
        return exchange(self.port, request, **options)

    def test_miss_then_hit_without_origin(self):
        with origin_server() as origin:
            port = origin.server_port
            first = self.get(port, '/cached')
            self.assertTrue(first.startswith(b'HTTP/1.0 200'))
            self.assertEqual(first.split(b'\r\n\r\n', 1)[1], b'/cached')
        self.assertEqual(self.get(port, '/cached'), first)
        self.stop_proxy()
        logs = (self.data / 'logfile/logfile.txt').read_text()
        self.assertIn('[MISS]', logs)
        self.assertIn('[HIT]', logs)
        url = f'http://127.0.0.1:{port}/cached'
        digest = hashlib.sha1(url.encode()).hexdigest()
        self.assertEqual((self.data / 'cache' / digest[:3] / digest[3:]).read_bytes(), first)

    def test_html_response_finishes_after_log_thread(self):
        with origin_server() as origin:
            response = self.get(origin.server_port, '/html')
            self.assertEqual(response.split(b'\r\n\r\n', 1)[1], HTML)
            self.assertEqual(self.get(origin.server_port, '/html'), response)

    def test_binary_response_is_byte_exact(self):
        with origin_server() as origin:
            response = self.get(origin.server_port, '/binary')
            self.assertEqual(response.split(b'\r\n\r\n', 1)[1], BLOB)
            self.assertEqual(self.get(origin.server_port, '/binary'), response)

    def test_fragmented_request_headers(self):
        with origin_server() as origin:
            response = self.get(origin.server_port, '/fragmented', fragmented=True)
            self.assertEqual(response.split(b'\r\n\r\n', 1)[1], b'/fragmented')

    def test_parallel_requests_keep_complete_log_lines(self):
        with origin_server() as origin:
            paths = [f'/parallel/{i}' for i in range(20)]
            with ThreadPoolExecutor(max_workers=10) as pool:
                responses = list(pool.map(lambda p: self.get(origin.server_port, p), paths))
            for path, response in zip(paths, responses):
                self.assertEqual(response.split(b'\r\n\r\n', 1)[1], path.encode())
        self.stop_proxy()
        lines = (self.data / 'logfile/logfile.txt').read_text().splitlines()
        requests = [line for line in lines if line.startswith('[MISS]')]
        self.assertEqual(len(requests), len(paths))
        self.assertEqual({line.rsplit('/', 1)[1] for line in requests}, {str(i) for i in range(20)})

    def test_timeout_returns_504_and_discards_cache(self):
        with origin_server() as origin:
            response = self.get(origin.server_port, '/slow')
            self.assertTrue(response.startswith(b'HTTP/1.0 504'))
        self.assertEqual(list((self.data / 'cache').rglob('.pending-*')), [])
        self.assertEqual([p for p in (self.data / 'cache').rglob('*') if p.is_file()], [])

    def test_truncated_origin_response_is_not_cached(self):
        with origin_server() as origin:
            with Origin.lock:
                before = Origin.counts.get('/truncated', 0)
            for _ in range(2):
                self.get(origin.server_port, '/truncated')
            with Origin.lock:
                self.assertEqual(Origin.counts['/truncated'] - before, 2)
        self.assertEqual([p for p in (self.data / 'cache').rglob('*') if p.is_file()], [])

    def test_response_without_content_length(self):
        with origin_server() as origin:
            response = self.get(origin.server_port, '/no-length')
            self.assertEqual(response.split(b'\r\n\r\n', 1)[1], b'/no-length')

    def test_non_success_response_is_not_cached(self):
        with origin_server() as origin:
            for _ in range(2):
                self.assertTrue(self.get(origin.server_port, '/missing').startswith(b'HTTP/1.0 404'))
        self.assertEqual([p for p in (self.data / 'cache').rglob('*') if p.is_file()], [])

    def test_bad_request_does_not_stop_server(self):
        for request, status in [
            (b'GET http:// HTTP/1.1\r\n\r\n', 400),
            (b'POST http://example.test/ HTTP/1.1\r\n\r\n', 405),
            (b'CONNECT example.test:443 HTTP/1.1\r\n\r\n', 501),
        ]:
            response = exchange(self.port, request)
            self.assertTrue(response.startswith(f'HTTP/1.0 {status}'.encode()))
            self.assertIsNone(self.process.poll())

    def test_shutdown_releases_semaphore_and_reuses_cache(self):
        with origin_server() as origin:
            port = origin.server_port
            response = self.get(port, '/restart')
        self.stop_proxy()
        self.start_proxy()
        self.assertEqual(self.get(port, '/restart'), response)


if __name__ == '__main__':
    unittest.main(verbosity=2)

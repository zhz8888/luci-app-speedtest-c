#!/usr/bin/env python3
"""Loopback CAICT node and control plane used by the integration tests.

It validates the dovalid token exactly like the Go reference, issues and
releases sessions, streams a download payload and drains multipart uploads.
"""

import argparse
import hashlib
import json
import os
import threading
import uuid
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

# Fixed values copied from the CAICT app's node protocol.
TOKEN_SALT = "12345555"
UPLOAD_BOUNDARY = "00content0boundary00"
UPLOAD_SUFFIX = b"\r\n--" + UPLOAD_BOUNDARY.encode() + b"--\r\n"
# CAICT-styled 403 body used for unknown sessions.
FORBIDDEN_BODY = (
    b"<html><body><div style='text-align:center'>"
    b"<h1 style='margin-top: 10px;'>403 Forbidden!</h1><hr>"
    b"<span>caict-mock</span></div></body></html>"
)


# Thread-safe counters for the mock server.
class Stats:
    # Initializes the counters and the issued-session set.
    def __init__(self):
        self.lock = threading.Lock()
        self.issued = 0
        self.released = 0
        self.tokens_ok = 0
        self.tokens_bad = 0
        self.upload_bytes = 0
        self.upload_confirmed = 0
        self.upload_requests = 0
        self.download_requests = 0
        self.download_bytes = 0
        self.issued_keys = set()

    # Returns a copy of the counters for /mock/stats.
    def snapshot(self):
        with self.lock:
            return {
                "issued": self.issued,
                "released": self.released,
                "tokens_ok": self.tokens_ok,
                "tokens_bad": self.tokens_bad,
                "upload_bytes": self.upload_bytes,
                "upload_confirmed": self.upload_confirmed,
                "upload_requests": self.upload_requests,
                "download_requests": self.download_requests,
                "download_bytes": self.download_bytes,
                "active_sessions": len(self.issued_keys),
            }


# Rebuilds the CAICT token exactly as the daemon does.
def expected_token(model, imei, ts, bandwidth):
    h1 = hashlib.md5(f"model={model}&imei={imei}".encode()).hexdigest()
    h2 = hashlib.md5(
        f"stime={ts}&band={int(bandwidth)}&rand={TOKEN_SALT}".encode()
    ).hexdigest()
    return hashlib.md5((h1 + h2).encode()).hexdigest()


# Loopback HTTP handler for the control plane and node endpoints.
class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server_version = "mock-caict/1.0"

    # Silences the default per-request log.
    def log_message(self, fmt, *args):
        pass

    # Shortcut to the server-wide statistics.
    @property
    def stats(self):
        return self.server.stats

    # Writes a response, optionally chunked, and closes the connection.
    def send_body(self, code, body=b"", ctype="text/plain; charset=utf-8",
                  chunked=False, close=True):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        if chunked:
            self.send_header("Transfer-Encoding", "chunked")
        else:
            self.send_header("Content-Length", str(len(body)))
        if close:
            self.send_header("Connection", "close")
            self.close_connection = True
        self.end_headers()
        if not body:
            return
        try:
            if chunked:
                half = len(body) // 2
                for part in (body[:half], body[half:]):
                    if part:
                        self.wfile.write(b"%x\r\n" % len(part) + part + b"\r\n")
                self.wfile.write(b"0\r\n\r\n")
            else:
                self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            self.close_connection = True

    # Routes control-plane, stats and node GET endpoints.
    def do_GET(self):
        parsed = urlparse(self.path)
        path = parsed.path
        if path == "/dataServer/getIpLocSP.php":
            body = '1.2.3.4|["中国","北京","北京","朝阳","电信"]|1|电信|100000'.encode()
            self.send_body(200, body, chunked=self.server.chunked_control)
            return
        if path == "/dataServer/mobilematch_many.php":
            port = self.server.server_address[1]
            nodes = [{
                "hostid": "1001",
                "hostname": "mock-node-1",
                "hostip": "127.0.0.1",
                "port": str(port),
                "pname": "北京",
                "city": "北京",
                "oper": "电信",
            }]
            body = json.dumps(nodes, ensure_ascii=False).encode()
            self.send_body(200, body, "application/json",
                           chunked=self.server.chunked_control)
            return
        if path == "/mock/stats":
            body = json.dumps(self.stats.snapshot()).encode()
            self.send_body(200, body, "application/json")
            return
        if path == "/speed/dovalid":
            self.handle_dovalid(parsed)
            return
        if path == "/speed/File(1G).dl":
            self.handle_download(parsed)
            return
        self.send_body(404, b"not found")

    # Routes dovalid release and upload POST endpoints.
    def do_POST(self):
        parsed = urlparse(self.path)
        if parsed.path == "/speed/dovalid":
            self.handle_dovalid(parsed)
            return
        if parsed.path == "/speed/doAnalsLoad.do":
            self.handle_upload()
            return
        self.send_body(404, b"not found")

    # Validates the token or releases an issued session.
    def handle_dovalid(self, parsed):
        query = parse_qs(parsed.query, keep_blank_values=True)
        key = query.get("key", [""])[0]
        if key:
            with self.stats.lock:
                known = key in self.stats.issued_keys
                if known and self.command == "POST":
                    self.stats.issued_keys.discard(key)
                    self.stats.released += 1
            self.send_body(200, b"0" if known else b"-1-")
            return

        if self.server.reject:
            self.send_body(200, b"-1-")
            return

        model = query.get("model", [""])[0]
        imei = query.get("imei", [""])[0]
        ts = query.get("time", [""])[0]
        bandwidth = query.get("bandwidth", [""])[0]
        token = query.get("token", [""])[0]
        valid = (
            self.command == "GET"
            and query.get("flag", [""])[0] == "true"
            and model == "iphone"
            and imei
            and ts
            and bandwidth
            and query.get("pkg", [""])[0] == "com.cnspeedtest.globalspeed"
            and token == expected_token(model, imei, ts, bandwidth)
        )
        if not valid:
            with self.stats.lock:
                self.stats.tokens_bad += 1
            self.send_body(200, b"-1-")
            return

        key = str(uuid.uuid4())
        with self.stats.lock:
            self.stats.issued_keys.add(key)
            self.stats.issued += 1
            self.stats.tokens_ok += 1
        self.send_body(200, ("1-" + key).encode())

    # Streams the synthetic payload only for issued sessions.
    def handle_download(self, parsed):
        query = parse_qs(parsed.query, keep_blank_values=True)
        key = query.get("key", [""])[0]
        with self.stats.lock:
            known = key in self.stats.issued_keys
        if not known:
            self.send_body(403, FORBIDDEN_BODY, "text/html;charset=UTF-8")
            return

        payload = self.server.payload
        with self.stats.lock:
            self.stats.download_requests += 1
        self.send_response(200)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(payload))
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("Connection", "close")
        self.end_headers()
        self.close_connection = True
        chunk = b"\0" * 65536
        left = payload
        try:
            while left > 0:
                piece = chunk[: min(len(chunk), left)]
                self.wfile.write(piece)
                left -= len(piece)
                with self.stats.lock:
                    self.stats.download_bytes += len(piece)
        except (BrokenPipeError, ConnectionResetError):
            pass

    # Drains a multipart upload and counts its payload.
    def handle_upload(self):
        key = self.headers.get("Key", "")
        with self.stats.lock:
            known = key in self.stats.issued_keys
        if not known:
            self.send_body(403, FORBIDDEN_BODY, "text/html;charset=UTF-8")
            return
        try:
            length = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            length = 0
        if length <= 0:
            self.send_body(400, b"missing length")
            return
        remaining = length
        received = 0
        head = b""
        try:
            while remaining > 0:
                piece = self.rfile.read(min(65536, remaining))
                if not piece:
                    break
                remaining -= len(piece)
                received += len(piece)
                if len(head) < 1024:
                    head += piece[: 1024 - len(head)]
        except (BrokenPipeError, ConnectionResetError):
            pass
        marker = head.find(b"\r\n\r\n")
        payload_bytes = 0
        if marker >= 0:
            payload_bytes = received - (marker + 4) - len(UPLOAD_SUFFIX)
            if payload_bytes < 0:
                payload_bytes = 0
        with self.stats.lock:
            self.stats.upload_bytes += payload_bytes
            self.stats.upload_requests += 1
            attempt = self.stats.upload_requests
        if received != length:
            self.send_body(400, b"short body")
            return
        status = 200
        if self.server.upload_mode == "mixed" and attempt > 1:
            status = 500
        elif self.server.upload_mode == "fatal" and attempt > 1:
            status = 403
        if status == 200:
            with self.stats.lock:
                self.stats.upload_confirmed += payload_bytes
        self.send_body(status, b"0")


# Starts the loopback mock server and publishes its port.
def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", type=int, default=0)
    parser.add_argument("--port-file", required=True)
    parser.add_argument("--chunked-control", action="store_true")
    parser.add_argument("--reject", action="store_true")
    parser.add_argument("--upload-mode", choices=["normal", "mixed", "fatal"], default="normal")
    parser.add_argument("--payload", type=int, default=4 << 20)
    args = parser.parse_args()

    server = ThreadingHTTPServer(("127.0.0.1", args.port), Handler)
    server.daemon_threads = True
    server.stats = Stats()
    server.chunked_control = args.chunked_control
    server.reject = args.reject
    server.upload_mode = args.upload_mode
    server.payload = args.payload
    with open(args.port_file, "w", encoding="utf-8") as handle:
        handle.write(str(server.server_address[1]))
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()


if __name__ == "__main__":
    main()
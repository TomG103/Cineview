#!/usr/bin/env python3
"""Local HTTPS server for iPhone Safari camera access (WebRTC requires HTTPS on LAN)."""

import argparse
import functools
import http.server
import os
import socket
import ssl
import subprocess
from pathlib import Path


def get_lan_ip() -> str:
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            s.connect(("8.8.8.8", 80))
            return s.getsockname()[0]
    except Exception:
        return "127.0.0.1"


def ensure_cert(cert_dir: Path, lan_ip: str):
    cert = cert_dir / "cineview-cert.pem"
    key = cert_dir / "cineview-key.pem"
    if cert.exists() and key.exists():
        os.chmod(key, 0o600)
        return cert, key

    cert_dir.mkdir(mode=0o700, parents=True, exist_ok=True)
    os.chmod(cert_dir, 0o700)

    # Pre-create private key with strict 0600 permissions before OpenSSL writes to it
    fd = os.open(str(key), os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    os.close(fd)

    san_entries = [f"IP:{lan_ip}", "DNS:cineview.local", "IP:127.0.0.1"]
    san = ",".join(dict.fromkeys(san_entries))
    subprocess.run(
        [
            "openssl",
            "req",
            "-x509",
            "-newkey",
            "rsa:2048",
            "-keyout",
            str(key),
            "-out",
            str(cert),
            "-days",
            "365",
            "-nodes",
            "-subj",
            f"/CN={lan_ip}",
            "-addext",
            f"subjectAltName={san}",
        ],
        check=True,
    )
    os.chmod(key, 0o600)
    os.chmod(cert, 0o644)
    return cert, key


class HardenedStaticHandler(http.server.SimpleHTTPRequestHandler):
    """Static handler restricted to web_dir with security response headers."""

    def end_headers(self):
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("X-Frame-Options", "DENY")
        self.send_header("Referrer-Policy", "no-referrer")
        self.send_header("Content-Security-Policy", "object-src 'none'; base-uri 'none'; frame-ancestors 'none';")
        super().end_headers()

    def translate_path(self, path: str) -> str:
        resolved = Path(super().translate_path(path)).resolve()
        root = Path(self.directory).resolve()
        try:
            resolved.relative_to(root)
        except ValueError:
            return str(root / "__forbidden__")
        return str(resolved)


def main():
    parser = argparse.ArgumentParser(description="Cineview local LAN HTTPS server for iOS Safari")
    parser.add_argument("port", nargs="?", type=int, default=8443, help="HTTPS port (default: 8443)")
    parser.add_argument("--bind", default=None, help="Interface IP to bind (defaults to detected LAN IP)")
    args = parser.parse_args()

    web_dir = Path(__file__).resolve().parent / "www"
    if not web_dir.exists():
        web_dir = Path(__file__).resolve().parents[2] / "web-core"

    lan_ip = get_lan_ip()
    bind_ip = args.bind if args.bind else lan_ip
    cert, key = ensure_cert(Path.home() / ".config" / "cineview" / "certs", lan_ip)

    handler = functools.partial(HardenedStaticHandler, directory=str(web_dir))
    httpd = http.server.ThreadingHTTPServer((bind_ip, args.port), handler)
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.minimum_version = ssl.TLSVersion.TLSv1_2
    ctx.load_cert_chain(certfile=str(cert), keyfile=str(key))
    httpd.socket = ctx.wrap_socket(httpd.socket, server_side=True)

    print(f"Cineview iOS HTTPS Server running (bound to {bind_ip}:{args.port}):")
    print(f"  Open on iPhone Safari: https://{lan_ip}:{args.port}/index.html")
    print("  Note: Run only on trusted local networks.")
    print("  Tap Share -> Add to Home Screen (or install Cineview-iPhone.mobileconfig)")
    httpd.serve_forever()


if __name__ == "__main__":
    main()

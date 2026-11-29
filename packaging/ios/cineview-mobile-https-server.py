#!/usr/bin/env python3
"""Local HTTPS server for iPhone Safari camera access (WebRTC requires HTTPS on LAN)."""

import functools
import http.server
import os
import socket
import ssl
import subprocess
import sys
from pathlib import Path


def get_lan_ip() -> str:
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.connect(("8.8.8.8", 80))
        ip = s.getsockname()[0]
        s.close()
        return ip
    except Exception:
        return "127.0.0.1"


def ensure_cert(cert_dir: Path, lan_ip: str):
    cert = cert_dir / "cineview-cert.pem"
    key = cert_dir / "cineview-key.pem"
    if cert.exists() and key.exists():
        return cert, key
    cert_dir.mkdir(parents=True, exist_ok=True)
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
            f"subjectAltName=IP:{lan_ip},DNS:cineview.local,IP:127.0.0.1",
        ],
        check=True,
    )
    return cert, key


def main():
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 8443
    web_dir = Path(__file__).resolve().parent / "www"
    if not web_dir.exists():
        web_dir = Path(__file__).resolve().parents[2] / "web-core"

    lan_ip = get_lan_ip()
    cert, key = ensure_cert(Path.home() / ".config" / "cineview" / "certs", lan_ip)

    handler = functools.partial(http.server.SimpleHTTPRequestHandler, directory=str(web_dir))
    httpd = http.server.ThreadingHTTPServer(("0.0.0.0", port), handler)
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(certfile=str(cert), keyfile=str(key))
    httpd.socket = ctx.wrap_socket(httpd.socket, server_side=True)

    print(f"Cineview iOS HTTPS Server running:")
    print(f"  Open on iPhone Safari: https://{lan_ip}:{port}/index.html")
    print(f"  Tap Share -> Add to Home Screen (or install Cineview-iPhone.mobileconfig)")
    httpd.serve_forever()


if __name__ == "__main__":
    main()

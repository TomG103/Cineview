#!/usr/bin/env python3
"""Local HTTPS server for iPhone Safari camera access (WebRTC requires HTTPS on LAN)."""

import argparse
import functools
import http.server
import os
import plistlib
import socket
import ssl
import subprocess
import uuid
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
    ip_marker = cert_dir / "cineview-san.txt"
    hostname_local = f"{socket.gethostname()}.local"
    san_entries = [f"IP:{lan_ip}", f"DNS:{hostname_local}", "DNS:cineview.local", "IP:127.0.0.1"]
    san = ",".join(dict.fromkeys(san_entries))

    if cert.exists() and key.exists() and ip_marker.exists():
        if ip_marker.read_text(encoding="utf-8").strip() == san:
            os.chmod(key, 0o600)
            return cert, key

    cert_dir.mkdir(mode=0o700, parents=True, exist_ok=True)
    os.chmod(cert_dir, 0o700)

    fd = os.open(str(key), os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    os.close(fd)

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
    ip_marker.write_text(san + "\n", encoding="utf-8")
    return cert, key


def build_dynamic_mobileconfig(app_url: str, icon_png: bytes | None) -> bytes:
    webclip: dict = {
        "FullScreen": True,
        "IgnoreManifestScope": True,
        "IsRemovable": True,
        "Label": "Cineview",
        "PayloadDescription": "Installs Cineview Director's Viewfinder as a full-screen iPhone app",
        "PayloadDisplayName": "Cineview WebClip",
        "PayloadIdentifier": "io.cineview.app.webclip",
        "PayloadType": "com.apple.webClip.managed",
        "PayloadUUID": str(uuid.uuid4()).upper(),
        "PayloadVersion": 1,
        "Precomposed": True,
        "URL": app_url,
    }
    if icon_png:
        webclip["Icon"] = icon_png
    profile = {
        "PayloadContent": [webclip],
        "PayloadDescription": "Cineview Cinema Director's Viewfinder — Install full-screen Home Screen app on iPhone/iPad.",
        "PayloadDisplayName": "Cineview Director's Viewfinder",
        "PayloadIdentifier": "io.cineview.app.profile",
        "PayloadOrganization": "Cineview",
        "PayloadRemovalDisallowed": False,
        "PayloadType": "Configuration",
        "PayloadUUID": str(uuid.uuid4()).upper(),
        "PayloadVersion": 1,
    }
    return plistlib.dumps(profile, fmt=plistlib.FMT_XML)


class HardenedStaticHandler(http.server.SimpleHTTPRequestHandler):
    """Static handler restricted to web_dir with security headers & dynamic iOS WebClip."""

    default_host: str = "127.0.0.1:8443"
    icon_png_bytes: bytes | None = None

    def do_GET(self):
        clean = self.path.split("?", 1)[0]
        if clean == "/" or clean == "":
            self.send_response(302)
            self.send_header("Location", "/index.html")
            self.end_headers()
            return
        if clean == "/Cineview-iPhone.mobileconfig":
            host_hdr = self.headers.get("Host") or self.default_host
            safe_host = "".join(ch for ch in host_hdr if ch.isalnum() or ch in ".:-[]")
            app_url = f"https://{safe_host}/index.html"
            payload = build_dynamic_mobileconfig(app_url, self.icon_png_bytes)
            self.send_response(200)
            self.send_header("Content-Type", "application/x-apple-aspen-config")
            self.send_header("Content-Disposition", 'attachment; filename="Cineview-iPhone.mobileconfig"')
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)
            return
        super().do_GET()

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

    here = Path(__file__).resolve().parent
    web_dir = here / "www"
    if not web_dir.exists():
        web_dir = here.parents[1] / "web-core"
        if not web_dir.exists():
            web_dir = here.parents[2] / "web-core"

    icon_bytes = None
    mc_path = here / "Cineview-iPhone.mobileconfig"
    if mc_path.exists():
        try:
            mc = plistlib.loads(mc_path.read_bytes())
            icon_bytes = mc["PayloadContent"][0].get("Icon")
        except Exception:
            icon_bytes = None

    lan_ip = get_lan_ip()
    bind_ip = args.bind if args.bind else lan_ip
    xdg_cfg = Path(os.environ.get("XDG_CONFIG_HOME") or (Path.home() / ".config"))
    cert, key = ensure_cert(xdg_cfg / "cineview" / "certs", lan_ip)

    HardenedStaticHandler.default_host = f"{lan_ip}:{args.port}"
    HardenedStaticHandler.icon_png_bytes = icon_bytes
    handler = functools.partial(HardenedStaticHandler, directory=str(web_dir))
    httpd = http.server.ThreadingHTTPServer((bind_ip, args.port), handler)
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.minimum_version = ssl.TLSVersion.TLSv1_2
    ctx.load_cert_chain(certfile=str(cert), keyfile=str(key))
    httpd.socket = ctx.wrap_socket(httpd.socket, server_side=True)

    print(f"Cineview iOS HTTPS Server running (bound to {bind_ip}:{args.port}):")
    print(f"  1. Open in iPhone Safari:   https://{lan_ip}:{args.port}/index.html")
    print(f"  2. Direct WebClip Profile:  https://{lan_ip}:{args.port}/Cineview-iPhone.mobileconfig")
    print("  3. Or tap Share -> Add to Home Screen in Safari.")
    httpd.serve_forever()


if __name__ == "__main__":
    main()

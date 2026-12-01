#!/usr/bin/env python3
"""Empaqueta, compila nativamente en la tablet (chroot /sysroot) e inicia tablet-gestures."""
import http.server
import os
import socketserver
import tarfile
import telnetlib
import threading
import time

APP_DIR = "/home/danilo/Documentos/TABLET/FUNCIONALIDADES_FINALES/apps/tablet-gestures"
START_PHOSH = "/home/danilo/Documentos/TABLET/FUNCIONALIDADES_FINALES/subsistemas/03_pantalla_rotacion_touch/start_phosh.sh"
TAR_PATH = "/tmp/tablet-gestures.tar.gz"
PORT = 8099

with tarfile.open(TAR_PATH, "w:gz") as tar:
    for item in ["Makefile", "install_gestures.sh", "tablet-gestures-ctl", "src", "protocols"]:
        full = os.path.join(APP_DIR, item)
        if os.path.exists(full):
            tar.add(full, arcname=item)

class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path == "/tablet-gestures.tar.gz":
            data = open(TAR_PATH, "rb").read()
        elif self.path == "/start_phosh.sh":
            data = open(START_PHOSH, "rb").read()
        else:
            self.send_response(404)
            self.end_headers()
            return
        self.send_response(200)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, fmt, *args):
        pass

socketserver.TCPServer.allow_reuse_address = True
server = socketserver.TCPServer(("172.16.42.2", PORT), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()

tn = telnetlib.Telnet("172.16.42.1", 23, timeout=5)
tn.read_until(b"# ", timeout=3)

def cmd(c, to=90):
    tn.write(c.encode() + b"\n")
    return tn.read_until(b"# ", timeout=to).decode("utf-8", errors="replace")

print("[*] Desplegando fuente en /sysroot/usr/src/tablet-gestures...")
print(cmd(f"mkdir -p /sysroot/usr/src/tablet-gestures && wget -q -O /sysroot/tmp/tablet-gestures.tar.gz http://172.16.42.2:{PORT}/tablet-gestures.tar.gz && tar -xzf /sysroot/tmp/tablet-gestures.tar.gz -C /sysroot/usr/src/tablet-gestures"))

print("[*] Actualizando start_phosh.sh...")
print(cmd(f"wget -q -O /sysroot/usr/bin/start_phosh.sh http://172.16.42.2:{PORT}/start_phosh.sh && chmod 755 /sysroot/usr/bin/start_phosh.sh && cp -f /sysroot/usr/bin/start_phosh.sh /bin/start_phosh.sh 2>/dev/null || true"))

print("[*] Compilando e instalando en la tablet (aarch64)...")
print(cmd("chroot /sysroot sh /usr/src/tablet-gestures/install_gestures.sh", to=120))

time.sleep(1.0)
print("=== LOG TABLET_GESTURES ===")
print(cmd("cat /sysroot/var/log/tablet_gestures.log"))

tn.close()
server.shutdown()

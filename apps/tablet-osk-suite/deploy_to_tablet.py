#!/usr/bin/env python3
"""Empaqueta, compila nativamente en la tablet (chroot /sysroot) e inicia tablet-osk-suite."""
import http.server
import os
import socketserver
import tarfile
import telnetlib
import threading
import time

APP_DIR = "/home/danilo/Documentos/TABLET/FUNCIONALIDADES_FINALES/apps/tablet-osk-suite"
START_PHOSH = "/home/danilo/Documentos/TABLET/FUNCIONALIDADES_FINALES/subsistemas/03_pantalla_rotacion_touch/start_phosh.sh"
BT_DAEMON = "/home/danilo/Documentos/TABLET/FUNCIONALIDADES_FINALES/subsistemas/04_wifi_conectividad/tablet_bt_daemon.py"
TAR_PATH = "/tmp/tablet-osk-suite.tar.gz"
PORT = 8098

with tarfile.open(TAR_PATH, "w:gz") as tar:
    for item in ["Makefile", "install_osk.sh", "tablet-osk-ctl", "src", "protocols", "tests"]:
        full = os.path.join(APP_DIR, item)
        if os.path.exists(full):
            tar.add(full, arcname=item)

class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path == "/tablet-osk-suite.tar.gz":
            data = open(TAR_PATH, "rb").read()
        elif self.path == "/start_phosh.sh":
            data = open(START_PHOSH, "rb").read()
        elif self.path == "/tablet_bt_daemon.py":
            data = open(BT_DAEMON, "rb").read()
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

print("[*] Desplegando fuente en /sysroot/usr/src/tablet-osk-suite...")
print(cmd(f"mkdir -p /sysroot/usr/src/tablet-osk-suite && wget -q -O /sysroot/tmp/tablet-osk-suite.tar.gz http://172.16.42.2:{PORT}/tablet-osk-suite.tar.gz && tar -xzf /sysroot/tmp/tablet-osk-suite.tar.gz -C /sysroot/usr/src/tablet-osk-suite"))

print("[*] Actualizando start_phosh.sh...")
print(cmd(f"wget -q -O /sysroot/usr/bin/start_phosh.sh http://172.16.42.2:{PORT}/start_phosh.sh && chmod 755 /sysroot/usr/bin/start_phosh.sh && cp -f /sysroot/usr/bin/start_phosh.sh /bin/start_phosh.sh 2>/dev/null || true"))

print("[*] Actualizando tablet_bt_daemon.py (arranque persistente tras reinicio)...")
print(cmd(f"wget -q -O /sysroot/usr/bin/tablet_bt_daemon.py http://172.16.42.2:{PORT}/tablet_bt_daemon.py && chmod 755 /sysroot/usr/bin/tablet_bt_daemon.py"))

print("[*] Compilando e instalando en la tablet (aarch64)...")
print(cmd("chroot /sysroot sh /usr/src/tablet-osk-suite/install_osk.sh", to=120))

time.sleep(1.0)
print("=== LOG TABLET_OSK ===")
print(cmd("cat /sysroot/var/log/tablet_osk.log"))

tn.close()
server.shutdown()

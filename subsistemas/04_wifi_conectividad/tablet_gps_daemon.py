#!/usr/bin/env python3
"""
tablet_gps_daemon.py - Puente GNSS hardware MediaTek MT6789 (mnld) -> NMEA-0183 TCP / GeoClue2.

Arranca /opt/mnld/mnld (Bionic via /android_compat/bin/linker64 + libprop_shim.so),
escucha tramas NMEA-0183 en @mtk_mnl2hal (108 bytes), las reenvia por TCP en el
puerto 10110 (compatible con GeoClue2 [network-nmea] y gpsd) y registra telemetria
en /tmp/gps_nmea.log y /tmp/gps_status.json.
"""

import json
import os
import select
import signal
import socket
import struct
import subprocess
import sys
import time

NMEA_TCP_PORT = 10110
MNLD_DIR = "/opt/mnld"
LINKER64 = "/android_compat/bin/linker64"
COMPAT_LIB = "/android_compat/lib64"
STATUS_FILE = "/tmp/gps_status.json"
NMEA_LOG = "/tmp/gps_nmea.log"

_running = True


def _on_signal(signum, frame):
    global _running
    _running = False


def ensure_gps_nodes():
    os.makedirs("/data/vendor/gps", exist_ok=True)
    os.makedirs("/vendor/etc", exist_ok=True)
    if os.path.exists(f"{MNLD_DIR}/MNL_Config.xml") and not os.path.exists("/vendor/etc/MNL_Config.xml"):
        try:
            subprocess.call(["cp", "-f", f"{MNLD_DIR}/MNL_Config.xml", "/vendor/etc/MNL_Config.xml"])
        except Exception:
            pass
    for dev, cls_path in [
        ("/dev/gps_pwr", "/sys/class/gps_pwr/gps_pwr/dev"),
        ("/dev/gps_emi", "/sys/class/gpsemi/gps_emi/dev"),
        ("/dev/fw_log_gps", "/sys/class/gpsfwlog/fw_log_gps/dev"),
    ]:
        if not os.path.exists(dev) and os.path.exists(cls_path):
            try:
                maj, minor = open(cls_path).read().strip().split(":")
                os.mknod(dev, 0o666 | 0o020000, os.makedev(int(maj), int(minor)))
            except Exception:
                pass
        try:
            os.chmod(dev, 0o666)
        except Exception:
            pass


def start_mnld():
    subprocess.call("pkill -f '/opt/mnld/mnld' 2>/dev/null || true", shell=True)
    time.sleep(0.2)
    env = os.environ.copy()
    env["LD_LIBRARY_PATH"] = f"{MNLD_DIR}:{COMPAT_LIB}"
    env["LD_PRELOAD"] = f"{MNLD_DIR}/libprop_shim.so"
    log_f = open("/var/log/mnld.log", "wb")
    proc = subprocess.Popen(
        [LINKER64, f"{MNLD_DIR}/mnld"],
        env=env,
        stdout=log_f,
        stderr=log_f,
        stdin=subprocess.DEVNULL,
    )
    return proc, log_f


def send_hal2mnl(tx_sock, cmd_id):
    tx_name = b"\x00mtk_hal2mnl" + b"\x00" * (108 - 12)
    try:
        tx_sock.sendto(struct.pack("<ii", 1, cmd_id), tx_name)
    except Exception:
        pass


def main():
    signal.signal(signal.SIGINT, _on_signal)
    signal.signal(signal.SIGTERM, _on_signal)

    ensure_gps_nodes()

    # 1. Bind abstract UNIX DGRAM socket @mtk_mnl2hal (108 bytes) BEFORE starting mnld
    rx = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
    rx.bind(b"\x00mtk_mnl2hal" + b"\x00" * (108 - 12))
    rx.setblocking(False)

    tx = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)

    # 2. TCP NMEA-0183 server on 127.0.0.1:10110
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", NMEA_TCP_PORT))
    srv.listen(8)
    srv.setblocking(False)
    clients = []

    # 3. Optional Avahi mDNS announcement for GeoClue2 [network-nmea]
    avahi_proc = None
    if subprocess.call("which avahi-publish-service >/dev/null 2>&1", shell=True) == 0:
        try:
            avahi_proc = subprocess.Popen(
                ["avahi-publish-service", "Tablet-MT6789-GPS", "_nmea-0183._tcp", str(NMEA_TCP_PORT), "accuracy=exact"],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
        except Exception:
            avahi_proc = None

    # 4. Launch mnld and trigger GPS_START
    mnld_proc, mnld_log = start_mnld()
    print(f"[tablet_gps] mnld iniciado (PID {mnld_proc.pid}), escuchando @mtk_mnl2hal -> TCP :{NMEA_TCP_PORT}", flush=True)

    time.sleep(2.0)
    send_hal2mnl(tx, 0)    # HAL2MNL_HAL_REBOOT
    time.sleep(0.3)
    send_hal2mnl(tx, 101)  # HAL2MNL_GPS_INIT
    time.sleep(0.3)
    send_hal2mnl(tx, 102)  # HAL2MNL_GPS_START

    nmea_total = 0
    last_gga = ""
    last_rmc = ""
    sats_in_view = 0
    fix_quality = 0
    last_status_write = 0.0

    nmea_out = open(NMEA_LOG, "w")

    try:
        while _running:
            if mnld_proc.poll() is not None:
                print("[tablet_gps] mnld terminó inesperadamente; reiniciando...", flush=True)
                mnld_proc, mnld_log = start_mnld()
                time.sleep(2.0)
                send_hal2mnl(tx, 0)
                time.sleep(0.3)
                send_hal2mnl(tx, 101)
                time.sleep(0.3)
                send_hal2mnl(tx, 102)

            rlist, _, _ = select.select([rx, srv], [], [], 1.0)
            if srv in rlist:
                try:
                    c, _ = srv.accept()
                    c.setblocking(False)
                    clients.append(c)
                except Exception:
                    pass

            if rx in rlist:
                while True:
                    try:
                        data = rx.recv(8192)
                    except BlockingIOError:
                        break
                    except Exception:
                        break
                    if b"$" not in data:
                        continue
                    idx = data.find(b"$")
                    raw = data[idx:].split(b"\x00", 1)[0].decode("ascii", errors="ignore").strip()
                    if not raw.startswith("$"):
                        continue
                    for line in raw.splitlines():
                        line = line.strip()
                        if not line.startswith("$"):
                            continue
                        nmea_total += 1
                        payload = (line + "\r\n").encode("ascii", errors="ignore")
                        nmea_out.write(line + "\n")
                        nmea_out.flush()

                        parts = line.split(",")
                        if line.startswith(("$GPGGA", "$GNGGA")) and len(parts) >= 8:
                            last_gga = line
                            try:
                                fix_quality = int(parts[6]) if parts[6] else 0
                                sats_in_view = int(parts[7]) if parts[7] else sats_in_view
                            except ValueError:
                                pass
                        elif line.startswith(("$GPRMC", "$GNRMC")):
                            last_rmc = line
                        elif line.startswith(("$GPGSV", "$GLGSV", "$GAGSV", "$BDGSV", "$GBGSV")) and len(parts) >= 4:
                            try:
                                sv = int(parts[3]) if parts[3] else 0
                                if sv > sats_in_view:
                                    sats_in_view = sv
                            except ValueError:
                                pass

                        dead = []
                        for c in clients:
                            try:
                                c.sendall(payload)
                            except Exception:
                                dead.append(c)
                        for c in dead:
                            clients.remove(c)
                            try:
                                c.close()
                            except Exception:
                                pass

            now = time.time()
            if now - last_status_write >= 2.0:
                last_status_write = now
                try:
                    with open(STATUS_FILE, "w") as sf:
                        json.dump({
                            "running": True,
                            "mnld_pid": mnld_proc.pid,
                            "nmea_lines": nmea_total,
                            "fix_quality": fix_quality,
                            "sats": sats_in_view,
                            "last_gga": last_gga,
                            "last_rmc": last_rmc,
                            "tcp_port": NMEA_TCP_PORT,
                            "updated_at": int(now),
                        }, sf, indent=2)
                except Exception:
                    pass
    finally:
        send_hal2mnl(tx, 103)  # HAL2MNL_GPS_STOP
        time.sleep(0.2)
        send_hal2mnl(tx, 104)  # HAL2MNL_GPS_CLEANUP
        time.sleep(0.3)
        if mnld_proc.poll() is None:
            mnld_proc.terminate()
            try:
                mnld_proc.wait(timeout=3)
            except Exception:
                mnld_proc.kill()
        if avahi_proc:
            avahi_proc.terminate()
        for c in clients:
            try:
                c.close()
            except Exception:
                pass
        srv.close()
        rx.close()
        tx.close()
        nmea_out.close()
        mnld_log.close()
        print("[tablet_gps] Detenido limpiamente.", flush=True)


if __name__ == "__main__":
    main()

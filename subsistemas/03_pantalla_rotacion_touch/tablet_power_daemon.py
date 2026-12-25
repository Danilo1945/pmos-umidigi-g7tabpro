#!/usr/bin/env python3
# ==============================================================================
# DAEMON MAESTRO DE GESTIÓN DE ENERGÍA, BOTÓN POWER, VOLUMEN, BRILLO Y SUSPENSIÓN
# UMIDIGI G7 Tab Pro (MT6789 Helio G99) - postmarketOS Phosh + GPU Mali-G57
# ==============================================================================
import os
import stat
import sys
import glob
import time
import select
import struct
import fcntl
import subprocess
import threading
import signal

signal.signal(signal.SIGHUP, signal.SIG_IGN)

EVENT_FORMAT = 'llHHI'
EVENT_SIZE = struct.calcsize(EVENT_FORMAT)
EV_KEY = 1
EV_REL = 2
EV_ABS = 3

KEY_VOLUMEDOWN = 114
KEY_VOLUMEUP   = 115
KEY_POWER      = 116

EVIOCGRAB = 0x40044590

MIN_SAFE_BRIGHTNESS = 10
MAX_SAFE_BRIGHTNESS = 255

is_screen_on = True
saved_backlight_level = 35
last_power_press_time = 0.0
touch_grab_fds = []

# Control de inactividad en 2 etapas (Etapa 1: atenuar -> bloquear y apagar pantalla; Etapa 2: suspensión profunda s2idle)
last_activity_time = time.monotonic()
is_dimmed_by_idle = False
pre_dim_backlight = None
screen_off_since = None
deep_suspend_pending_delay = None
was_charging_standby = False
_idle_lock = threading.Lock()
_idle_dconf_mtime = 0.0
_active_inhibitors = {}
_next_inhibitor_cookie = 1
_idle_settings_cache = {
    "screen_timeout": 120,
    "batt_timeout": 300,
    "batt_type": "suspend",
    "ac_timeout": 600,
    "ac_type": "suspend",
}

current_sensor_orientation = "bottom-up"
sensor_dbus_conn = None
login1_dbus_conn = None
_cached_session_addr = None
_cached_session_conn = None

BACKLIGHT_PATHS = [
    "/sys/devices/platform/soc/soc:mtk_leds/leds/lcd-backlight/brightness",
    "/sys/class/leds/lcd-backlight/brightness",
]

def release_static_backlight_locks():
    """Libera bloqueos estáticos de depuración para permitir que este daemon apague la pantalla en reposo."""
    subprocess.run("killall -9 backlight_lock backlight_guard 2>/dev/null || true", shell=True)
    for bp in BACKLIGHT_PATHS:
        subprocess.run(f"umount -l {bp} 2>/dev/null || true", shell=True)
        subprocess.run(f"chmod 666 {bp} 2>/dev/null || true", shell=True)

_cached_phosh_pid = None

def get_session_dbus_address():
    """Obtiene siempre la dirección D-Bus de la sesión activa de Phosh en tiempo real sin fork de subprocesos."""
    global _cached_phosh_pid, _cached_session_addr
    if _cached_phosh_pid and _cached_session_addr and os.path.exists(f"/proc/{_cached_phosh_pid}/comm"):
        try:
            with open(f"/proc/{_cached_phosh_pid}/comm", "r") as f:
                if f.read().strip() == "phosh":
                    if _cached_session_addr.startswith("unix:path="):
                        sock_path = _cached_session_addr.split("unix:path=", 1)[1].split(",", 1)[0]
                        if os.path.exists(sock_path):
                            return _cached_session_addr
                    else:
                        return _cached_session_addr
        except Exception:
            pass

    _cached_phosh_pid = None
    _cached_session_addr = None

    for pdir in glob.glob("/proc/[0-9]*"):
        try:
            with open(f"{pdir}/comm", "r") as cf:
                if cf.read().strip() != "phosh":
                    continue
            with open(f"{pdir}/environ", "rb") as ef:
                for item in ef.read().split(b"\0"):
                    if item.startswith(b"DBUS_SESSION_BUS_ADDRESS="):
                        addr = item.split(b"=", 1)[1].decode("utf-8")
                        _cached_phosh_pid = os.path.basename(pdir)
                        _cached_session_addr = addr
                        os.environ["DBUS_SESSION_BUS_ADDRESS"] = addr
                        return addr
        except Exception:
            pass
    return os.environ.get("DBUS_SESSION_BUS_ADDRESS")

def get_phosh_session_bus():
    """Crea o reutiliza una conexión Gio.DBusConnection directa al bus de sesión actual de Phosh."""
    global _cached_session_addr, _cached_session_conn, _cached_phosh_pid
    addr = get_session_dbus_address()
    if not addr:
        return None
    from gi.repository import Gio
    if _cached_session_conn is not None and _cached_session_addr == addr and not _cached_session_conn.is_closed():
        return _cached_session_conn
    try:
        flags = Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION
        _cached_session_conn = Gio.DBusConnection.new_for_address_sync(addr, flags, None, None)
        _cached_session_addr = addr
        return _cached_session_conn
    except Exception as e:
        print(f"[-] Error conectando al bus de sesión ({addr}): {e}", flush=True)
        _cached_session_conn = None
        _cached_session_addr = None
        _cached_phosh_pid = None
        return None

def grab_touchscreen(grab=True):
    """Bloquea el panel táctil mientras la pantalla está apagada para evitar toques fantasma."""
    global touch_grab_fds
    if not grab:
        for fd in touch_grab_fds:
            try:
                fcntl.ioctl(fd, EVIOCGRAB, 0)
            except Exception:
                pass
            try:
                os.close(fd)
            except Exception:
                pass
        touch_grab_fds = []
        return

    if touch_grab_fds:
        return
    for ev in sorted(glob.glob('/dev/input/event*')):
        try:
            ev_name = os.path.basename(ev)
            name_file = f"/sys/class/input/{ev_name}/device/name"
            if os.path.exists(name_file):
                with open(name_file, "r") as f:
                    dname = f.read().strip().lower()
                if "chipone" in dname or "tddi" in dname or "fts" in dname:
                    fd = os.open(ev, os.O_RDONLY | os.O_NONBLOCK)
                    fcntl.ioctl(fd, EVIOCGRAB, 1)
                    touch_grab_fds.append(fd)
        except Exception:
            pass

def get_current_backlight():
    for bp in BACKLIGHT_PATHS:
        try:
            if os.path.exists(bp):
                with open(bp, "r") as f:
                    return int(f.read().strip())
        except Exception:
            pass
    return saved_backlight_level

def set_backlight_hardware(level):
    level = int(level)
    if level != 0:
        level = max(MIN_SAFE_BRIGHTNESS, min(MAX_SAFE_BRIGHTNESS, level))
    for bp in BACKLIGHT_PATHS:
        try:
            if os.path.exists(bp):
                with open(bp, "w") as f:
                    f.write(f"{level}\n")
                break
        except Exception:
            pass
    for dp in ["/run/dummy_brightness", "/sysroot/run/dummy_brightness"]:
        try:
            if os.path.exists(dp):
                with open(dp, "w") as f:
                    f.write(f"{level}\n")
        except Exception:
            pass

def set_cpu_and_gpu_power(active=True):
    if active:
        # 1. Reanimar núcleos secundarios 1 a 7 si estaban apagados
        for c in range(1, 8):
            p = f"/sys/devices/system/cpu/cpu{c}/online"
            try:
                if os.path.exists(p):
                    with open(p, "w") as f:
                        f.write("1\n")
            except Exception:
                pass

        # 2. Gobernador dinámico eficiente schedutil (escala 500 MHz - 2.2 GHz bajo demanda real)
        for g in glob.glob("/sys/devices/system/cpu/cpu*/cpufreq/scaling_governor"):
            try:
                with open(g, "w") as f:
                    f.write("schedutil\n")
            except Exception:
                pass
        try:
            if os.path.exists("/proc/sys/kernel/sched_util_clamp_min"):
                with open("/proc/sys/kernel/sched_util_clamp_min", "w") as f:
                    f.write("0\n")
        except Exception:
            pass

        # 2.5. Deshabilitar estados cpuidle profundos (state3..6: mcusysoff, system_mem, system_pll, system_bus)
        # mientras la pantalla está activa para evitar que el SoC apague clk26m/infra_bus y pierda
        # interrupciones edge de mtk-kpd (botones físicos de volumen) cuando no hay audio reproduciéndose.
        for c in range(8):
            for st in (3, 4, 5, 6):
                dp = f"/sys/devices/system/cpu/cpu{c}/cpuidle/state{st}/disable"
                try:
                    if os.path.exists(dp):
                        with open(dp, "w") as f:
                            f.write("1\n")
                except Exception:
                    pass

        # 3. Escalado dinámico DVFS de GPU ARM Mali-G57 MC2 (390 - 880 MHz) y bus DRAM LPDDR4X (DVFSRC)
        try:
            if os.path.exists("/proc/gpufreqv2/limit_table"):
                with open("/proc/gpufreqv2/limit_table", "w") as f:
                    f.write("switch 2 0 0\n")  # Desactivar falso techo THERMAL_AP (OPP 37) cuando las zonas térmicas no están pobladas
            if os.path.exists("/proc/gpufreqv2/fix_target_opp_index"):
                with open("/proc/gpufreqv2/fix_target_opp_index", "w") as f:
                    f.write("-1\n")  # Habilitar DVFS dinámico en lugar de clavar 812 MHz fijos
            for mf in glob.glob("/sys/class/devfreq/*mali/min_freq"):
                with open(mf, "w") as f:
                    f.write("390000000\n")
            for mf in glob.glob("/sys/class/devfreq/*mali/max_freq"):
                with open(mf, "w") as f:
                    f.write("880000000\n")
            for mg in glob.glob("/sys/class/devfreq/*mali/governor"):
                with open(mg, "w") as f:
                    f.write("simple_ondemand\n")
            for dg in glob.glob("/sys/class/devfreq/*dvfsrc*/governor"):
                with open(dg, "w") as f:
                    f.write("simple_ondemand\n")
        except Exception:
            pass
    else:
        # Reposo / Deep Standby:
        # 1. CPU0 al mínimo (powersave a 500 MHz) y uclamp_min en 0
        try:
            if os.path.exists("/proc/sys/kernel/sched_util_clamp_min"):
                with open("/proc/sys/kernel/sched_util_clamp_min", "w") as f:
                    f.write("0\n")
        except Exception:
            pass
        g0 = "/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor"
        try:
            if os.path.exists(g0):
                with open(g0, "w") as f:
                    f.write("powersave\n")
        except Exception:
            pass

        # 2. Apagar núcleos 1 a 7 (CPU Hotplug para cortar corriente estática masivamente)
        for c in range(1, 8):
            p = f"/sys/devices/system/cpu/cpu{c}/online"
            try:
                if os.path.exists(p):
                    with open(p, "w") as f:
                        f.write("0\n")
            except Exception:
                pass

        # 2.5. Rehabilitar estados cpuidle profundos en cpu0 durante reposo para máximo ahorro de batería
        for st in (3, 4, 5, 6):
            dp = f"/sys/devices/system/cpu/cpu0/cpuidle/state{st}/disable"
            try:
                if os.path.exists(dp):
                    with open(dp, "w") as f:
                        f.write("0\n")
            except Exception:
                pass

        # 3. Fijar GPU Mali y bus DRAM DVFSRC a frecuencia mínima en standby
        try:
            if os.path.exists("/proc/gpufreqv2/fix_target_opp_index"):
                with open("/proc/gpufreqv2/fix_target_opp_index", "w") as f:
                    f.write("37\n")
            for mf in glob.glob("/sys/class/devfreq/*mali/min_freq"):
                with open(mf, "w") as f:
                    f.write("390000000\n")
            for mf in glob.glob("/sys/class/devfreq/*mali/max_freq"):
                with open(mf, "w") as f:
                    f.write("390000000\n")
            for mg in glob.glob("/sys/class/devfreq/*mali/governor"):
                with open(mg, "w") as f:
                    f.write("powersave\n")
            for dg in glob.glob("/sys/class/devfreq/*dvfsrc*/governor"):
                with open(dg, "w") as f:
                    f.write("powersave\n")
        except Exception:
            pass

def lock_screen():
    """Activa el bloqueo de pantalla de Phosh (org.gnome.ScreenSaver.Lock) de forma limpia y síncrona."""
    global _cached_session_conn, _cached_session_addr, _cached_phosh_pid
    from gi.repository import Gio
    for attempt in range(2):
        try:
            bus = get_phosh_session_bus()
            if not bus:
                return
            bus.call_sync(
                'org.gnome.ScreenSaver',
                '/org/gnome/ScreenSaver',
                'org.gnome.ScreenSaver',
                'Lock',
                None,
                None,
                Gio.DBusCallFlags.NONE,
                1000,
                None
            )
            print("[+] Pantalla bloqueada en Phosh (ScreenSaver.Lock).", flush=True)
            return
        except Exception as e:
            _cached_session_conn = None
            _cached_session_addr = None
            _cached_phosh_pid = None
            if attempt == 1:
                print(f"[-] Error en ScreenSaver.Lock: {e}", flush=True)

saved_transform = "180"

def get_current_transform():
    """Lee la transformación actual de DSI-1 (ej. '180', '90', '270', 'normal') sin fork de shell ni LD_PRELOAD."""
    try:
        env = {
            "PATH": "/usr/bin:/bin:/usr/sbin:/sbin",
            "WAYLAND_DISPLAY": "wayland-0",
            "XDG_RUNTIME_DIR": "/tmp/runtime-root",
        }
        args = ["/usr/bin/wlr-randr"] if os.path.exists("/usr/bin/wlr-randr") else ["chroot", "/sysroot", "/usr/bin/wlr-randr"]
        out = subprocess.check_output(args, env=env, stderr=subprocess.DEVNULL, timeout=1.0).decode()
        for line in out.splitlines():
            line = line.strip()
            if line.startswith("Transform:"):
                val = line.split(":", 1)[1].strip()
                if val in ("normal", "90", "180", "270"):
                    return val
    except Exception:
        pass
    return saved_transform

def optimize_thread_affinities():
    """Asigna los hilos críticos de composición (phoc) y renderizado/video (firefox) a los núcleos rápidos Cortex-A76 (CPU 6-7)."""
    if not is_screen_on or _sleeping_in_kernel or not hasattr(os, "sched_setaffinity"):
        return
    try:
        for pdir in glob.glob("/proc/[0-9]*"):
            try:
                with open(f"{pdir}/comm", "r") as f:
                    pcomm = f.read().strip()
            except Exception:
                continue
            pid = int(os.path.basename(pdir))
            if pcomm == "phoc":
                try:
                    os.sched_setaffinity(pid, {6, 7})
                    os.setpriority(os.PRIO_PROCESS, pid, -10)
                except Exception:
                    pass
            elif pcomm in ("firefox-real", "firefox", "Isolated Web Co", "RDD Process", "Utility Process", "Web Content"):
                for tdir in glob.glob(f"{pdir}/task/[0-9]*"):
                    try:
                        tid = int(os.path.basename(tdir))
                        with open(f"{tdir}/comm", "r") as tf:
                            tcomm = tf.read().strip()
                        if tcomm in ("Renderer", "SwComposite", "Compositor", "WRRenderBackend#1", "WRSceneBuilder#1"):
                            os.sched_setaffinity(tid, {6, 7})
                            os.setpriority(os.PRIO_PROCESS, tid, -5)
                        elif tcomm in ("Isolated Web Co", "MediaSupervisor", "RemVidChild", "ImageBridgeChld") or tcomm.startswith(("MediaPDecoder", "FFmpegVideo", "dav1d-worker")):
                            os.sched_setaffinity(tid, {4, 5, 6, 7})
                            os.setpriority(os.PRIO_PROCESS, tid, -4)
                    except Exception:
                        pass
    except Exception:
        pass

def check_and_remap_rotation():
    """Mapea el botón Rotar de Phosh entre 180° (vertical derecho) y 90° (horizontal del lado del estuche)."""
    global saved_transform
    if not is_screen_on or _sleeping_in_kernel or time.time() < _resume_lock_until:
        return
    curr = get_current_transform()
    if curr == saved_transform:
        return
    if curr in ("180", "90"):
        saved_transform = curr
        return
    if curr == "normal":
        target = "90" if saved_transform == "180" else "180"
    elif curr == "270":
        target = "90"
    else:
        return
    saved_transform = target
    wlr_bin = "/usr/bin/wlr-randr" if os.path.exists("/usr/bin/wlr-randr") else "chroot /sysroot /usr/bin/wlr-randr"
    try:
        subprocess.call(
            f"WAYLAND_DISPLAY=wayland-0 XDG_RUNTIME_DIR=/tmp/runtime-root {wlr_bin} --output DSI-1 --transform {target} 2>/dev/null || true",
            shell=True,
        )
        print(f"[*] Rotación remapeada: {curr} -> {target}", flush=True)
    except Exception:
        pass

def ensure_desired_orientation(force=False, async_exec=False):
    global saved_transform
    target_transform = saved_transform
    wlr_bin = "/usr/bin/wlr-randr" if os.path.exists("/usr/bin/wlr-randr") else "chroot /sysroot /usr/bin/wlr-randr"
    try:
        if not force:
            cmd_check = f"WAYLAND_DISPLAY=wayland-0 XDG_RUNTIME_DIR=/tmp/runtime-root {wlr_bin} 2>/dev/null || true"
            out = subprocess.check_output(cmd_check, shell=True, stderr=subprocess.DEVNULL).decode().strip()
            if "Enabled: yes" in out and f"Transform: {target_transform}" in out:
                return
        cmd = f"WAYLAND_DISPLAY=wayland-0 XDG_RUNTIME_DIR=/tmp/runtime-root {wlr_bin} --output DSI-1 --on --transform {target_transform} 2>/dev/null || true"
        if async_exec:
            subprocess.Popen(cmd, shell=True)
        else:
            subprocess.call(cmd, shell=True)
    except Exception:
        pass

def _read_dsi_dpms():
    try:
        with open("/sys/class/drm/card0/card0-DSI-1/dpms", "r") as f:
            return f.read().strip()
    except Exception:
        return ""

def set_display_output(on=True):
    """Enciende o apaga físicamente la salida DSI-1 usando el PowerSaveMode nativo de Phosh (DPMS sin destruir wl_output ni corromper el Lockscreen)."""
    global saved_transform, _cached_session_conn, _cached_session_addr, _cached_phosh_pid
    target_dpms = "On" if on else "Off"
    mode_val = 0 if on else 3
    dbus_ok = False
    try:
        from gi.repository import Gio, GLib
        for attempt in range(2):
            try:
                bus = get_phosh_session_bus()
                if not bus:
                    break
                bus.call_sync(
                    'org.gnome.Mutter.DisplayConfig',
                    '/org/gnome/Mutter/DisplayConfig',
                    'org.freedesktop.DBus.Properties',
                    'Set',
                    GLib.Variant('(ssv)', (
                        'org.gnome.Mutter.DisplayConfig',
                        'PowerSaveMode',
                        GLib.Variant('i', mode_val),
                    )),
                    None,
                    Gio.DBusCallFlags.NONE,
                    1000,
                    None
                )
                dbus_ok = True
                break
            except Exception as e:
                _cached_session_conn = None
                _cached_session_addr = None
                _cached_phosh_pid = None
                if attempt == 1:
                    print(f"[-] Error en DisplayConfig.PowerSaveMode={mode_val}: {e}", flush=True)
    except Exception:
        pass

    if dbus_ok:
        for _ in range(12):
            if _read_dsi_dpms() == target_dpms:
                return
            time.sleep(0.05)

    # Fallback a wlr-randr únicamente si PowerSaveMode no logró cambiar el estado DPMS
    if _read_dsi_dpms() == target_dpms:
        return
    target_transform = saved_transform
    wlr_bin = "/usr/bin/wlr-randr" if os.path.exists("/usr/bin/wlr-randr") else "chroot /sysroot /usr/bin/wlr-randr"
    try:
        if on:
            cmd = f"WAYLAND_DISPLAY=wayland-0 XDG_RUNTIME_DIR=/tmp/runtime-root {wlr_bin} --output DSI-1 --on --transform {target_transform} 2>/dev/null || true"
        else:
            cmd = f"WAYLAND_DISPLAY=wayland-0 XDG_RUNTIME_DIR=/tmp/runtime-root {wlr_bin} --output DSI-1 --off 2>/dev/null || true"
        subprocess.call(cmd, shell=True)
    except Exception:
        pass

_wifi_disabled_by_s2idle = False
_wifi_recover_lock = threading.Lock()
_last_wifi_recover_ts = 0.0

def ensure_mtk_wifi_interface(force=False):
    """Recupera wlan0 tras un reset de hardware ConnSys MT6631 ([WMT-CORE] opfunc_hw_rst -> WIFI-HW: missing)."""
    global _last_wifi_recover_ts
    if os.path.exists("/sys/class/net/wlan0"):
        return True
    if os.path.exists("/tmp/wmt_wifi_start.lock"):
        return False
    if not os.path.exists("/dev/wmtWifi"):
        return False
    now = time.monotonic()
    if not force and (now - _last_wifi_recover_ts < 20.0):
        return False
    if not _wifi_recover_lock.acquire(blocking=False):
        return False
    try:
        _last_wifi_recover_ts = now
        # Verificar si el usuario apagó el Wi-Fi intencionalmente en NetworkManager
        nm_bin = "/usr/bin/nmcli" if os.path.exists("/usr/bin/nmcli") else "chroot /sysroot /usr/bin/nmcli"
        try:
            st = subprocess.check_output(f"{nm_bin} radio wifi 2>/dev/null || true", shell=True, text=True, timeout=3).strip().lower()
            if st == "disabled" and not force:
                return False
        except Exception:
            pass

        print("[!] Interfaz wlan0 ausente (posible reset ConnSys MT6631): reencendiendo /dev/wmtWifi...", flush=True)
        try:
            with open("/dev/wmtWifi", "w") as f:
                f.write("1\n")
        except Exception as e:
            print(f"[-] Error escribiendo /dev/wmtWifi: {e}", flush=True)
            return False

        for _ in range(30):
            if os.path.exists("/sys/class/net/wlan0/ifindex"):
                break
            time.sleep(0.15)

        if not os.path.exists("/sys/class/net/wlan0/ifindex"):
            print("[-] wlan0 no reapareció tras reencender /dev/wmtWifi.", flush=True)
            return False

        try:
            with open("/sys/class/net/wlan0/ifindex", "r") as f:
                ifidx = f.read().strip()
            udev_content = (
                "I:243319448\n"
                "E:DEVPATH=/devices/platform/soc/18000000.wifi/net/wlan0\n"
                "E:DEVTYPE=wlan\n"
                "E:ID_NET_DRIVER=wlan\n"
                f"E:IFINDEX={ifidx}\n"
                "E:INTERFACE=wlan0\n"
                "E:SUBSYSTEM=net\n"
                "E:SYSTEMD_READY=1\n"
                "E:USEC_INITIALIZED=243319448\n"
                "TAGS=:systemd:\n"
            )
            for udir in ("/run/udev/data", "/sysroot/run/udev/data"):
                if os.path.isdir(os.path.dirname(udir)):
                    os.makedirs(udir, exist_ok=True)
                    with open(f"{udir}/n{ifidx}", "w") as uf:
                        uf.write(udev_content)
        except Exception:
            pass

        subprocess.call("ip link set wlan0 up 2>/dev/null || true", shell=True)
        subprocess.call(f"{nm_bin} device set wlan0 managed yes 2>/dev/null || true", shell=True)
        subprocess.call(f"{nm_bin} radio wifi on 2>/dev/null || true", shell=True)
        # Si NetworkManager aún reporta WIFI-HW missing, reiniciar NM para que relea el nuevo ifindex
        try:
            hw = subprocess.check_output(f"{nm_bin} radio 2>/dev/null || true", shell=True, text=True, timeout=3)
            if "missing" in hw.splitlines()[-1].lower():
                subprocess.call("killall NetworkManager 2>/dev/null || true; sleep 0.4; /usr/sbin/NetworkManager 2>/dev/null &", shell=True)
                time.sleep(1.5)
                subprocess.call(f"{nm_bin} device set wlan0 managed yes 2>/dev/null || true", shell=True)
        except Exception:
            pass
        print("[+] Interfaz wlan0 recuperada y registrada en NetworkManager.", flush=True)
        return True
    finally:
        _wifi_recover_lock.release()

def _emit_prepare_for_sleep(sleeping):
    """Notifica PrepareForSleep(bool) en org.freedesktop.login1 para despertar/dormir NetworkManager."""
    if login1_dbus_conn:
        try:
            from gi.repository import GLib
            login1_dbus_conn.emit_signal(
                None, '/org/freedesktop/login1', 'org.freedesktop.login1.Manager',
                'PrepareForSleep', GLib.Variant('(b)', (bool(sleeping),))
            )
        except Exception:
            pass

def set_wifi_radio(on=True):
    """Activa o desactiva el radio Wi-Fi y sincroniza /dev/wmtWifi + rfkill + NetworkManager."""
    nm_bin = "/usr/bin/nmcli" if os.path.exists("/usr/bin/nmcli") else "chroot /sysroot /usr/bin/nmcli"
    rfkill_bin = "/usr/sbin/rfkill" if os.path.exists("/usr/sbin/rfkill") else "rfkill"
    try:
        if on:
            _emit_prepare_for_sleep(False)
            time.sleep(0.15)
            if os.path.exists("/dev/wmtWifi"):
                try:
                    subprocess.run(["/bin/sh", "-c", "echo 1 > /dev/wmtWifi"], timeout=3, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                    time.sleep(0.4)
                except Exception:
                    pass
            if not os.path.exists("/sys/class/net/wlan0"):
                ensure_mtk_wifi_interface(force=True)
            subprocess.call(f"{rfkill_bin} unblock wifi 2>/dev/null || true", shell=True)
            subprocess.call("ip link set wlan0 up 2>/dev/null || true", shell=True)
            subprocess.call(f"{nm_bin} networking on 2>/dev/null || true", shell=True)
            subprocess.call(f"{nm_bin} radio wifi on 2>/dev/null || true", shell=True)
            subprocess.call(f"{nm_bin} device set wlan0 managed yes 2>/dev/null || true", shell=True)
        else:
            subprocess.call(f"{nm_bin} radio wifi off 2>/dev/null || ip link set wlan0 down 2>/dev/null || true", shell=True)
            if os.path.exists("/dev/wmtWifi"):
                try:
                    subprocess.run(["/bin/sh", "-c", "echo 0 > /dev/wmtWifi"], timeout=2, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                    time.sleep(0.3)
                except Exception:
                    pass
    except Exception:
        pass

def is_pc_usb_connected():
    """Devuelve True si el USB gadget está enumerado por un host PC."""
    try:
        with open("/sys/class/udc/musb-hdrc/state", "r") as f:
            return f.read().strip().lower() == "configured"
    except Exception:
        return False

def read_battery_temp_c():
    """Lee la temperatura real de la celda en °C (fallback 25.0°C)."""
    try:
        with open("/sys/class/power_supply/battery/temp", "r") as f:
            val = int(f.read().strip())
            t = val / 10.0
            if -20.0 <= t <= 85.0:
                return t
    except Exception:
        pass
    return 25.0

def read_vbus_mv():
    """Lee el voltaje físico VBUS (en mV) desde el ADC del Sub-PMIC MT6375 o AUXADC VCDT. Retorna None si no se pudo leer ningún ADC."""
    # 1. ADC del Sub-PMIC MT6375 (escala = 6.25 mV por cuenta; 0 cuando no hay cable)
    for adc in glob.glob("/sys/bus/iio/devices/iio:device*/in_voltage1_raw"):
        try:
            with open(adc, "r") as f:
                raw = int(f.read().strip())
            if raw >= 0:
                return int(raw * 6.25)
        except Exception:
            pass
    # 2. Alternativa: divisor VCDT en AUXADC (escala ~9.4 mV por unidad de _input)
    for adc in glob.glob("/sys/bus/iio/devices/iio:device*/in_voltage2_VCDT_input"):
        try:
            with open(adc, "r") as f:
                val = int(f.read().strip())
            if val >= 0:
                return int(val * 9.4)
        except Exception:
            pass
    return None

def is_usb_charger_connected():
    """Detecta si el cargador USB está físicamente conectado midiendo VBUS >= 3.8V (sin confiar en musb-hdrc/state que queda pegado en 'configured' al desconectar)."""
    vbus_mv = read_vbus_mv()
    if vbus_mv is not None:
        return vbus_mv >= 3800
    for p in [
        "/sys/class/power_supply/11017000.i2c:mt6375@34:chg/online",
        "/sys/devices/platform/soc/11017000.i2c/i2c-5/5-0034/11017000.i2c:mt6375@34:chg/power_supply/11017000.i2c:mt6375@34:chg/online",
    ]:
        try:
            if os.path.exists(p):
                with open(p, "r") as f:
                    if f.read().strip() == "1":
                        return True
        except Exception:
            pass
    return False

def kick_hardware_charger(force=False):
    """Refresca el watchdog de 40s y aplica carga rápida MT6375 (3A pared / 2A PC, 4.40V CV, JEITA) sin spamear online=1/BC1.2."""
    chg_dir = "/sys/class/power_supply/11017000.i2c:mt6375@34:chg"
    if not os.path.exists(chg_dir):
        return
    temp_c = read_battery_temp_c()
    allow_charge = True
    if temp_c <= 0.0 or temp_c >= 52.0:
        allow_charge = False
        cv, aicr, ichg = "4240", "500", "500"
    elif temp_c >= 45.0:
        cv, aicr, ichg = "4240", "1500", "1500"
    elif temp_c < 10.0:
        cv, aicr, ichg = "4350", "1500", "1000"
    else:
        cv = "4400"
        if is_pc_usb_connected():
            aicr, ichg = "2000", "2000"
        else:
            aicr, ichg = "3000", "3000"

    # Solo escribir online=1 si estaba en 0 (evitar relanzar mt6375_chg_bc12_work_func cada ciclo)
    try:
        with open(f"{chg_dir}/online", "r") as f:
            online_cur = f.read().strip()
        if online_cur != "1":
            with open(f"{chg_dir}/online", "w") as f:
                f.write("1\n")
    except Exception:
        pass

    for attr, val in [
        ("input_voltage_limit", "4400"),
        ("constant_charge_voltage", cv),
        ("input_current_limit", aicr),
        ("constant_charge_current", ichg),
        ("status", "1" if allow_charge else "0"),
    ]:
        try:
            with open(f"{chg_dir}/{attr}", "w") as f:
                f.write(f"{val}\n")
        except Exception:
            pass

def enter_kernel_s2idle():
    """Intenta suspender el SoC en s2idle (/sys/power/state = mem). Retorna True si durmió y despertó."""
    for attempt in range(4):
        try:
            with open("/sys/power/state", "w") as f:
                f.write("mem\n")
            return True
        except Exception as e:
            print(f"[-] Intento {attempt+1} de s2idle falló ({e}), reintentando...", flush=True)
            time.sleep(0.5)
    return False

_bt_was_running = False
_resume_lock_until = 0.0
_sleeping_in_kernel = False
_in_s2idle_loop = False
_power_key_wake_event = threading.Event()
_power_state_lock = threading.Lock()

def _set_wdt_pet_paused(paused=True):
    """Envía SIGUSR1 (desarmar TOPRGU para s2idle) o SIGUSR2 (rearmar tras despertar) a wdt_pet."""
    sig = "-USR1" if paused else "-USR2"
    try:
        subprocess.call(f"killall {sig} wdt_pet 2>/dev/null || pkill {sig} -x wdt_pet 2>/dev/null || true", shell=True)
    except Exception:
        pass

_waydroid_frozen = False

def _set_heavy_apps_frozen(freeze=True):
    """Congela/descongela Waydroid (LXC), phoc y tablet-rotate-suggest durante s2idle para eliminar consumo en despertares internos."""
    global _waydroid_frozen
    try:
        if freeze:
            subprocess.call("killall -STOP phoc tablet-rotate-suggest 2>/dev/null || true", shell=True)
            if subprocess.run("pgrep -f 'lxc-start.*waydroid' >/dev/null 2>&1", shell=True).returncode == 0:
                subprocess.call("lxc-freeze -P /var/lib/waydroid/lxc -n waydroid 2>/dev/null || true", shell=True)
                _waydroid_frozen = True
                print("[*] Contenedor Waydroid congelado (lxc-freeze) para s2idle.", flush=True)
        else:
            if _waydroid_frozen:
                subprocess.call("lxc-unfreeze -P /var/lib/waydroid/lxc -n waydroid 2>/dev/null || true", shell=True)
                _waydroid_frozen = False
            subprocess.call("killall -CONT phoc tablet-rotate-suggest 2>/dev/null || true", shell=True)
    except Exception:
        pass

def _read_last_resume_reason():
    try:
        with open("/sys/kernel/wakeup_reasons/last_resume_reason", "r") as f:
            return f.read().strip().replace("\n", " | ")
    except Exception:
        return ""

def _run_s2idle_loop():
    """Entra en s2idle y reingresa automáticamente ante despertares espurios (alarmtimer/RTC/gauge) sin encender pantalla."""
    global _sleeping_in_kernel, _in_s2idle_loop, _resume_lock_until, _bt_was_running, _wifi_disabled_by_s2idle

    # Congelar Waydroid, phoc y rotate-suggest antes de s2idle profundo
    _set_heavy_apps_frozen(freeze=True)

    # Desactivar Bluetooth y Wi-Fi antes de s2idle profundo
    bt_check = subprocess.run("pgrep -f tablet_bt_daemon.py >/dev/null 2>&1", shell=True)
    if bt_check.returncode == 0:
        _bt_was_running = True
        subprocess.call("pkill -f tablet_bt_daemon.py 2>/dev/null || true; pkill -f btattach 2>/dev/null || true", shell=True)

    _wifi_disabled_by_s2idle = True
    set_wifi_radio(on=False)
    _emit_prepare_for_sleep(True)

    set_cpu_and_gpu_power(active=False)
    subprocess.call("sync", shell=True)
    time.sleep(0.5)

    # CRÍTICO: Desarmar el watchdog hardware TOPRGU (timeout máx 31s, sin callback suspend en mtk_wdt.ko)
    # antes de congelar el espacio de usuario en s2idle para evitar reinicios automáticos a los 31s.
    _set_wdt_pet_paused(paused=True)
    time.sleep(0.25)

    _in_s2idle_loop = True
    try:
        while not is_screen_on:
            _power_key_wake_event.clear()
            print("[*] Entrando en /sys/power/state -> mem (s2idle, WDT desarmado)...", flush=True)
            t_start_boot = time.clock_gettime(time.CLOCK_BOOTTIME)
            _sleeping_in_kernel = True
            slept = enter_kernel_s2idle()
            _sleeping_in_kernel = False

            if not slept:
                print("[-] No se pudo entrar en s2idle; quedando en reposo profundo por software.", flush=True)
                return

            # Dar 0.60s al hilo principal para entregar KEY_POWER (incluye debounce de 100-250ms de hall.ko)
            if _power_key_wake_event.wait(timeout=0.60):
                _resume_lock_until = time.monotonic() + 1.5
                print("[*] Hardware despertó de s2idle por botón Power/Hall!", flush=True)
                _set_wdt_pet_paused(paused=False)
                _set_heavy_apps_frozen(freeze=False)
                wake_tablet()
                return

            # Si se conectó un cargador durante s2idle, pasar a Smart Charging Standby con carga rápida
            if is_usb_charger_connected():
                print("[*] Cargador detectado al salir de s2idle -> Smart Charging Standby (carga rápida).", flush=True)
                _set_wdt_pet_paused(paused=False)
                kick_hardware_charger(force=True)
                return

            # Despertar interno/espurio (p. ej. alarmtimer de mt6358_battery o RTC): volver a dormir SIN encender pantalla
            elapsed_real = time.clock_gettime(time.CLOCK_BOOTTIME) - t_start_boot
            reason = _read_last_resume_reason()
            print(f"[*] Despertar interno tras {elapsed_real:.1f}s reales en s2idle (motivo='{reason}'): reingresando en s2idle...", flush=True)
            if elapsed_real < 2.0:
                time.sleep(1.5)
    finally:
        _sleeping_in_kernel = False
        _in_s2idle_loop = False
        _set_wdt_pet_paused(paused=False)
        _set_heavy_apps_frozen(freeze=False)
        _emit_prepare_for_sleep(False)

def enter_deep_sleep_from_standby(reason="etapa2"):
    """Pasa de Etapa 1 (Pantalla apagada / Smart Charging Standby) a Etapa 2 (s2idle profundo)."""
    global deep_suspend_pending_delay, was_charging_standby
    if not _power_state_lock.acquire(blocking=False):
        return
    try:
        if is_screen_on or is_usb_charger_connected():
            return
        deep_suspend_pending_delay = None
        was_charging_standby = False
        print(f"[*] Etapa 2 ({reason}): pasando de pantalla apagada a s2idle profundo...", flush=True)
        _run_s2idle_loop()
    finally:
        _power_state_lock.release()

def sleep_tablet(deep_suspend=True, reason="dbus_suspend", suspend_after=None):
    global is_screen_on, saved_backlight_level, saved_transform, login1_dbus_conn, _bt_was_running, _resume_lock_until, _sleeping_in_kernel
    global is_dimmed_by_idle, pre_dim_backlight, screen_off_since, deep_suspend_pending_delay, was_charging_standby
    if not _power_state_lock.acquire(blocking=False):
        return
    try:
        if not is_screen_on:
            return
        charging_active = is_usb_charger_connected()
        print(f"[*] Bloqueo / Apagado de pantalla solicitado (motivo={reason}, cargador={charging_active}, deep={deep_suspend}, s2idle_en={suspend_after})...", flush=True)
        with _idle_lock:
            if is_dimmed_by_idle and pre_dim_backlight is not None:
                saved_backlight_level = max(MIN_SAFE_BRIGHTNESS, min(MAX_SAFE_BRIGHTNESS, pre_dim_backlight))
            else:
                cur = get_current_backlight()
                if cur >= MIN_SAFE_BRIGHTNESS:
                    saved_backlight_level = min(cur, MAX_SAFE_BRIGHTNESS)
            is_dimmed_by_idle = False
            pre_dim_backlight = None
        saved_transform = get_current_transform()

        is_screen_on = False
        screen_off_since = time.monotonic()

        # 1. Apagar backlight físico a 0 de inmediato
        set_backlight_hardware(0)

        # 2. Bloquear toques en el panel táctil mientras la pantalla está apagada
        grab_touchscreen(grab=True)

        # 3. Bloquear sesión de Phosh y darle tiempo a crear el Lockscreen con DSI-1 aún activo
        lock_screen()
        time.sleep(0.30)

        # 4. Apagar salida DSI-1 via PowerSaveMode nativo de Phosh (DPMS Off sin destruir wl_output ni pausar phosh/phoc)
        # Esto libera disp_crtc0_wakelock para s2idle y evita que Phosh pierda referencia de self->lockscreen al desbloquear.
        set_display_output(on=False)
        time.sleep(0.15)
        subprocess.call("killall -STOP firefox-real firefox 2>/dev/null || true", shell=True)

        if charging_active:
            # MODO SMART CHARGING STANDBY:
            # No congelamos el kernel en /sys/power/state para que el watchdog de 40s del Sub-PMIC MT6375
            # siga recibiendo pulsos de carga rápida (3000 mA pared / 2000 mA PC, 4.40V CV) y USB no caiga,
            # pero apagamos cores 1..7, pantalla DSI-1, backlight y GPU al mínimo.
            set_cpu_and_gpu_power(active=False)
            kick_hardware_charger(force=True)
            was_charging_standby = True
            deep_suspend_pending_delay = None
            print("[+] Smart Charging Standby activo: pantalla apagada, cores 1-7 offline, carga rápida MT6375 activa.", flush=True)
            return

        if not deep_suspend:
            # ETAPA 1 (Pantalla apagada y bloqueada sin suspender aún):
            # Ahorro de energía inmediato (pantalla off, cores 1-7 offline, GPU 390 MHz) manteniendo Wi-Fi/audio activos
            # y despertar instantáneo con Power. Tras suspend_after segundos sin actividad, pasará a Etapa 2 (s2idle).
            set_cpu_and_gpu_power(active=False)
            was_charging_standby = False
            deep_suspend_pending_delay = suspend_after
            if suspend_after is not None:
                print(f"[+] Etapa 1 activa (pantalla apagada y bloqueada): cores 1-7 offline; s2idle profundo programado en {int(suspend_after)}s.", flush=True)
            else:
                print("[+] Etapa 1 activa (pantalla apagada y bloqueada): suspensión profunda desactivada en configuración.", flush=True)
            return

        was_charging_standby = False
        deep_suspend_pending_delay = None
        _run_s2idle_loop()
    finally:
        _sleeping_in_kernel = False
        _power_state_lock.release()

def _post_wake_verify():
    for delay in (0.12, 0.25, 0.50):
        time.sleep(delay)
        if not is_screen_on:
            return
        ensure_desired_orientation(force=False, async_exec=False)

def _restore_radios_async():
    global _wifi_disabled_by_s2idle, _bt_was_running
    time.sleep(0.3)
    if _wifi_disabled_by_s2idle:
        _wifi_disabled_by_s2idle = False
        set_wifi_radio(on=True)
    elif not os.path.exists("/sys/class/net/wlan0"):
        ensure_mtk_wifi_interface(force=False)
    if _bt_was_running:
        _bt_was_running = False
        log_path = "/var/log/tablet_bt.log" if os.path.isdir("/var/log") else "/sysroot/var/log/tablet_bt.log"
        if os.path.exists("/usr/bin/tablet_bt_daemon.py"):
            subprocess.Popen(f"nohup python3 -u /usr/bin/tablet_bt_daemon.py >{log_path} 2>&1 &", shell=True)
        elif os.path.exists("/sysroot/usr/bin/tablet_bt_daemon.py"):
            subprocess.Popen("nohup chroot /sysroot /usr/bin/python3 -u /usr/bin/tablet_bt_daemon.py >/var/log/tablet_bt.log 2>&1 &", shell=True)

def wake_tablet():
    global is_screen_on, saved_backlight_level, login1_dbus_conn, last_power_press_time
    global is_dimmed_by_idle, pre_dim_backlight, screen_off_since, deep_suspend_pending_delay, was_charging_standby
    print("[*] Despertando tablet: encendiendo cores, phoc, DSI-1, brillo y radios...", flush=True)
    is_screen_on = True
    screen_off_since = None
    deep_suspend_pending_delay = None
    was_charging_standby = False
    last_power_press_time = time.monotonic()
    with _idle_lock:
        is_dimmed_by_idle = False
        pre_dim_backlight = None
    reset_idle_timer(restore_dim=False)

    # 1. Encender los 8 núcleos de CPU y habilitar schedutil + GPU Mali dinámica
    set_cpu_and_gpu_power(active=True)

    # 2. Garantizar que phoc, phosh y navegadores estén activos antes de encender la pantalla
    subprocess.call("killall -CONT phoc phosh firefox-real firefox 2>/dev/null || true", shell=True)

    # 3. Reactivar salida DSI-1 via PowerSaveMode=0 nativo de Phosh (preserva Transform: 180 y Lockscreen sin recrear wl_output)
    set_display_output(on=True)
    ensure_desired_orientation(force=False, async_exec=False)

    # 4. Liberar bloqueo del panel táctil (ya sincronizado con DSI-1 en Transform: 180)
    grab_touchscreen(grab=False)

    # 5. Restaurar brillo LCD seguro de inmediato
    target_b = max(MIN_SAFE_BRIGHTNESS, min(MAX_SAFE_BRIGHTNESS, saved_backlight_level))
    set_backlight_hardware(target_b)

    # 6. Emitir PrepareForSleep(False) ANTES de reactivar Wi-Fi/BT para que NetworkManager salga de 'asleep'
    _emit_prepare_for_sleep(False)
    threading.Thread(target=_restore_radios_async, daemon=True).start()

    # 7. Verificación post-wake en segundo plano por si Phosh reconfigura el monitor al despertar
    threading.Thread(target=_post_wake_verify, daemon=True).start()

    print(f"[*] Tablet activa: brillo {target_b}, 8 cores online en schedutil, GPU dinámica lista.", flush=True)

def toggle_screen_power():
    global last_power_press_time, is_screen_on, _resume_lock_until, _sleeping_in_kernel, _in_s2idle_loop
    now = time.monotonic()
    if _sleeping_in_kernel or _in_s2idle_loop or now < _resume_lock_until or (now - last_power_press_time < 0.5):
        return
    last_power_press_time = now

    if is_screen_on:
        # Un clic en Power bloquea y apaga la pantalla de inmediato (Etapa 1) y, si está en batería,
        # tras 30s sin reactivarla pasa automáticamente a s2idle profundo (Etapa 2).
        refresh_idle_settings()
        batt_action = _idle_settings_cache.get("batt_type", "suspend")
        grace_s2idle = 30 if batt_action == "suspend" else None
        sleep_tablet(deep_suspend=False, reason="power_key", suspend_after=grace_s2idle)
    else:
        wake_tablet()

def show_volume_osd(vol, is_muted=False):
    global _cached_session_conn, _cached_session_addr, _cached_phosh_pid
    from gi.repository import Gio, GLib
    level = max(0.0, min(1.0, float(vol)))
    if is_muted or level <= 0.03:
        icon_name = 'audio-volume-muted-symbolic'
    elif level < 0.35:
        icon_name = 'audio-volume-low-symbolic'
    elif level < 0.70:
        icon_name = 'audio-volume-medium-symbolic'
    else:
        icon_name = 'audio-volume-high-symbolic'
    params = {
        'icon': GLib.Variant('s', icon_name),
        'label': GLib.Variant('s', f'Volumen ({int(round(level * 100))}%)'),
        'level': GLib.Variant('d', level),
        'max-level': GLib.Variant('d', 1.0)
    }
    variant_params = GLib.Variant('(a{sv})', (params,))
    for attempt in range(2):
        try:
            bus = get_phosh_session_bus()
            if not bus:
                return
            bus.call_sync(
                'org.gnome.Shell',
                '/org/gnome/Shell',
                'org.gnome.Shell',
                'ShowOSD',
                variant_params,
                None,
                Gio.DBusCallFlags.NONE,
                300,
                None
            )
            return
        except Exception as e:
            _cached_session_conn = None
            _cached_session_addr = None
            _cached_phosh_pid = None
            if attempt == 1:
                print(f"[-] Error mostrando OSD de volumen: {e}", flush=True)

_cached_vol_pct = None
_cached_vol_muted = False
_last_vol_sync_ts = 0.0

def _run_audio_cmd(cmd, wait=True):
    if os.path.exists("/usr/bin/pactl"):
        full = f"export XDG_RUNTIME_DIR=/tmp/runtime-root; {cmd} 2>/dev/null"
    else:
        full = f"chroot /sysroot env XDG_RUNTIME_DIR=/tmp/runtime-root /bin/sh -c '{cmd}' 2>/dev/null"
    if wait:
        return subprocess.run(full, shell=True, capture_output=True, text=True)
    else:
        return subprocess.Popen(full, shell=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

def get_pipewire_volume():
    """Lee el volumen en la misma escala porcentual cúbica de PulseAudio/Phosh."""
    global _cached_vol_pct, _cached_vol_muted, _last_vol_sync_ts
    try:
        res_v = _run_audio_cmd("pactl get-sink-volume @DEFAULT_SINK@", wait=True)
        res_m = _run_audio_cmd("pactl get-sink-mute @DEFAULT_SINK@", wait=True)
        is_muted = "yes" in res_m.stdout.lower()
        import re
        m = re.search(r'(\d+)%', res_v.stdout)
        if m:
            val = min(1.0, max(0.0, int(m.group(1)) / 100.0))
            _cached_vol_pct = int(round(val * 100))
            _cached_vol_muted = is_muted
            _last_vol_sync_ts = time.time()
            return val, is_muted
    except Exception:
        pass
    try:
        res = _run_audio_cmd("wpctl get-volume @DEFAULT_AUDIO_SINK@", wait=True)
        out = res.stdout.strip()
        is_muted = "[MUTED]" in out
        parts = out.split()
        if len(parts) >= 2:
            val = float(parts[1])
            _cached_vol_pct = int(round(val * 100))
            _cached_vol_muted = is_muted
            _last_vol_sync_ts = time.time()
            return val, is_muted
    except Exception:
        pass
    return 0.5, False

def adjust_volume(up=True):
    try:
        vol, is_muted = get_pipewire_volume()
        pct = int(round(vol * 100))
        if up:
            new_pct = min(100, pct + 5) if not is_muted else max(10, pct)
            new_muted = False
            _run_audio_cmd(
                f"pactl set-sink-mute @DEFAULT_SINK@ 0 && pactl set-sink-volume @DEFAULT_SINK@ {new_pct}%",
                wait=True
            )
        else:
            new_pct = max(0, pct - 5)
            new_muted = (new_pct == 0)
            _run_audio_cmd(
                f"pactl set-sink-volume @DEFAULT_SINK@ {new_pct}% && pactl set-sink-mute @DEFAULT_SINK@ {1 if new_muted else 0}",
                wait=True
            )
        show_volume_osd(new_pct / 100.0, new_muted)
        ts = time.strftime("%H:%M:%S")
        print(f"[{ts}] [+] Volumen ajustado: {new_pct}% (muted={new_muted})", flush=True)
    except Exception as e:
        print(f"[-] Error ajustando volumen: {e}", flush=True)

def start_dbus_services():
    global login1_dbus_conn
    from gi.repository import Gio, GLib

    hostname_policy = '''<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-BUS Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig>
  <policy user="root">
    <allow own="org.freedesktop.hostname1"/>
    <allow send_destination="org.freedesktop.hostname1"/>
    <allow receive_sender="org.freedesktop.hostname1"/>
  </policy>
  <policy context="default">
    <allow send_destination="org.freedesktop.hostname1"/>
    <allow receive_sender="org.freedesktop.hostname1"/>
  </policy>
</busconfig>
'''
    for pdir in ["/etc/dbus-1/system.d", "/sysroot/etc/dbus-1/system.d"]:
        try:
            if os.path.isdir(pdir):
                with open(os.path.join(pdir, "org.freedesktop.hostname1.conf"), "w") as f:
                    f.write(hostname_policy)
        except Exception:
            pass
    subprocess.call("killall -HUP dbus-daemon 2>/dev/null || true", shell=True)

    LOGIN1_XML = '''
    <node>
      <interface name="org.freedesktop.login1.Session">
        <method name="SetBrightness">
          <arg type="s" name="subsystem" direction="in"/>
          <arg type="s" name="device" direction="in"/>
          <arg type="u" name="value" direction="in"/>
        </method>
      </interface>
      <interface name="org.freedesktop.login1.Manager">
        <method name="GetSession">
          <arg type="s" name="session_id" direction="in"/>
          <arg type="o" name="session" direction="out"/>
        </method>
        <method name="CanSuspend">
          <arg type="s" name="result" direction="out"/>
        </method>
        <method name="CanPowerOff">
          <arg type="s" name="result" direction="out"/>
        </method>
        <method name="CanReboot">
          <arg type="s" name="result" direction="out"/>
        </method>
        <method name="Suspend">
          <arg type="b" name="interactive" direction="in"/>
        </method>
        <method name="Wake"/>
        <method name="PowerOff">
          <arg type="b" name="interactive" direction="in"/>
        </method>
        <method name="Reboot">
          <arg type="b" name="interactive" direction="in"/>
        </method>
        <signal name="PrepareForSleep">
          <arg type="b" name="start"/>
        </signal>
        <signal name="PrepareForShutdown">
          <arg type="b" name="start"/>
        </signal>
        <property name="PreparingForSleep" type="b" access="read"/>
        <property name="PreparingForShutdown" type="b" access="read"/>
      </interface>
    </node>
    '''
    node_info = Gio.DBusNodeInfo.new_for_xml(LOGIN1_XML)

    def handle_login1_method(conn, sender, path, iface, method, params, invocation):
        global saved_backlight_level
        if method == "SetBrightness":
            sub, dev, val = params.unpack()
            val_int = max(MIN_SAFE_BRIGHTNESS, min(MAX_SAFE_BRIGHTNESS, int(val)))
            invocation.return_value(None)
            if val_int != saved_backlight_level:
                saved_backlight_level = val_int
                if is_screen_on:
                    set_backlight_hardware(val_int)
        elif method == "GetSession":
            invocation.return_value(GLib.Variant('(o)', ('/org/freedesktop/login1/session/auto',)))
        elif method == "CanSuspend":
            invocation.return_value(GLib.Variant('(s)', ('yes',)))
        elif method == "CanPowerOff":
            invocation.return_value(GLib.Variant('(s)', ('yes',)))
        elif method == "CanReboot":
            invocation.return_value(GLib.Variant('(s)', ('yes',)))
        elif method == "Suspend":
            print("[*] DBus login1.Manager.Suspend llamado desde la GUI de Phosh!", flush=True)
            invocation.return_value(None)
            if is_screen_on:
                threading.Thread(target=sleep_tablet, daemon=True).start()
            elif not _in_s2idle_loop and not _sleeping_in_kernel:
                threading.Thread(
                    target=enter_deep_sleep_from_standby,
                    kwargs={"reason": "dbus_suspend"},
                    daemon=True,
                ).start()
        elif method == "Wake":
            print("[*] DBus login1.Manager.Wake llamado!", flush=True)
            wake_tablet()
            invocation.return_value(None)
        elif method == "PowerOff":
            print("[*] DBus login1.Manager.PowerOff llamado!", flush=True)
            subprocess.Popen("sync; sleep 0.2; /bin/busybox poweroff -f 2>/dev/null || poweroff -f", shell=True)
            invocation.return_value(None)
        elif method == "Reboot":
            print("[*] DBus login1.Manager.Reboot llamado!", flush=True)
            subprocess.Popen("sync; sleep 0.2; /bin/busybox reboot -f 2>/dev/null || reboot -f", shell=True)
            invocation.return_value(None)
        else:
            invocation.return_value(None)

    def handle_login1_get_prop(conn, sender, path, iface, prop):
        if prop == "PreparingForSleep":
            return GLib.Variant('b', not is_screen_on)
        elif prop == "PreparingForShutdown":
            return GLib.Variant('b', False)
        return None

    def on_system_bus_acquired(conn, name):
        global login1_dbus_conn
        login1_dbus_conn = conn
        conn.register_object(
            '/org/freedesktop/login1/session/auto',
            node_info.interfaces[0],
            handle_login1_method, None, None
        )
        conn.register_object(
            '/org/freedesktop/login1/session/self',
            node_info.interfaces[0],
            handle_login1_method, None, None
        )
        conn.register_object(
            '/org/freedesktop/login1',
            node_info.interfaces[1],
            handle_login1_method,
            handle_login1_get_prop,
            None
        )

    SENSOR_XML = '''
    <node>
      <interface name="net.hadess.SensorProxy">
        <method name="ClaimAccelerometer"/>
        <method name="ReleaseAccelerometer"/>
        <method name="ClaimLight"/>
        <method name="ReleaseLight"/>
        <method name="SetOrientation">
          <arg type="s" name="orientation" direction="in"/>
        </method>
        <property name="HasAccelerometer" type="b" access="read"/>
        <property name="AccelerometerOrientation" type="s" access="read"/>
        <property name="HasAmbientLight" type="b" access="read"/>
      </interface>
    </node>
    '''
    sensor_node_info = Gio.DBusNodeInfo.new_for_xml(SENSOR_XML)

    def set_sensor_orientation(new_orientation):
        global current_sensor_orientation, sensor_dbus_conn
        current_sensor_orientation = new_orientation
        target_transform = "180" if new_orientation == "bottom-up" else ("90" if new_orientation == "left-up" else "normal")
        print(f"[*] Cambio de orientación a: {new_orientation} (transform={target_transform})", flush=True)
        if sensor_dbus_conn:
            try:
                changed_props = GLib.Variant('a{sv}', {'AccelerometerOrientation': GLib.Variant('s', new_orientation)})
                sensor_dbus_conn.emit_signal(
                    None, '/net/hadess/SensorProxy', 'org.freedesktop.DBus.Properties', 'PropertiesChanged',
                    GLib.Variant('(sa{sv}as)', ('net.hadess.SensorProxy', changed_props, GLib.Variant('as', [])))
                )
            except Exception:
                pass
        ensure_desired_orientation(force=True)

    def handle_sensor_method(conn, sender, path, iface, method, params, invocation):
        if method == "SetOrientation":
            orient = params.unpack()[0]
            set_sensor_orientation(orient)
        invocation.return_value(None)

    def handle_sensor_get_prop(conn, sender, path, iface, prop):
        if prop == 'HasAccelerometer':
            return GLib.Variant('b', False)
        elif prop == 'AccelerometerOrientation':
            return GLib.Variant('s', current_sensor_orientation)
        elif prop == 'HasAmbientLight':
            return GLib.Variant('b', False)
        return None

    COMPASS_XML = '''
    <node>
      <interface name="net.hadess.SensorProxy.Compass">
        <method name="ClaimCompass"/>
        <method name="ReleaseCompass"/>
        <property name="HasCompass" type="b" access="read"/>
        <property name="CompassHeading" type="d" access="read"/>
      </interface>
    </node>
    '''
    compass_node_info = Gio.DBusNodeInfo.new_for_xml(COMPASS_XML)
    compass_state = {
        "claimers": set(),
        "heading": -1.0,
        "last_emitted": -999.0,
        "stop_evt": threading.Event(),
        "lock": threading.Lock(),
    }

    def _emit_compass_heading(val):
        compass_state["heading"] = val
        if val >= 0 and abs(val - compass_state["last_emitted"]) < 0.8:
            return False
        compass_state["last_emitted"] = val
        if sensor_dbus_conn:
            try:
                sensor_dbus_conn.emit_signal(
                    None,
                    '/net/hadess/SensorProxy/Compass',
                    'org.freedesktop.DBus.Properties',
                    'PropertiesChanged',
                    GLib.Variant(
                        '(sa{sv}as)',
                        ('net.hadess.SensorProxy.Compass', {'CompassHeading': GLib.Variant('d', val)}, [])
                    )
                )
            except Exception:
                pass
        return False

    def _compass_worker():
        ensure_hf_manager()
        fd = None
        try:
            fd = os.open("/dev/hf_manager", os.O_RDWR | os.O_NONBLOCK)
            cmd = bytearray(52)
            cmd[0] = 3  # SENSOR_TYPE_ORIENTATION (SCP fusionado tilt-compensated)
            cmd[1] = 1
            struct.pack_into("<qq", cmd, 8, 125000000, 0)  # 8 Hz
            os.write(fd, cmd)
            while not compass_state["stop_evt"].is_set():
                r, _, _ = select.select([fd], [], [], 0.4)
                if not r:
                    continue
                data = os.read(fd, 38 * 16)
                if not data:
                    continue
                rot_off = 90.0 if current_sensor_orientation == "left-up" else (0.0 if current_sensor_orientation == "normal" else 180.0)
                heading = None
                for i in range(0, len(data) - (len(data) % 38), 38):
                    _, stype, _, _, _, w0, _, _, _, _, _, _ = struct.unpack("<qBBBBiiiiiiH", data[i:i + 38])
                    if stype == 3:
                        heading = (w0 / 1e6 + rot_off) % 360.0
                if heading is not None:
                    GLib.idle_add(_emit_compass_heading, round(heading, 1))
        except Exception as e:
            print(f"[-] Compass worker error: {e}", flush=True)
        finally:
            if fd is not None:
                try:
                    cmd = bytearray(52)
                    cmd[0] = 3
                    cmd[1] = 0
                    os.write(fd, cmd)
                except Exception:
                    pass
                try:
                    os.close(fd)
                except Exception:
                    pass

    def handle_compass_method(conn, sender, path, iface, method, params, invocation):
        if method == "ClaimCompass":
            with compass_state["lock"]:
                was_empty = len(compass_state["claimers"]) == 0
                compass_state["claimers"].add(sender)
                if was_empty:
                    compass_state["stop_evt"].clear()
                    threading.Thread(target=_compass_worker, daemon=True).start()
                    print(f"[+] Compass reclamada por {sender} (SCP ORIENTATION activo)", flush=True)
        elif method == "ReleaseCompass":
            with compass_state["lock"]:
                compass_state["claimers"].discard(sender)
                if not compass_state["claimers"]:
                    compass_state["stop_evt"].set()
                    GLib.idle_add(_emit_compass_heading, -1.0)
                    print("[+] Compass liberada (0 mA)", flush=True)
        invocation.return_value(None)

    def handle_compass_get_prop(conn, sender, path, iface, prop):
        if prop == 'HasCompass':
            return GLib.Variant('b', True)
        elif prop == 'CompassHeading':
            return GLib.Variant('d', compass_state["heading"])
        return None

    def _on_compass_name_owner_changed(conn, sender, path, iface, sig, params, _ud):
        _name, old_owner, new_owner = params.unpack()
        if old_owner and not new_owner:
            with compass_state["lock"]:
                if old_owner in compass_state["claimers"]:
                    compass_state["claimers"].discard(old_owner)
                    if not compass_state["claimers"]:
                        compass_state["stop_evt"].set()
                        GLib.idle_add(_emit_compass_heading, -1.0)

    def on_sensor_bus_acquired(conn, name):
        global sensor_dbus_conn
        sensor_dbus_conn = conn
        conn.register_object(
            '/net/hadess/SensorProxy',
            sensor_node_info.interfaces[0],
            handle_sensor_method,
            handle_sensor_get_prop,
            None
        )
        conn.register_object(
            '/net/hadess/SensorProxy/Compass',
            compass_node_info.interfaces[0],
            handle_compass_method,
            handle_compass_get_prop,
            None
        )
        conn.signal_subscribe(
            'org.freedesktop.DBus',
            'org.freedesktop.DBus',
            'NameOwnerChanged',
            '/org/freedesktop/DBus',
            None,
            Gio.DBusSignalFlags.NONE,
            _on_compass_name_owner_changed,
            None
        )

    HOSTNAME_XML = '''
    <node>
      <interface name="org.freedesktop.hostname1">
        <property name="Hostname" type="s" access="read"/>
        <property name="StaticHostname" type="s" access="read"/>
        <property name="PrettyHostname" type="s" access="read"/>
        <property name="IconName" type="s" access="read"/>
        <property name="Chassis" type="s" access="read"/>
        <property name="OperatingSystemPrettyName" type="s" access="read"/>
        <property name="HardwareVendor" type="s" access="read"/>
        <property name="HardwareModel" type="s" access="read"/>
        <property name="FirmwareVersion" type="s" access="read"/>
      </interface>
    </node>
    '''
    hostname_node_info = Gio.DBusNodeInfo.new_for_xml(HOSTNAME_XML)

    def handle_hostname_get_prop(conn, sender, path, iface, prop):
        if prop in ('Hostname', 'StaticHostname'):
            return GLib.Variant('s', 'umidigi-g7-tab-pro')
        elif prop == 'PrettyHostname':
            return GLib.Variant('s', 'UMIDIGI G7 Tab Pro')
        elif prop == 'IconName':
            return GLib.Variant('s', 'computer-tablet')
        elif prop == 'Chassis':
            return GLib.Variant('s', 'tablet')
        elif prop == 'OperatingSystemPrettyName':
            return GLib.Variant('s', 'postmarketOS v24.12 (GKI 5.10)')
        elif prop == 'HardwareVendor':
            return GLib.Variant('s', 'UMIDIGI')
        elif prop == 'HardwareModel':
            return GLib.Variant('s', 'G7 Tab Pro (MT6789 Helio G99)')
        elif prop == 'FirmwareVersion':
            return GLib.Variant('s', 'UMIDIGI_G7_Tab_Pro_E_V1.0')
        return None

    def on_hostname_bus_acquired(conn, name):
        conn.register_object(
            '/org/freedesktop/hostname1',
            hostname_node_info.interfaces[0],
            None,
            handle_hostname_get_prop,
            None
        )

    try:
        Gio.bus_own_name(Gio.BusType.SYSTEM, 'org.freedesktop.login1', Gio.BusNameOwnerFlags.NONE, on_system_bus_acquired, None, None)
    except Exception as e:
        print(f"[-] Error registrando org.freedesktop.login1: {e}", flush=True)

    try:
        Gio.bus_own_name(Gio.BusType.SYSTEM, 'net.hadess.SensorProxy', Gio.BusNameOwnerFlags.NONE, on_sensor_bus_acquired, None, None)
    except Exception as e:
        print(f"[-] Error registrando net.hadess.SensorProxy: {e}", flush=True)

    try:
        Gio.bus_own_name(Gio.BusType.SYSTEM, 'org.freedesktop.hostname1', Gio.BusNameOwnerFlags.NONE, on_hostname_bus_acquired, None, None)
    except Exception as e:
        print(f"[-] Error registrando org.freedesktop.hostname1: {e}", flush=True)

    SESSION_XML = '''
    <node>
      <interface name="org.gnome.SessionManager">
        <method name="Shutdown"/>
        <method name="Reboot"/>
        <method name="CanShutdown">
          <arg type="b" name="result" direction="out"/>
        </method>
        <method name="IsSessionRunning">
          <arg type="b" name="result" direction="out"/>
        </method>
        <method name="Logout">
          <arg type="u" name="mode" direction="in"/>
        </method>
        <method name="Inhibit">
          <arg type="s" name="app_id" direction="in"/>
          <arg type="u" name="toplevel_xid" direction="in"/>
          <arg type="s" name="reason" direction="in"/>
          <arg type="u" name="flags" direction="in"/>
          <arg type="u" name="inhibit_cookie" direction="out"/>
        </method>
        <method name="Uninhibit">
          <arg type="u" name="inhibit_cookie" direction="in"/>
        </method>
        <method name="IsInhibited">
          <arg type="u" name="flags" direction="in"/>
          <arg type="b" name="is_inhibited" direction="out"/>
        </method>
        <property name="Renderer" type="s" access="read"/>
      </interface>
    </node>
    '''
    session_node_info = Gio.DBusNodeInfo.new_for_xml(SESSION_XML)
    registered_session_addr = [None]

    def handle_session_method(conn, sender, path, iface, method, params, invocation):
        global _next_inhibitor_cookie
        if method == "Shutdown":
            print("[*] SessionManager.Shutdown llamado!", flush=True)
            subprocess.Popen("sync; sleep 0.2; /bin/busybox poweroff -f 2>/dev/null || poweroff -f", shell=True)
            invocation.return_value(None)
        elif method == "Reboot":
            print("[*] SessionManager.Reboot llamado!", flush=True)
            subprocess.Popen("sync; sleep 0.2; /bin/busybox reboot -f 2>/dev/null || reboot -f", shell=True)
            invocation.return_value(None)
        elif method == "CanShutdown":
            invocation.return_value(GLib.Variant('(b)', (True,)))
        elif method == "IsSessionRunning":
            invocation.return_value(GLib.Variant('(b)', (True,)))
        elif method == "Inhibit":
            app_id, xid, reason, flags = params.unpack()
            with _idle_lock:
                cookie = _next_inhibitor_cookie
                _next_inhibitor_cookie += 1
                _active_inhibitors[cookie] = (sender, app_id, reason, int(flags))
            print(f"[+] Inhibidor de inactividad registrado: {app_id} (flags={flags}, reason={reason}, cookie={cookie})", flush=True)
            invocation.return_value(GLib.Variant('(u)', (cookie,)))
        elif method == "Uninhibit":
            (cookie,) = params.unpack()
            with _idle_lock:
                removed = _active_inhibitors.pop(cookie, None)
            if removed:
                print(f"[+] Inhibidor liberado: {removed[1]} (cookie={cookie})", flush=True)
            invocation.return_value(None)
        elif method == "IsInhibited":
            (flags,) = params.unpack()
            with _idle_lock:
                inhibited = any((v[3] & int(flags)) != 0 for v in _active_inhibitors.values())
            invocation.return_value(GLib.Variant('(b)', (inhibited,)))
        else:
            invocation.return_value(None)

    def handle_session_get_prop(conn, sender, path, iface, prop):
        if prop == 'Renderer':
            return GLib.Variant('s', 'ARM Mali-G57 MC2 (Valhall r32p1)')
        return None

    def on_screensaver_signal(conn, sender, path, iface, signal, params):
        if signal == "ActiveChanged":
            if is_screen_on:
                ensure_desired_orientation(force=False)
                threading.Thread(target=_post_wake_verify, daemon=True).start()

    def on_name_owner_changed(conn, sender, path, iface, signal, params):
        try:
            name, old_owner, new_owner = params.unpack()
            if old_owner and not new_owner:
                with _idle_lock:
                    to_del = [c for c, v in _active_inhibitors.items() if v[0] == old_owner]
                    for c in to_del:
                        _active_inhibitors.pop(c, None)
        except Exception:
            pass

    def ensure_session_bus_registered():
        addr = get_session_dbus_address()
        if not addr or addr == registered_session_addr[0]:
            return True
        sbus = get_phosh_session_bus()
        if not sbus:
            return True
        try:
            sbus.register_object(
                '/org/gnome/SessionManager',
                session_node_info.interfaces[0],
                handle_session_method,
                handle_session_get_prop,
                None
            )
            Gio.bus_own_name_on_connection(sbus, 'org.gnome.SessionManager', Gio.BusNameOwnerFlags.NONE, None, None)
            sbus.signal_subscribe(
                'org.gnome.ScreenSaver', 'org.gnome.ScreenSaver', 'ActiveChanged',
                '/org/gnome/ScreenSaver', None, Gio.DBusSignalFlags.NONE,
                on_screensaver_signal
            )
            sbus.signal_subscribe(
                'org.freedesktop.DBus', 'org.freedesktop.DBus', 'NameOwnerChanged',
                '/org/freedesktop/DBus', None, Gio.DBusSignalFlags.NONE,
                on_name_owner_changed
            )
            registered_session_addr[0] = addr
            print(f"[+] Conectado al bus de sesión de Phosh ({addr})", flush=True)
        except Exception as e:
            print(f"[-] Aviso registrando en sesión Phosh: {e}", flush=True)
        return True

    GLib.timeout_add_seconds(2, ensure_session_bus_registered)

    loop = GLib.MainLoop()
    loop.run()

def _find_volume_daemon_pid():
    for pdir in glob.glob("/proc/[0-9]*"):
        try:
            with open(f"{pdir}/comm", "r") as f:
                if f.read().strip() == "tablet_volume_d":
                    return int(os.path.basename(pdir))
        except Exception:
            pass
    return None

def _ensure_volume_daemon():
    if _find_volume_daemon_pid() is not None:
        return True
    for bin_path in ["/usr/bin/tablet_volume_daemon", "/sysroot/usr/bin/tablet_volume_daemon"]:
        if os.path.exists(bin_path):
            try:
                if bin_path.startswith("/sysroot"):
                    subprocess.Popen(
                        "nohup chroot /sysroot /usr/bin/tablet_volume_daemon >/var/log/tablet_volume.log 2>&1 &",
                        shell=True
                    )
                else:
                    subprocess.Popen(
                        f"nohup {bin_path} >/var/log/tablet_volume.log 2>&1 &",
                        shell=True
                    )
                time.sleep(0.2)
                return True
            except Exception:
                pass
    return False

def _signal_volume_daemon(up=True):
    pid = _find_volume_daemon_pid()
    if pid is not None:
        try:
            os.kill(pid, signal.SIGUSR1 if up else signal.SIGUSR2)
            return True
        except Exception:
            pass
    return False

def ensure_hf_manager():
    """Carga hf_manager.ko y sensorhub.ko del SCP y crea /dev/hf_manager si falta."""
    try:
        def _get_major():
            try:
                with open("/proc/devices", "r") as f:
                    for line in f:
                        parts = line.strip().split()
                        if len(parts) == 2 and parts[1] == "hf_manager":
                            return int(parts[0])
            except Exception:
                pass
            return None

        major = _get_major()
        if major is None:
            kver = os.uname().release
            insmod_bin = "/usr/sbin/insmod" if os.path.exists("/usr/sbin/insmod") else "insmod"
            for mod in ("hf_manager.ko", "sensorhub.ko"):
                mod_path = f"/lib/modules/{kver}/{mod}"
                if os.path.exists(mod_path):
                    subprocess.call([insmod_bin, mod_path], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            time.sleep(0.25)
            major = _get_major()

        if major is None:
            return
        need_mknod = True
        if os.path.exists("/dev/hf_manager"):
            try:
                st = os.stat("/dev/hf_manager")
                if stat.S_ISCHR(st.st_mode) and os.major(st.st_rdev) == major:
                    need_mknod = False
                else:
                    os.unlink("/dev/hf_manager")
            except Exception:
                pass
        if need_mknod:
            os.mknod("/dev/hf_manager", 0o666 | stat.S_IFCHR, os.makedev(major, 0))
            os.chmod("/dev/hf_manager", 0o666)
            print(f"[+] Nodo SCP creado: /dev/hf_manager ({major}:0)", flush=True)
    except Exception as e:
        print(f"[-] ensure_hf_manager error: {e}", flush=True)

def ensure_hall_sensor():
    """Carga hall.ko (sensor Hall magnetico LN4913 en GPIO 14) y crea su nodo /dev/input/eventN."""
    try:
        if not os.path.exists("/sys/devices/platform/hall/hall_enable"):
            kver = os.uname().release
            insmod_bin = "/usr/sbin/insmod" if os.path.exists("/usr/sbin/insmod") else "insmod"
            for mod_path in (
                f"/lib/modules/{kver}/hall.ko",
                "/lib/modules/hall.ko",
            ):
                if os.path.exists(mod_path):
                    subprocess.call([insmod_bin, mod_path], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                    break

        if os.path.exists("/sys/devices/platform/hall/hall_enable"):
            try:
                with open("/sys/devices/platform/hall/hall_enable", "w") as f:
                    f.write("1\n")
            except Exception:
                pass

        if os.path.exists("/sys/devices/platform/hall/power/wakeup"):
            try:
                with open("/sys/devices/platform/hall/power/wakeup", "w") as f:
                    f.write("enabled\n")
            except Exception:
                pass

        # Crear /dev/input/eventN para 'hall' si no fue creado por udev/mdev
        for ev_dir in sorted(glob.glob("/sys/class/input/event*")):
            name_file = os.path.join(ev_dir, "device", "name")
            dev_file = os.path.join(ev_dir, "dev")
            if not (os.path.exists(name_file) and os.path.exists(dev_file)):
                continue
            with open(name_file, "r") as f:
                if f.read().strip() != "hall":
                    continue
            ev_name = os.path.basename(ev_dir)
            dev_node = f"/dev/input/{ev_name}"
            if not os.path.exists(dev_node):
                with open(dev_file, "r") as f:
                    maj, mino = [int(x) for x in f.read().strip().split(":")]
                os.mknod(dev_node, 0o666 | stat.S_IFCHR, os.makedev(maj, mino))
                os.chmod(dev_node, 0o666)
                print(f"[+] Nodo Hall creado: {dev_node} ({maj}:{mino})", flush=True)
    except Exception as e:
        print(f"[-] ensure_hall_sensor error: {e}", flush=True)

def get_grabbed_devices(include_kpd=True):
    devs = {}
    for ev in sorted(glob.glob('/dev/input/event*')):
        try:
            ev_name = os.path.basename(ev)
            name_file = f"/sys/class/input/{ev_name}/device/name"
            dname = ""
            if os.path.exists(name_file):
                with open(name_file, "r") as f:
                    dname = f.read().strip()
            if "mtk-pmic-keys" in dname or (include_kpd and "mtk-kpd" in dname) or dname == "hall":
                fd = os.open(ev, os.O_RDONLY | os.O_NONBLOCK)
                try:
                    fcntl.ioctl(fd, EVIOCGRAB, 1)
                    print(f"[+] EVIOCGRAB activo en {dname} ({ev})", flush=True)
                except Exception as e:
                    print(f"[-] Error aplicando EVIOCGRAB a {dname}: {e}", flush=True)
                devs[fd] = (ev, dname)
        except Exception:
            pass
    return devs

def ensure_cpuinfo_model_name():
    """Inyecta 'model name : MediaTek Helio G99 (MT6789) Octa-Core' en /proc/cpuinfo para que GNOME Settings Acerca de muestre el procesador en ARM64."""
    try:
        with open("/proc/cpuinfo", "r") as f:
            content = f.read()
        if "model name" in content:
            return
        lines = []
        for line in content.splitlines():
            lines.append(line)
            if line.startswith("processor"):
                lines.append("model name\t: MediaTek Helio G99 (MT6789) Octa-Core")
        custom_text = "\n".join(lines) + "\n"
        for target_tmp, target_proc in [
            ("/tmp/cpuinfo_custom", "/proc/cpuinfo"),
            ("/sysroot/run/cpuinfo_custom", "/sysroot/proc/cpuinfo"),
            ("/run/cpuinfo_custom", "/proc/cpuinfo"),
        ]:
            d = os.path.dirname(target_tmp)
            if os.path.isdir(d) and os.path.exists(target_proc):
                with open(target_tmp, "w") as f:
                    f.write(custom_text)
                subprocess.call(["mount", "--bind", target_tmp, target_proc], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    except Exception as e:
        print(f"[-] Aviso en ensure_cpuinfo_model_name: {e}", flush=True)

def ensure_block_devices_for_udisks():
    """Notifica a udev el dispositivo SCSI padre y bloques (UFS sdc y loop0p2) para que UDisks2 y GNOME Settings muestren la Capacidad del Disco."""
    try:
        for b in [
            "/sys/class/block/sdc/device",
            "/sys/class/block/sdc",
            "/sys/class/block/sdc61",
            "/sys/class/block/loop0",
            "/sys/class/block/loop0p1",
            "/sys/class/block/loop0p2",
        ]:
            uev = f"{b}/uevent"
            if os.path.exists(uev):
                with open(uev, "w") as f:
                    f.write("change\n")
        time.sleep(0.3)
        subprocess.call("killall -9 udisksd 2>/dev/null || true", shell=True)
    except Exception:
        pass

def reset_idle_timer(restore_dim=True):
    """Reinicia el contador de inactividad y restaura el brillo si estaba atenuado por aviso."""
    global last_activity_time, is_dimmed_by_idle, pre_dim_backlight
    restore_target = None
    with _idle_lock:
        last_activity_time = time.monotonic()
        if restore_dim and is_dimmed_by_idle and is_screen_on:
            restore_target = pre_dim_backlight if pre_dim_backlight is not None else saved_backlight_level
            is_dimmed_by_idle = False
            pre_dim_backlight = None
    if restore_target is not None:
        set_backlight_hardware(max(MIN_SAFE_BRIGHTNESS, min(MAX_SAFE_BRIGHTNESS, restore_target)))

def _get_dconf_user_path():
    for p in ("/sysroot/root/.config/dconf/user", "/root/.config/dconf/user"):
        if os.path.exists(p):
            return p
    return None

def refresh_idle_settings(force=False):
    """Lee los timeouts de suspensión de GNOME/Phosh solo cuando cambia dconf."""
    global _idle_dconf_mtime
    dconf_path = _get_dconf_user_path()
    mtime = 0.0
    if dconf_path:
        try:
            mtime = os.stat(dconf_path).st_mtime
        except Exception:
            pass
    if not force and mtime == _idle_dconf_mtime and _idle_dconf_mtime != 0.0:
        return

    schema = "org.gnome.settings-daemon.plugins.power"
    cmd_body = (
        f"HOME=/root gsettings get {schema} sleep-inactive-battery-timeout; "
        f"HOME=/root gsettings get {schema} sleep-inactive-battery-type; "
        f"HOME=/root gsettings get {schema} sleep-inactive-ac-timeout; "
        f"HOME=/root gsettings get {schema} sleep-inactive-ac-type; "
        "HOME=/root gsettings get org.gnome.desktop.session idle-delay"
    )
    if os.path.exists("/sysroot/usr/bin/gsettings"):
        cmd = ["chroot", "/sysroot", "/bin/sh", "-c", cmd_body]
    else:
        cmd = ["/bin/sh", "-c", cmd_body]
    try:
        res = subprocess.run(cmd, capture_output=True, text=True, timeout=3)
        if res.returncode == 0:
            lines = [ln.strip().strip("'") for ln in res.stdout.strip().splitlines() if ln.strip()]
            if len(lines) >= 4:
                _idle_settings_cache["batt_timeout"] = int(lines[0])
                _idle_settings_cache["batt_type"] = lines[1]
                _idle_settings_cache["ac_timeout"] = int(lines[2])
                _idle_settings_cache["ac_type"] = lines[3]
                if len(lines) >= 5:
                    # gsettings devuelve 'uint32 120' -> extraer el entero
                    toks = lines[4].split()
                    _idle_settings_cache["screen_timeout"] = int(toks[-1]) if toks else 0
                _idle_dconf_mtime = mtime if mtime else time.time()
    except Exception:
        pass

def _sync_passive_input_fds(fds):
    """Sincroniza los dispositivos pasivos abiertos sin cerrar los que siguen conectados."""
    skip_keywords = ("mtk-kpd", "mtk-pmic-keys", "headset", "jack", "sensor", "accel", "hall")
    desired = {}
    for ev in sorted(glob.glob('/dev/input/event*')):
        try:
            ev_name = os.path.basename(ev)
            name_file = f"/sys/class/input/{ev_name}/device/name"
            dname = ""
            if os.path.exists(name_file):
                with open(name_file, "r") as f:
                    dname = f.read().strip()
            if any(k in dname.lower() for k in skip_keywords):
                continue
            desired[ev] = dname or ev_name
        except Exception:
            pass

    existing_by_path = {path: fd for fd, path in fds.items()}
    changed = False
    for path, fd in existing_by_path.items():
        if path not in desired:
            try:
                os.close(fd)
            except Exception:
                pass
            fds.pop(fd, None)
            changed = True

    for path, dname in desired.items():
        if path not in existing_by_path:
            try:
                fd = os.open(path, os.O_RDONLY | os.O_NONBLOCK)
                fds[fd] = path
                changed = True
            except Exception:
                pass

    if changed and fds:
        names = [f"{os.path.basename(p)}({desired.get(p, '')})" for p in sorted(fds.values())]
        print(f"[+] Monitor de inactividad pasivo en: {', '.join(names)}", flush=True)

def _close_fds(fds):
    for fd in list(fds.keys()):
        try:
            os.close(fd)
        except Exception:
            pass
    fds.clear()

def idle_input_monitor():
    """Hilo pasivo que detecta actividad del usuario en touch/teclado/ratón y reinicia el timer de inactividad."""
    fds = {}
    last_scan = 0.0
    while True:
        if not is_screen_on or _sleeping_in_kernel:
            if fds:
                _close_fds(fds)
            time.sleep(0.5)
            continue

        now = time.monotonic()
        if not fds or (now - last_scan >= 10.0):
            _sync_passive_input_fds(fds)
            last_scan = now

        if not fds:
            time.sleep(1.0)
            continue

        try:
            r, _, _ = select.select(list(fds.keys()), [], [], 1.0)
        except Exception:
            _close_fds(fds)
            continue

        saw_activity = False
        for fd in r:
            try:
                while True:
                    raw = os.read(fd, EVENT_SIZE * 32)
                    if not raw:
                        break
                    for offset in range(0, len(raw) - (len(raw) % EVENT_SIZE), EVENT_SIZE):
                        _, _, etype, _, _ = struct.unpack(EVENT_FORMAT, raw[offset:offset + EVENT_SIZE])
                        if etype in (EV_KEY, EV_REL, EV_ABS):
                            saw_activity = True
                    if len(raw) < EVENT_SIZE * 32:
                        break
            except BlockingIOError:
                pass
            except Exception:
                try:
                    os.close(fd)
                except Exception:
                    pass
                fds.pop(fd, None)

        if saw_activity:
            reset_idle_timer(restore_dim=True)

def is_idle_inhibited(check_pactl=False):
    """Retorna True si hay inhibidores D-Bus (SessionManager.Inhibit) o reproducción de audio/video activa."""
    with _idle_lock:
        if any((v[3] & 12) != 0 for v in _active_inhibitors.values()):
            return True

    # 1. Verificación rápida en ALSA (/proc/asound) sin lanzar subprocesos
    for st_path in glob.glob("/proc/asound/card*/pcm*p/sub*/status"):
        try:
            with open(st_path, "r") as f:
                if "RUNNING" in f.read():
                    return True
        except Exception:
            pass

    # 2. Verificación en PipeWire/PulseAudio solo cuando se acerca el timeout (p. ej. audio BT o stream activo)
    if check_pactl:
        try:
            addr = get_session_dbus_address()
            xrd = "/tmp/runtime-root"
            if addr and addr.startswith("unix:path="):
                sock = addr.split("unix:path=", 1)[1].split(",", 1)[0]
                if os.path.dirname(sock) and os.path.dirname(sock) != "/tmp":
                    xrd = os.path.dirname(sock)
            env = os.environ.copy()
            env["HOME"] = "/root"
            env["XDG_RUNTIME_DIR"] = xrd
            if addr:
                env["DBUS_SESSION_BUS_ADDRESS"] = addr
            res = subprocess.run(["pactl", "list", "sink-inputs"], env=env, capture_output=True, text=True, timeout=2)
            if res.returncode == 0 and "Corked: no" in res.stdout:
                return True
        except Exception:
            pass
    return False

def check_idle_timeout():
    """Política de inactividad en 2 etapas:
    - Etapa 1 (idle-delay): atenúa 15s antes -> bloquea y apaga pantalla (cores 1-7 off, Wi-Fi activo).
    - Etapa 2 (sleep-inactive-battery-timeout): tras más tiempo en pantalla apagada sin cargador -> s2idle profundo.
    """
    global is_dimmed_by_idle, pre_dim_backlight, saved_backlight_level, screen_off_since
    if _sleeping_in_kernel or _in_s2idle_loop:
        return

    refresh_idle_settings()
    charging = is_usb_charger_connected()
    screen_timeout = int(_idle_settings_cache.get("screen_timeout", 120))
    batt_action = _idle_settings_cache.get("batt_type", "suspend")
    batt_timeout = int(_idle_settings_cache.get("batt_timeout", 300))
    ac_action = _idle_settings_cache.get("ac_type", "suspend")
    ac_timeout = int(_idle_settings_cache.get("ac_timeout", 600))

    # --- ETAPA 2: Si la pantalla YA está apagada (Etapa 1), comprobar si toca suspender en s2idle ---
    if not is_screen_on:
        if charging:
            return
        if screen_off_since is not None and deep_suspend_pending_delay is not None:
            if (time.monotonic() - screen_off_since) >= deep_suspend_pending_delay:
                if is_idle_inhibited(check_pactl=True):
                    # Mantener música / audio en segundo plano sin suspender
                    screen_off_since = time.monotonic()
                    return
                threading.Thread(
                    target=enter_deep_sleep_from_standby,
                    kwargs={"reason": "inactividad_etapa2"},
                    daemon=True,
                ).start()
        return

    # --- ETAPA 1: Pantalla encendida -> calcular tiempo para apagar pantalla y bloquear ---
    if screen_timeout > 0:
        # Ejecutar 2s antes del idle-delay de Phosh para que tablet_power_daemon pause phosh antes de apagar DSI-1
        stage1_timeout = max(15, screen_timeout - 2)
        use_two_stage = True
        if not charging and batt_action == "suspend" and batt_timeout > 0:
            # Si batt_timeout > screen_timeout, esperar la diferencia; si no, 60s de gracia en Etapa 1
            stage2_delay = max(30, batt_timeout - screen_timeout) if batt_timeout > screen_timeout else 60
        else:
            stage2_delay = None
    else:
        use_two_stage = False
        action = ac_action if charging else batt_action
        stage1_timeout = ac_timeout if charging else batt_timeout
        stage2_delay = None
        if action != "suspend" or stage1_timeout <= 0:
            if is_dimmed_by_idle:
                reset_idle_timer(restore_dim=True)
            return

    with _idle_lock:
        idle_elapsed = time.monotonic() - last_activity_time
        dimmed = is_dimmed_by_idle

    dim_lead = 15 if stage1_timeout > 20 else max(4, stage1_timeout // 3)
    near_threshold = idle_elapsed >= max(5, stage1_timeout - dim_lead - 4)
    if is_idle_inhibited(check_pactl=near_threshold):
        reset_idle_timer(restore_dim=True)
        return

    if idle_elapsed >= stage1_timeout:
        if use_two_stage:
            print(f"[*] Inactividad Etapa 1 ({int(idle_elapsed)}s >= {stage1_timeout}s, cargador={charging}): bloqueando y apagando pantalla...", flush=True)
            threading.Thread(
                target=sleep_tablet,
                kwargs={"deep_suspend": False, "reason": "idle_stage1", "suspend_after": stage2_delay},
                daemon=True,
            ).start()
        else:
            print(f"[*] Inactividad detectada ({int(idle_elapsed)}s >= {stage1_timeout}s, cargador={charging}): suspendiendo automáticamente...", flush=True)
            threading.Thread(
                target=sleep_tablet,
                kwargs={"deep_suspend": True, "reason": "idle_direct"},
                daemon=True,
            ).start()
    elif idle_elapsed >= (stage1_timeout - dim_lead) and not dimmed:
        cur_b = get_current_backlight()
        dim_target = max(MIN_SAFE_BRIGHTNESS, cur_b // 4)
        with _idle_lock:
            if not is_dimmed_by_idle and is_screen_on:
                pre_dim_backlight = cur_b if cur_b >= MIN_SAFE_BRIGHTNESS else saved_backlight_level
                saved_backlight_level = pre_dim_backlight
                is_dimmed_by_idle = True
        set_backlight_hardware(dim_target)

def housekeeping_worker():
    """Hilo secundario para tareas periódicas (rotación, afinidades CPU, backlight watchdog, inactividad y carga en reposo) sin bloquear la lectura de teclas."""
    last_check_hw = time.monotonic()
    last_check_rot = time.monotonic()
    last_save_time = 0.0
    last_chg_kick = 0.0
    unplugged_standby_since = None
    refresh_idle_settings(force=True)
    while True:
        time.sleep(2.0)
        now_m = time.monotonic()
        now_wall = time.time()
        try:
            check_idle_timeout()
            if now_m - last_check_rot >= 2.0:
                last_check_rot = now_m
                check_and_remap_rotation()
                optimize_thread_affinities()
            if now_wall > 1700000000 and (now_m - last_save_time >= 60.0):
                last_save_time = now_m
                try:
                    with open("/var/lib/last_valid_time", "w") as tf:
                        tf.write(str(int(now_wall)) + "\n")
                except Exception:
                    pass
            if now_m - last_check_hw >= 2.0:
                last_check_hw = now_m
                if is_screen_on:
                    unplugged_standby_since = None
                    cur_b = get_current_backlight()
                    if cur_b < MIN_SAFE_BRIGHTNESS or cur_b > MAX_SAFE_BRIGHTNESS:
                        set_backlight_hardware(saved_backlight_level)
                    if not os.path.exists("/sys/class/net/wlan0") and os.path.exists("/dev/wmtWifi"):
                        threading.Thread(target=ensure_mtk_wifi_interface, kwargs={"force": False}, daemon=True).start()
                else:
                    if is_usb_charger_connected():
                        unplugged_standby_since = None
                        if now_m - last_chg_kick >= 20.0:
                            last_chg_kick = now_m
                            kick_hardware_charger()
                    elif was_charging_standby and not _in_s2idle_loop and not _sleeping_in_kernel:
                        if unplugged_standby_since is None:
                            unplugged_standby_since = now_m
                        elif (now_m - unplugged_standby_since) >= 10.0:
                            unplugged_standby_since = None
                            threading.Thread(
                                target=enter_deep_sleep_from_standby,
                                kwargs={"reason": "cargador_desconectado"},
                                daemon=True,
                            ).start()
        except Exception:
            pass

def main():
    print("[+] tablet_power_daemon v5: Iniciando controlador optimizado (Smart Charging Standby, Fast Audio/Brightness, SysInfo)...", flush=True)
    release_static_backlight_locks()
    ensure_cpuinfo_model_name()
    ensure_block_devices_for_udisks()
    ensure_hf_manager()
    ensure_hall_sensor()
    set_backlight_hardware(saved_backlight_level)
    set_cpu_and_gpu_power(active=True)

    try:
        subprocess.call("HOME=/root dconf write /sm/puri/phosh/enable-suspend true 2>/dev/null", shell=True)
    except Exception:
        pass

    t_dbus = threading.Thread(target=start_dbus_services, daemon=True)
    t_dbus.start()

    t_hk = threading.Thread(target=housekeeping_worker, daemon=True)
    t_hk.start()

    t_idle = threading.Thread(target=idle_input_monitor, daemon=True)
    t_idle.start()

    devs = get_grabbed_devices(include_kpd=True)

    while True:
        if not devs:
            time.sleep(0.5)
            devs = get_grabbed_devices(include_kpd=True)
            continue

        try:
            r, _, _ = select.select(list(devs.keys()), [], [], 1.0)
        except Exception:
            devs = get_grabbed_devices(include_kpd=True)
            continue

        for fd in r:
            try:
                raw = os.read(fd, EVENT_SIZE * 16)
                if len(raw) < EVENT_SIZE:
                    continue
                for offset in range(0, len(raw) - (len(raw) % EVENT_SIZE), EVENT_SIZE):
                    sec, usec, etype, code, val = struct.unpack(EVENT_FORMAT, raw[offset:offset + EVENT_SIZE])
                    if etype == EV_KEY and val in (1, 2):
                        if code == KEY_POWER and val == 1:
                            ev_info = devs.get(fd, ("", ""))
                            if ev_info[1] == "hall":
                                print("[+] Sensor Hall (funda magnetica): KEY_POWER detectado", flush=True)
                            if _in_s2idle_loop or _sleeping_in_kernel:
                                _power_key_wake_event.set()
                            else:
                                threading.Thread(target=toggle_screen_power, daemon=True).start()
                        elif code == KEY_VOLUMEUP:
                            reset_idle_timer(restore_dim=True)
                            adjust_volume(up=True)
                        elif code == KEY_VOLUMEDOWN:
                            reset_idle_timer(restore_dim=True)
                            adjust_volume(up=False)

            except BlockingIOError:
                pass
            except Exception:
                try:
                    os.close(fd)
                except Exception:
                    pass
                devs.pop(fd, None)

if __name__ == "__main__":
    main()

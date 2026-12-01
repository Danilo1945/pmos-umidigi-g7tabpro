#!/usr/bin/env python3
# ==============================================================================
# DAEMON MAESTRO DE GESTIÓN DE ENERGÍA, BOTÓN POWER, VOLUMEN, BRILLO Y SUSPENSIÓN
# UMIDIGI G7 Tab Pro (MT6789 Helio G99) - postmarketOS Phosh + GPU Mali-G57
# ==============================================================================
import os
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

# Control de inactividad (auto-suspensión y atenuación previa)
last_activity_time = time.monotonic()
is_dimmed_by_idle = False
pre_dim_backlight = None
_idle_lock = threading.Lock()
_idle_dconf_mtime = 0.0
_idle_settings_cache = {
    "batt_timeout": 180,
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
    """Activa el bloqueo de pantalla de Phosh (org.gnome.ScreenSaver.Lock) de forma asíncrona e instantánea."""
    try:
        from gi.repository import Gio, GLib
        bus = get_phosh_session_bus()
        if not bus:
            return
        bus.call(
            'org.gnome.ScreenSaver',
            '/org/gnome/ScreenSaver',
            'org.gnome.ScreenSaver',
            'SetActive',
            GLib.Variant('(b)', (True,)),
            None,
            Gio.DBusCallFlags.NONE,
            500,
            None,
            None
        )
        bus.call(
            'org.gnome.ScreenSaver',
            '/org/gnome/ScreenSaver',
            'org.gnome.ScreenSaver',
            'Lock',
            None,
            None,
            Gio.DBusCallFlags.NONE,
            500,
            None,
            None
        )
        print("[+] Pantalla bloqueada en Phosh (ScreenSaver.Lock).", flush=True)
    except Exception as e:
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

def set_display_output(on=True):
    """Enciende o apaga físicamente la salida DSI-1 en Phoc/wlroots."""
    global saved_transform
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

def set_wifi_radio(on=True):
    """Activa o desactiva el radio Wi-Fi para evitar despertares por IRQ 149 (wlan0) durante s2idle."""
    state = "on" if on else "off"
    try:
        subprocess.call(f"chroot /sysroot /usr/bin/nmcli radio wifi {state} 2>/dev/null || nmcli radio wifi {state} 2>/dev/null || ip link set wlan0 {'up' if on else 'down'} 2>/dev/null || true", shell=True)
    except Exception:
        pass

def is_usb_charger_connected():
    """Detecta si el cargador USB (VBUS >= 4.1V o MT6375 online) está conectado."""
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
    for adc in glob.glob("/sys/bus/iio/devices/iio:device*/in_voltage1_raw"):
        try:
            with open(adc, "r") as f:
                raw = int(f.read().strip())
                if int(raw * 6.25) >= 4100:
                    return True
        except Exception:
            pass
    return False

def kick_hardware_charger():
    """Refresca el watchdog hardware del cargador Sub-PMIC MT6375 para que la carga continúe con pantalla bloqueada."""
    chg_dir = "/sys/class/power_supply/11017000.i2c:mt6375@34:chg"
    if not os.path.exists(chg_dir):
        return
    for attr, val in [
        ("online", "1"),
        ("constant_charge_voltage", "4350"),
        ("input_current_limit", "2000"),
        ("constant_charge_current", "2000"),
        ("status", "1"),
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
_power_state_lock = threading.Lock()

def sleep_tablet():
    global is_screen_on, saved_backlight_level, saved_transform, login1_dbus_conn, _bt_was_running, _resume_lock_until, _sleeping_in_kernel
    global is_dimmed_by_idle, pre_dim_backlight
    if not _power_state_lock.acquire(blocking=False):
        return
    try:
        if not is_screen_on:
            return
        charging_active = is_usb_charger_connected()
        print(f"[*] Bloqueo / Suspensión solicitado (cargador_conectado={charging_active})...", flush=True)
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

        # 1. Apagar backlight físico a 0 de inmediato
        set_backlight_hardware(0)

        # 2. Bloquear toques en el panel táctil mientras la pantalla está apagada
        grab_touchscreen(grab=True)

        # 3. Bloquear sesión de Phosh para que al despertar aparezca el Lockscreen
        lock_screen()
        time.sleep(0.08)

        # 4. Apagar salida DSI-1 y pausar phoc para que no la reactive ni retenga disp_crtc0_wakelock
        set_display_output(on=False)
        time.sleep(0.05)
        subprocess.call("killall -STOP phoc 2>/dev/null || true", shell=True)

        # 5. Congelar navegadores
        subprocess.call("killall -STOP firefox-real firefox 2>/dev/null || true", shell=True)

        if charging_active:
            # MODO SMART CHARGING STANDBY:
            # No congelamos el kernel en /sys/power/state para que el watchdog de 40s del Sub-PMIC MT6375
            # siga recibiendo pulsos de carga a 2000 mA y la conexión USB no caiga, pero apagamos cores 1..7,
            # pantalla DSI-1, backlight y GPU al mínimo.
            set_cpu_and_gpu_power(active=False)
            kick_hardware_charger()
            print("[+] Smart Charging Standby activo: pantalla apagada y bloqueada, CPU cores 1-7 offline, cargando batería a 2000 mA.", flush=True)
            return

        # Si NO está cargando, cerrar Bluetooth y Wi-Fi para entrar en s2idle profundo
        bt_check = subprocess.run("pgrep -f tablet_bt_daemon.py >/dev/null 2>&1", shell=True)
        _bt_was_running = (bt_check.returncode == 0)
        if _bt_was_running:
            subprocess.call("pkill -f tablet_bt_daemon.py 2>/dev/null || true; pkill -f btattach 2>/dev/null || true", shell=True)

        # 6. Desactivar Wi-Fi para evitar que IRQ 149 (wlan0) despierte el s2idle inmediatamente
        set_wifi_radio(on=False)

        if login1_dbus_conn:
            try:
                from gi.repository import GLib
                login1_dbus_conn.emit_signal(
                    None, '/org/freedesktop/login1', 'org.freedesktop.login1.Manager',
                    'PrepareForSleep', GLib.Variant('(b)', (True,))
                )
            except Exception:
                pass

        # 7. Reducción drástica de energía previa al s2idle
        set_cpu_and_gpu_power(active=False)

        # 8. Sincronizar buffers y esperar a que STP-PSM / WMT entren en reposo
        subprocess.call("sync", shell=True)
        time.sleep(0.7)

        # 9. Suspensión real de hardware (bloquea hasta que el usuario pulse Power)
        print("[*] Entrando en /sys/power/state -> mem (s2idle)...", flush=True)
        _sleeping_in_kernel = True
        slept = enter_kernel_s2idle()
        _resume_lock_until = time.time() + 1.5
        _sleeping_in_kernel = False
        if slept:
            print("[*] Hardware despertó de s2idle!", flush=True)
            wake_tablet()
        else:
            print("[-] No se pudo entrar en s2idle; quedando en reposo profundo por software.", flush=True)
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
    time.sleep(0.3)
    set_wifi_radio(on=True)
    if _bt_was_running:
        log_path = "/var/log/tablet_bt.log" if os.path.isdir("/var/log") else "/sysroot/var/log/tablet_bt.log"
        if os.path.exists("/usr/bin/tablet_bt_daemon.py"):
            subprocess.Popen(f"nohup python3 -u /usr/bin/tablet_bt_daemon.py >{log_path} 2>&1 &", shell=True)
        elif os.path.exists("/sysroot/usr/bin/tablet_bt_daemon.py"):
            subprocess.Popen("nohup chroot /sysroot /usr/bin/python3 -u /usr/bin/tablet_bt_daemon.py >/var/log/tablet_bt.log 2>&1 &", shell=True)

def wake_tablet():
    global is_screen_on, saved_backlight_level, login1_dbus_conn, last_power_press_time
    global is_dimmed_by_idle, pre_dim_backlight
    print("[*] Despertando tablet: encendiendo cores, phoc, DSI-1, brillo y radios...", flush=True)
    is_screen_on = True
    last_power_press_time = time.time()
    with _idle_lock:
        is_dimmed_by_idle = False
        pre_dim_backlight = None
    reset_idle_timer(restore_dim=False)

    # 1. Encender los 8 núcleos de CPU y habilitar schedutil + GPU Mali dinámica
    set_cpu_and_gpu_power(active=True)

    # 2. Reanudar phoc y navegadores pausados
    subprocess.call("killall -CONT phoc 2>/dev/null || true", shell=True)
    subprocess.call("killall -CONT firefox-real firefox 2>/dev/null || true", shell=True)
    time.sleep(0.1)

    # 3. Reactivar salida DSI-1 (--on) y forzar Transform: 180 síncronamente ANTES de liberar el touch
    ensure_desired_orientation(force=True, async_exec=False)

    # 4. Liberar bloqueo del panel táctil (ya sincronizado con DSI-1 en Transform: 180)
    grab_touchscreen(grab=False)

    # 5. Restaurar brillo LCD seguro de inmediato
    target_b = max(MIN_SAFE_BRIGHTNESS, min(MAX_SAFE_BRIGHTNESS, saved_backlight_level))
    set_backlight_hardware(target_b)

    # 6. Reactivar Wi-Fi y Bluetooth en segundo plano para no retrasar el encendido de pantalla
    threading.Thread(target=_restore_radios_async, daemon=True).start()

    if login1_dbus_conn:
        try:
            from gi.repository import GLib
            login1_dbus_conn.emit_signal(
                None, '/org/freedesktop/login1', 'org.freedesktop.login1.Manager',
                'PrepareForSleep', GLib.Variant('(b)', (False,))
            )
        except Exception:
            pass

    # 7. Verificación post-wake en segundo plano por si Phosh reconfigura el monitor al despertar
    threading.Thread(target=_post_wake_verify, daemon=True).start()

    print(f"[*] Tablet activa: brillo {target_b}, 8 cores online en schedutil, GPU dinámica lista.", flush=True)

def toggle_screen_power():
    global last_power_press_time, is_screen_on, _resume_lock_until, _sleeping_in_kernel
    now = time.time()
    if _sleeping_in_kernel or now < _resume_lock_until or (now - last_power_press_time < 0.5):
        return
    last_power_press_time = now

    if is_screen_on:
        sleep_tablet()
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
        <property name="Renderer" type="s" access="read"/>
      </interface>
    </node>
    '''
    session_node_info = Gio.DBusNodeInfo.new_for_xml(SESSION_XML)
    registered_session_addr = [None]

    def handle_session_method(conn, sender, path, iface, method, params, invocation):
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
            if "mtk-pmic-keys" in dname or (include_kpd and "mtk-kpd" in dname):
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
        f"HOME=/root gsettings get {schema} sleep-inactive-ac-type"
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
                _idle_dconf_mtime = mtime if mtime else time.time()
    except Exception:
        pass

def get_passive_input_fds():
    """Abre dispositivos de entrada (touch, pen, teclado/ratón BT/USB) sin EVIOCGRAB para detectar actividad."""
    fds = {}
    skip_keywords = ("mtk-kpd", "mtk-pmic-keys", "headset", "jack", "sensor", "accel")
    for ev in sorted(glob.glob('/dev/input/event*')):
        try:
            ev_name = os.path.basename(ev)
            name_file = f"/sys/class/input/{ev_name}/device/name"
            dname = ""
            if os.path.exists(name_file):
                with open(name_file, "r") as f:
                    dname = f.read().strip().lower()
            if any(k in dname for k in skip_keywords):
                continue
            fd = os.open(ev, os.O_RDONLY | os.O_NONBLOCK)
            fds[fd] = ev
        except Exception:
            pass
    return fds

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
            _close_fds(fds)
            fds = get_passive_input_fds()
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

def check_idle_timeout():
    """Evalúa inactividad, atenúa la pantalla 15s antes como aviso y suspende al cumplirse el tiempo."""
    global is_dimmed_by_idle, pre_dim_backlight, saved_backlight_level
    if not is_screen_on or _sleeping_in_kernel:
        return

    refresh_idle_settings()
    charging = is_usb_charger_connected()
    if charging:
        action = _idle_settings_cache.get("ac_type", "suspend")
        timeout = int(_idle_settings_cache.get("ac_timeout", 600))
    else:
        action = _idle_settings_cache.get("batt_type", "suspend")
        timeout = int(_idle_settings_cache.get("batt_timeout", 180))

    if action != "suspend" or timeout <= 0:
        if is_dimmed_by_idle:
            reset_idle_timer(restore_dim=True)
        return

    with _idle_lock:
        idle_elapsed = time.monotonic() - last_activity_time
        dimmed = is_dimmed_by_idle

    dim_lead = 15 if timeout > 20 else max(4, timeout // 3)

    if idle_elapsed >= timeout:
        print(f"[*] Inactividad detectada ({int(idle_elapsed)}s >= {timeout}s, cargador={charging}): suspendiendo automáticamente...", flush=True)
        threading.Thread(target=sleep_tablet, daemon=True).start()
    elif idle_elapsed >= (timeout - dim_lead) and not dimmed:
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
    last_check_hw = time.time()
    last_check_rot = time.time()
    last_save_time = 0.0
    refresh_idle_settings(force=True)
    while True:
        time.sleep(2.0)
        now = time.time()
        try:
            check_idle_timeout()
            if now - last_check_rot >= 2.0:
                last_check_rot = now
                check_and_remap_rotation()
                optimize_thread_affinities()
            if now > 1700000000 and (now - last_save_time >= 60.0):
                last_save_time = now
                try:
                    with open("/var/lib/last_valid_time", "w") as tf:
                        tf.write(str(int(now)) + "\n")
                except Exception:
                    pass
            if now - last_check_hw >= 2.0:
                last_check_hw = now
                if is_screen_on:
                    cur_b = get_current_backlight()
                    if cur_b < MIN_SAFE_BRIGHTNESS or cur_b > MAX_SAFE_BRIGHTNESS:
                        set_backlight_hardware(saved_backlight_level)
                else:
                    if is_usb_charger_connected():
                        kick_hardware_charger()
        except Exception:
            pass

def main():
    print("[+] tablet_power_daemon v5: Iniciando controlador optimizado (Smart Charging Standby, Fast Audio/Brightness, SysInfo)...", flush=True)
    release_static_backlight_locks()
    ensure_cpuinfo_model_name()
    ensure_block_devices_for_udisks()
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

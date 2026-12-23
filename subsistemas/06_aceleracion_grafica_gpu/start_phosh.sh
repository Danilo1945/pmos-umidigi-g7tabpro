#!/bin/sh
# ==============================================================================
# Script Maestro Supervisor Integral: Phoc + Phosh + Todos los Subsistemas
# Renderizador: GPU ARM Mali-G57 MC2 (GLES2 + libgpu_interface_driver.so + NEON)
# Plataforma: UMIDIGI G7 Tab Pro (TG2403GBA / MediaTek Helio G99 MT6789)
# postmarketOS Edge / Linux 5.10.185-android12 aarch64 (musl libc)
# ==============================================================================

# 1. Sanitización de procesos residuales y liberación de DRM Master
mkdir -p /var/log /sysroot/var/log 2>/dev/null || true
killall -9 drm_splash panel_pwm_force feedbackd callaudiod dconf-service at-spi-bus-launcher at-spi2-registryd backlight_lock backlight_guard 2>/dev/null || true
pkill -f "capture_touch" 2>/dev/null || true
# Detener cualquier bucle residual de /init (ej. sync_debug_to_misc o telnetd busy-loop)
for _pid in $(ps -o pid,ppid,comm | awk '$2 == 1 && $3 == "init" && $1 != 1 {print $1}'); do
    if ! ps -o ppid,comm | awk -v p="$_pid" '$1 == p && ($2 ~ /tcpsvd|getty|sh|unudhcpd/) {found=1} END {exit !found}'; then
        kill -9 "$_pid" 2>/dev/null || true
    fi
done

# Inhabilitar feedbackd permanentemente para evitar cuelgues de D-Bus en eventos táctiles
chmod 000 /usr/libexec/feedbackd /sysroot/usr/libexec/feedbackd 2>/dev/null || true
rm -f /sysroot/usr/share/dbus-1/services/org.sigxcpu.Feedback.service /usr/share/dbus-1/services/org.sigxcpu.Feedback.service 2>/dev/null || true

# Fijar CPU en schedutil en todos los núcleos (escala dinámica A76 / A55) y DVFSRC en simple_ondemand
for gov in /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor; do
    echo schedutil > "$gov" 2>/dev/null || true
done
for dg in /sys/class/devfreq/*dvfsrc*/governor; do
    [ -f "$dg" ] && echo simple_ondemand > "$dg" 2>/dev/null || true
done

# 2. Liberar bind-mounts estáticos de brillo y fijar nivel inicial seguro anti-UVLO (15/255)
umount -l /sys/devices/platform/soc/soc:mtk_leds/leds/lcd-backlight/brightness 2>/dev/null || true
umount -l /sysroot/sys/devices/platform/soc/soc:mtk_leds/leds/lcd-backlight/brightness 2>/dev/null || true
umount -l /sys/class/leds/lcd-backlight/brightness 2>/dev/null || true
chmod 666 /sys/devices/platform/soc/soc:mtk_leds/leds/lcd-backlight/brightness /sys/class/leds/lcd-backlight/brightness 2>/dev/null || true
echo 15 > /sys/devices/platform/soc/soc:mtk_leds/leds/lcd-backlight/brightness 2>/dev/null || true
echo 15 > /sys/class/leds/lcd-backlight/brightness 2>/dev/null || true

# 3. Watchdog de silicio activo
if ! pgrep -f wdt_pet >/dev/null 2>&1; then
    [ -x /bin/wdt_pet ] && /bin/wdt_pet >/dev/null 2>&1 &
    [ -x /usr/bin/wdt_pet ] && /usr/bin/wdt_pet >/dev/null 2>&1 &
    [ -x /sysroot/usr/bin/wdt_pet ] && /sysroot/usr/bin/wdt_pet >/dev/null 2>&1 &
fi

# 3.1 Cargar cadena de GPU Mali-G57 si el módulo mali_kbase no está cargado
if ! grep -q "mali_kbase" /proc/modules 2>/dev/null; then
    [ -x /sysroot/usr/bin/load_mali_chain.sh ] && /sysroot/usr/bin/load_mali_chain.sh || true
    [ -x /usr/bin/load_mali_chain.sh ] && /usr/bin/load_mali_chain.sh || true
fi
chmod 666 /dev/mali0 /sysroot/dev/mali0 /dev/dma_heap/* /sysroot/dev/dma_heap/* 2>/dev/null || true

# Configuración dinámica DVFS para GPU Mali-G57 (390 - 880 MHz bajo demanda)
if [ -d /proc/gpufreqv2 ]; then
    echo "switch 2 0 0" > /proc/gpufreqv2/limit_table 2>/dev/null || true
    echo -1 > /proc/gpufreqv2/fix_target_opp_index 2>/dev/null || true
fi
for mf in /sys/class/devfreq/*.mali/min_freq; do
    [ -f "$mf" ] && echo 390000000 > "$mf" 2>/dev/null || true
done
for mf in /sys/class/devfreq/*.mali/max_freq; do
    [ -f "$mf" ] && echo 880000000 > "$mf" 2>/dev/null || true
done
for mg in /sys/class/devfreq/*.mali/governor; do
    [ -f "$mg" ] && echo simple_ondemand > "$mg" 2>/dev/null || true
done
echo 0 > /proc/sys/kernel/sched_util_clamp_min 2>/dev/null || true

# 3.2 Cargar driver táctil Chipone TDDI parcheado
if [ ! -e /dev/input/event2 ]; then
    rmmod tddi_9551 2>/dev/null || true
    insmod /sysroot/lib/modules/tddi_9551_patched.ko 2>/dev/null || \
    insmod /lib/modules/tddi_9551_patched.ko 2>/dev/null || \
    insmod /lib/modules/5.10.185-android12-9-gcc7d44e69095-dirty/tddi_9551.ko 2>/dev/null || true
    mdev -s 2>/dev/null || true
fi

# 3.3 Cargar cadena de módulos ALSA Audio (MT6789 AFE + MT6366 + 4x AW87359) si no hay tarjeta registrada
if ! grep -q "mt6789" /proc/asound/cards 2>/dev/null; then
    for am in nvmem-mt635x-efuse mt635x_auxadc mt6358_battery mtk-afe-external scp adsp \
              mtk-scp-audiocommon audio_ipi snd-soc-audiodsp-common mtk-scp-audio \
              mtk-sp-spk-amp snd-soc-mtk-common mtk-scp-ultra snd-soc-mtk-scp-ultra \
              snd-soc-aw87xxx snd-soc-mt6789-afe mt6358-accdet mtk-btcvsd \
              snd-soc-mt6366 mt6789-mt6366; do
        modprobe "$am" 2>/dev/null || \
        insmod "/lib/modules/5.10.185-android12-9-gcc7d44e69095-dirty/$am.ko" 2>/dev/null || \
        insmod "/sysroot/lib/modules/5.10.185-android12-9-gcc7d44e69095-dirty/$am.ko" 2>/dev/null || \
        insmod "/lib/modules/$am.ko" 2>/dev/null || true
    done
    for i in $(seq 1 30); do
        grep -q "mt6789" /proc/asound/cards 2>/dev/null && break
        sleep 0.1
    done
fi
mkdir -p /dev/snd /sysroot/dev/snd 2>/dev/null || true
for d in /sys/class/sound/*; do
    [ -e "$d" ] || continue
    sname=$(basename "$d")
    if [ -f "$d/dev" ]; then
        sdev=$(cat "$d/dev")
        smaj=${sdev%%:*}
        smin=${sdev##*:}
        mknod "/dev/snd/$sname" c "$smaj" "$smin" 2>/dev/null || true
        mknod "/sysroot/dev/snd/$sname" c "$smaj" "$smin" 2>/dev/null || true
    fi
done
chmod 755 /dev/snd /sysroot/dev/snd 2>/dev/null || true
chmod 666 /dev/snd/* /sysroot/dev/snd/* 2>/dev/null || true

# 4. Montaje de /dev/shm tmpfs (512M) (Requerido por Wayland/wlroots y buffers de video wl_shm de Firefox)
mkdir -p /dev/shm /sysroot/dev/shm 2>/dev/null || true
if ! grep -q ' /dev/shm ' /proc/mounts 2>/dev/null; then
    mount -t tmpfs -o mode=1777,size=512M shm /dev/shm 2>/dev/null || true
else
    mount -o remount,size=512M /dev/shm 2>/dev/null || true
fi
if [ -d /sysroot/dev/shm ] && ! grep -q ' /sysroot/dev/shm ' /proc/mounts 2>/dev/null; then
    mount -t tmpfs -o mode=1777,size=512M shm /sysroot/dev/shm 2>/dev/null || true
else
    mount -o remount,size=512M /sysroot/dev/shm 2>/dev/null || true
fi
chmod 1777 /dev/shm /sysroot/dev/shm 2>/dev/null || true

# 5. Permisos y metadatos udev de dispositivos de entrada (calibración 1:1 para rotación 180°)
chmod 666 /dev/dri/* /sysroot/dev/dri/* 2>/dev/null || true
chmod 666 /dev/input/* /sysroot/dev/input/* 2>/dev/null || true

mkdir -p /run/udev/data /sysroot/run/udev/data /etc/udev/rules.d /sysroot/etc/udev/rules.d 2>/dev/null || true
cat << 'UDEVEOF' > /run/udev/data/c13:66
I:3249649026
E:DEVNAME=/dev/input/event2
E:DEVPATH=/devices/platform/soc/11e00000.i2c/i2c-0/0-0048/input/input2/event2
E:MAJOR=13
E:MINOR=66
E:SUBSYSTEM=input
E:ID_INPUT=1
E:ID_INPUT_TOUCHSCREEN=1
E:ID_BUS=i2c
E:LIBINPUT_CALIBRATION_MATRIX=-1 0 1 0 -1 1
UDEVEOF
cp -f /run/udev/data/c13:66 /sysroot/run/udev/data/c13:66 2>/dev/null || true

cat << 'UDEVEOF' > /run/udev/data/c13:67
I:3249649027
E:DEVNAME=/dev/input/event3
E:DEVPATH=/devices/platform/soc/11e00000.i2c/i2c-0/0-0048/input/input3/event3
E:MAJOR=13
E:MINOR=67
E:SUBSYSTEM=input
E:ID_INPUT=1
E:ID_INPUT_TABLET=1
E:ID_BUS=i2c
E:LIBINPUT_CALIBRATION_MATRIX=-1 0 1 0 -1 1
UDEVEOF
cp -f /run/udev/data/c13:67 /sysroot/run/udev/data/c13:67 2>/dev/null || true

cat << 'UDEVEOF' > /etc/udev/rules.d/99-touchscreen.rules
ACTION=="add|change", KERNEL=="event[0-9]*", ATTRS{name}=="chipone_tddi", ENV{LIBINPUT_CALIBRATION_MATRIX}="-1 0 1 0 -1 1", ENV{ID_INPUT_TOUCHSCREEN}="1"
ACTION=="add|change", KERNEL=="event[0-9]*", ATTRS{name}=="chipone-tddi,pen", ENV{LIBINPUT_CALIBRATION_MATRIX}="-1 0 1 0 -1 1", ENV{ID_INPUT_TABLET}="1"
UDEVEOF
cp -f /etc/udev/rules.d/99-touchscreen.rules /sysroot/etc/udev/rules.d/99-touchscreen.rules 2>/dev/null || true

# 6. Configuración de phoc.ini (rotación 180° y deshabilitar Writeback)
mkdir -p /etc /sysroot/etc
PHOC_INI_TARGET="/etc/phoc.ini"
[ -d /sysroot/etc ] && PHOC_INI_TARGET="/sysroot/etc/phoc.ini"
cat << 'PHOCEOF' > "$PHOC_INI_TARGET"
[core]
xwayland=false

[output:DSI-1]
enable=true
scale=1.0
rotate=180
mode=1200x1920@60.000Hz

[output:Writeback-1]
enable=false

[output:Writeback-2]
enable=false
PHOCEOF
[ -f /sysroot/etc/phoc.ini ] && cp -f /sysroot/etc/phoc.ini /etc/phoc.ini 2>/dev/null || true

# 7. Creación de phosh_wrapper.sh con aceleración GPU nativa (GSK_RENDERER=gl) y 60 FPS
mkdir -p /usr/bin /sysroot/usr/bin
WRAPPER_TARGET="/usr/bin/phosh_wrapper.sh"
[ -d /sysroot/usr/bin ] && WRAPPER_TARGET="/sysroot/usr/bin/phosh_wrapper.sh"
cat << 'WRAPPEREOF' > "$WRAPPER_TARGET"
#!/bin/sh
unset LD_PRELOAD
export HOME=/root
export USER=root
export XDG_RUNTIME_DIR=/tmp/runtime-root
export WAYLAND_DISPLAY=wayland-0
export GDK_BACKEND=wayland
export QT_QPA_PLATFORM=wayland
export XDG_SESSION_TYPE=wayland
export XDG_CURRENT_DESKTOP=GNOME:Phosh
export XDG_SESSION_DESKTOP=phosh
export NO_AT_BRIDGE=1
export LANG=es_EC.UTF-8
export LC_ALL=es_EC.UTF-8
export LANGUAGE=es_EC:es

# Renderizador Cairo SHM para clientes GTK4 (compositor Phoc acelerado por GPU Mali)
export GSK_RENDERER=cairo
unset GDK_GL
unset GDK_RENDERING
unset GDK_DISABLE

# 1. Esperar disponibilidad del socket Wayland de Phoc
count=0
while [ ! -S /tmp/runtime-root/wayland-0 ] && [ $count -lt 80 ]; do
    sleep 0.1
    count=$((count + 1))
done

# 2. Esperar a que el compositor Phoc complete la inicializacion de KMS y registre DSI-1
count=0
while [ $count -lt 80 ]; do
    if /usr/bin/wlr-randr 2>/dev/null | grep -q "DSI-1"; then
        echo "[wrapper] Salida DSI-1 detectada y activa en Wayland compositor!" >> /var/log/phosh_user.log
        break
    fi
    sleep 0.2
    count=$((count + 1))
done
sleep 0.5

# 3. Configuraciones de energia seguras para GNOME y animaciones fluidas a 60 FPS
# (No sobrescribir org.gnome.desktop.session idle-delay para respetar Etapa 1 de apagado de pantalla en Configuración -> Energía)
gsettings set org.gnome.settings-daemon.plugins.power active false 2>/dev/null || true
gsettings set org.gnome.settings-daemon.plugins.color active false 2>/dev/null || true
gsettings set org.gnome.settings-daemon.plugins.power idle-dim false 2>/dev/null || true
gsettings set org.gnome.desktop.interface enable-animations true 2>/dev/null || true
gsettings set sm.puri.phosh favorites "['org.gnome.Calls.desktop', 'sm.puri.Chatty.desktop', 'org.gnome.Contacts.desktop', 'firefox.desktop', 'org.gnome.Nautilus.desktop', 'org.gnome.Calculator.desktop', 'org.gnome.Console.desktop', 'org.gnome.Settings.desktop']" 2>/dev/null || true
dconf write /sm/puri/phosh/enable-suspend true 2>/dev/null || true

# 4. Iniciar wireplumber, squeekboard y gsd-rfkill, y propagar entorno Wayland/GNOME al bus D-Bus
if [ -x /usr/bin/wireplumber ]; then
    pkill -x wireplumber 2>/dev/null || true
    sleep 0.1
    /usr/bin/wireplumber >/var/log/wireplumber.log 2>&1 &
fi
if ! pgrep -x squeekboard >/dev/null 2>&1; then
    /usr/bin/squeekboard >/var/log/squeekboard.log 2>&1 &
fi
chmod 666 /dev/rfkill 2>/dev/null || true
if [ -x /usr/libexec/gsd-rfkill ] && ! pgrep -x gsd-rfkill >/dev/null 2>&1; then
    /usr/libexec/gsd-rfkill >/var/log/gsd-rfkill.log 2>&1 &
fi

# 4.1 Iniciar de forma permanente los gestos de borde y la suite de teclado flotante (salvo desactivación manual)
if [ -x /usr/bin/tablet-gestures-ctl ] && [ ! -f /tmp/runtime-root/tablet_gestures.disabled ]; then
    /usr/bin/tablet-gestures-ctl start >/dev/null 2>&1 || true
fi
if [ -x /usr/bin/tablet-osk-ctl ] && [ ! -f /tmp/runtime-root/tablet_osk.disabled ]; then
    /usr/bin/tablet-osk-ctl start >/dev/null 2>&1 || true
fi
if [ -x /usr/bin/tablet-rotate-suggest ] && ! pgrep -x tablet-rotate-suggest >/dev/null 2>&1; then
    (for _i in 1 2 3 4 5 6 7 8 9 10; do [ -e /dev/hf_manager ] && break; sleep 0.5; done; /usr/bin/tablet-rotate-suggest >/tmp/tablet_rotate.log 2>&1) &
fi
if [ -x /usr/bin/tablet_gps_sync.py ] && ! pgrep -f tablet_gps_sync.py >/dev/null 2>&1; then
    /usr/bin/python3 -u /usr/bin/tablet_gps_sync.py >/tmp/tablet_gps_sync.log 2>&1 &
fi

export SDL_VIDEODRIVER=wayland
export SDL_RENDER_DRIVER=opengles2
export LIBGL_ES=2
export PULSE_LATENCY_MSEC=60
export LD_LIBRARY_PATH="/usr/lib/libhybris_mali"
export HYBRIS_LD_LIBRARY_PATH="/usr/lib/mali_android"
export HYBRIS_ANDROID_SDK_VERSION=30
export HYBRIS_EGLPLATFORM=null
export LD_PRELOAD="/usr/lib/libhybris_gbm_bridge.so /usr/lib/libhybris_mali/libEGL.so.1 /usr/lib/libhybris_mali/libGLESv2.so.2 /usr/lib/libphosh_backlight_shim.so"
dbus-update-activation-environment WAYLAND_DISPLAY XDG_CURRENT_DESKTOP XDG_SESSION_DESKTOP XDG_SESSION_TYPE XDG_RUNTIME_DIR GSK_RENDERER GDK_BACKEND SDL_VIDEODRIVER SDL_RENDER_DRIVER LIBGL_ES PULSE_LATENCY_MSEC HOME USER LANG LC_ALL LANGUAGE LD_LIBRARY_PATH HYBRIS_LD_LIBRARY_PATH HYBRIS_ANDROID_SDK_VERSION HYBRIS_EGLPLATFORM LD_PRELOAD 2>/dev/null || true

echo "[wrapper] Lanzando sesion GNOME Mobile Phosh con aceleracion GPU completa..." >> /var/log/phosh_user.log
exec /usr/libexec/phosh -U >> /var/log/phosh_user.log 2>&1
WRAPPEREOF
chmod 755 "$WRAPPER_TARGET"
[ -f /sysroot/usr/bin/phosh_wrapper.sh ] && cp -f /sysroot/usr/bin/phosh_wrapper.sh /usr/bin/phosh_wrapper.sh 2>/dev/null || true

# 8. Autoejecución en entorno chroot de postmarketOS si se invoca desde initramfs
if [ ! -f /usr/bin/phoc ] && [ -f /sysroot/usr/bin/phoc ]; then
    # Si el Wi-Fi aún no se ha levantado ni hay una inicialización en curso, dispararlo en segundo plano
    if ! ip link show wlan0 >/dev/null 2>&1 && ! pgrep -f wmt_wifi_start.sh >/dev/null 2>&1 && [ ! -d /tmp/wmt_wifi_start.lock ]; then
        [ -x /bin/wmt_wifi_start.sh ] && /bin/wmt_wifi_start.sh >/tmp/wmt_wifi_init.log 2>&1 &
    fi
    grep -q ' /sysroot/proc ' /proc/mounts || mount -t proc proc /sysroot/proc 2>/dev/null || true
    grep -q ' /sysroot/sys ' /proc/mounts || mount -t sysfs sysfs /sysroot/sys 2>/dev/null || true
    grep -q ' /sysroot/dev ' /proc/mounts || mount --bind /dev /sysroot/dev 2>/dev/null || true
    grep -q ' /sysroot/dev/pts ' /proc/mounts || mount -t devpts devpts /sysroot/dev/pts 2>/dev/null || true
    grep -q ' /sysroot/run ' /proc/mounts || mount -t tmpfs tmpfs /sysroot/run 2>/dev/null || true
    mkdir -p /sysroot/run/udev 2>/dev/null || true
    grep -q ' /sysroot/run/udev ' /proc/mounts || mount --bind /run/udev /sysroot/run/udev 2>/dev/null || true
    grep -q ' /sysroot/tmp ' /proc/mounts || mount -t tmpfs tmpfs /sysroot/tmp 2>/dev/null || true
    grep -q ' /sysroot/dev/shm ' /proc/mounts || mount -t tmpfs -o mode=1777,size=128M shm /sysroot/dev/shm 2>/dev/null || true
    chmod 755 /dev/input /sysroot/dev/input 2>/dev/null || true
    chmod 666 /dev/input/* /sysroot/dev/input/* 2>/dev/null || true
    cp -f /bin/start_phosh.sh /sysroot/usr/bin/start_phosh.sh 2>/dev/null || true
    exec chroot /sysroot /usr/bin/start_phosh.sh "$@"
fi

# ==============================================================================
# DENTRO DEL CHROOT (/sysroot): INICIO DE TODOS LOS SUBSISTEMAS Y DEMONIOS
# ==============================================================================
chmod 755 /dev/input 2>/dev/null || true
chmod 666 /dev/input/* /dev/dri/* /dev/mali0 2>/dev/null || true

mkdir -p /tmp/runtime-root /var/log /run/dbus /var/run/dbus
chmod 700 /tmp/runtime-root 2>/dev/null || true

export HOME=/root
export USER=root
export XDG_RUNTIME_DIR=/tmp/runtime-root
export DBUS_SYSTEM_BUS_ADDRESS=unix:path=/run/dbus/system_bus_socket

# 9. Asegurar /etc/machine-id, udevd (con regla para wlan0 MT6631) y D-Bus System Bus activos
[ -s /etc/machine-id ] || dbus-uuidgen --ensure=/etc/machine-id 2>/dev/null || true
mkdir -p /etc/udev/rules.d 2>/dev/null || true
cat << 'EOF_UDEV_RULE' > /etc/udev/rules.d/99-mtk-wifi.rules
SUBSYSTEM=="net", KERNEL=="wlan*", ENV{ID_NET_DRIVER}="wlan", ENV{DEVTYPE}="wlan", ENV{SYSTEMD_READY}="1", TAG+="systemd"
EOF_UDEV_RULE
if ! pgrep -x udevd >/dev/null 2>&1; then
    /usr/bin/udevd --daemon 2>/dev/null || /sbin/udevd --daemon 2>/dev/null || /usr/sbin/udevd --daemon 2>/dev/null || true
else
    udevadm control --reload-rules 2>/dev/null || true
fi
if ! pgrep -x dbus-daemon >/dev/null 2>&1; then
    rm -f /run/dbus/dbus.pid /var/run/dbus/dbus.pid 2>/dev/null || true
    dbus-daemon --system --fork 2>/dev/null || true
fi

# 10. Subsistema 04: Conectividad Wi-Fi (wpa_supplicant + NetworkManager)
if ip link show wlan0 >/dev/null 2>&1; then
    ip link set wlan0 up 2>/dev/null || true
    if [ -f /sys/class/net/wlan0/ifindex ]; then
        wlan_ifidx=$(cat /sys/class/net/wlan0/ifindex 2>/dev/null)
        mkdir -p /run/udev/data 2>/dev/null || true
        cat << EOF_UDEV_N > "/run/udev/data/n$wlan_ifidx"
I:243319448
E:DEVPATH=/devices/platform/soc/18000000.wifi/net/wlan0
E:DEVTYPE=wlan
E:ID_NET_DRIVER=wlan
E:IFINDEX=$wlan_ifidx
E:INTERFACE=wlan0
E:SUBSYSTEM=net
E:SYSTEMD_READY=1
E:USEC_INITIALIZED=243319448
TAGS=:systemd:
EOF_UDEV_N
    fi
fi
if ! pgrep -x wpa_supplicant >/dev/null 2>&1; then
    mkdir -p /etc/wpa_supplicant /run/wpa_supplicant 2>/dev/null || true
    [ ! -f /etc/wpa_supplicant/wpa_supplicant.conf ] && printf "ctrl_interface=/run/wpa_supplicant\nctrl_interface_group=0\nupdate_config=1\n" > /etc/wpa_supplicant/wpa_supplicant.conf
    /usr/sbin/wpa_supplicant -u -B -c /etc/wpa_supplicant/wpa_supplicant.conf 2>/dev/null || true
fi
if ! pgrep -x NetworkManager >/dev/null 2>&1; then
    /usr/sbin/NetworkManager 2>/dev/null &
fi

# 11. Subsistema 02: Batería, RTC NVMem (desbloquea mt6358-gauge), Cargador MT6375 y Proveedor UPower
for bm in rtc-mt6397 mt635x_auxadc charger_class mt6375-charger mt6358_battery; do
    modprobe "$bm" 2>/dev/null || insmod "/lib/modules/5.10.185-android12-9-gcc7d44e69095-dirty/$bm.ko" 2>/dev/null || true
done
if [ -f /usr/bin/upower_battery_provider.py ] && ! pgrep -f upower_battery_provider.py >/dev/null 2>&1; then
    killall -9 upowerd 2>/dev/null || true
    python3 -u /usr/bin/upower_battery_provider.py > /var/log/upower_provider.log 2>&1 &
elif [ -f /usr/bin/tablet_battery_daemon.py ] && ! pgrep -f tablet_battery_daemon.py >/dev/null 2>&1; then
    python3 -u /usr/bin/tablet_battery_daemon.py > /var/log/battery_daemon.log 2>&1 &
fi

# 12. Subsistema 01: Audio (PipeWire + WirePlumber + 4x Amplificadores AW87359)
for i in $(seq 1 30); do
    grep -q "mt6789" /proc/asound/cards 2>/dev/null && break
    sleep 0.1
done
mkdir -p /dev/snd 2>/dev/null || true
for d in /sys/class/sound/*; do
    [ -e "$d" ] || continue
    sname=$(basename "$d")
    if [ -f "$d/dev" ]; then
        sdev=$(cat "$d/dev")
        smaj=${sdev%%:*}
        smin=${sdev##*:}
        mknod "/dev/snd/$sname" c "$smaj" "$smin" 2>/dev/null || true
    fi
done
chmod 755 /dev/snd 2>/dev/null || true
chmod 666 /dev/snd/* 2>/dev/null || true
rm -f /etc/pipewire/pipewire.conf.d/00-disable-portal.conf /etc/pipewire/pipewire.conf.d/10-null.conf 2>/dev/null || true
if ! pgrep -x pipewire >/dev/null 2>&1; then
    rm -f /tmp/runtime-root/pipewire-0*.lock /tmp/runtime-root/pulse/native* 2>/dev/null || true
    XDG_RUNTIME_DIR=/tmp/runtime-root DBUS_SYSTEM_BUS_ADDRESS=unix:path=/run/dbus/system_bus_socket /usr/bin/pipewire > /var/log/pipewire.log 2>&1 &
    sleep 0.3
fi
if ! pgrep -x wireplumber >/dev/null 2>&1; then
    XDG_RUNTIME_DIR=/tmp/runtime-root DBUS_SYSTEM_BUS_ADDRESS=unix:path=/run/dbus/system_bus_socket /usr/bin/wireplumber > /var/log/wireplumber.log 2>&1 &
fi
if ! pgrep -x pipewire-pulse >/dev/null 2>&1; then
    XDG_RUNTIME_DIR=/tmp/runtime-root DBUS_SYSTEM_BUS_ADDRESS=unix:path=/run/dbus/system_bus_socket /usr/bin/pipewire-pulse > /var/log/pipewire-pulse.log 2>&1 &
fi
if [ -f /usr/bin/tablet_audio_daemon.py ] && ! pgrep -f tablet_audio_daemon.py >/dev/null 2>&1; then
    python3 -u /usr/bin/tablet_audio_daemon.py > /var/log/tablet_audio.log 2>&1 &
elif [ -f /usr/local/bin/tablet_audio_daemon.py ] && ! pgrep -f tablet_audio_daemon.py >/dev/null 2>&1; then
    python3 -u /usr/local/bin/tablet_audio_daemon.py > /var/log/tablet_audio.log 2>&1 &
fi

# 12.1 Subsistema 04: Bluetooth MediaTek ConnSys (hci0 + BlueZ)
if [ -f /usr/bin/tablet_bt_daemon.py ] && ! pgrep -f tablet_bt_daemon.py >/dev/null 2>&1; then
    python3 -u /usr/bin/tablet_bt_daemon.py > /var/log/tablet_bt.log 2>&1 &
fi

# 12.2 Sincronización de reloj (última hora válida + chronyd NTP cuando haya red)
if [ "$(date +%s)" -lt 1700000000 ] && [ -f /var/lib/last_valid_time ]; then
    SAVED_TS=$(cat /var/lib/last_valid_time 2>/dev/null)
    if [ -n "$SAVED_TS" ] && [ "$SAVED_TS" -gt 1700000000 ] 2>/dev/null; then
        date -s "@$SAVED_TS" >/dev/null 2>&1 || true
    fi
fi
if [ -x /usr/sbin/chronyd ] && ! pgrep -f "chrony_wait_sync" >/dev/null 2>&1; then
    (
        # chrony_wait_sync: esperar conectividad antes de resolver pool.ntp.org
        for _i in $(seq 1 60); do
            if ping -c 1 -W 1 1.1.1.1 >/dev/null 2>&1; then
                pkill -x chronyd >/dev/null 2>&1 || true
                sleep 0.2
                /usr/sbin/chronyd -f /etc/chrony/chrony.conf >/dev/null 2>&1 || true
                break
            fi
            sleep 2
        done
    ) >/dev/null 2>&1 &
fi

# 13. Subsistema 03: Botón Físico Power, Suspensión D-Bus login1, Brillo y Volumen
HOME=/root dconf write /sm/puri/phosh/enable-suspend true 2>/dev/null || true
if [ -f /usr/bin/tablet_power_daemon.py ] && ! pgrep -f tablet_power_daemon.py >/dev/null 2>&1; then
    python3 -u /usr/bin/tablet_power_daemon.py > /var/log/tablet_power.log 2>&1 &
    for i in $(seq 1 25); do
        if gdbus call --system --dest org.freedesktop.DBus --object-path /org/freedesktop/DBus --method org.freedesktop.DBus.GetNameOwner org.freedesktop.login1 >/dev/null 2>&1; then
            break
        fi
        sleep 0.1
    done
fi

# 13.1 Optimización de Firefox (Wayland, jemalloc, H.264 NEON y desactivación de #cinematics YouTube)
if [ -f /usr/lib/firefox/firefox-real ]; then
    cat << 'FFEOF' > /usr/lib/firefox/firefox
#!/bin/sh
export LD_PRELOAD=/usr/lib/libjemalloc.so.2
unset LD_LIBRARY_PATH HYBRIS_LD_LIBRARY_PATH HYBRIS_ANDROID_SDK_VERSION HYBRIS_EGLPLATFORM
export HOME=/root
export USER=root
export XDG_RUNTIME_DIR=/tmp/runtime-root
export WAYLAND_DISPLAY=wayland-0
export MOZ_ENABLE_WAYLAND=1
export GDK_BACKEND=wayland
export PULSE_LATENCY_MSEC=60
if [ -z "$DBUS_SESSION_BUS_ADDRESS" ] && [ -n "$(pidof phosh)" ]; then
    export DBUS_SESSION_BUS_ADDRESS=$(tr '\0' '\n' < /proc/$(pidof phosh | awk '{print $1}')/environ 2>/dev/null | grep '^DBUS_SESSION_BUS_ADDRESS=' | cut -d= -f2-)
fi
exec /usr/lib/firefox/firefox-real "$@"
FFEOF
    chmod 755 /usr/lib/firefox/firefox 2>/dev/null || true
    for pdir in /root/.config/mozilla/firefox/*.default*; do
        [ -d "$pdir" ] || continue
        mkdir -p "$pdir/chrome" 2>/dev/null || true
        cat << 'CSSEOF' > "$pdir/chrome/userContent.css"
@-moz-document domain("youtube.com") {
    #cinematics, ytd-watch-flexy #cinematics, #cinematics-container, .ytp-webgl-spherical-control {
        display: none !important;
        visibility: hidden !important;
        opacity: 0 !important;
        pointer-events: none !important;
    }
    ytd-masthead, #background.ytd-masthead, tp-yt-app-header, .ytp-chrome-bottom, .ytp-settings-menu {
        backdrop-filter: none !important;
        -webkit-backdrop-filter: none !important;
    }
}
CSSEOF
    done
fi

# 14. Variables de entorno Wayland y Renderizador GPU GLES2 (ARM Mali-G57)
export WLR_RENDERER=gles2
export WLR_RENDERER_ALLOW_SOFTWARE=0
export WLR_BACKENDS=drm,libinput
export WLR_DRM_DEVICES=/dev/dri/card0
export WLR_NO_HARDWARE_CURSORS=1
export WLR_DRM_NO_MODIFIERS=1
export WLR_DRM_NO_ATOMIC=1

export GDK_BACKEND=wayland
export QT_QPA_PLATFORM=wayland
export SDL_VIDEODRIVER=wayland
export XDG_SESSION_TYPE=wayland
export XDG_CURRENT_DESKTOP=GNOME:Phosh
export XDG_SESSION_DESKTOP=phosh
export MOZ_ENABLE_WAYLAND=1
export LANG=es_EC.UTF-8
export LC_ALL=es_EC.UTF-8
export LANGUAGE=es_EC:es

# Variables de entorno para el driver nativo Android libGLES_mali.so (Valhall r32p1) via libhybris
export HYBRIS_LD_LIBRARY_PATH=/usr/lib/mali_android
export HYBRIS_ANDROID_SDK_VERSION=30
export HYBRIS_EGLPLATFORM=null
export LD_LIBRARY_PATH=/usr/lib/libhybris_mali

# Fijar OPP 37 (390 MHz @ 575 mV) para evitar brownouts PMIC UVLO bajo carga GPU real
echo 37 > /proc/gpufreqv2/fix_target_opp_index 2>/dev/null || true

# NOTA: NO precargar libjemalloc.so.2 (corrompe TLS_SLOT_OPENGL_API [tpidr_el0, #24] en libGLES_mali.so)
PHOC_PRELOAD="/usr/lib/libseat_direct.so /usr/lib/libhybris_gbm_bridge.so /usr/lib/libhybris_mali/libEGL.so.1 /usr/lib/libhybris_mali/libGLESv2.so.2"
unset LD_PRELOAD

# 15. Bucle Supervisor de Alta Disponibilidad para Phoc + Phosh Acelerado por GPU (libhybris + Mali r32p1)
while true; do
    echo "[supervisor] Iniciando Phoc con GPU real Mali-G57 (libhybris r32p1) + Phosh en pantalla DSI-1..." >> /var/log/phosh_supervisor.log
    rm -f $XDG_RUNTIME_DIR/wayland-* 2>/dev/null || true
    dbus-run-session -- env LD_PRELOAD="$PHOC_PRELOAD" /usr/bin/phoc -v -S -C /etc/phoc.ini -E "/usr/bin/phosh_wrapper.sh" >> /var/log/phosh_gpu.log 2>&1
    echo "[supervisor] Phoc finalizó (código $?). Reiniciando sesión en 2 segundos..." >> /var/log/phosh_supervisor.log
    sleep 2
done

#!/bin/sh
set -e
cd "$(dirname "$0")"

echo "[*] Instalando dependencias de compilacion (si faltan)..."
apk add --no-cache cairo-dev libxkbcommon-dev wayland-dev wayland-protocols >/dev/null 2>&1 || true

echo "[*] Compilando tablet-gestures..."
rm -rf build tablet-gestures
make -j4
install -Dm755 tablet-gestures /usr/bin/tablet-gestures
install -Dm755 tablet-gestures-ctl /usr/bin/tablet-gestures-ctl

mkdir -p /etc/udev/rules.d
cat << 'EOF' > /etc/udev/rules.d/99-tablet-gestures-kbd.rules
SUBSYSTEM=="input", ATTRS{name}=="Tablet Gestures Virtual Kbd", MODE="0666", ENV{ID_INPUT}="1", ENV{ID_INPUT_KEYBOARD}="1"
EOF
udevadm control --reload-rules >/dev/null 2>&1 || true

mkdir -p /usr/share/applications
cat << 'EOF' > /usr/share/applications/tablet-gestures-toggle.desktop
[Desktop Entry]
Type=Application
Name=Gestos Borde ON/OFF
Comment=Activar o desactivar gestos laterales estilo Android
Exec=/usr/bin/tablet-gestures-ctl toggle
Icon=input-touchpad
Terminal=false
Categories=Utility;Accessibility;
StartupNotify=false
EOF

echo "[+] Binario y control instalados en /usr/bin/tablet-gestures*"

if [ -S /tmp/runtime-root/wayland-0 ]; then
    echo "[*] Reiniciando supervisor tablet-gestures..."
    /usr/bin/tablet-gestures-ctl restart
    sleep 0.8
    echo "[+] Estado:"
    /usr/bin/tablet-gestures-ctl status
fi

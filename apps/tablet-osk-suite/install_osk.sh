#!/bin/sh
set -e
cd "$(dirname "$0")"

echo "[*] Instalando dependencias de compilacion (si faltan)..."
apk add --no-cache cairo-dev pango-dev libxkbcommon-dev wayland-protocols >/dev/null 2>&1 || true

echo "[*] Compilando tablet-osk-suite..."
rm -rf build tablet-osk-suite
make -j4
install -Dm755 tablet-osk-suite /usr/bin/tablet-osk-suite
install -Dm755 tablet-osk-ctl /usr/bin/tablet-osk-ctl

mkdir -p /etc/udev/rules.d
cat << 'EOF' > /etc/udev/rules.d/99-tablet-uinput-gamepad.rules
SUBSYSTEM=="input", ATTRS{name}=="Tablet Virtual Xbox 360 Pad", MODE="0666"
EOF
udevadm control --reload-rules >/dev/null 2>&1 || true

for acdir in /usr/share/libretro/autoconfig/udev /root/.config/retroarch/autoconfig/udev; do
    mkdir -p "$acdir"
    cat << 'EOF' > "$acdir/Tablet Virtual Xbox 360 Pad.cfg"
input_driver = "udev"
input_device = "Tablet Virtual Xbox 360 Pad"
input_vendor_id = "4617"
input_product_id = "1"
input_b_btn = "0"
input_a_btn = "1"
input_y_btn = "2"
input_x_btn = "3"
input_l_btn = "4"
input_r_btn = "5"
input_l2_btn = "6"
input_r2_btn = "7"
input_select_btn = "8"
input_start_btn = "9"
input_menu_toggle_btn = "10"
input_up_btn = "h0up"
input_down_btn = "h0down"
input_left_btn = "h0left"
input_right_btn = "h0right"
input_l_x_plus_axis = "+0"
input_l_x_minus_axis = "-0"
input_l_y_plus_axis = "+1"
input_l_y_minus_axis = "-1"
input_r_x_plus_axis = "+2"
input_r_x_minus_axis = "-2"
input_r_y_plus_axis = "+3"
input_r_y_minus_axis = "-3"
EOF
done

mkdir -p /usr/share/applications
cat << 'EOF' > /usr/share/applications/tablet-osk-toggle.desktop
[Desktop Entry]
Type=Application
Name=Burbuja Teclado ON/OFF
Comment=Activar o desactivar la burbuja flotante de teclado y trackpad
Exec=/usr/bin/tablet-osk-ctl toggle
Icon=input-keyboard
Terminal=false
Categories=Utility;Accessibility;
StartupNotify=false
EOF

cat << 'EOF' > /usr/share/applications/tablet-osk-keyboard.desktop
[Desktop Entry]
Type=Application
Name=Teclado Dividido
Comment=Mostrar u ocultar el teclado flotante dividido al instante
Exec=/usr/bin/tablet-osk-ctl keyboard
Icon=input-keyboard
Terminal=false
Categories=Utility;Accessibility;
StartupNotify=false
EOF

cat << 'EOF' > /usr/share/applications/tablet-osk-gamepad.desktop
[Desktop Entry]
Type=Application
Name=Controles Juego (RetroArch)
Comment=Mostrar u ocultar controles flotantes y joystick virtual
Exec=/usr/bin/tablet-osk-ctl gamepad
Icon=input-gaming
Terminal=false
Categories=Game;Utility;
StartupNotify=false
EOF

echo "[+] Binario y accesos instalados en /usr/bin/ y /usr/share/applications/"

if [ -S /tmp/runtime-root/wayland-0 ]; then
    echo "[*] Reiniciando supervisor tablet-osk-suite..."
    /usr/bin/tablet-osk-ctl restart
    sleep 0.8
    echo "[+] Procesos activos:"
    ps | grep -E "tablet-osk-suite" | grep -v grep || true
fi

# Tablet Gestures (`tablet-gestures`)

Servicio nativo en **C11 + Wayland** para **UMIDIGI G7 Tab Pro** (`Phoc 0.57.0` / `Phosh`), diseñado con latencia mínima para navegación táctil estilo Android sin interferir con `tablet-osk-suite`.

## Gestos Implementados

1. **Bordes Laterales (Izquierdo y Derecho):**
   - Zona de detección táctil: `22 px` en cada borde (`LAYER_TOP`, márgenes `80 px` superior y `64 px` inferior; el resto es *click-through* mediante `wl_surface_set_input_region`).
   - **Deslizar hacia adentro (`>= 60 px`):** píldora azul `<` → envía **`Alt + Left`** (Atrás en navegadores, archivos y apps GTK) vía `zwp_virtual_keyboard_v1`.
   - **Deslizar largo hacia adentro (`>= 380 px`):** píldora ámbar/roja `✕` → envía **`Esc`** (cerrar diálogos/salir de pantalla completa).
   - Cancelación automática si se inicia un scroll vertical (`> 48 px` antes de entrar `20 px`).

2. **Borde Inferior (Barra de Navegación):**
   - Zona de detección táctil: `42 px` de alto en la franja central inferior (`margin_left/right = 60 px`, `LAYER_TOP`).
   - **Deslizar hacia arriba (`>= 55 px`):** píldora azul `▲` → envía **`Super`** (`KEY_LEFTMETA`) para abrir/cerrar el *Overview*.
   - **Deslizar hacia la derecha (`>= 55 px`):** píldora verde `▶` → envía **`Alt + Tab`** (siguiente aplicación).
   - **Deslizar hacia la izquierda (`>= 55 px`):** píldora verde `◀` → envía **`Alt + Shift + Tab`** (aplicación anterior).

## Teclado `uinput` para Atajos del Compositor
- `Phoc` solo evalúa atajos globales (`Alt+Tab`, `Super`) provenientes de dispositivos de entrada físicos/kernel (`libinput`), no de `zwp_virtual_keyboard_v1`.
- [virt_kbd.c](src/virt_kbd.c) crea el dispositivo `Tablet Gestures Virtual Kbd` vía `/dev/uinput`, genera su nodo `/dev/input/event*` con `mknod` si es necesario y dispara `udevadm trigger --action=add` con la regla `/etc/udev/rules.d/99-tablet-gestures-kbd.rules` (`ID_INPUT_KEYBOARD=1`).

## Compilación, Control y Despliegue
```bash
# Compilar en local o tablet:
make -j4

# Instalar en la tablet (/usr/bin/tablet-gestures, /usr/bin/tablet-gestures-ctl y regla udev):
./install_gestures.sh

# Desplegar desde el PC por USB RNDIS:
python3 deploy_to_tablet.py

# Control manual en la tablet:
tablet-gestures-ctl {start|stop|restart|toggle|status}
```

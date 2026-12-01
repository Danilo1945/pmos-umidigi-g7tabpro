# Tablet OSK & Trackpad Suite (`tablet-osk-suite`)

Suite flotante nativa en **C11 + Wayland** para **UMIDIGI G7 Tab Pro** (`Phoc 0.57.0` / `Phosh` / `Waydroid`), diseñada para latencia mínima (`< 2 ms`) y cero interferencia en pantalla.

## Características
1. **Burbuja Flotante Auto-Ocultable en Bordes/Esquinas**:
   - Se arrastra a cualquier borde (izquierdo, derecho, superior o inferior) y se oculta dejando solo una pestaña semitransparente de `18×60 px`.
   - **Toque 1 en pestaña**: saca la burbuja (`60×60 px`).
   - **Toque 2 en burbuja**: despliega el menú radial con **Teclado Dividido**, **Trackpad Virtual**, **Combo Ambos** y **Squeekboard ON/OFF**.
2. **Trackpad Virtual Flotante (`zwlr_virtual_pointer_v1`)**:
   - Ventana movible y redimensionable con aceleración adaptativa, tap-to-click, doble tap + arrastre, tap de 2 dedos (clic derecho), scroll suave de 2 dedos y botones físicos virtuales (`Izq`, `Medio`, `Drag Lock`, `Der`).
3. **Teclado Flotante Dividido en Esquinas (`zwp_virtual_keyboard_v1`)**:
   - Dos superficies independientes (`kbd_left` y `kbd_right`) ancladas abajo en las esquinas, dejando el centro **100% libre y transparente al tacto**.
   - **Multi-touch real (`wl_touch`)**: rollover entre ambos pulgares y `Shift`/`Ctrl`/`Alt` sostenido o *one-shot*.
   - **Distribución dinámica XKB (`libxkbcommon`)**: lee `org.gnome.desktop.input-sources` (Español con `ñ/Ñ`, Inglés `us` y cualquier otra distribución del sistema), actualizando etiquetas y keymap en vivo.
   - **Teclas de función `F1–F12`**, `Esc`, `Del`, flechas, `123/Sym` con pad numérico `3×4`, barra de `Macros` (`Ctrl+C/V/Z/A/X/S`, `Alt+Tab`, `Ctrl+F`) y **Portapapeles estilo Gboard (`📋`)** vía `zwlr_data_control_manager_v1` con historial, fijado (`📌`) y pegado en 1 toque.

## Compilación y Pruebas
```bash
# Compilar y ejecutar pruebas unitarias en host o tablet:
make -j4
make test

# Instalar y lanzar en la tablet:
./install_osk.sh
# O desde el PC por USB RNDIS:
python3 deploy_to_tablet.py
```

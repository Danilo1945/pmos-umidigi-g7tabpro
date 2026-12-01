# Tablet OSK & Trackpad Suite (`tablet-osk-suite`)

Suite flotante nativa en **C11 + Wayland** para **UMIDIGI G7 Tab Pro** (`Phoc 0.57.0` / `Phosh` / `Waydroid`), diseñada para latencia mínima (`< 2 ms`) y cero interferencia en pantalla.

## Características
1. **Burbuja Flotante Auto-Ocultable en Bordes/Esquinas**:
   - Se arrastra a cualquier borde (izquierdo, derecho, superior o inferior) y se oculta dejando solo una pestaña semitransparente de `18×60 px`.
   - **Toque 1 en pestaña**: saca la burbuja (`60×60 px`).
   - **Toque 2 en burbuja**: despliega el menú radial con **Teclado Dividido**, **Trackpad Virtual**, **Combo Ambos** y **Squeekboard ON/OFF**.
2. **Trackpad Virtual Flotante (`zwlr_virtual_pointer_v1`)**:
   - Ventana movible y redimensionable con aceleración adaptativa, tap-to-click, doble tap + arrastre, tap de 2 dedos (clic derecho), scroll suave de 2 dedos y botones físicos virtuales (`Izq`, `Medio`, `Drag Lock`, `Der`).
   - Al abrirse, se posiciona automáticamente al lado del borde y altura donde esté ubicada la burbuja flotante.
3. **Teclado Flotante Dividido o Unido (`zwp_virtual_keyboard_v1`)**:
   - Dos superficies independientes (`kbd_left` y `kbd_right`) ancladas abajo en las esquinas por defecto, dejando el centro **100% libre y transparente al tacto**.
   - **Botón `▭ Unir` / `◫ Div`:** alterna entre teclado dividido (por defecto) y teclado combinado continuo de lado a lado (`margin_side = 0`).
   - **Botón `🪟 Flot` / `📌 Fijo`:** alterna entre modo flotante (`LAYER_OVERLAY`, por defecto) y modo acoplado bajo ventana (`dock_spacer` en `LAYER_TOP` con `exclusive_zone = alto_teclado` para que Phoc empuje la ventana activa hacia arriba sin tapar las últimas líneas).
   - **Opacidad ajustable (5 niveles):** `92% → 100% → 78% → 62% → 45%`.
   - **Multi-touch real (`wl_touch`)**: rollover entre ambos pulgares y `Shift`/`Ctrl`/`Alt` sostenido o *one-shot*.
   - **Distribución dinámica XKB (`libxkbcommon`)**: lee `org.gnome.desktop.input-sources` (Español con `ñ/Ñ`, Inglés `us` y cualquier otra distribución del sistema), actualizando etiquetas y keymap en vivo.
   - **Teclas de función `F1–F12`** (ocultas por defecto, activables con el botón `F1-F12`), `Esc`, `Del`, flechas, `123/Sym` con pad numérico `3×4`, barra de `Macros`, panel **`✂ Sel`** (con `⌫` repetible continuo al mantener presionado) y **Portapapeles estilo Gboard (`📋`)** vía `zwlr_data_control_manager_v1` con historial persistente, fijado (`📌`) y pegado en 1 toque.
4. **Toque Largo Global (`longpress.c`)**:
   - Lectura pasiva del touchscreen (`/dev/input/event*` sin `EVIOCGRAB`): al mantener 1 dedo quieto `500 ms` fuera de las superficies propias de `tablet-osk-suite` y soltarlo, envía un **clic derecho (`BTN_RIGHT`)** en la coordenada exacta (ajustada a `output_transform`) para abrir el menú contextual nativo de cualquier aplicación (**Copiar / Pegar**) sin abrir el teclado.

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

# Subsistema de Batería y Energía - UMIDIGI G7 Tab Pro (MT6789)
**postmarketOS Edge (Kernel 5.10.185-pmos aarch64)**

---

## 1. Arquitectura de Hardware de Alimentación
- **PMIC MT6366 / MT6358**:
  - Incorpora el medidor de combustible (Fuel Gauge `mt6358-gauge`).
  - Nodos sysfs:
    - Voltaje: `/sys/class/power_supply/battery/voltage_now`
    - Corriente instantánea: `/sys/devices/platform/soc/10026000.pwrap/10026000.pwrap:mt6366/mt6358-gauge/FG_Battery_CurrentConsumption`
    - Interfaz UI: `/sys/devices/platform/soc/10026000.pwrap/10026000.pwrap:mt6366/mt6358-gauge/UI_SOC`
- **Cargador Rápido Sub-PMIC MT6375**:
  - Controla la negociación de carga Tipo C (USB-PD / PE+).
  - Estado del cargador:
    - `/sys/class/power_supply/11017000.i2c:mt6375@34:chg/online`
    - `/sys/class/power_supply/11017000.i2c:mt6375@34:chg/status`

---

## 2. Problemas Superados
1. **Porcentaje congelado en 50% o 1%**:
   - En kernels genéricos Android adaptados a Linux mainline/pmos, el daemon del espacio de usuario propietario de MediaTek no corre, dejando `UI_SOC` sin alimentar.
2. **Ausencia del Icono de Carga (Rayo) o Icono Rojo en 0% en Phosh**:
   - El nodo `/sys/class/power_supply/battery/status` permanecía permanentemente en `Discharging` o `Not charging` porque el driver MTK espera órdenes privativas del HAL de Android.
   - En implementaciones previas, se ejecutaba `killall upowerd` al cambiar el estado. Al ser eliminado el proceso D-Bus `upowerd`, Phosh (`battery-manager.c` / `PhoshBatteryManager`) perdía la conexión y no se reconectaba, entrando en fallback visual: icono rojo `battery-missing-symbolic` y porcentaje estático en `0%`.
3. **Fluctuación de porcentaje bajo carga de CPU**:
   - Cuando la CPU/GPU consume corriente pico, la resistencia interna de la celda ($R_{bat} \approx 85\text{ m}\Omega$) provoca una caída de tensión resistiva ($I \cdot R$). Si se lee el voltaje directo, el porcentaje parece descender bruscamente y luego subir.

---

## 3. Solución Implementada (Daemon v4)
- **Compensación IR en Tiempo Real**:
  $$V_{OCV} = V_{bat} - (I_{bat} \cdot R_{int})$$
- **Tabla OCV Calibrada para 7500mAh**:
  Curva de descarga no lineal de 100 puntos enlazada a voltajes entre 4.37V (100%) y 3.00V (1%).
- **Filtro Exponencial IIR**:
  Suavizado $\alpha = 0.2$ para evitar saltos bruscos.
- **Detección Tri-fuente de Carga con Debounce**:
  Combina corriente positiva entrante ($I > 30\text{ mA}$), flag de online de MT6375 y estado de carga filtrado por 2 ciclos estables.
- **Emulación de Status mediante Bind Mount Persistente**:
  Se monta un archivo temporal con `mount --bind /tmp/battery_fake_status /sys/class/power_supply/battery/status` tanto en `/` como en `/sysroot`. No se desmonta agresivamente, sino que se reescribe su contenido atómicamente.
- **Notificación Atómica a UPower sin Matar el Proceso**:
  En lugar de `killall upowerd`, se sintetizan eventos `change` en `/sys/class/power_supply/battery/uevent` y se invoca el método oficial D-Bus `org.freedesktop.UPower.Device.Refresh` vía `busctl`. Esto actualiza Phosh en milisegundos sin cortar la sesión gráfica.
- **Feedback Auditivo**:
  Emisión de sonidos `power-plug.ogg` y `power-unplug.ogg` por PipeWire.

---

## 4. Evolución v5: Ingeniería Inversa REA/Ghidra, Coulomb Counting Real (8080 mAh) y Salud de Celda

### Diagnóstico de Ingeniería Inversa (`mt6358_battery.ko` + `libfgauge_gm30.so` + DTS)
Mediante análisis con **REA + Ghidra 12.2** sobre `mt6358_battery.ko`, `libfgauge_gm30.so` (extraído de `vendor_a.img`) y el perfil `battery0_profile_t1` del Device Tree (`vendor_boot_part_0.dts`):
- **Capacidad oficial y parámetros de fábrica:** Celda de **`8080.0 mAh`** (`0x13ba0` en DTS, `30.70 Wh` @ 3.8 V nominal), resistencia shunt `R_FG_VALUE = 5 mΩ`, resistencia de pistas/medidor `FG_METER_RESISTANCE = 70 mΩ` y `CAR_TUNE_VALUE = 98`.
- **Registros hardware PMIC FGADC (`10026000.pwrap`):**
  - `coulomb_get` escribe `1` en `0xd0a` y lee el acumulador de 20 bits en `0xd14`/`0xd16` (factor `0x1a7db = 108507`, unidades finales de `0.1 mAh`).
  - `battery_current_get` (`0xd8a`) y `psy_gauge_get_property` (`0xd88`) leen la corriente bidireccional con factor `0x5d21e = 381470 / 100000` (unidades de `0.1 mA`).
  - `libfgauge_gm30.so` (`fg_update_c_dod`) no estima el SOC continuo por voltaje instantáneo: parte de un ancla OCV compensada (`fg_compensate_battery_voltage`, sumando `R_bat + 70 mΩ + 5 mΩ`) e integra coulombios reales (`car * 10000 / quse_tb1`).
- **Causa raíz de la caída aparente ≥ 1 %/min:**
  1. `mt6358-gauge` quedaba bloqueado en `/sys/kernel/debug/devices_deferred` esperando a `supplier:platform:mt6358-rtc` (`nvmem-cells`) al no estar cargado `rtc-mt6397.ko`.
  2. Sin `FG_Battery_CurrentConsumption`, `upower_battery_provider.py` usaba el fallback fijo `450 mA` en descarga (compensando solo `38.25 mV` frente a `140–320 mV` de caída IR real bajo reproducción de video) junto con un limitador de rampa de `1%` cada `>= 30 s`, provocando una caída visual sostenida de ~1 %/min aunque la celda sana (`~66–78 mΩ` medidos frente a `81–91 mΩ` nominales) solo consuma ~0.28–0.41 %/min reales.
  3. Adicionalmente, CPU (`performance` + `uclamp_min=1024`), GPU Mali (`fix_target_opp_index=15` a 812 MHz) y bus DRAM (`mtk-dvfsrc-devfreq` a 4.266 GHz) estaban clavados al máximo con pantalla encendida.

### Solución Implementada en Producción (`upower_battery_provider.py` v5 + `start_phosh.sh`)
- **Desbloqueo de `mt6358-gauge`:** carga automática de `rtc-mt6397` antes de `mt6358_battery` en `ensure_charger_modules()` y `start_phosh.sh` (manteniendo `FG_daemon_disable=0`).
- **Perfil oficial `OCV_PROFILE_T1` (8080 mAh / 30.70 Wh):** tabla de 100 puntos `(OCV_mv10, SoC%, R_bat_mohm10)` extraída de `battery0_profile_t1` con `R_METER_OHM = 0.070 Ω`.
- **Seguimiento por Coulomb Counting Hardware:** `read_coulomb_mah()` (`coulomb_get`) + `read_signed_ibat_ma()` (`battery_current_get`) con persistencia en `/var/lib/upower_fg_state.json`, eliminando caídas falsas por sag de voltaje y reportando `Energy`, `EnergyRate` y `TimeToEmpty`/`TimeToFull` con corriente real.
- **Escalado dinámico de energía (junto con `tablet_power_daemon.py`):** CPU en `schedutil` (`sched_util_clamp_min=0`), GPU Mali en `simple_ondemand` (`390–880 MHz`, `fix_target_opp_index=-1`) y `mtk-dvfsrc-devfreq` en `simple_ondemand`.

---

## 5. Evolución v6: Precisión Real Post-Suspensión (`s2idle`), Carga Rápida 3A/4.40V y Protección JEITA

### Diagnóstico de Fallos Corregidos
1. **Pérdida de descarga durante suspensión y falsos 90%**:
   - `upower_battery_provider.py` descartaba el delta de `coulomb_get` si `|ΔCAR| > 300 mAh` al despertar de `s2idle`, reanclando al `_smoothed_soc` viejo.
   - `load_fg_state()` usaba `time.time()` contra `/var/lib/last_valid_time`, pudiendo restaurar porcentajes antiguos tras arranques en frío.
   - La compensación IR en descarga sumaba `R_METER_OHM = 70 mΩ` extra sobre `R_bat`, cuando la medición directa en `BATADC` (`ΔV/ΔI = 88.6 mΩ`) y `ptim_resist_get` (`77 mΩ`) confirman que el valor real corresponde únicamente a `R_bat` (`85–118 mΩ`).
   - En `tablet_power_daemon.py`, los despertares internos de `alarmtimer` (`mt6358_battery` cada 60 s) hacían que `sleep_tablet()` llamara ciegamente a `wake_tablet()`, encendiendo pantalla y Wi-Fi en bucle hasta agotar la batería.
2. **Carga lenta en cargador de pared**:
   - `constant_charge_voltage` estaba limitado a `4350 mV` en lugar del valor de fábrica del DTS (`battery_cv = 4400 mV`), entrando en fase CV prematuramente (~80%) e impidiendo llegar al 100% real (`4382.9 mV`).
   - `input_current_limit` y `constant_charge_current` estaban fijados a `2000 mA` en vez del valor de fábrica para adaptador AC (`3000 mA`), y `kick_hardware_charger()` escribía `online=1` cada 2 s en Standby, relanzando `mt6375_chg_bc12_work_func` continuamente.

### Solución v6 en Producción (`upower_battery_provider.py` + `tablet_power_daemon.py`)
- **Telemetría de energía exacta (`CLOCK_BOOTTIME` + `monotonic()` + `boot_id`)**:
  - Conserva el consumo real de coulombios durante `s2idle`, cruza con OCV reposado al despertar (sin doble conteo de `70 mΩ`, error verificado `< 5 mV`), valida `boot_id` para no restaurar estado de arranques previos y aplica corte rápido ante voltaje crítico (`< 3500 mV` bajo carga o `OCV < 3620 mV`).
- **Carga rápida MT6375 de fábrica + JEITA**:
  - Detecta automáticamente PC USB (`/sys/class/udc/musb-hdrc/state == configured` → `2000 mA / 4400 mV`) vs cargador de pared (`3000 mA / 4400 mV`, protegido por `MIVR = 4400 mV`).
  - Protección térmica JEITA leyendo `/sys/class/power_supply/battery/temp` (`< 10°C`: 1A, `10–45°C`: 3A/4.40V, `45–52°C`: 1.5A/4.24V, `≤ 0°C` o `≥ 52°C`: pausa).
  - Eliminado el spam de `online=1` (solo se escribe al pasar de `0 -> 1`; refresco del WDT de 40 s cada `20–24 s`).
- **Suspensión `s2idle` real sin despertares fantasma**:
  - `_run_s2idle_loop()` distingue botón físico `KEY_POWER` (enciende pantalla), conexión de cargador (entra en Smart Charging Standby a 3A/4.40V) y despertares internos `alarmtimer`/RTC (vuelve a `s2idle` sin encender pantalla).

---

## 6. Archivos en este Directorio
- `upower_battery_provider.py`: Proveedor D-Bus maestro de `org.freedesktop.UPower` con Coulomb Counting real (`mtk-gauge`), perfil 8080 mAh y carga MT6375.
- `tablet_battery_daemon.py`: Demonio anterior con audio y bind mount.
- `battery_daemon.c` & `battery_table.h`: Implementación en C de alto rendimiento sin sobrecarga.
- `battery_daemon`: Binario precompilado aarch64.
- `Makefile`: Script para compilar el binario C.
- `install_battery.sh`: Instalador para OpenRC (`/etc/init.d/tablet-battery`).

---

## 6. Restauración Rápida
```bash
sudo /home/danilo/Documentos/TABLET/FUNCIONALIDADES_FINALES/subsistemas/02_bateria_energia/install_battery.sh
```

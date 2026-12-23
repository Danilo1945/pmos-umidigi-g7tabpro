#!/usr/bin/env python3
# ==============================================================================
# Proveedor Maestro UPower D-Bus y Gestor de Carga Rápida (MT6375 + MT6366)
# UMIDIGI G7 Tab Pro (TG2403GBA / MediaTek Helio G99 MT6789 - Celda 8080 mAh)
# ==============================================================================
import dbus, dbus.service, dbus.mainloop.glib, glob, json, sys, time, os, subprocess, signal
from gi.repository import GLib

signal.signal(signal.SIGHUP, signal.SIG_IGN)

BUS_NAME = 'org.freedesktop.UPower'
DAEMON_IFACE = 'org.freedesktop.UPower'
DEV_IFACE = 'org.freedesktop.UPower.Device'
PROPS_IFACE = 'org.freedesktop.DBus.Properties'
INTRO_IFACE = 'org.freedesktop.DBus.Introspectable'

CHG_DIR = '/sys/class/power_supply/11017000.i2c:mt6375@34:chg'
GAUGE_DEV_DIR = '/sys/devices/platform/soc/10026000.pwrap/10026000.pwrap:mt6366/mt6358-gauge'
GAUGE_PSY_DIR = '/sys/class/power_supply/mtk-gauge'
BAT_PSY_DIR = '/sys/class/power_supply/battery'
PATH_INIT = f'{BAT_PSY_DIR}/init_done'
PATH_UI_SOC = f'{GAUGE_DEV_DIR}/UI_SOC'
PATH_FG_CURRENT = f'{GAUGE_DEV_DIR}/FG_Battery_CurrentConsumption'
PATH_FG_CUR_GET = f'{GAUGE_PSY_DIR}/battery_current_get'
PATH_FG_COULOMB = f'{GAUGE_PSY_DIR}/coulomb_get'
PATH_FG_VBAT = f'{GAUGE_PSY_DIR}/bat_vol_get'
STATE_FILE = '/var/lib/upower_fg_state.json'

Q_MAX_MAH = 8080.0
ENERGY_FULL_WH = 30.70  # 8080 mAh * 3.8 V nominal
# Nota: medicion real en BATADC/PTIM (delta_V/delta_I = 88.6 mOhm, ptim_resist_get = 77 mOhm)
# confirma que la resistencia ya corresponde a R_bat de OCV_PROFILE_T1 (~85-118 mOhm) sin sumar 70 mOhm extra.
CHG_CV_MV = 4400        # battery_cv = 4400000 uV en DTS oficial (celda LiHV 4.40V)
CHG_MIVR_MV = 4400      # input_voltage_limit = 4400 mV (protege adaptadores debiles sin cortar carga)
CHG_AC_CURR_MA = 3000   # ac_charger_current / ac_charger_input_current = 3000 mA en DTS oficial
CHG_PC_CURR_MA = 2000   # limite seguro para puertos USB de PC (protegido ademas por MIVR)
UDC_STATE_PATH = '/sys/class/udc/musb-hdrc/state'
BAT_TEMP_PATH = f'{BAT_PSY_DIR}/temp'

SOUND_PLUG = '/usr/share/sounds/oxygen/stereo/power-plug.ogg'
SOUND_UNPLUG = '/usr/share/sounds/oxygen/stereo/power-unplug.ogg'

# Tabla oficial de 100 puntos extraida de battery0_profile_t1 (25C, 8080 mAh) en vendor_boot DTS:
# (OCV en mV*10, SoC %, R_bat en mOhm*10)
OCV_PROFILE_T1 = [
    (43829, 100.0, 880), (43663, 99.0, 886), (43533, 98.0, 890), (43413, 97.0, 891), (43296, 96.0, 888),
    (43178, 95.0, 884), (43061, 94.0, 883), (42943, 93.0, 886), (42826, 92.0, 887), (42709, 91.0, 889),
    (42592, 90.0, 890), (42474, 89.0, 891), (42357, 88.0, 894), (42241, 87.0, 893), (42125, 86.0, 888),
    (42010, 85.0, 893), (41896, 84.0, 900), (41782, 83.0, 900), (41669, 82.0, 904), (41556, 81.0, 905),
    (41444, 80.0, 907), (41333, 79.0, 910), (41222, 78.0, 913), (41113, 77.0, 915), (41005, 76.0, 919),
    (40898, 75.0, 924), (40796, 74.0, 932), (40700, 73.0, 940), (40605, 72.0, 945), (40500, 71.0, 955),
    (40389, 70.0, 967), (40278, 69.0, 972), (40169, 68.0, 973), (40065, 67.0, 971), (39965, 66.0, 967),
    (39868, 65.0, 964), (39773, 64.0, 960), (39681, 63.0, 957), (39590, 62.0, 953), (39490, 61.0, 943),
    (39383, 60.0, 926), (39270, 59.0, 906), (39159, 58.0, 886), (39058, 57.0, 872), (38967, 56.0, 862),
    (38885, 55.0, 857), (38811, 54.0, 854), (38742, 53.0, 855), (38679, 52.0, 854), (38618, 51.0, 854),
    (38559, 50.0, 854), (38504, 49.0, 855), (38451, 48.0, 859), (38401, 47.0, 860), (38352, 46.0, 861),
    (38304, 45.0, 861), (38259, 44.0, 863), (38215, 43.0, 865), (38173, 42.0, 866), (38133, 41.0, 866),
    (38093, 40.0, 867), (38054, 39.0, 868), (38017, 38.0, 870), (37979, 37.0, 871), (37944, 36.0, 873),
    (37908, 35.0, 875), (37873, 34.0, 877), (37838, 33.0, 877), (37802, 32.0, 876), (37766, 31.0, 875),
    (37729, 30.0, 873), (37692, 29.0, 872), (37654, 28.0, 870), (37616, 27.0, 868), (37577, 26.0, 866),
    (37537, 25.0, 865), (37498, 24.0, 865), (37462, 23.0, 866), (37427, 22.0, 868), (37391, 21.0, 872),
    (37348, 20.0, 875), (37294, 19.0, 877), (37235, 18.0, 878), (37176, 17.0, 882), (37118, 16.0, 888),
    (37048, 15.0, 892), (36969, 14.0, 890), (36918, 13.0, 892), (36893, 12.0, 898), (36877, 11.0, 908),
    (36859, 10.0, 922), (36834, 9.0, 939),  (36790, 8.0, 961),  (36672, 7.0, 979),  (36364, 6.0, 969),
    (35880, 5.0, 981),  (35226, 4.0, 1014), (34285, 3.0, 1068), (32622, 2.0, 1215), (31794, 1.0, 1180),
]

def _get_boot_id():
    try:
        with open('/proc/sys/kernel/random/boot_id', 'r') as f:
            return f.read().strip()
    except Exception:
        return ''

BOOT_ID = _get_boot_id()

def _boottime():
    try:
        return time.clock_gettime(time.CLOCK_BOOTTIME)
    except Exception:
        return time.monotonic()

_smoothed_soc = None
_displayed_soc = None
_last_soc_step_mono = 0.0
_q_anchor_mah = None
_car_anchor_mah = None
_last_car_mah = None
_idle_since_mono = None
_last_state_save_mono = 0.0
_last_chg_kick_mono = 0.0
_last_tick_boot = None
_last_diag_mono = 0.0
_vbat_window = []
_tick_counter = 0
_last_charging = None
_last_chg_mode = None
_shared_props = None
_last_telemetry_mono = 0.0

def read_val(path):
    try:
        with open(path, 'r') as f:
            return f.read().strip()
    except Exception:
        return None

def write_val(path, val):
    try:
        with open(path, 'w') as f:
            f.write(str(val) + '\n')
        return True
    except Exception:
        return False

def find_iio_mt6375():
    # 1. Ruta física directa en I2C-5 del Sub-PMIC MT6375
    matches = glob.glob('/sys/devices/platform/soc/11017000.i2c/i2c-5/5-0034/11017000.i2c:mt6375@34:adc/iio:device*')
    if matches:
        return matches[0]
    # 2. Búsqueda por atributo name o canales específicos de MT6375
    for d in sorted(glob.glob('/sys/bus/iio/devices/iio:device*')):
        name = (read_val(f'{d}/name') or '').lower()
        if 'mt6375' in name or os.path.exists(f'{d}/in_current6_raw'):
            return d
    return '/sys/bus/iio/devices/iio:device0'

def find_iio_auxadc():
    # 1. Ruta física directa en PWRAP del PMIC principal MT6366 (mt635x-auxadc)
    matches = glob.glob('/sys/devices/platform/soc/10026000.pwrap/10026000.pwrap:mt6366/mt635x-auxadc/iio:device*')
    if matches:
        return matches[0]
    # 2. Búsqueda por presencia del canal BATADC
    for d in sorted(glob.glob('/sys/bus/iio/devices/iio:device*')):
        if os.path.exists(f'{d}/in_voltage0_BATADC_input'):
            return d
    return '/sys/bus/iio/devices/iio:device1'

def calc_soc_mv(v_mv):
    vocv_mv10 = int(round(v_mv * 10.0))
    if vocv_mv10 >= OCV_PROFILE_T1[0][0]:
        return 100.0
    if vocv_mv10 <= OCV_PROFILE_T1[-1][0]:
        return 1.0
    for i in range(len(OCV_PROFILE_T1) - 1):
        v_high, s_high, _ = OCV_PROFILE_T1[i]
        v_low, s_low, _ = OCV_PROFILE_T1[i + 1]
        if v_low <= vocv_mv10 <= v_high:
            frac = (vocv_mv10 - v_low) / float(v_high - v_low) if v_high != v_low else 0.0
            return s_low + frac * (s_high - s_low)
    return 50.0

def lookup_rbat_ohm(soc_hint):
    """Obtiene la resistencia interna de celda (Ohm) para el SoC dado desde battery0_profile_t1."""
    idx = max(0, min(len(OCV_PROFILE_T1) - 1, int(round(100.0 - soc_hint))))
    return OCV_PROFILE_T1[idx][2] / 10000.0

def play_plug_sound(charging):
    snd = SOUND_PLUG if charging else SOUND_UNPLUG
    if os.path.exists(snd):
        cmd = f"XDG_RUNTIME_DIR=/tmp/runtime-root pw-play {snd} >/dev/null 2>&1 &"
        subprocess.Popen(cmd, shell=True)

def ensure_charger_modules():
    if os.path.exists(CHG_DIR) and os.path.exists(PATH_FG_COULOMB):
        return
    krel = '5.10.185-android12-9-gcc7d44e69095-dirty'
    for mod in ['rtc-mt6397', 'mt635x_auxadc', 'mt6375-auxadc', 'charger_class', 'mt6375-charger', 'mt6358_battery']:
        subprocess.call(['modprobe', mod], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        for prefix in ['', '/sysroot']:
            ko_path = f'{prefix}/lib/modules/{krel}/{mod}.ko'
            if os.path.exists(ko_path):
                subprocess.call(['insmod', ko_path], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

def read_vbus_mv():
    iio_mt6375 = find_iio_mt6375()
    iio_auxadc = find_iio_auxadc()
    # 1. Leer VBUS desde ADC del Sub-PMIC MT6375 (escala = 6.25 mV)
    raw = read_val(f'{iio_mt6375}/in_voltage1_raw')
    if raw and raw.lstrip('-').isdigit():
        val = int(int(raw) * 6.25)
        if val > 1000:
            return val
    # 2. Alternativa: mtk-master-charger voltage_now (mV)
    v_mst = read_val('/sys/class/power_supply/mtk-master-charger/voltage_now')
    if v_mst and v_mst.lstrip('-').isdigit():
        val = int(v_mst)
        if val > 1000:
            return val // 1000 if val > 100000 else val
    # 3. Alternativa: divisor VCDT en AUXADC (538 mV ~ 5.0V VBUS)
    vcdt = read_val(f'{iio_auxadc}/in_voltage2_VCDT_input')
    if vcdt and vcdt.lstrip('-').isdigit():
        return int(int(vcdt) * 9.4)
    return 0

def read_signed_ibat_ma(charging):
    """Devuelve corriente real de batería en mA con signo (+ carga, - descarga) y bandera has_hw."""
    # 1. Fuel Gauge PMIC MT6358/MT6366: battery_current_get (unidades de 0.1 mA, con signo)
    raw_fg = read_val(PATH_FG_CUR_GET)
    if raw_fg and raw_fg.lstrip('-').isdigit():
        return int(raw_fg) / 10.0, True

    # 2. Atributo sysfs FG_Battery_CurrentConsumption (unidades de uA / 0.1 mA*1000)
    fg_raw = read_val(PATH_FG_CURRENT)
    if fg_raw and fg_raw.lstrip('-').isdigit():
        return int(fg_raw) / 1000.0, True

    # 3. Alternativa en carga: ADC del Sub-PMIC MT6375 (escala = 2.5 mA)
    if charging:
        iio_mt6375 = find_iio_mt6375()
        raw = read_val(f'{iio_mt6375}/in_current6_raw')
        if raw and raw.lstrip('-').isdigit():
            val = int(raw) * 2.5
            if val > 0:
                return float(val), True

    return (0.0 if charging else -450.0), False

def read_coulomb_mah():
    """Lee el acumulador hardware de coulombios FGADC (coulomb_get en 0.1 mAh -> mAh)."""
    raw = read_val(PATH_FG_COULOMB)
    if raw and raw.lstrip('-').isdigit():
        return int(raw) / 10.0
    return None

def is_pc_usb_connected():
    """Devuelve True si el controlador USB gadget esta enumerado por un host PC."""
    st = (read_val(UDC_STATE_PATH) or '').strip().lower()
    return st == 'configured'

def read_battery_temp_c():
    """Lee la temperatura real de la celda en grados Celsius (fallback 25.0C)."""
    raw = read_val(BAT_TEMP_PATH)
    if raw and raw.lstrip('-').isdigit():
        t = int(raw) / 10.0
        if -20.0 <= t <= 85.0:
            return t
    raw2 = read_val(f'{BAT_PSY_DIR}/temperature')
    if raw2 and raw2.lstrip('-').isdigit():
        t = float(int(raw2))
        if -20.0 <= t <= 85.0:
            return t
    return 25.0

def load_fg_state(current_car_mah, ocv_soc):
    """Solo restaura el ancla guardada si pertenece al MISMO arranque (boot_id) y coincide razonablemente con OCV."""
    try:
        if os.path.exists(STATE_FILE):
            with open(STATE_FILE, 'r') as f:
                st = json.load(f)
            if BOOT_ID and st.get('boot_id') != BOOT_ID:
                return None, None
            saved_car = float(st.get('car_mah', 0))
            saved_q = float(st.get('q_mah', 0))
            saved_soc = (saved_q / Q_MAX_MAH) * 100.0
            if (
                abs(current_car_mah - saved_car) <= 600.0
                and 80.0 <= saved_q <= Q_MAX_MAH
                and abs(ocv_soc - saved_soc) <= 15.0
            ):
                return saved_q, saved_car
    except Exception:
        pass
    return None, None

def save_fg_state(q_mah, car_mah, force=False):
    global _last_state_save_mono
    now_m = time.monotonic()
    if not force and (now_m - _last_state_save_mono) < 15.0:
        return
    _last_state_save_mono = now_m
    try:
        tmp_path = STATE_FILE + '.tmp'
        with open(tmp_path, 'w') as f:
            json.dump({
                'boot_id': BOOT_ID,
                'ts': time.time(),
                'mono': round(now_m, 2),
                'q_mah': round(q_mah, 2),
                'car_mah': round(car_mah, 2),
            }, f)
        os.replace(tmp_path, STATE_FILE)
    except Exception:
        pass

def manage_hardware_charging():
    global _tick_counter, _last_charging, _last_chg_kick_mono, _last_chg_mode
    _tick_counter += 1
    ensure_charger_modules()
    write_val(PATH_INIT, 1)

    vbus_mv = read_vbus_mv()
    usb_present = (vbus_mv >= 4100)
    now_m = time.monotonic()

    if os.path.exists(CHG_DIR):
        online_str = read_val(f'{CHG_DIR}/online') or '0'
        status_str = (read_val(f'{CHG_DIR}/status') or '').lower()

        if usb_present:
            is_pc = is_pc_usb_connected()
            temp_c = read_battery_temp_c()

            # Proteccion termica JEITA basada en DTS oficial (T1=0C, T2=10C, T3=45C, T4=50C)
            allow_charge = True
            if temp_c <= 0.0 or temp_c >= 52.0:
                allow_charge = False
                target_cv, target_aicr, target_ichg = 4240, 500, 500
                mode_tag = f'JEITA-STOP({temp_c:.1f}C)'
            elif temp_c >= 45.0:
                target_cv, target_aicr, target_ichg = 4240, 1500, 1500
                mode_tag = f'JEITA-WARM({temp_c:.1f}C)'
            elif temp_c < 10.0:
                target_cv, target_aicr, target_ichg = 4350, 1500, 1000
                mode_tag = f'JEITA-COLD({temp_c:.1f}C)'
            else:
                target_cv = CHG_CV_MV
                if is_pc:
                    target_aicr = CHG_PC_CURR_MA
                    target_ichg = CHG_PC_CURR_MA
                    mode_tag = 'PC-USB-2A'
                else:
                    target_aicr = CHG_AC_CURR_MA
                    target_ichg = CHG_AC_CURR_MA
                    mode_tag = 'WALL-FAST-3A'

            cur_cv = read_val(f'{CHG_DIR}/constant_charge_voltage') or ''
            cur_aicr = read_val(f'{CHG_DIR}/input_current_limit') or ''
            cur_ichg = read_val(f'{CHG_DIR}/constant_charge_current') or ''
            cur_mivr = read_val(f'{CHG_DIR}/input_voltage_limit') or ''

            # Solo escribir online=1 cuando realmente paso de 0 -> 1 (evita relanzar BC1.2 constantemente)
            if online_str != '1':
                write_val(f'{CHG_DIR}/online', 1)

            params_mismatch = (
                cur_cv != str(target_cv)
                or cur_aicr != str(target_aicr)
                or cur_ichg != str(target_ichg)
                or cur_mivr != str(CHG_MIVR_MV)
            )
            status_stopped = allow_charge and (('charging' not in status_str and 'full' not in status_str) or 'not' in status_str)
            wdt_refresh = (now_m - _last_chg_kick_mono) >= 24.0

            if params_mismatch or status_stopped or wdt_refresh or mode_tag != _last_chg_mode:
                write_val(f'{CHG_DIR}/input_voltage_limit', CHG_MIVR_MV)
                write_val(f'{CHG_DIR}/constant_charge_voltage', target_cv)
                write_val(f'{CHG_DIR}/input_current_limit', target_aicr)
                write_val(f'{CHG_DIR}/constant_charge_current', target_ichg)
                write_val(f'{CHG_DIR}/status', 1 if allow_charge else 0)
                _last_chg_kick_mono = now_m
                if mode_tag != _last_chg_mode:
                    print(f'[UPower] Cargador modo={mode_tag} VBUS={vbus_mv}mV CV={target_cv}mV AICR={target_aicr}mA ICHG={target_ichg}mA T={temp_c:.1f}C', flush=True)
                    _last_chg_mode = mode_tag
            charging = allow_charge
        else:
            if online_str != '0' or ('charging' in status_str and 'not' not in status_str):
                write_val(f'{CHG_DIR}/status', 0)
                write_val(f'{CHG_DIR}/online', 0)
            _last_chg_mode = None
            charging = False
    else:
        charging = usb_present

    if _last_charging is not None and charging != _last_charging:
        _vbat_window.clear()
        play_plug_sound(charging)
    _last_charging = charging
    return charging

def _read_single_vbat_mv():
    iio_auxadc = find_iio_auxadc()
    iio_mt6375 = find_iio_mt6375()

    # 1. Leer canal ADC real de la celda (BATADC en MT6366)
    for adc_path in [
        f'{iio_auxadc}/in_voltage0_BATADC_input',
        '/sys/devices/platform/soc/10026000.pwrap/10026000.pwrap:mt6366/mt635x-auxadc/iio:device1/in_voltage0_BATADC_input',
        '/sys/devices/platform/soc/10026000.pwrap/10026000.pwrap:mt6366/mt635x-auxadc/iio:device0/in_voltage0_BATADC_input',
        '/sys/class/power_supply/battery/voltage_now',
    ]:
        v = read_val(adc_path)
        if v and v.lstrip('-').isdigit():
            val = int(v)
            cand = val // 1000 if val > 100000 else val
            if 2850 <= cand <= 4550:
                return cand

    # 2. Alternativa desde el ADC VBAT del MT6375 (escala = 1.25 mV)
    raw_vbat = read_val(f'{iio_mt6375}/in_voltage4_raw')
    if raw_vbat and raw_vbat.lstrip('-').isdigit():
        cand = int(int(raw_vbat) * 1.25)
        if 2850 <= cand <= 4550:
            return cand

    return None

def read_vbat_mv():
    global _vbat_window
    samples = []
    for _ in range(3):
        s = _read_single_vbat_mv()
        if s is not None:
            samples.append(s)
        time.sleep(0.01)
    if not samples:
        return _vbat_window[-1] if _vbat_window else None
    samples.sort()
    med = samples[len(samples) // 2]
    _vbat_window.append(med)
    if len(_vbat_window) > 11:
        _vbat_window.pop(0)
    win_sorted = sorted(_vbat_window)
    # Promedio recortado (trimmed mean) descartando extremos si hay suficientes muestras
    if len(win_sorted) >= 5:
        core = win_sorted[1:-1]
        return int(round(sum(core) / float(len(core))))
    return win_sorted[len(win_sorted) // 2]

def compute_telemetry(charging):
    global _smoothed_soc, _displayed_soc, _last_soc_step_mono
    global _q_anchor_mah, _car_anchor_mah, _last_car_mah, _idle_since_mono
    global _last_tick_boot, _last_diag_mono

    now_m = time.monotonic()
    now_boot = _boottime()
    dt_boot = (now_boot - _last_tick_boot) if _last_tick_boot is not None else 0.0
    _last_tick_boot = now_boot
    woke_from_sleep = (dt_boot >= 20.0)
    if woke_from_sleep:
        # Limpiar ventana de voltaje tras suspender para medir voltaje reposado real
        _vbat_window.clear()

    v_mv = read_vbat_mv()
    if v_mv is None:
        v_mv = 3850

    ibat_signed_ma, has_hw_cur = read_signed_ibat_ma(charging)
    ibat_abs_ma = abs(ibat_signed_ma)
    chg_status = (read_val(f'{CHG_DIR}/status') or '').lower() if os.path.exists(CHG_DIR) else ''
    is_full_hw = charging and (v_mv >= 4375) and ('full' in chg_status or (has_hw_cur and 0.0 <= ibat_signed_ma < 220.0))

    # Estimacion OCV usando R_bat real del perfil (verificado en vivo: delta_V/delta_I ~ 88 mOhm, PTIM = 77 mOhm)
    approx_soc = calc_soc_mv(float(v_mv))
    r_bat_ohm = lookup_rbat_ohm(approx_soc)
    if is_full_hw:
        v_ocv = max(float(v_mv), 4382.9)
    elif ibat_signed_ma > 20.0:
        v_ocv = max(3179.4, float(v_mv) - (ibat_signed_ma * r_bat_ohm))
    elif ibat_signed_ma < -20.0:
        v_ocv = min(4382.9, float(v_mv) + (ibat_abs_ma * r_bat_ohm))
    else:
        v_ocv = float(v_mv)

    ocv_soc = calc_soc_mv(v_ocv)
    car_mah = read_coulomb_mah()
    urgent_sync = False

    if car_mah is not None:
        if _q_anchor_mah is None or _car_anchor_mah is None:
            saved_q, saved_car = load_fg_state(car_mah, ocv_soc)
            if saved_q is not None:
                _q_anchor_mah = saved_q
                _car_anchor_mah = saved_car
            else:
                _q_anchor_mah = (ocv_soc / 100.0) * Q_MAX_MAH
                _car_anchor_mah = car_mah
        elif _last_car_mah is not None:
            delta_car = car_mah - _last_car_mah
            # Solo considerar reset de hardware si el salto es fisicamente imposible (>1500 mAh en <60s)
            # NUNCA descartar la descarga ocurrida durante suspension s2idle.
            if abs(delta_car) > 1500.0 and dt_boot < 60.0:
                print(f'[UPower] Reset FGADC detectado (delta_car={delta_car:.1f}mAh en {dt_boot:.1f}s), reanclando a OCV={ocv_soc:.1f}%', flush=True)
                _q_anchor_mah = (ocv_soc / 100.0) * Q_MAX_MAH
                _car_anchor_mah = car_mah
                urgent_sync = True

        _last_car_mah = car_mah
        q_now_mah = max(80.0, min(Q_MAX_MAH, _q_anchor_mah + (car_mah - _car_anchor_mah)))
        raw_soc = (q_now_mah / Q_MAX_MAH) * 100.0

        # Calibracion en carga completa real (CV=4400 mV, corriente baja)
        if is_full_hw:
            _q_anchor_mah = Q_MAX_MAH
            _car_anchor_mah = car_mah
            raw_soc = 100.0
        else:
            # Al despertar de suspension, la celda estuvo en reposo: cruzar coulombios con OCV reposado
            if woke_from_sleep and abs(ocv_soc - raw_soc) > 6.0:
                target_q = (ocv_soc / 100.0) * Q_MAX_MAH
                q_now_mah = q_now_mah + 0.50 * (target_q - q_now_mah)
                _q_anchor_mah = q_now_mah
                _car_anchor_mah = car_mah
                raw_soc = (q_now_mah / Q_MAX_MAH) * 100.0
                urgent_sync = True

            # Recalibracion continua por deriva OCV (funciona tanto en reposo como con pantalla activa)
            div = abs(ocv_soc - raw_soc)
            outside_flat = (ocv_soc < 20.0 or ocv_soc > 60.0)
            can_recal = (
                (has_hw_cur and ibat_abs_ma < 550.0 and div > 5.0)
                or (has_hw_cur and ibat_abs_ma < 1300.0 and ((outside_flat and div > 7.0) or div > 12.0))
            )
            if can_recal:
                if _idle_since_mono is None:
                    _idle_since_mono = now_m
                elif (now_m - _idle_since_mono) >= 20.0:
                    blend = 0.35 if div > 15.0 else 0.20
                    target_q = (ocv_soc / 100.0) * Q_MAX_MAH
                    q_now_mah = q_now_mah + blend * (target_q - q_now_mah)
                    _q_anchor_mah = q_now_mah
                    _car_anchor_mah = car_mah
                    raw_soc = (q_now_mah / Q_MAX_MAH) * 100.0
                    _idle_since_mono = now_m
            else:
                _idle_since_mono = None

            # Proteccion critica de voltaje bajo real (evita apagado subito mostrando porcentaje alto)
            if not charging and (v_mv < 3500 or v_ocv < 3620.0):
                if raw_soc > (ocv_soc + 2.0):
                    raw_soc = max(1.0, ocv_soc)
                    _q_anchor_mah = (raw_soc / 100.0) * Q_MAX_MAH
                    _car_anchor_mah = car_mah
                    urgent_sync = True

        save_fg_state(q_now_mah, car_mah, force=(woke_from_sleep or urgent_sync))
    else:
        raw_soc = ocv_soc

    if _smoothed_soc is None or _displayed_soc is None or woke_from_sleep or urgent_sync:
        _smoothed_soc = float(raw_soc)
        _displayed_soc = max(1, min(100, int(_smoothed_soc + 0.5)))
        _last_soc_step_mono = now_m
    else:
        alpha = 0.25 if car_mah is not None else 0.12
        _smoothed_soc = alpha * float(raw_soc) + (1.0 - alpha) * _smoothed_soc
        diff = _smoothed_soc - float(_displayed_soc)

        if abs(diff) >= 8.0 and (now_m - _last_soc_step_mono) >= 5.0:
            # Convergencia acelerada si hay gran diferencia real (evita quedarse rezagado minutos)
            step = max(-3, min(3, int(diff / 2.0)))
            if step == 0:
                step = 1 if diff > 0 else -1
            _displayed_soc = max(1, min(100, _displayed_soc + step))
            _last_soc_step_mono = now_m
        elif (now_m - _last_soc_step_mono) >= 15.0:
            if charging:
                if is_full_hw and _displayed_soc < 100:
                    _displayed_soc += 1
                    _last_soc_step_mono = now_m
                elif diff >= 0.75 and _displayed_soc < 100:
                    _displayed_soc += 1
                    _last_soc_step_mono = now_m
                elif diff <= -1.5 and _displayed_soc > 1:
                    _displayed_soc -= 1
                    _last_soc_step_mono = now_m
            else:
                if diff <= -0.75 and _displayed_soc > 1:
                    _displayed_soc -= 1
                    _last_soc_step_mono = now_m
                elif diff >= 3.0 and _displayed_soc < 100:
                    _displayed_soc += 1
                    _last_soc_step_mono = now_m

    soc = _displayed_soc
    write_val(PATH_UI_SOC, soc)

    if woke_from_sleep or urgent_sync or (now_m - _last_diag_mono) >= 60.0:
        _last_diag_mono = now_m
        print(
            f'[UPower] V={v_mv}mV OCV={v_ocv:.0f}mV({ocv_soc:.1f}%) I={ibat_signed_ma:+.0f}mA '
            f'CAR={car_mah if car_mah is not None else -1:.1f}mAh raw={raw_soc:.1f}% UI={soc}% '
            f'chg={charging} dt={dt_boot:.0f}s',
            flush=True
        )

    return soc, v_mv / 1000.0, ibat_signed_ma, is_full_hw

def build_shared_properties(force=False):
    global _shared_props, _last_telemetry_mono
    now_m = time.monotonic()
    if not force and _shared_props is not None and (now_m - _last_telemetry_mono) < 2.2:
        return _shared_props

    _last_telemetry_mono = now_m
    now_f = time.time()
    charging = manage_hardware_charging()
    soc, volts, ibat_signed_ma, is_full_hw = compute_telemetry(charging)
    ibat_abs_ma = abs(ibat_signed_ma)

    # Estado UPower: 1=Charging, 2=Discharging, 4=Fully charged
    if charging and ibat_signed_ma >= -50.0:
        state = 4 if (is_full_hw or (soc >= 99 and ibat_abs_ma < 180.0)) else 1
        icon_suffix = '-charging-symbolic' if state == 1 else '-charged-symbolic'
    else:
        state = 2
        icon_suffix = '-symbolic'

    if soc >= 90:
        level_str = 'full'
    elif soc >= 60:
        level_str = 'good'
    elif soc >= 30:
        level_str = 'medium'
    elif soc >= 15:
        level_str = 'low'
    else:
        level_str = 'caution'

    icon_name = f'battery-{level_str}{icon_suffix}'
    now = int(now_f)
    energy_full = ENERGY_FULL_WH
    energy_now = round((soc / 100.0) * energy_full, 2)
    if state == 1:
        eff_ma = max(50.0, ibat_abs_ma)
        energy_rate = round((eff_ma * volts) / 1000.0, 2)
    elif state == 4:
        energy_rate = 0.0
    else:
        eff_ma = max(100.0, ibat_abs_ma)
        energy_rate = round((eff_ma * volts) / 1000.0, 2)

    time_to_empty = 0
    time_to_full = 0
    if state == 2 and energy_rate > 0.1:
        time_to_empty = int((energy_now / energy_rate) * 3600)
    elif state == 1 and energy_rate > 0.1:
        time_to_full = int(((energy_full - energy_now) / energy_rate) * 3600)

    if soc <= 5 and not charging:
        warn_level = 4  # Critical
    elif soc <= 12 and not charging:
        warn_level = 3  # Low
    else:
        warn_level = 1  # None

    _shared_props = {
        'NativePath': dbus.String('mt6375-charger'),
        'Vendor': dbus.String('Mediatek'),
        'Model': dbus.String('UMIDIGI G7 Tab Pro'),
        'Serial': dbus.String('TG2403GBA'),
        'Type': dbus.UInt32(2),                 # UP_DEVICE_KIND_BATTERY = 2
        'PowerSupply': dbus.Boolean(True),
        'IsPresent': dbus.Boolean(True),
        'IsRechargeable': dbus.Boolean(True),
        'HasHistory': dbus.Boolean(False),
        'HasStatistics': dbus.Boolean(False),
        'Online': dbus.Boolean(charging),
        'State': dbus.UInt32(state),
        'Technology': dbus.UInt32(2),           # Lithium-polymer
        'WarningLevel': dbus.UInt32(warn_level),
        'BatteryLevel': dbus.UInt32(1),         # UP_DEVICE_LEVEL_NONE = 1 (usa Percentage continuo)
        'Percentage': dbus.Double(float(soc)),
        'Energy': dbus.Double(energy_now),
        'EnergyEmpty': dbus.Double(0.0),
        'EnergyFull': dbus.Double(energy_full),
        'EnergyFullDesign': dbus.Double(energy_full),
        'EnergyRate': dbus.Double(energy_rate),
        'Voltage': dbus.Double(round(volts, 3)),
        'TimeToEmpty': dbus.Int64(time_to_empty),
        'TimeToFull': dbus.Int64(time_to_full),
        'IconName': dbus.String(icon_name),
        'UpdateTime': dbus.UInt64(now),
    }
    return _shared_props

class BatteryDevice(dbus.service.Object):
    def __init__(self, bus, path):
        self.path = path
        self._p = dict(build_shared_properties(force=False))
        super().__init__(bus, path)

    def _refresh(self):
        self._p = dict(build_shared_properties(force=False))

    @dbus.service.method(PROPS_IFACE, in_signature='s', out_signature='a{sv}')
    def GetAll(self, iface):
        if iface != DEV_IFACE:
            return dbus.Dictionary(signature='sv')
        if not self._p:
            self._refresh()
        return dbus.Dictionary(self._p, signature='sv')

    @dbus.service.method(PROPS_IFACE, in_signature='ss', out_signature='v')
    def Get(self, iface, prop):
        if iface != DEV_IFACE:
            return dbus.String('')
        if not self._p:
            self._refresh()
        return self._p.get(prop, dbus.String(''))

    @dbus.service.method(DEV_IFACE, in_signature='', out_signature='')
    def Refresh(self):
        self._refresh()

    @dbus.service.signal(PROPS_IFACE, signature='sa{sv}as')
    def PropertiesChanged(self, iface, changed, invalidated):
        pass

    @dbus.service.method(INTRO_IFACE, out_signature='s')
    def Introspect(self):
        return '''<node>
  <interface name="org.freedesktop.UPower.Device">
    <method name="Refresh"/>
    <property name="NativePath" type="s" access="read"/>
    <property name="Vendor" type="s" access="read"/>
    <property name="Model" type="s" access="read"/>
    <property name="Serial" type="s" access="read"/>
    <property name="Type" type="u" access="read"/>
    <property name="PowerSupply" type="b" access="read"/>
    <property name="IsPresent" type="b" access="read"/>
    <property name="IsRechargeable" type="b" access="read"/>
    <property name="HasHistory" type="b" access="read"/>
    <property name="HasStatistics" type="b" access="read"/>
    <property name="Online" type="b" access="read"/>
    <property name="State" type="u" access="read"/>
    <property name="Technology" type="u" access="read"/>
    <property name="WarningLevel" type="u" access="read"/>
    <property name="BatteryLevel" type="u" access="read"/>
    <property name="Percentage" type="d" access="read"/>
    <property name="Energy" type="d" access="read"/>
    <property name="EnergyEmpty" type="d" access="read"/>
    <property name="EnergyFull" type="d" access="read"/>
    <property name="EnergyFullDesign" type="d" access="read"/>
    <property name="EnergyRate" type="d" access="read"/>
    <property name="Voltage" type="d" access="read"/>
    <property name="TimeToEmpty" type="x" access="read"/>
    <property name="TimeToFull" type="x" access="read"/>
    <property name="IconName" type="s" access="read"/>
    <property name="UpdateTime" type="t" access="read"/>
  </interface>
  <interface name="org.freedesktop.DBus.Properties">
    <method name="Get">
      <arg name="interface_name" type="s" direction="in"/>
      <arg name="property_name" type="s" direction="in"/>
      <arg name="value" type="v" direction="out"/>
    </method>
    <method name="GetAll">
      <arg name="interface_name" type="s" direction="in"/>
      <arg name="properties" type="a{sv}" direction="out"/>
    </method>
  </interface>
  <interface name="org.freedesktop.DBus.Introspectable">
    <method name="Introspect">
      <arg name="xml_data" type="s" direction="out"/>
    </method>
  </interface>
</node>'''

class UpowerDaemon(dbus.service.Object):
    def __init__(self, bus, dev_paths):
        super().__init__(bus, '/org/freedesktop/UPower')
        self.dev_paths = dev_paths

    @dbus.service.method(DAEMON_IFACE, in_signature='', out_signature='ao')
    def EnumerateDevices(self):
        return dbus.Array([dbus.ObjectPath(p) for p in self.dev_paths])

    @dbus.service.method(DAEMON_IFACE, in_signature='', out_signature='o')
    def GetDisplayDevice(self):
        return dbus.ObjectPath('/org/freedesktop/UPower/devices/DisplayDevice')

    @dbus.service.method(DAEMON_IFACE, in_signature='', out_signature='b')
    def OnBattery(self):
        return not (read_vbus_mv() >= 4100)

    @dbus.service.method(DAEMON_IFACE, in_signature='', out_signature='b')
    def LidIsClosed(self):
        return False

    @dbus.service.method(DAEMON_IFACE, in_signature='', out_signature='b')
    def LidIsPresent(self):
        return False

    @dbus.service.method(DAEMON_IFACE, in_signature='', out_signature='s')
    def GetCriticalAction(self):
        return 'PowerOff'

    @dbus.service.method(DAEMON_IFACE, in_signature='', out_signature='s')
    def DaemonVersion(self):
        return '1.91.0'

    @dbus.service.method(INTRO_IFACE, out_signature='s')
    def Introspect(self):
        return '<node name=/></node>'

def main():
    # Asegurar que no haya demonios conflictivos intentando relanzar upowerd
    subprocess.call(['pkill', '-9', '-f', 'tablet_battery_daemon.py'], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    subprocess.call(['killall', '-9', 'battery_daemon', 'upowerd'], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    ensure_charger_modules()
    manage_hardware_charging()

    dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
    bus = dbus.SystemBus()
    try:
        bus.get_object('org.freedesktop.DBus', '/org/freedesktop/DBus').ReleaseName(BUS_NAME)
    except Exception:
        pass
    time.sleep(0.3)
    try:
        name = dbus.service.BusName(BUS_NAME, bus, do_not_queue=True)
        print('Claimed', BUS_NAME, flush=True)
    except dbus.exceptions.NameExistsException:
        sys.stderr.write('Name still busy\n')
        sys.exit(2)

    paths = [
        '/org/freedesktop/UPower/devices/battery_battery',
        '/org/freedesktop/UPower/devices/battery_fake0',
        '/org/freedesktop/UPower/devices/DisplayDevice',
    ]
    devs = [BatteryDevice(bus, p) for p in paths]
    daemon = UpowerDaemon(bus, paths)
    print('Ready, devices:', paths, flush=True)

    def tick():
        try:
            shared = build_shared_properties(force=True)
            for d in devs:
                d._p = dict(shared)
                d.PropertiesChanged(
                    DEV_IFACE,
                    {
                        'Percentage': d._p['Percentage'],
                        'State': d._p['State'],
                        'WarningLevel': d._p['WarningLevel'],
                        'IconName': d._p['IconName'],
                        'Voltage': d._p['Voltage'],
                        'Energy': d._p['Energy'],
                        'EnergyRate': d._p['EnergyRate'],
                        'TimeToEmpty': d._p['TimeToEmpty'],
                        'TimeToFull': d._p['TimeToFull'],
                        'Online': d._p['Online'],
                        'UpdateTime': d._p['UpdateTime'],
                    },
                    []
                )
        except Exception as e:
            print('tick err', e, flush=True)
        return True

    GLib.timeout_add_seconds(3, tick)
    loop = GLib.MainLoop()
    loop.run()

if __name__ == '__main__':
    main()

#!/usr/bin/env python3
"""
tablet_gps_monitor.py - App GTK3 nativa (Phosh) para monitorear y controlar el GPS hardware MT6789.
Muestra estado, switch ON/OFF sincronizado con el panel de control de Phosh, coordenadas,
altitud, satélites y tramas NMEA-0183 en vivo, más acceso directo a GNOME Maps.
"""

import json
import os
import subprocess
import gi

gi.require_version("Gtk", "3.0")
from gi.repository import Gtk, GLib, Gio

STATUS_FILE = "/tmp/gps_status.json"
NMEA_LOG = "/tmp/gps_nmea.log"


def parse_nmea_coord(val_str, hemi):
    if not val_str or not hemi:
        return None
    try:
        dot = val_str.index(".")
        deg_len = dot - 2
        deg = float(val_str[:deg_len])
        mins = float(val_str[deg_len:])
        res = deg + mins / 60.0
        if res > 89.5:  # MTK placeholder 8960.0000 = sin fix
            return None
        if hemi in ("S", "W"):
            res = -res
        return res
    except Exception:
        return None


class GpsMonitorWindow(Gtk.Window):
    def __init__(self):
        super().__init__(title="GPS Satélites (MT6789)")
        self.set_default_size(420, 620)
        self.set_border_width(14)

        self.loc_settings = Gio.Settings.new("org.gnome.system.location")
        self._updating_switch = False

        vbox = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=12)
        self.add(vbox)

        # Cabecera con switch GPS
        header_box = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=10)
        lbl_title = Gtk.Label()
        lbl_title.set_markup("<span size='x-large' weight='bold'>GPS Satelital</span>")
        lbl_title.set_xalign(0)
        header_box.pack_start(lbl_title, True, True, 0)

        self.gps_switch = Gtk.Switch()
        self.gps_switch.set_active(self.loc_settings.get_boolean("enabled"))
        self.gps_switch.connect("notify::active", self.on_switch_toggled)
        header_box.pack_end(self.gps_switch, False, False, 0)
        vbox.pack_start(header_box, False, False, 0)

        self.loc_settings.connect("changed::enabled", self.on_gsettings_changed)

        # Estado general
        self.lbl_state = Gtk.Label()
        self.lbl_state.set_xalign(0)
        vbox.pack_start(self.lbl_state, False, False, 0)

        # Tarjeta de coordenadas
        grid = Gtk.Grid(column_spacing=16, row_spacing=8)
        vbox.pack_start(grid, False, False, 4)

        fields = [
            ("Latitud:", "lbl_lat"),
            ("Longitud:", "lbl_lon"),
            ("Altitud:", "lbl_alt"),
            ("Satélites:", "lbl_sats"),
            ("Tramas NMEA:", "lbl_lines"),
            ("Servidor NMEA:", "lbl_tcp"),
        ]
        for row, (label_text, attr) in enumerate(fields):
            k = Gtk.Label()
            k.set_markup(f"<b>{label_text}</b>")
            k.set_xalign(0)
            v = Gtk.Label(label="--")
            v.set_xalign(0)
            v.set_selectable(True)
            setattr(self, attr, v)
            grid.attach(k, 0, row, 1, 1)
            grid.attach(v, 1, row, 1, 1)

        self.lbl_tcp.set_text("127.0.0.1:10110 (GeoClue2)")

        # Botón abrir GNOME Maps
        btn_box = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=10)
        btn_maps = Gtk.Button(label="Abrir Mapas (GNOME Maps)")
        btn_maps.connect("clicked", self.on_open_maps)
        btn_box.pack_start(btn_maps, True, True, 0)
        vbox.pack_start(btn_box, False, False, 4)

        # Vista de tramas NMEA en vivo
        lbl_nmea = Gtk.Label()
        lbl_nmea.set_markup("<b>Tramas NMEA-0183 en vivo:</b>")
        lbl_nmea.set_xalign(0)
        vbox.pack_start(lbl_nmea, False, False, 0)

        sw = Gtk.ScrolledWindow()
        sw.set_vexpand(True)
        self.tv = Gtk.TextView()
        self.tv.set_editable(False)
        self.tv.set_monospace(True)
        self.tv.set_wrap_mode(Gtk.WrapMode.NONE)
        sw.add(self.tv)
        vbox.pack_start(sw, True, True, 0)

        self.refresh_ui()
        GLib.timeout_add(1500, self.refresh_ui)

    def on_gsettings_changed(self, settings, key):
        self._updating_switch = True
        self.gps_switch.set_active(settings.get_boolean("enabled"))
        self._updating_switch = False

    def on_switch_toggled(self, sw, _pspec):
        if self._updating_switch:
            return
        active = sw.get_active()
        self.loc_settings.set_boolean("enabled", active)
        cmd = ["/usr/bin/tablet-gps-ctl", "start" if active else "stop"]
        subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def on_open_maps(self, _btn):
        subprocess.Popen(["/usr/bin/gnome-maps"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def refresh_ui(self):
        running = subprocess.call("pgrep -f tablet_gps_daemon.py >/dev/null 2>&1", shell=True) == 0
        loc_on = self.loc_settings.get_boolean("enabled")

        if not running:
            if loc_on:
                self.lbl_state.set_markup("<span foreground='#e5a50a'>● Iniciando receptor GNSS MT6789...</span>")
            else:
                self.lbl_state.set_markup("<span foreground='#999999'>● GPS hardware apagado (0 mA)</span>")
            self.lbl_lat.set_text("--")
            self.lbl_lon.set_text("--")
            self.lbl_alt.set_text("--")
            self.lbl_sats.set_text("0")
            self.lbl_lines.set_text("0")
            return True

        data = {}
        try:
            with open(STATUS_FILE, "r") as f:
                data = json.load(f)
        except Exception:
            pass

        fix = int(data.get("fix_quality", 0))
        sats = int(data.get("sats", 0))
        lines = int(data.get("nmea_lines", 0))
        gga = data.get("last_gga", "")

        lat_str, lon_str, alt_str = "Buscando satélites...", "Buscando satélites...", "--"
        if gga:
            parts = gga.split(",")
            if len(parts) >= 10:
                lat = parse_nmea_coord(parts[2], parts[3])
                lon = parse_nmea_coord(parts[4], parts[5])
                if lat is not None and lon is not None:
                    lat_str = f"{lat:.6f}°"
                    lon_str = f"{lon:.6f}°"
                if parts[9]:
                    alt_str = f"{parts[9]} m"

        if fix > 0:
            self.lbl_state.set_markup("<span foreground='#2ec27e' weight='bold'>● FIX SATELITAL ACTIVO (GPS+GLONASS+Galileo+BeiDou)</span>")
        else:
            self.lbl_state.set_markup("<span foreground='#3584e4' weight='bold'>● Receptor GNSS activo — buscando señal satelital...</span>")

        self.lbl_lat.set_text(lat_str)
        self.lbl_lon.set_text(lon_str)
        self.lbl_alt.set_text(alt_str)
        self.lbl_sats.set_text(str(sats))
        self.lbl_lines.set_text(str(lines))

        try:
            if os.path.exists(NMEA_LOG):
                with open(NMEA_LOG, "r", errors="ignore") as f:
                    tail = f.readlines()[-18:]
                self.tv.get_buffer().set_text("".join(tail))
        except Exception:
            pass

        return True


def main():
    win = GpsMonitorWindow()
    win.connect("destroy", Gtk.main_quit)
    win.show_all()
    Gtk.main()


if __name__ == "__main__":
    main()

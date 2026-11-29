/*
 * VNSnowKey GNOME Shell Top Bar Panel Indicator (GNOME 45–52)
 * Left-click: toggle VI <-> EN directly (matching KDE Plasma tray behavior)
 * Right-click: open Input Method, Charset, Safe Mode, and Settings menu
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

import Clutter from 'gi://Clutter';
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import GObject from 'gi://GObject';
import St from 'gi://St';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import * as PanelMenu from 'resource:///org/gnome/shell/ui/panelMenu.js';
import * as PopupMenu from 'resource:///org/gnome/shell/ui/popupMenu.js';

const DAEMON_BUS = 'org.vnsnowkey.Daemon';
const DAEMON_PATH = '/org/vnsnowkey/Daemon';
const DAEMON_IFACE = 'org.vnsnowkey.Daemon';

const GUI_BUS = 'org.vnsnowkey.Gui';
const GUI_PATH = '/org/vnsnowkey/Gui';
const GUI_IFACE = 'org.vnsnowkey.Gui';

const INPUT_METHODS = [
    'Telex',
    'Simple Telex',
    'VNI',
    'VIQR',
    'Telex 2',
    'Telex W',
    'Telex + VNI',
    'Telex + VNI + VIQR',
    'Microsoft layout',
    'VNI Bàn phím tiếng Pháp',
];

const OUTPUT_CHARSETS = [
    'Unicode',
    'TCVN3 (ABC)',
    'VNI Windows',
    'Unicode tổ hợp',
    'VIQR',
    'Windows 1258 codepage',
];

const VNSnowKeyPanelButton = GObject.registerClass(
class VNSnowKeyPanelButton extends PanelMenu.Button {
    _init(onPrimaryClick) {
        super._init(0.0, 'VNSnowKey', false);
        this._onPrimaryClick = onPrimaryClick;
        // GNOME 49+ attaches a built-in Clutter.ClickGesture that toggles this.menu on primary click;
        // disable it so our vfunc_event handles left-click (toggle VI/EN) and right-click (menu) uniformly on GNOME 45-52.
        if (this._clickGesture && typeof this._clickGesture.set_enabled === 'function') {
            this._clickGesture.set_enabled(false);
        }
    }

    // Override PanelMenu.Button.vfunc_event so GNOME Shell does NOT auto-open this.menu on left-click.
    vfunc_event(event) {
        const type = event.type();
        if (type === Clutter.EventType.TOUCH_BEGIN) {
            if (this.menu && this.menu.isOpen) {
                this.menu.close(true);
            }
            if (this._onPrimaryClick) {
                this._onPrimaryClick();
            }
            return Clutter.EVENT_STOP;
        }
        if (type === Clutter.EventType.BUTTON_PRESS) {
            const btn = event.get_button();
            if (btn === Clutter.BUTTON_PRIMARY || btn === Clutter.BUTTON_MIDDLE) {
                if (this.menu && this.menu.isOpen) {
                    this.menu.close(true);
                }
                if (this._onPrimaryClick) {
                    this._onPrimaryClick();
                }
                return Clutter.EVENT_STOP;
            }
            if (btn === Clutter.BUTTON_SECONDARY) {
                if (this.menu) {
                    this.menu.toggle();
                }
                return Clutter.EVENT_STOP;
            }
        }
        return super.vfunc_event(event);
    }
});

function findSymbolicIconFile(isVi) {
    const fileName = isVi ? 'vnsnowkey-vi-symbolic.svg' : 'vnsnowkey-en-symbolic.svg';
    const candidates = [
        `/usr/share/vnsnowkey/icons/${fileName}`,
        `/usr/local/share/vnsnowkey/icons/${fileName}`,
        `${GLib.get_home_dir()}/.local/share/icons/hicolor/scalable/status/${fileName}`,
    ];
    for (const p of candidates) {
        const f = Gio.File.new_for_path(p);
        if (f.query_exists(null)) {
            return f;
        }
    }
    return null;
}

export class VNSnowKeyPanelController {
    constructor() {
        this._destroyed = false;
        this._daemonAlive = false;
        this._viEnabled = true;
        this._safeMode = false;
        this._inputMethod = 'Telex';
        this._charset = 'Unicode';

        this._button = new VNSnowKeyPanelButton(() => {
            if (!this._destroyed) {
                this._callDaemon('Toggle', null);
            }
        });
        this._box = new St.BoxLayout({style_class: 'panel-status-menu-box'});
        this._icon = new St.Icon({
            style_class: 'system-status-icon',
            icon_size: 16,
        });
        this._fallbackLabel = new St.Label({
            text: 'V',
            y_align: Clutter.ActorAlign.CENTER,
            visible: false,
        });
        this._box.add_child(this._icon);
        this._box.add_child(this._fallbackLabel);
        this._button.add_child(this._box);

        this._buildMenu();

        this._button.visible = false;
        Main.panel.addToStatusArea('vnsnowkey-indicator', this._button, 1, 'right');

        this._stateChangedId = Gio.DBus.session.signal_subscribe(
            DAEMON_BUS,
            DAEMON_IFACE,
            'StateChanged',
            DAEMON_PATH,
            null,
            Gio.DBusSignalFlags.NONE,
            (_conn, _sender, _path, _iface, _signal, params) => {
                if (this._destroyed || !params) {
                    return;
                }
                const [vi, im, cs, safe] = params.deep_unpack();
                this._daemonAlive = true;
                this._viEnabled = Boolean(vi);
                this._inputMethod = String(im);
                this._charset = String(cs);
                this._safeMode = Boolean(safe);
                this._updateVisuals();
            }
        );

        this._nameWatchId = Gio.bus_watch_name(
            Gio.BusType.SESSION,
            DAEMON_BUS,
            Gio.BusNameWatcherFlags.NONE,
            () => {
                if (this._destroyed) {
                    return;
                }
                this._daemonAlive = true;
                this._button.visible = true;
                this._notifyPanelTray(true);
                this._refreshStatus();
            },
            () => {
                if (this._destroyed) {
                    return;
                }
                this._daemonAlive = false;
                this._button.visible = false;
            }
        );
    }

    _buildMenu() {
        const menu = this._button.menu;

        this._statusItem = new PopupMenu.PopupMenuItem('VNSnowKey: Tiếng Việt (VI)', {
            reactive: false,
            can_focus: false,
        });
        menu.addMenuItem(this._statusItem);

        const toggleItem = new PopupMenu.PopupMenuItem('Chuyển Tiếng Việt / Tiếng Anh (VI ↔ EN)');
        toggleItem.connect('activate', () => this._callDaemon('Toggle', null));
        menu.addMenuItem(toggleItem);

        menu.addMenuItem(new PopupMenu.PopupSeparatorMenuItem());

        this._imSubMenu = new PopupMenu.PopupSubMenuMenuItem('Kiểu gõ (Input Method)');
        this._imItems = new Map();
        for (const im of INPUT_METHODS) {
            const item = new PopupMenu.PopupMenuItem(im);
            item.connect('activate', () => {
                this._callDaemon('SetInputMethod', new GLib.Variant('(s)', [im]));
            });
            this._imSubMenu.menu.addMenuItem(item);
            this._imItems.set(im, item);
        }
        menu.addMenuItem(this._imSubMenu);

        this._csSubMenu = new PopupMenu.PopupSubMenuMenuItem('Bảng mã (Output Charset)');
        this._csItems = new Map();
        for (const cs of OUTPUT_CHARSETS) {
            const item = new PopupMenu.PopupMenuItem(cs);
            item.connect('activate', () => {
                this._callDaemon('SetOutputCharset', new GLib.Variant('(s)', [cs]));
            });
            this._csSubMenu.menu.addMenuItem(item);
            this._csItems.set(cs, item);
        }
        menu.addMenuItem(this._csSubMenu);

        this._safeSwitch = new PopupMenu.PopupSwitchMenuItem('Chế độ An toàn (Nhả phím)', false);
        this._safeSwitch.connect('toggled', (_item, state) => {
            this._callDaemon('SetSafeMode', new GLib.Variant('(b)', [Boolean(state)]));
        });
        menu.addMenuItem(this._safeSwitch);

        menu.addMenuItem(new PopupMenu.PopupSeparatorMenuItem());

        const settingsItem = new PopupMenu.PopupMenuItem('Cài đặt VNSnowKey...');
        settingsItem.connect('activate', () => this._openSettings());
        menu.addMenuItem(settingsItem);

        const quitItem = new PopupMenu.PopupMenuItem('Thoát biểu tượng');
        quitItem.connect('activate', () => {
            this._notifyPanelTray(false);
            this._button.visible = false;
        });
        menu.addMenuItem(quitItem);
    }

    _updateVisuals() {
        const isVi = this._viEnabled && !this._safeMode && this._daemonAlive;
        const iconFile = findSymbolicIconFile(isVi);
        if (iconFile) {
            this._icon.gicon = new Gio.FileIcon({file: iconFile});
            this._icon.visible = true;
            this._fallbackLabel.visible = false;
        } else {
            this._icon.visible = false;
            this._fallbackLabel.text = isVi ? 'V' : 'E';
            this._fallbackLabel.visible = true;
        }

        const modeText = this._safeMode
            ? 'Safe Mode (EN)'
            : (isVi ? 'Tiếng Việt (VI)' : 'Tiếng Anh (EN)');
        this._statusItem.label.text = `VNSnowKey: ${modeText} — ${this._inputMethod}`;

        for (const [im, item] of this._imItems.entries()) {
            item.setOrnament(im === this._inputMethod ? PopupMenu.Ornament.DOT : PopupMenu.Ornament.NONE);
        }
        for (const [cs, item] of this._csItems.entries()) {
            item.setOrnament(cs === this._charset ? PopupMenu.Ornament.DOT : PopupMenu.Ornament.NONE);
        }
        this._safeSwitch.setToggleState(this._safeMode);
    }

    _refreshStatus() {
        Gio.DBus.session.call(
            DAEMON_BUS,
            DAEMON_PATH,
            DAEMON_IFACE,
            'GetStatus',
            null,
            new GLib.VariantType('(s)'),
            Gio.DBusCallFlags.NONE,
            1000,
            null,
            (conn, res) => {
                if (this._destroyed) {
                    return;
                }
                try {
                    const out = conn.call_finish(res);
                    const [raw] = out.deep_unpack();
                    for (const line of String(raw).split('\n')) {
                        const eq = line.indexOf('=');
                        if (eq <= 0) continue;
                        const k = line.slice(0, eq).trim();
                        const v = line.slice(eq + 1).trim();
                        if (k === 'mode') this._viEnabled = (v === 'vi');
                        else if (k === 'input_method') this._inputMethod = v;
                        else if (k === 'charset') this._charset = v;
                        else if (k === 'safe_mode') this._safeMode = (v === 'true');
                    }
                    this._updateVisuals();
                } catch (_e) {
                }
            }
        );
    }

    _notifyPanelTray(active) {
        this._callDaemon('NotifyGnomePanelTray', new GLib.Variant('(b)', [Boolean(active)]));
    }

    _callDaemon(method, params) {
        try {
            Gio.DBus.session.call(
                DAEMON_BUS,
                DAEMON_PATH,
                DAEMON_IFACE,
                method,
                params,
                null,
                Gio.DBusCallFlags.NONE,
                1000,
                null,
                null
            );
        } catch (_e) {
        }
    }

    _openSettings() {
        Gio.DBus.session.call(
            GUI_BUS,
            GUI_PATH,
            GUI_IFACE,
            'ActivateSettings',
            null,
            null,
            Gio.DBusCallFlags.NONE,
            1000,
            null,
            (conn, res) => {
                try {
                    conn.call_finish(res);
                } catch (_e) {
                    try {
                        GLib.spawn_command_line_async('vnsnowkey-gui --settings');
                    } catch (_e2) {
                    }
                }
            }
        );
    }

    destroy() {
        if (this._destroyed) {
            return;
        }
        this._destroyed = true;
        if (this._daemonAlive) {
            this._notifyPanelTray(false);
        }
        if (this._stateChangedId) {
            try {
                Gio.DBus.session.signal_unsubscribe(this._stateChangedId);
            } catch (_e) {
            }
            this._stateChangedId = 0;
        }
        if (this._nameWatchId) {
            try {
                Gio.bus_unwatch_name(this._nameWatchId);
            } catch (_e) {
            }
            this._nameWatchId = 0;
        }
        if (this._button) {
            this._button.destroy();
            this._button = null;
        }
    }
}

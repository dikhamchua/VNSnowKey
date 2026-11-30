%global debug_package %{nil}

Name:           vnsnowkey
Version:        3.0.0
Release:        1
Summary:        Vietnamese Input Method for Linux Wayland and X11

License:        GPL-3.0-or-later
URL:            https://github.com/hotantruyen/VNSnowKey
Source0:        vnsnowkey-%{version}.tar.gz

BuildRequires:  gcc
BuildRequires:  gcc-c++
BuildRequires:  make
BuildRequires:  pkgconfig
BuildRequires:  pkgconfig(libevdev)
BuildRequires:  pkgconfig(xkbcommon)
BuildRequires:  pkgconfig(Qt6Core)
BuildRequires:  pkgconfig(Qt6DBus)
BuildRequires:  pkgconfig(Qt6Gui)
BuildRequires:  pkgconfig(Qt6Widgets)
BuildRequires:  pkgconfig(Qt6Svg)
BuildRequires:  pkgconfig(libsystemd)
BuildRequires:  pkgconfig(wayland-client)
BuildRequires:  pkgconfig(wayland-scanner)
BuildRequires:  /usr/bin/dbus-run-session

Requires:       udev
Requires:       xkeyboard-config
Requires:       xkbcomp
Requires:       kmod
Requires:       libX11
Requires:       libXfixes
Recommends:     setxkbmap
Recommends:     wl-clipboard
Recommends:     qt6-qtwayland
Recommends:     (gnome-shell-extension-appindicator if gnome-shell)

%description
VNSnowKey is a Vietnamese Input Method (BambooEngine core, evdev + uinput +
XKB 8-level overlay) for Linux supporting KDE Plasma, GNOME, Hyprland,
Sway, and X11 sessions.

%prep
%autosetup

%build
%make_build PREFIX=/usr HAVE_KF6_SNI=0 all

%check
QT_QPA_PLATFORM=offscreen make HAVE_KF6_SNI=0 test

%install
make DESTDIR=%{buildroot} PREFIX=/usr install
rm -rf %{buildroot}/usr/share/licenses/vnsnowkey

%post
rm -f /etc/xdg/autostart/org.vnsnowkey.Autostart.desktop
rm -f /etc/udev/rules.d/70-vnsnowkey-uinput.rules /usr/local/lib/udev/rules.d/70-vnsnowkey-uinput.rules /etc/udev/rules.d/99-vnsnowkey-uinput.rules /usr/lib/udev/rules.d/99-vnsnowkey-uinput.rules /etc/udev/rules.d/99-vnsnowkey.rules /usr/lib/udev/rules.d/99-vnsnowkey.rules
if [ -e /proc/modules ] && command -v modprobe >/dev/null 2>&1; then
    modprobe uinput >/dev/null 2>&1 || true
fi
if command -v systemd-sysusers >/dev/null 2>&1; then
    systemd-sysusers /usr/lib/sysusers.d/vnsnowkey.conf >/dev/null 2>&1 || true
fi
if ! getent passwd vnsnowkey >/dev/null 2>&1; then
    useradd -r -s /sbin/nologin -d /nonexistent -U vnsnowkey >/dev/null 2>&1 || true
fi
if getent group input >/dev/null 2>&1; then
    usermod -aG input vnsnowkey >/dev/null 2>&1 || true
fi
udevadm control --reload-rules >/dev/null 2>&1 || true
udevadm settle --timeout=3 >/dev/null 2>&1 || true
if command -v setfacl >/dev/null 2>&1; then
    setfacl -b /dev/input/event* /dev/uinput >/dev/null 2>&1 || true
fi
udevadm trigger --subsystem-match=misc --action=change >/dev/null 2>&1 || true
udevadm trigger --subsystem-match=input --action=change >/dev/null 2>&1 || true
udevadm settle --timeout=3 >/dev/null 2>&1 || true
if [ -d /run/systemd/system ] && command -v systemctl >/dev/null 2>&1; then
    systemctl daemon-reload >/dev/null 2>&1 || true
    systemctl enable --now vnsnowkey.service >/dev/null 2>&1 || true
    systemctl try-restart vnsnowkey.service >/dev/null 2>&1 || true
fi
if command -v gtk-update-icon-cache >/dev/null 2>&1; then
    gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor >/dev/null 2>&1 || true
fi
_target_users="${SUDO_USER:-${PKEXEC_USER:-}}"
for _bus in /run/user/*/bus; do
    [ -S "${_bus}" ] || continue
    _b_uid="$(basename "$(dirname "${_bus}")")"
    [ "${_b_uid}" -ge 1000 ] 2>/dev/null || continue
    _b_user="$(id -nu "${_b_uid}" 2>/dev/null || true)"
    if [ -n "${_b_user}" ]; then
        case " ${_target_users} " in
            *" ${_b_user} "*) ;;
            *) _target_users="${_target_users} ${_b_user}" ;;
        esac
    fi
done

for _u in ${_target_users}; do
    [ -n "${_u}" ] && [ "${_u}" != "root" ] && id "${_u}" >/dev/null 2>&1 || continue
    _u_uid="$(id -u "${_u}" 2>/dev/null || true)"
    _u_home="$(getent passwd "${_u}" 2>/dev/null | cut -d: -f6 || true)"
    if [ -n "${_u_uid}" ] && [ -S "/run/user/${_u_uid}/bus" ]; then
        for _uuid in vnsnowkey-focus@vnsnowkey.org appindicatorsupport@rgcjonas.gmail.com; do
            if command -v gnome-extensions >/dev/null 2>&1; then
                runuser -u "${_u}" -- env \
                    XDG_RUNTIME_DIR="/run/user/${_u_uid}" \
                    DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/${_u_uid}/bus" \
                    gnome-extensions enable "${_uuid}" >/dev/null 2>&1 || true
            fi
            if command -v gsettings >/dev/null 2>&1; then
                _cur_exts="$(runuser -u "${_u}" -- env \
                    XDG_RUNTIME_DIR="/run/user/${_u_uid}" \
                    DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/${_u_uid}/bus" \
                    gsettings get org.gnome.shell enabled-extensions 2>/dev/null || true)"
                _new_exts=""
                case "${_cur_exts}" in
                    *"'${_uuid}'"*) ;;
                    "@as []"|"[]") _new_exts="['${_uuid}']" ;;
                    *"['"*"]"*) _new_exts="${_cur_exts%]}, '${_uuid}']" ;;
                esac
                if [ -n "${_new_exts}" ]; then
                    runuser -u "${_u}" -- env \
                        XDG_RUNTIME_DIR="/run/user/${_u_uid}" \
                        DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/${_u_uid}/bus" \
                        gsettings set org.gnome.shell enabled-extensions "${_new_exts}" >/dev/null 2>&1 || true
                fi
                runuser -u "${_u}" -- env \
                    XDG_RUNTIME_DIR="/run/user/${_u_uid}" \
                    DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/${_u_uid}/bus" \
                    gsettings set org.gnome.shell disable-user-extensions false >/dev/null 2>&1 || true
            fi
        done
        if command -v systemctl >/dev/null 2>&1; then
            runuser -u "${_u}" -- env \
                XDG_RUNTIME_DIR="/run/user/${_u_uid}" \
                DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/${_u_uid}/bus" \
                systemctl --user daemon-reload >/dev/null 2>&1 || true
            _auto_disabled=0
            if [ -n "${_u_home}" ] && [ -f "${_u_home}/.config/vnsnowkey/config.toml" ] && \
               grep -Eq '^[[:space:]]*autostart[[:space:]]*=[[:space:]]*false' "${_u_home}/.config/vnsnowkey/config.toml"; then
                _auto_disabled=1
            fi
            if [ "${_auto_disabled}" -eq 0 ]; then
                runuser -u "${_u}" -- env \
                    XDG_RUNTIME_DIR="/run/user/${_u_uid}" \
                    DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/${_u_uid}/bus" \
                    systemctl --user enable --now vnsnowkeyd.service vnsnowkey-gui.service >/dev/null 2>&1 || true
                runuser -u "${_u}" -- env \
                    XDG_RUNTIME_DIR="/run/user/${_u_uid}" \
                    DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/${_u_uid}/bus" \
                    systemctl --user restart vnsnowkeyd.service vnsnowkey-gui.service >/dev/null 2>&1 || true
            else
                runuser -u "${_u}" -- env \
                    XDG_RUNTIME_DIR="/run/user/${_u_uid}" \
                    DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/${_u_uid}/bus" \
                    systemctl --user try-restart vnsnowkeyd.service vnsnowkey-gui.service >/dev/null 2>&1 || true
            fi
        fi
    fi
done
echo "==> VNSnowKey has been installed (privilege-separated input mode)."
echo "==> 1. Ensure system I/O service is active (no 'input' group needed for your user):"
echo "       sudo systemctl enable --now vnsnowkey.service"
echo "==> 2. Enable user session services:"
echo "       systemctl --user daemon-reload && systemctl --user enable --now vnsnowkeyd.service vnsnowkey-gui.service"
echo "==> 3. Desktop-specific extras:"
echo "       - GNOME Wayland: gnome-extensions enable vnsnowkey-focus@vnsnowkey.org appindicatorsupport@rgcjonas.gmail.com"
echo "       - KDE Plasma:    System Settings -> Keyboard -> Virtual Keyboard -> VNSnowKey"

%preun
if [ $1 -eq 0 ]; then
    if [ -d /run/systemd/system ] && command -v systemctl >/dev/null 2>&1; then
        systemctl disable --now vnsnowkey.service >/dev/null 2>&1 || true
    fi
    if command -v pkill >/dev/null 2>&1; then
        pkill -x vnsnowkey-sysd >/dev/null 2>&1 || true
    fi
fi

%postun
if [ $1 -eq 0 ]; then
    rm -rf /run/vnsnowkey
    if command -v udevadm >/dev/null 2>&1; then
        udevadm control --reload-rules >/dev/null 2>&1 || true
        udevadm settle --timeout=3 >/dev/null 2>&1 || true
        if command -v setfacl >/dev/null 2>&1; then
            setfacl -b /dev/input/event* /dev/uinput >/dev/null 2>&1 || true
        fi
        udevadm trigger --subsystem-match=misc --action=change >/dev/null 2>&1 || true
        udevadm trigger --subsystem-match=input --action=change >/dev/null 2>&1 || true
        udevadm settle --timeout=3 >/dev/null 2>&1 || true
    fi
    if [ -d /run/systemd/system ] && command -v systemctl >/dev/null 2>&1; then
        systemctl daemon-reload >/dev/null 2>&1 || true
    fi
    if command -v gtk-update-icon-cache >/dev/null 2>&1 && [ -d /usr/share/icons/hicolor ]; then
        gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor >/dev/null 2>&1 || true
    fi
fi

%files
%license LICENSE CREDITS
%{_bindir}/vnsnowkey-sysd
%{_bindir}/vnsnowkeyd
%{_bindir}/vnsnowkey
%{_bindir}/vnsnowkey-gui
%{_bindir}/vnsnowkey-im
/usr/lib/udev/rules.d/70-vnsnowkey-uinput.rules
/usr/lib/modules-load.d/vnsnowkey-uinput.conf
/usr/lib/sysusers.d/vnsnowkey.conf
/usr/lib/systemd/system/vnsnowkey.service
/usr/lib/systemd/system-preset/90-vnsnowkey.preset
/usr/lib/systemd/user/vnsnowkeyd.service
/usr/lib/systemd/user/vnsnowkey-gui.service
/usr/lib/systemd/user-preset/90-vnsnowkey.preset
%{_datadir}/applications/org.vnsnowkey.App.desktop
%{_datadir}/applications/org.vnsnowkey.InputMethod.desktop
%{_datadir}/vnsnowkey/
%{_datadir}/gnome-shell/extensions/vnsnowkey-focus@vnsnowkey.org/
%{_datadir}/icons/hicolor/scalable/apps/vnsnowkey.svg
%{_datadir}/icons/hicolor/256x256/apps/vnsnowkey.png
%{_datadir}/icons/hicolor/scalable/status/vnsnowkey-vi-symbolic.svg
%{_datadir}/icons/hicolor/scalable/status/vnsnowkey-en-symbolic.svg

%changelog
* Mon Nov 30 2026 VNSnowKey Contributors <vnsnowkey@localhost> - 3.0.0-1
- Introduce privilege-separated system I/O daemon (vnsnowkey-sysd) running as sandboxed 'vnsnowkey' system user with SO_PEERCRED, systemd-logind seat check, and /proc/<pid>/exe validation; zero IPC latency overhead on hot typing path.
- Remove udev uaccess ACLs on /dev/input/event* and /dev/uinput and stop adding regular desktop users to 'input' group across all distros.
- Fix GNOME Shell Top Bar PanelIndicator (Gio.bus_watch_name + GNOME 49+ Clutter.ClickGesture) and harden cross-distro/X11/Wayland uninstaller and post-remove scripts.

* Sun Nov 29 2026 VNSnowKey Contributors <vnsnowkey@localhost> - 2.0.4-1
- Synchronize multi-desktop tray single left-click VI/EN toggle across KDE Plasma (SniTrayBackend KDE 6 D-Bus compliance) and GNOME Shell (native Top Bar PanelIndicator overriding vfunc_event with automatic AppIndicator suppression).
- Unify autostart across RPM/DEB/Arch (90-vnsnowkey.preset, udevadm settle, Discover/PackageKit user detection, enable --now, and GUI daemon auto-launch).
- Add Config v9 browser/krunner profiles (Flatpak Chrome/Edge, Falkon, Konqueror, Navigator, KRunner), zero-delay XkbKeymap anti-flicker output, lock-free CapsLock LED read, Numpad word boundaries, and GameMode/per-app Vietnamese continuity.

* Sun Nov 29 2026 VNSnowKey Contributors <vnsnowkey@localhost> - 2.0.3-1
- Synchronize GNOME Wayland (Fedora/Ubuntu) search/URL bar pacing (SpaceBackspace flush settle, KEY_SPACE Ctrl+Shift+U commit), strict active extension state check, startup Wayland XKB reload, and auto try-restart services across RPM/DEB/Arch.
- Expand browser defaults (Zen, LibreWolf, Floorp, Waterfox) via Config v7 and upgrade cross-desktop automated test suites.

* Sun Nov 29 2026 VNSnowKey Contributors <vnsnowkey@localhost> - 2.0.2-1
- Default browser profiles to 1200us frame pacing (v5->v6 migration) and add 2ms selection-cancel flush separation for Fedora/Ubuntu GNOME Wayland Firefox/Chromium search bars.
- Support SpaceBackspace fallback when activeAppClass is empty (e.g. GNOME Wayland prior to relogin).

* Sun Nov 29 2026 VNSnowKey Contributors <vnsnowkey@localhost> - 2.0.1-1
- Prevent KEY_DELETE mid-sentence character loss when editing Vietnamese text in browsers while preserving URL bar inline autocomplete cancellation.
- Integrate Wayland Text-Input surrounding_text and content_type signals via vnsnowkey-im.
- Force baseline Fedora 41 container build in build-rpm.sh for Qt 6.11 compatibility on Fedora 45+.

* Sun Nov 22 2026 VNSnowKey Contributors <vnsnowkey@localhost> - 2.0.0-1
- Major Release 2.0.0:
- Add dedicated About tab with version display, GitHub update checker, author and license information.
- Overhaul system theme integration: dynamically adapt cards, sidebar, header bar, and icons to system Light and Dark themes via FreeDesktop Portal and window palette.
- Restore default remember_per_app_lang=true and set default auto_restore_english=false.
- Expand settings window geometry to 880x580 for comfortable multi-desktop display.

* Sat Nov 21 2026 VNSnowKey Contributors <vnsnowkey@localhost> - 1.0.6-1
- Fix browser URL/search inline autocomplete: replace selected suggestions with atomic KEY_DELETE before diff backspacing, eliminating 'd' -> 'dđ' and diacritic corruption.
- Eliminate fast-typing Vietnamese lockout: auto-unlock word buffer when evolving into valid syllables (e.g. "truyền") without requiring space or full-word deletion.
- Prevent premature English locking when auto_restore_english=false and improve mid-typing composition resilience across Wayland and X11.

* Fri Nov 20 2026 VNSnowKey Contributors <vnsnowkey@localhost> - 1.0.5-1
- Synchronize Wayland and X11 output pacing (default_delay_us = 1200), disable intrusive Space+Backspace browser autocompleteFix by default with v2->v3 migration, and harden X11/XWayland XKB application.

* Fri Nov 20 2026 VNSnowKey Contributors <vnsnowkey@localhost> - 1.0.4-1
- Always reset buffer on Enter/Tab/Esc/autocompleteFix, prevent per-app VI/EN leakage & focus epoch races, cancel mod-only hotkeys on wheel/side-buttons, resync on SYN_DROPPED, and tighten password dialog detection.

* Fri Nov 20 2026 VNSnowKey Contributors <vnsnowkey@localhost> - 1.0.3-1
- Fix CapsLock ASCII + Vietnamese case handling, focus password-caption false positives, per-app language leakage, X11 MappingNotify XKB guard, and per-device modifier tracking.

* Fri Nov 20 2026 VNSnowKey Contributors <vnsnowkey@localhost> - 1.0.1-1
- Fix X11 reboot & GNOME/KDE XKB overlay application, add live keymap verification, auto-fallback, and multi-distro uninstaller.

* Mon Nov 16 2026 VNSnowKey Contributors <vnsnowkey@localhost> - 1.0.0-1
- Rebranded project to VNSnowKey (GPL-3.0-or-later) with full multi-distro Wayland/X11, GNOME Shell 51/52, GameMode, and post-click buffer protection support.

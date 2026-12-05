/*
 * VNSnowKey - Vietnamese Input Method for Linux (Wayland & X11)
 * Copyright (C) 2026 VNSnowKey Contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "../config/config.hpp"
#include "../engine/session_processor.hpp"
#include "../focus/focus_tracker.hpp"
#include "../focus/game_mode_monitor.hpp"
#include "../input/evdev_capture.hpp"
#include "../ipc/sysd_client.hpp"
#include "../output/uinput_emitter.hpp"
#include <QDBusContext>
#include <QDBusServiceWatcher>
#include <QObject>
#include <QString>
#include <QTimer>
#include <string>

namespace vnsnowkey {

class DaemonServer : public QObject, protected QDBusContext {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.vnsnowkey.Daemon")

public:
    explicit DaemonServer(const std::string& configPath = "", bool noGrab = false, QObject* parent = nullptr);
    ~DaemonServer() override;

    bool start(std::string* errorMsg = nullptr);
    void stop();

    static std::string buildDiagnosticsReport(
        const UinputEmitter* emitter = nullptr,
        const EvdevCapture* capture = nullptr,
        const FocusTracker* focus = nullptr,
        bool waylandImConnected = false,
        const SysdStatusSnapshot* sysdSnapshot = nullptr,
        bool useSysd = false,
        bool sysdConnected = false);

public Q_SLOTS:
    bool Toggle();
    bool SetVietnamese(bool enabled);
    bool SetSafeMode(bool safe);
    bool PanicStop();
    bool ResumeFromPanic();
    QString GetStatusJson();
    QString GetStatus();
    bool ReloadConfig();
    bool SetInputMethod(const QString& imName);
    bool SetOutputCharset(const QString& charsetName);
    bool SetCharset(const QString& charsetName);
    bool ConvertClipboard(const QString& fromCharset, const QString& toCharset);
    bool ReapplyXkbOverlay();
    void NotifyWindowFocus(
        const QString& appClass,
        const QString& appName,
        const QString& caption,
        const QString& windowId);
    void NotifyDesktopCursorVisible(bool visible);
    void NotifyInputMethodState(bool active, bool bridgeAlive);
    void NotifyInputContext(bool hasContext, bool hasSelection, bool hasTextAfterCursor, bool isUrlBar);
    void NotifyGnomePanelTray(bool active);
    QString RunDiagnostics();
    void Quit();

Q_SIGNALS:
    void StateChanged(
        bool vietnameseEnabled,
        const QString& inputMethod,
        const QString& outputCharset,
        bool safeMode,
        const QString& activeApp);

private Q_SLOTS:
    void onKWinTextInputChanged();
    void onImBridgeServiceUnregistered(const QString& serviceName);
    void onGnomePanelTrayServiceUnregistered(const QString& serviceName);
    void onKeyboardHotplug();
    void onXkbMappingChanged();
    void onXkbWatchdogTimer();
    void onSysdReconnectTimer();
    void onPrepareForSleep(bool goingToSleep);

private:
    void handleIoLanguageToggled(bool newVie, uint64_t epoch, const std::string& appClassSnapshot);
    void handleIoPanicTriggered();
    bool tryConnectAndConfigureSysd();
    void pushConfigToIo(bool effectiveVie);
    void pushStateToIoAfterReconnect();
    SysdStatusSnapshot fetchIoStatusSnapshot() const;

    void emitStateChangedSignal();
    void showOsdNotification(const QString& text);
    void updateGameModeForFocus(const std::string& appClass, bool isPasswordDialog);
    bool queryKWinTextInputSupported() const;
    void verifyAndEnsureXkbOverlay(bool allowReload, bool notifyOnFailure);
    void runXkbWatchdogCheck(bool forceCheck);
    QString computeViInactiveReason(const SysdStatusSnapshot* snap = nullptr) const;

    std::string configPath_;
    bool noGrab_ = false;
    Config config_;
    bool effectiveVietnameseEnabled_ = true;
    uint64_t lastFocusCheckEpoch_ = 0;
    bamboo::SessionProcessor processor_;
    UinputEmitter emitter_;
    EvdevCapture capture_;
    bool useSysd_ = false;
    bool forceDirectIo_ = false;
    std::string explicitDevicesPacked_;
    mutable SysdClient sysdClient_;
    QTimer sysdReconnectTimer_;
    int cachedXkbFallbackMethod_ = -1;
    std::optional<bool> cachedCapsHint_;
    bool cachedInputHasContext_ = false;
    bool cachedInputHasSelection_ = false;
    bool cachedInputHasAfterCursor_ = false;
    bool cachedInputIsUrlBar_ = false;
    bool cachedGameChatActive_ = false;
    bool cachedGameSignalControlled_ = false;
    std::string cachedFocusAppClass_;
    bool cachedFocusIsPassword_ = false;
    FocusTracker focusTracker_;
    GameModeMonitor gameModeMonitor_;
    QDBusServiceWatcher imBridgeWatcher_;
    QDBusServiceWatcher gnomePanelTrayWatcher_;
    QTimer xkbWatchdogTimer_;
    QTimer xkbMappingDebounceTimer_;
    std::string lastVerifiedX11Display_;
    std::string lastFocusRawApp_;
    std::string lastFocusEffectiveApp_;
    uint64_t xkbAutoHealCount_ = 0;
    bool sysSleepConnected_ = false;
    bool gnomePanelTrayActive_ = false;
    bool overlayUpdatedOnStart_ = false;
    bool waylandCompositorReloaded_ = false;
    bool xkbOverlayVerified_ = true;
    bool xkbFailureNotified_ = false;
    std::string xkbDiagnosticNote_;
};

} // namespace vnsnowkey

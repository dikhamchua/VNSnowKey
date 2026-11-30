/*
 * VNSnowKey - Vietnamese Input Method for Linux (Wayland & X11)
 * Session-side IPC client connecting vnsnowkeyd to vnsnowkey-sysd
 * Copyright (C) 2026 VNSnowKey Contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "sysd_protocol.hpp"
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace vnsnowkey {

class SysdClient {
public:
    using LanguageToggleCb = std::function<void(bool newVie, uint64_t epoch, const std::string& appClassSnapshot)>;
    using VoidCb = std::function<void()>;
    using GameChatKeyCb = std::function<void(bool isExitKey)>;
    using ClipboardGetFn = std::function<std::string()>;
    using ClipboardSetFn = std::function<void(const std::string&)>;

    SysdClient();
    ~SysdClient();

    SysdClient(const SysdClient&) = delete;
    SysdClient& operator=(const SysdClient&) = delete;

    bool connectToDaemon(const std::string& socketPath = "");
    void disconnect();
    bool isConnected() const { return connected_.load(std::memory_order_acquire); }
    const std::string& socketPath() const { return socketPath_; }

    bool configure(bool noGrab, const std::string& explicitDevsPacked, const Config& cfg, bool effectiveVietnameseEnabled);
    bool setVietnamese(bool enabled, uint64_t* outEpoch = nullptr);
    bool setVietnameseFromFocus(
        bool enabled,
        uint64_t expectedEpoch,
        bool* outApplied = nullptr,
        uint64_t* outEpoch = nullptr,
        bool* outCurrentVie = nullptr);
    bool getLanguageState(uint64_t& outEpoch, bool& outCurrentVie);
    bool setSafeMode(bool safe);
    bool notifyFocusChanged(const std::string& appClass, bool isPasswordDialog);
    bool setInputContext(bool hasContext, bool hasSelection, bool hasTextAfterCursor, bool isUrlBar);
    bool setGameChatActive(bool chatActive, bool signalControlled);
    bool setXkbFallbackMethod(int methodOrMinusOne);
    bool setExternalCapsLockHint(std::optional<bool> lockOn);
    bool resyncAllModifiersFromKernel();
    bool queryStatus(SysdStatusSnapshot& outSnapshot);
    bool flushPendingOutput();

    void setOnLanguageToggled(LanguageToggleCb cb) { onLangToggled_ = std::move(cb); }
    void setOnPanicTriggered(VoidCb cb) { onPanic_ = std::move(cb); }
    void setOnGameChatKey(GameChatKeyCb cb) { onGameChatKey_ = std::move(cb); }
    void setOnKeyboardHotplug(VoidCb cb) { onKeyboardHotplug_ = std::move(cb); }
    void setOnDisconnected(VoidCb cb) { onDisconnected_ = std::move(cb); }
    void setClipboardHooks(ClipboardGetFn getFn, ClipboardSetFn setFn);

private:
    struct PendingReply {
        bool completed = false;
        bool ok = false;
        std::vector<uint8_t> body;
    };

    struct ClipboardJob {
        uint64_t seqId = 0;
        bool isSet = false;
        std::string text;
    };

    bool sendRequest(
        SysdMsgType type,
        const std::vector<uint8_t>& body,
        bool& outOk,
        std::vector<uint8_t>& outReplyBody,
        int timeoutMs = 2000);
    bool sendPacketLocked(SysdMsgType type, const std::vector<uint8_t>& payload);
    void readerLoop();
    void clipboardLoop();
    void enqueueClipboardJob(ClipboardJob job);

    std::string socketPath_;
    int sockFd_ = -1;
    std::atomic<bool> connected_{false};
    std::atomic<bool> stopping_{false};
    std::atomic<uint64_t> nextSeq_{1};

    std::mutex sendMutex_;
    std::mutex replyMutex_;
    std::condition_variable replyCv_;
    std::map<uint64_t, std::shared_ptr<PendingReply>> pendingReplies_;

    std::mutex clipMutex_;
    std::condition_variable clipCv_;
    std::deque<ClipboardJob> clipJobs_;
    std::thread readerThread_;
    std::thread clipThread_;

    LanguageToggleCb onLangToggled_;
    VoidCb onPanic_;
    GameChatKeyCb onGameChatKey_;
    VoidCb onKeyboardHotplug_;
    VoidCb onDisconnected_;
    ClipboardGetFn clipboardGetFn_;
    ClipboardSetFn clipboardSetFn_;
};

} // namespace vnsnowkey

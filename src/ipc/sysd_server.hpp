/*
 * VNSnowKey - Vietnamese Input Method for Linux (Wayland & X11)
 * Privileged System Input/Engine Server (vnsnowkey-sysd)
 * Copyright (C) 2026 VNSnowKey Contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "sysd_protocol.hpp"
#include "../config/config.hpp"
#include "../engine/session_processor.hpp"
#include "../input/evdev_capture.hpp"
#include "../output/uinput_emitter.hpp"
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <sys/types.h>
#include <thread>
#include <vector>

namespace vnsnowkey {

struct PeerAuthResult {
    bool authorized = false;
    uid_t uid = static_cast<uid_t>(-1);
    pid_t pid = -1;
    std::string exePath;
    std::string reason;
};

class SysdServer {
public:
    explicit SysdServer(const std::string& socketPath = "");
    ~SysdServer();

    SysdServer(const SysdServer&) = delete;
    SysdServer& operator=(const SysdServer&) = delete;

    // Bind socket, enter event loop (blocks until stop() or fatal error)
    bool bindAndListen(std::string* errorMsg = nullptr);
    int run();
    void stop();

    // Test hooks for deterministic E2E & security testing
    void setTestUinputFd(int fd) { testOutFd_ = fd; }
    void setTestInputPaths(std::vector<std::string> paths) { testInPaths_ = std::move(paths); }
    void setTestMode(bool enabled, uid_t allowedUid = static_cast<uid_t>(-1));
    const std::string& socketPath() const { return socketPath_; }

    // Evaluate SO_PEERCRED + logind active seat + binary path policy cleanly
    PeerAuthResult authenticatePeerFd(int fd) const;
    static bool isExecutableAllowed(const std::string& selfExe, const std::string& peerExe, bool isTestMode);

private:
    struct PendingClipboardWait {
        bool completed = false;
        bool ok = false;
        std::string text;
    };

    void handleNewConnection();
    void handleClientReadable();
    void disconnectClientLocked(const char* reason);
    void dispatchClientMessage(SysdMsgType type, const std::vector<uint8_t>& payload);
    bool sendPacketThreadSafe(SysdMsgType type, uint16_t flags, const std::vector<uint8_t>& payload);
    void sendReply(uint64_t seqId, bool ok, const std::vector<uint8_t>& body = {});
    void teardownInputSession();
    void cleanupSocketResources();
    bool isSeatStillAuthorizedForClient() const;

    std::string requestClipboardFromClient();
    void pushClipboardToClient(const std::string& text);

    std::string socketPath_;
    int listenFd_ = -1;
    int wakePipe_[2] = {-1, -1};

    std::atomic<bool> running_{false};
    std::atomic<bool> pendingPanicSafeMode_{false};
    bool testMode_ = false;
    uid_t testAllowedUid_ = static_cast<uid_t>(-1);
    int testOutFd_ = -1;
    std::vector<std::string> testInPaths_;

    int clientFd_ = -1;
    uid_t clientUid_ = static_cast<uid_t>(-1);
    pid_t clientPid_ = -1;
    bool sessionConfigured_ = false;
    bool sessionNoGrab_ = false;

    std::mutex sendMutex_;
    std::mutex clipMutex_;
    std::condition_variable clipCv_;
    std::atomic<uint64_t> nextClipSeq_{1};
    std::map<uint64_t, std::shared_ptr<PendingClipboardWait>> pendingClip_;
    std::thread flushThread_;

    bamboo::SessionProcessor processor_;
    UinputEmitter emitter_;
    EvdevCapture capture_;
    Config activeConfig_;
};

} // namespace vnsnowkey

/*
 * VNSnowKey - Vietnamese Input Method for Linux (Wayland & X11)
 * Privileged System Input/Engine Server (vnsnowkey-sysd)
 * Copyright (C) 2026 VNSnowKey Contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "sysd_server.hpp"
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <iostream>
#include <poll.h>
#include <signal.h>
#include <sstream>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <systemd/sd-daemon.h>
#include <systemd/sd-login.h>
#include <unistd.h>

namespace vnsnowkey {

namespace {

std::string stripDeletedSuffix(std::string s) {
    static constexpr const char* kDeleted = " (deleted)";
    const size_t kLen = std::strlen(kDeleted);
    if (s.size() > kLen && s.compare(s.size() - kLen, kLen, kDeleted) == 0) {
        s.resize(s.size() - kLen);
    }
    return s;
}

std::string readProcExe(pid_t pid, std::string* outErr = nullptr) {
    if (pid <= 0) return {};
    std::error_code ec;
    std::string target = std::filesystem::read_symlink(
        std::filesystem::path("/proc") / std::to_string(pid) / "exe", ec).string();
    if (ec) {
        if (outErr) *outErr = ec.message();
        return {};
    }
    return stripDeletedSuffix(std::move(target));
}

bool isLocalSeatUserSession(const char* sessId) {
    if (!sessId || !sessId[0]) return false;

    char* sessSeat = nullptr;
    bool hasPhysicalSeat = (::sd_session_get_seat(sessId, &sessSeat) >= 0 && sessSeat && sessSeat[0] != '\0');
    if (sessSeat) std::free(sessSeat);
    if (!hasPhysicalSeat) {
        return false; // Reject remote SSH / seatless background sessions
    }

    char* sessType = nullptr;
    if (::sd_session_get_type(sessId, &sessType) < 0 || !sessType) {
        return false;
    }
    std::string t(sessType);
    std::free(sessType);
    // Support Wayland, X11, Mir, plus TTY logins that launch startx/Hyprland/Sway on a physical seat
    if (t != "wayland" && t != "x11" && t != "mir" && t != "tty") {
        return false;
    }

    char* sessClass = nullptr;
    if (::sd_session_get_class(sessId, &sessClass) >= 0 && sessClass) {
        std::string cls(sessClass);
        std::free(sessClass);
        if (cls != "user") {
            return false;
        }
    }
    return true;
}

bool hasActiveGraphicalSeatForUid(uid_t uid) {
    // 1. Primary check: active session on seat0 must belong to this uid on a physical local user session
    char* activeSess = nullptr;
    uid_t seatUid = static_cast<uid_t>(-1);
    if (::sd_seat_get_active("seat0", &activeSess, &seatUid) >= 0 && activeSess) {
        if (seatUid == static_cast<uid_t>(-1)) {
            ::sd_session_get_uid(activeSess, &seatUid);
        }
        bool ok = isLocalSeatUserSession(activeSess);
        std::free(activeSess);
        return (seatUid == uid && ok);
    }

    // 2. Fallback for multi-seat compositors without seat0 active pointer:
    // require at least one active physical-seat user session owned by this uid.
    char** sessions = nullptr;
    int count = ::sd_uid_get_sessions(uid, 1 /*require_active*/, &sessions);
    bool found = false;
    if (count > 0 && sessions) {
        for (int i = 0; i < count; ++i) {
            if (isLocalSeatUserSession(sessions[i])) {
                found = true;
            }
            std::free(sessions[i]);
        }
        std::free(sessions);
    }
    return found;
}

} // namespace

SysdServer::SysdServer(const std::string& socketPath)
    : socketPath_(socketPath.empty() ? resolveSysdSocketPath() : socketPath),
      capture_(processor_, emitter_) {
    if (socketPath_ != kSysdDefaultSocketPath && std::getenv("VNSNOWKEY_SYSD_TEST_MODE") != nullptr) {
        testMode_ = true;
        testAllowedUid_ = ::geteuid();
    }

    emitter_.setClipboardHooks(
        [this]() { return requestClipboardFromClient(); },
        [this](const std::string& txt) { pushClipboardToClient(txt); });

    capture_.setOnLanguageToggled([this](bool newVie, const std::string& appClassSnapshot) {
        SysdByteWriter w;
        w.writeU64(0);
        w.writeBool(newVie);
        w.writeU64(capture_.langToggleEpoch());
        w.writeString(appClassSnapshot);
        sendPacketThreadSafe(SysdMsgType::S2C_EventLanguageToggled, 0, w.data());
    });

    capture_.setOnPanicTriggered([this]() {
        pendingPanicSafeMode_.store(true, std::memory_order_release);
        if (wakePipe_[1] >= 0) {
            char b = 1;
            ssize_t u = ::write(wakePipe_[1], &b, 1);
            (void)u;
        }
        SysdByteWriter w;
        w.writeU64(0);
        sendPacketThreadSafe(SysdMsgType::S2C_EventPanicTriggered, 0, w.data());
    });

    capture_.setOnGameChatKey([this](bool isExitKey) {
        SysdByteWriter w;
        w.writeU64(0);
        w.writeBool(isExitKey);
        sendPacketThreadSafe(SysdMsgType::S2C_EventGameChatKey, 0, w.data());
    });

    capture_.setOnKeyboardHotplug([this]() {
        SysdByteWriter w;
        w.writeU64(0);
        sendPacketThreadSafe(SysdMsgType::S2C_EventKeyboardHotplug, 0, w.data());
    });
}

SysdServer::~SysdServer() {
    stop();
    cleanupSocketResources();
}

void SysdServer::setTestMode(bool enabled, uid_t allowedUid) {
    testMode_ = enabled;
    testAllowedUid_ = (allowedUid == static_cast<uid_t>(-1)) ? ::geteuid() : allowedUid;
}

bool SysdServer::isExecutableAllowed(const std::string& selfExe, const std::string& peerExe, bool isTestMode) {
    if (peerExe.empty()) {
        return false;
    }
    const std::filesystem::path peerPath(peerExe);
    const std::string base = peerPath.filename().string();
    if (isTestMode) {
        // In test harness mode, allow vnsnowkeyd or unit test binaries running under the same build owner UID
        return (base == "vnsnowkeyd" || base.rfind("test_", 0) == 0);
    }
    if (base != "vnsnowkeyd") {
        return false;
    }
    // If vnsnowkey-sysd is installed cleanly under /usr/bin or /usr/local/bin, restrict controller binary
    // to official system binary locations so an unprivileged binary in ~/Downloads/vnsnowkeyd cannot impersonate it.
    if (selfExe == "/usr/bin/vnsnowkey-sysd" || selfExe == "/usr/local/bin/vnsnowkey-sysd") {
        return (peerExe == "/usr/bin/vnsnowkeyd" || peerExe == "/usr/local/bin/vnsnowkeyd");
    }
    return true;
}

PeerAuthResult SysdServer::authenticatePeerFd(int fd) const {
    PeerAuthResult res;
    struct ucred cred{};
    socklen_t len = sizeof(cred);
    if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0 || len != sizeof(cred)) {
        res.reason = "SO_PEERCRED failed";
        return res;
    }
    res.uid = cred.uid;
    res.pid = cred.pid;
    if (cred.pid <= 0) {
        res.reason = "Invalid peer PID";
        return res;
    }

    if (testMode_) {
        if (cred.uid != testAllowedUid_) {
            res.reason = "Unauthorized UID in test mode";
            return res;
        }
        res.exePath = readProcExe(cred.pid);
        const std::string selfExe = readProcExe(::getpid());
        if (!isExecutableAllowed(selfExe, res.exePath, true)) {
            res.reason = "Disallowed executable in test mode: " + res.exePath;
            return res;
        }
        res.authorized = true;
        return res;
    }

    if (cred.uid < 1000) {
        res.reason = "Rejected non-login UID";
        return res;
    }

    uid_t ownerUid = static_cast<uid_t>(-1);
    if (::sd_pid_get_owner_uid(cred.pid, &ownerUid) == 0 && ownerUid != cred.uid) {
        res.reason = "Peer PID owner UID mismatch";
        return res;
    }

    if (!hasActiveGraphicalSeatForUid(cred.uid)) {
        res.reason = "Peer UID does not own active graphical seat";
        return res;
    }

    std::string peerErr;
    res.exePath = readProcExe(cred.pid, &peerErr);
    const std::string selfExe = readProcExe(::getpid());
    if (!isExecutableAllowed(selfExe, res.exePath, false)) {
        res.reason = "Disallowed peer executable: " + (res.exePath.empty() ? ("<unreadable: " + peerErr + ">") : res.exePath);
        return res;
    }

    res.authorized = true;
    return res;
}

bool SysdServer::bindAndListen(std::string* errorMsg) {
    if (listenFd_ >= 0) {
        return true;
    }

    if (::pipe2(wakePipe_, O_NONBLOCK | O_CLOEXEC) != 0) {
        if (errorMsg) *errorMsg = std::string("pipe2 failed: ") + std::strerror(errno);
        return false;
    }

    std::error_code ec;
    std::filesystem::path sockPath(socketPath_);
    if (sockPath.has_parent_path()) {
        std::filesystem::create_directories(sockPath.parent_path(), ec);
    }
    std::filesystem::remove(sockPath, ec);

    int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        if (errorMsg) *errorMsg = std::string("socket(AF_UNIX) failed: ") + std::strerror(errno);
        return false;
    }

    struct sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (socketPath_.size() >= sizeof(addr.sun_path)) {
        if (errorMsg) *errorMsg = "Socket path too long: " + socketPath_;
        ::close(fd);
        return false;
    }
    std::snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", socketPath_.c_str());

    if (::bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0) {
        if (errorMsg) *errorMsg = std::string("bind(") + socketPath_ + ") failed: " + std::strerror(errno);
        ::close(fd);
        return false;
    }

    // Socket mode 0666 permits local users to attempt connect(), while SO_PEERCRED + systemd-logind + /proc/<pid>/exe
    // strictly reject any peer except the single active graphical session's vnsnowkeyd.
    if (::chmod(socketPath_.c_str(), testMode_ ? 0600 : 0666) != 0) {
        if (errorMsg) *errorMsg = std::string("chmod(") + socketPath_ + ") failed: " + std::strerror(errno);
        ::close(fd);
        return false;
    }

    if (::listen(fd, 8) != 0) {
        if (errorMsg) *errorMsg = std::string("listen failed: ") + std::strerror(errno);
        ::close(fd);
        return false;
    }

    listenFd_ = fd;
    return true;
}

int SysdServer::run() {
    if (listenFd_ < 0 && !bindAndListen(nullptr)) {
        return 1;
    }

    running_.store(true, std::memory_order_release);
    ::sd_notify(0, "READY=1");

    auto lastSeatCheck = std::chrono::steady_clock::now();

    while (running_.load(std::memory_order_acquire)) {
        struct pollfd fds[3]{};
        int nfds = 0;
        fds[nfds].fd = listenFd_;
        fds[nfds].events = POLLIN;
        ++nfds;

        fds[nfds].fd = wakePipe_[0];
        fds[nfds].events = POLLIN;
        ++nfds;

        const int clientSlot = nfds;
        if (clientFd_ >= 0) {
            fds[nfds].fd = clientFd_;
            fds[nfds].events = POLLIN;
            ++nfds;
        }

        int rc = ::poll(fds, static_cast<nfds_t>(nfds), 500);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }

        if (fds[1].revents & POLLIN) {
            char drain[64];
            while (::read(wakePipe_[0], drain, sizeof(drain)) > 0) {}
        }

        if (pendingPanicSafeMode_.exchange(false, std::memory_order_acq_rel)) {
            capture_.enterSafeMode();
        }

        // Process existing client disconnect/messages BEFORE accepting new connections so a clean
        // disconnect immediately frees the exclusive controller slot for a reconnecting client.
        if (clientFd_ >= 0 && clientSlot < nfds) {
            if (fds[clientSlot].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                disconnectClientLocked("peer hung up");
            } else if (fds[clientSlot].revents & POLLIN) {
                handleClientReadable();
            }
        }

        if (fds[0].revents & POLLIN) {
            handleNewConnection();
        }

        if (!testMode_ && clientFd_ >= 0) {
            auto now = std::chrono::steady_clock::now();
            if (std::chrono::duration_cast<std::chrono::milliseconds>(now - lastSeatCheck).count() >= 1000) {
                lastSeatCheck = now;
                if (!isSeatStillAuthorizedForClient()) {
                    disconnectClientLocked("active graphical seat switched away from controller UID");
                }
            }
        }
    }

    cleanupSocketResources();
    return 0;
}

void SysdServer::stop() {
    running_.store(false, std::memory_order_release);
    if (wakePipe_[1] >= 0) {
        char b = 1;
        ssize_t u = ::write(wakePipe_[1], &b, 1);
        (void)u;
    }
}

void SysdServer::cleanupSocketResources() {
    {
        std::lock_guard<std::mutex> lk(clipMutex_);
        for (auto& [id, st] : pendingClip_) {
            st->completed = true;
            st->ok = false;
        }
        clipCv_.notify_all();
    }

    teardownInputSession();
    if (flushThread_.joinable()) {
        flushThread_.join();
    }

    {
        std::lock_guard<std::mutex> lk(sendMutex_);
        if (clientFd_ >= 0) {
            ::close(clientFd_);
            clientFd_ = -1;
        }
    }
    if (listenFd_ >= 0) {
        ::close(listenFd_);
        listenFd_ = -1;
        std::error_code ec;
        std::filesystem::remove(socketPath_, ec);
    }
    if (wakePipe_[0] >= 0) {
        ::close(wakePipe_[0]);
        wakePipe_[0] = -1;
    }
    if (wakePipe_[1] >= 0) {
        ::close(wakePipe_[1]);
        wakePipe_[1] = -1;
    }
}

void SysdServer::handleNewConnection() {
    while (true) {
        int newFd = ::accept4(listenFd_, nullptr, nullptr, SOCK_CLOEXEC);
        if (newFd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            if (errno == EINTR) continue;
            break;
        }

        PeerAuthResult auth = authenticatePeerFd(newFd);
        if (!auth.authorized) {
            if (!testMode_) {
                std::cerr << "[vnsnowkey-sysd] Rejected peer pid=" << auth.pid
                          << " uid=" << auth.uid << ": " << auth.reason << "\n";
            }
            ::close(newFd);
            continue;
        }

        if (clientFd_ >= 0) {
            // Check if existing controller process is still alive; only allow 1 exclusive active controller
            if (clientPid_ > 0 && ::kill(clientPid_, 0) == 0) {
                if (!testMode_) {
                    std::cerr << "[vnsnowkey-sysd] Rejected secondary peer pid=" << auth.pid
                              << " (active controller pid=" << clientPid_ << ")\n";
                }
                ::close(newFd);
                continue;
            }
            disconnectClientLocked("replacing dead controller");
        }

        if (!testMode_) {
            std::cerr << "[vnsnowkey-sysd] Accepted controller pid=" << auth.pid
                      << " uid=" << auth.uid << " exe=" << auth.exePath << "\n";
        }
        clientFd_ = newFd;
        clientUid_ = auth.uid;
        clientPid_ = auth.pid;
        sessionConfigured_ = false;
    }
}

void SysdServer::handleClientReadable() {
    SysdMsgType type{};
    uint16_t flags = 0;
    std::vector<uint8_t> payload;
    if (!sysdRecvPacket(clientFd_, type, flags, payload)) {
        disconnectClientLocked("client recv failed");
        return;
    }
    (void)flags;
    dispatchClientMessage(type, payload);
}

void SysdServer::disconnectClientLocked(const char* /*reason*/) {
    {
        std::lock_guard<std::mutex> lk(clipMutex_);
        for (auto& [id, st] : pendingClip_) {
            st->completed = true;
            st->ok = false;
        }
        clipCv_.notify_all();
    }
    {
        std::lock_guard<std::mutex> lk(sendMutex_);
        if (clientFd_ >= 0) {
            ::close(clientFd_);
            clientFd_ = -1;
        }
    }
    clientUid_ = static_cast<uid_t>(-1);
    clientPid_ = -1;
    sessionConfigured_ = false;
    teardownInputSession();
}

void SysdServer::teardownInputSession() {
    capture_.stop();
    if (flushThread_.joinable()) {
        flushThread_.join();
    }
    emitter_.shutdown();
    processor_.reset();
}

bool SysdServer::isSeatStillAuthorizedForClient() const {
    if (clientFd_ < 0 || clientUid_ == static_cast<uid_t>(-1)) {
        return false;
    }
    if (clientPid_ > 0 && ::kill(clientPid_, 0) != 0 && errno == ESRCH) {
        return false;
    }
    return hasActiveGraphicalSeatForUid(clientUid_);
}

bool SysdServer::sendPacketThreadSafe(SysdMsgType type, uint16_t flags, const std::vector<uint8_t>& payload) {
    std::lock_guard<std::mutex> lk(sendMutex_);
    if (clientFd_ < 0) return false;
    return sysdSendPacket(clientFd_, type, flags, payload);
}

void SysdServer::sendReply(uint64_t seqId, bool ok, const std::vector<uint8_t>& body) {
    SysdByteWriter w;
    w.writeU64(seqId);
    w.writeBool(ok);
    std::vector<uint8_t> full = w.take();
    if (!body.empty()) {
        full.insert(full.end(), body.begin(), body.end());
    }
    sendPacketThreadSafe(SysdMsgType::S2C_Reply, 0, full);
}

void SysdServer::dispatchClientMessage(SysdMsgType type, const std::vector<uint8_t>& payload) {
    SysdByteReader r(payload.data(), payload.size());
    uint64_t seqId = 0;
    if (!r.readU64(seqId)) {
        disconnectClientLocked("truncated message");
        return;
    }

    switch (type) {
        case SysdMsgType::C2S_Configure: {
            bool noGrab = false;
            std::string explicitDevsPacked;
            Config cfg;
            bool effectiveVie = true;
            if (!r.readBool(noGrab) ||
                !r.readString(explicitDevsPacked, 8192) ||
                !r.readConfig(cfg) ||
                !r.readBool(effectiveVie)) {
                sendReply(seqId, false);
                return;
            }
            activeConfig_ = std::move(cfg);
            sessionNoGrab_ = noGrab;

            processor_.setOptions(activeConfig_.toSessionOptions());
            processor_.macroTable().setMacros(activeConfig_.macros);
            Config effCfg = activeConfig_;
            effCfg.vietnameseEnabled = effectiveVie;
            capture_.updateConfig(effCfg);
            capture_.setVietnameseEnabled(effectiveVie);
            if (activeConfig_.safeMode) {
                capture_.enterSafeMode();
            } else {
                capture_.exitSafeMode();
            }

            auto buildExplicitInputPaths = [&]() {
                std::vector<std::string> res;
                for (const auto& p : testInPaths_) {
                    if (p.rfind("fd:", 0) == 0) {
                        try {
                            int srcFd = std::stoi(p.substr(3));
                            int dupFd = ::dup(srcFd);
                            if (dupFd >= 0) res.push_back("fd:" + std::to_string(dupFd));
                        } catch (...) {}
                    } else {
                        res.push_back(p);
                    }
                }
                if (res.empty() && !explicitDevsPacked.empty()) {
                    std::stringstream ss(explicitDevsPacked);
                    std::string item;
                    while (std::getline(ss, item, ':')) {
                        if (!item.empty()) res.push_back(item);
                    }
                }
                return res;
            };

            if (!sessionConfigured_) {
                if (testOutFd_ >= 0) {
                    int dupOut = ::dup(testOutFd_);
                    emitter_.initializeWithFd(dupOut >= 0 ? dupOut : testOutFd_);
                } else {
                    emitter_.initialize();
                }
                if (!sessionNoGrab_ && emitter_.isInitialized()) {
                    capture_.start(buildExplicitInputPaths());
                }
                sessionConfigured_ = true;
            } else {
                if (sessionNoGrab_ && capture_.isRunning()) {
                    capture_.stop();
                } else if (!sessionNoGrab_ && !capture_.isRunning() && emitter_.isInitialized()) {
                    capture_.start(buildExplicitInputPaths());
                }
            }

            sendReply(seqId, emitter_.isInitialized());
            break;
        }

        case SysdMsgType::C2S_SetVietnamese: {
            bool enabled = true;
            if (!r.readBool(enabled)) {
                sendReply(seqId, false);
                return;
            }
            capture_.setVietnameseEnabled(enabled);
            SysdByteWriter body;
            body.writeU64(capture_.langToggleEpoch());
            sendReply(seqId, true, body.data());
            break;
        }

        case SysdMsgType::C2S_SetVietnameseFromFocus: {
            bool enabled = true;
            uint64_t expectedEpoch = 0;
            if (!r.readBool(enabled) || !r.readU64(expectedEpoch)) {
                sendReply(seqId, false);
                return;
            }
            bool applied = capture_.setVietnameseEnabledFromFocus(enabled, expectedEpoch);
            SysdByteWriter body;
            body.writeBool(applied);
            body.writeU64(capture_.langToggleEpoch());
            body.writeBool(capture_.vietnameseEnabled());
            sendReply(seqId, true, body.data());
            break;
        }

        case SysdMsgType::C2S_GetLanguageState: {
            SysdByteWriter body;
            body.writeU64(capture_.langToggleEpoch());
            body.writeBool(capture_.vietnameseEnabled());
            sendReply(seqId, true, body.data());
            break;
        }

        case SysdMsgType::C2S_SetSafeMode: {
            bool safe = false;
            if (!r.readBool(safe)) {
                sendReply(seqId, false);
                return;
            }
            if (safe) {
                capture_.enterSafeMode();
            } else {
                capture_.exitSafeMode();
            }
            sendReply(seqId, true);
            break;
        }

        case SysdMsgType::C2S_FocusChanged: {
            std::string appClass;
            bool isPasswordDialog = false;
            if (!r.readString(appClass, 512) || !r.readBool(isPasswordDialog)) {
                sendReply(seqId, false);
                return;
            }
            capture_.notifyFocusChanged(appClass, isPasswordDialog);
            sendReply(seqId, true);
            break;
        }

        case SysdMsgType::C2S_InputContext: {
            bool hasCtx = false, hasSel = false, hasAfter = false, isUrl = false;
            if (!r.readBool(hasCtx) || !r.readBool(hasSel) || !r.readBool(hasAfter) || !r.readBool(isUrl)) {
                sendReply(seqId, false);
                return;
            }
            capture_.setInputContext(hasCtx, hasSel, hasAfter, isUrl);
            sendReply(seqId, true);
            break;
        }

        case SysdMsgType::C2S_GameChatActive: {
            bool chatActive = false, signalControlled = false;
            if (!r.readBool(chatActive) || !r.readBool(signalControlled)) {
                sendReply(seqId, false);
                return;
            }
            capture_.setGameChatActive(chatActive, signalControlled);
            sendReply(seqId, true);
            break;
        }

        case SysdMsgType::C2S_SetXkbFallbackMethod: {
            int32_t method = -1;
            if (!r.readI32(method)) {
                sendReply(seqId, false);
                return;
            }
            capture_.setXkbFallbackMethod(method);
            sendReply(seqId, true);
            break;
        }

        case SysdMsgType::C2S_SetExternalCapsLockHint: {
            bool hasVal = false, lockOn = false;
            if (!r.readBool(hasVal) || !r.readBool(lockOn)) {
                sendReply(seqId, false);
                return;
            }
            capture_.setExternalCapsLockHint(hasVal ? std::optional<bool>(lockOn) : std::nullopt);
            sendReply(seqId, true);
            break;
        }

        case SysdMsgType::C2S_ResyncModifiers: {
            capture_.resyncAllModifiersFromKernel();
            sendReply(seqId, true);
            break;
        }

        case SysdMsgType::C2S_QueryStatus: {
            SysdStatusSnapshot st;
            st.uinputInitialized = emitter_.isInitialized();
            st.captureRunning = capture_.isRunning();
            st.safeMode = capture_.isInSafeMode();
            st.vietnameseEnabled = capture_.vietnameseEnabled();
            st.gameChatActive = capture_.isGameChatActive();
            st.xkbFallbackMethod = capture_.xkbFallbackMethod();
            st.langToggleEpoch = capture_.langToggleEpoch();
            st.stuckModRecoveries = capture_.stuckModRecoveries();
            st.synDropRecoveries = capture_.synDropRecoveries();
            st.stats = processor_.stats();
            for (const auto& d : capture_.getMonitoredDevices()) {
                SysdDeviceSummary s;
                s.path = d.path;
                s.name = d.name;
                s.isKeyboard = d.isKeyboard;
                s.isMouse = d.isMouse;
                s.isGrabbed = d.isGrabbed;
                st.devices.push_back(std::move(s));
            }
            SysdByteWriter body;
            body.writeStatusSnapshot(st);
            sendReply(seqId, true, body.data());
            break;
        }

        case SysdMsgType::C2S_FlushOutput: {
            if (flushThread_.joinable()) {
                flushThread_.join();
            }
            flushThread_ = std::thread([this, seqId]() {
                capture_.flushPendingOutput();
                sendReply(seqId, true);
            });
            break;
        }

        case SysdMsgType::C2S_ClipboardReply: {
            bool ok = false;
            std::string text;
            if (!r.readBool(ok) || !r.readString(text, 262144)) {
                return;
            }
            std::lock_guard<std::mutex> lk(clipMutex_);
            auto it = pendingClip_.find(seqId);
            if (it != pendingClip_.end()) {
                it->second->ok = ok;
                it->second->text = std::move(text);
                it->second->completed = true;
                clipCv_.notify_all();
            }
            break;
        }

        default:
            sendReply(seqId, false);
            break;
    }
}

std::string SysdServer::requestClipboardFromClient() {
    const uint64_t seq = nextClipSeq_.fetch_add(1, std::memory_order_relaxed);
    auto wait = std::make_shared<PendingClipboardWait>();
    {
        std::lock_guard<std::mutex> lk(clipMutex_);
        pendingClip_[seq] = wait;
    }

    SysdByteWriter w;
    w.writeU64(seq);
    if (!sendPacketThreadSafe(SysdMsgType::S2C_ClipboardGetReq, 0, w.data())) {
        std::lock_guard<std::mutex> lk(clipMutex_);
        pendingClip_.erase(seq);
        return {};
    }

    std::unique_lock<std::mutex> lk(clipMutex_);
    clipCv_.wait_for(lk, std::chrono::milliseconds(600), [&]() {
        return wait->completed || !running_.load(std::memory_order_acquire);
    });
    std::string out = wait->ok ? wait->text : std::string{};
    pendingClip_.erase(seq);
    return out;
}

void SysdServer::pushClipboardToClient(const std::string& text) {
    const uint64_t seq = nextClipSeq_.fetch_add(1, std::memory_order_relaxed);
    auto wait = std::make_shared<PendingClipboardWait>();
    {
        std::lock_guard<std::mutex> lk(clipMutex_);
        pendingClip_[seq] = wait;
    }

    SysdByteWriter w;
    w.writeU64(seq);
    w.writeString(text);
    if (!sendPacketThreadSafe(SysdMsgType::S2C_ClipboardSetReq, 0, w.data())) {
        std::lock_guard<std::mutex> lk(clipMutex_);
        pendingClip_.erase(seq);
        return;
    }

    std::unique_lock<std::mutex> lk(clipMutex_);
    clipCv_.wait_for(lk, std::chrono::milliseconds(600), [&]() {
        return wait->completed || !running_.load(std::memory_order_acquire);
    });
    pendingClip_.erase(seq);
}

} // namespace vnsnowkey

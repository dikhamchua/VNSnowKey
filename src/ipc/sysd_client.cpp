/*
 * VNSnowKey - Vietnamese Input Method for Linux (Wayland & X11)
 * Session-side IPC client implementation
 * Copyright (C) 2026 VNSnowKey Contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "sysd_client.hpp"
#include "../output/uinput_emitter.hpp"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace vnsnowkey {

SysdClient::SysdClient()
    : clipboardGetFn_([]() {
          std::string val;
          UinputEmitter::readSystemClipboard(val);
          return val;
      }),
      clipboardSetFn_([](const std::string& text) {
          (void)UinputEmitter::writeSystemClipboard(text);
      }) {}

SysdClient::~SysdClient() {
    disconnect();
}

void SysdClient::setClipboardHooks(ClipboardGetFn getFn, ClipboardSetFn setFn) {
    std::lock_guard<std::mutex> lk(clipMutex_);
    if (getFn) clipboardGetFn_ = std::move(getFn);
    if (setFn) clipboardSetFn_ = std::move(setFn);
}

bool SysdClient::connectToDaemon(const std::string& socketPath) {
    disconnect();

    socketPath_ = socketPath.empty() ? resolveSysdSocketPath() : socketPath;
    if (socketPath_.size() >= sizeof(sockaddr_un{}.sun_path)) {
        return false;
    }

    int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return false;
    }

    struct sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", socketPath_.c_str());

    if (::connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return false;
    }

    sockFd_ = fd;
    stopping_.store(false, std::memory_order_release);
    connected_.store(true, std::memory_order_release);
    clipThread_ = std::thread(&SysdClient::clipboardLoop, this);
    readerThread_ = std::thread(&SysdClient::readerLoop, this);
    return true;
}

void SysdClient::disconnect() {
    stopping_.store(true, std::memory_order_release);
    connected_.store(false, std::memory_order_release);

    {
        std::lock_guard<std::mutex> lk(sendMutex_);
        if (sockFd_ >= 0) {
            ::shutdown(sockFd_, SHUT_RDWR);
        }
    }

    {
        std::lock_guard<std::mutex> lk(replyMutex_);
        for (auto& [id, p] : pendingReplies_) {
            p->completed = true;
            p->ok = false;
        }
        replyCv_.notify_all();
    }

    clipCv_.notify_all();

    if (readerThread_.joinable()) {
        readerThread_.join();
    }
    if (clipThread_.joinable()) {
        clipThread_.join();
    }

    {
        std::lock_guard<std::mutex> lk(sendMutex_);
        if (sockFd_ >= 0) {
            ::close(sockFd_);
            sockFd_ = -1;
        }
    }
    {
        std::lock_guard<std::mutex> lk(clipMutex_);
        clipJobs_.clear();
    }
}

bool SysdClient::sendPacketLocked(SysdMsgType type, const std::vector<uint8_t>& payload) {
    if (sockFd_ < 0) return false;
    return sysdSendPacket(sockFd_, type, 0, payload);
}

bool SysdClient::sendRequest(
    SysdMsgType type,
    const std::vector<uint8_t>& body,
    bool& outOk,
    std::vector<uint8_t>& outReplyBody,
    int timeoutMs) {
    outOk = false;
    outReplyBody.clear();
    if (!connected_.load(std::memory_order_acquire)) {
        return false;
    }

    const uint64_t seq = nextSeq_.fetch_add(1, std::memory_order_relaxed);
    auto wait = std::make_shared<PendingReply>();
    {
        std::lock_guard<std::mutex> lk(replyMutex_);
        pendingReplies_[seq] = wait;
    }

    SysdByteWriter w;
    w.writeU64(seq);
    std::vector<uint8_t> pkt = w.take();
    if (!body.empty()) {
        pkt.insert(pkt.end(), body.begin(), body.end());
    }

    {
        std::lock_guard<std::mutex> lk(sendMutex_);
        if (!sendPacketLocked(type, pkt)) {
            std::lock_guard<std::mutex> rlk(replyMutex_);
            pendingReplies_.erase(seq);
            return false;
        }
    }

    std::unique_lock<std::mutex> lk(replyMutex_);
    bool woke = replyCv_.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&]() {
        return wait->completed || stopping_.load(std::memory_order_acquire) || !connected_.load(std::memory_order_acquire);
    });
    if (!woke || !wait->completed) {
        pendingReplies_.erase(seq);
        return false;
    }
    outOk = wait->ok;
    outReplyBody = std::move(wait->body);
    pendingReplies_.erase(seq);
    return true;
}

void SysdClient::enqueueClipboardJob(ClipboardJob job) {
    {
        std::lock_guard<std::mutex> lk(clipMutex_);
        clipJobs_.push_back(std::move(job));
    }
    clipCv_.notify_one();
}

void SysdClient::clipboardLoop() {
    while (!stopping_.load(std::memory_order_acquire)) {
        ClipboardJob job;
        ClipboardGetFn getFn;
        ClipboardSetFn setFn;
        {
            std::unique_lock<std::mutex> lk(clipMutex_);
            clipCv_.wait(lk, [&]() {
                return stopping_.load(std::memory_order_acquire) || !clipJobs_.empty();
            });
            if (stopping_.load(std::memory_order_acquire)) {
                break;
            }
            job = std::move(clipJobs_.front());
            clipJobs_.pop_front();
            getFn = clipboardGetFn_;
            setFn = clipboardSetFn_;
        }

        std::string resText;
        bool ok = true;
        if (job.isSet) {
            if (setFn) {
                setFn(job.text);
            } else {
                ok = false;
            }
        } else {
            if (getFn) {
                resText = getFn();
            } else {
                ok = false;
            }
        }

        SysdByteWriter w;
        w.writeU64(job.seqId);
        w.writeBool(ok);
        w.writeString(resText);
        std::lock_guard<std::mutex> lk(sendMutex_);
        sendPacketLocked(SysdMsgType::C2S_ClipboardReply, w.data());
    }
}

void SysdClient::readerLoop() {
    while (!stopping_.load(std::memory_order_acquire)) {
        SysdMsgType type{};
        uint16_t flags = 0;
        std::vector<uint8_t> payload;
        if (!sysdRecvPacket(sockFd_, type, flags, payload)) {
            break;
        }
        (void)flags;

        SysdByteReader r(payload.data(), payload.size());
        uint64_t seqId = 0;
        if (!r.readU64(seqId)) {
            break;
        }

        switch (type) {
            case SysdMsgType::S2C_Reply: {
                bool ok = false;
                if (!r.readBool(ok)) break;
                std::vector<uint8_t> body;
                if (r.remaining() > 0) {
                    const size_t used = payload.size() - r.remaining();
                    body.assign(payload.begin() + static_cast<std::ptrdiff_t>(used), payload.end());
                }
                std::lock_guard<std::mutex> lk(replyMutex_);
                auto it = pendingReplies_.find(seqId);
                if (it != pendingReplies_.end()) {
                    it->second->ok = ok;
                    it->second->body = std::move(body);
                    it->second->completed = true;
                    replyCv_.notify_all();
                }
                break;
            }

            case SysdMsgType::S2C_EventLanguageToggled: {
                bool newVie = true;
                uint64_t epoch = 0;
                std::string appCls;
                if (r.readBool(newVie) && r.readU64(epoch) && r.readString(appCls, 512)) {
                    if (onLangToggled_) {
                        onLangToggled_(newVie, epoch, appCls);
                    }
                }
                break;
            }

            case SysdMsgType::S2C_EventPanicTriggered: {
                if (onPanic_) {
                    onPanic_();
                }
                break;
            }

            case SysdMsgType::S2C_EventGameChatKey: {
                bool isExitKey = false;
                if (r.readBool(isExitKey) && onGameChatKey_) {
                    onGameChatKey_(isExitKey);
                }
                break;
            }

            case SysdMsgType::S2C_EventKeyboardHotplug: {
                if (onKeyboardHotplug_) {
                    onKeyboardHotplug_();
                }
                break;
            }

            case SysdMsgType::S2C_ClipboardGetReq: {
                ClipboardJob job;
                job.seqId = seqId;
                job.isSet = false;
                enqueueClipboardJob(std::move(job));
                break;
            }

            case SysdMsgType::S2C_ClipboardSetReq: {
                std::string text;
                if (r.readString(text, 262144)) {
                    ClipboardJob job;
                    job.seqId = seqId;
                    job.isSet = true;
                    job.text = std::move(text);
                    enqueueClipboardJob(std::move(job));
                }
                break;
            }

            default:
                break;
        }
    }

    connected_.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(replyMutex_);
        for (auto& [id, p] : pendingReplies_) {
            p->completed = true;
            p->ok = false;
        }
        replyCv_.notify_all();
    }
    if (!stopping_.load(std::memory_order_acquire) && onDisconnected_) {
        onDisconnected_();
    }
}

bool SysdClient::configure(
    bool noGrab,
    const std::string& explicitDevsPacked,
    const Config& cfg,
    bool effectiveVietnameseEnabled) {
    SysdByteWriter w;
    w.writeBool(noGrab);
    w.writeString(explicitDevsPacked);
    w.writeConfig(cfg);
    w.writeBool(effectiveVietnameseEnabled);
    bool ok = false;
    std::vector<uint8_t> reply;
    return sendRequest(SysdMsgType::C2S_Configure, w.data(), ok, reply, 6000) && ok;
}

bool SysdClient::setVietnamese(bool enabled, uint64_t* outEpoch) {
    SysdByteWriter w;
    w.writeBool(enabled);
    bool ok = false;
    std::vector<uint8_t> reply;
    if (!sendRequest(SysdMsgType::C2S_SetVietnamese, w.data(), ok, reply) || !ok) {
        return false;
    }
    if (outEpoch && !reply.empty()) {
        SysdByteReader r(reply.data(), reply.size());
        r.readU64(*outEpoch);
    }
    return true;
}

bool SysdClient::setVietnameseFromFocus(
    bool enabled,
    uint64_t expectedEpoch,
    bool* outApplied,
    uint64_t* outEpoch,
    bool* outCurrentVie) {
    SysdByteWriter w;
    w.writeBool(enabled);
    w.writeU64(expectedEpoch);
    bool ok = false;
    std::vector<uint8_t> reply;
    if (!sendRequest(SysdMsgType::C2S_SetVietnameseFromFocus, w.data(), ok, reply) || !ok) {
        return false;
    }
    SysdByteReader r(reply.data(), reply.size());
    bool applied = false;
    uint64_t epoch = 0;
    bool vie = true;
    if (!r.readBool(applied) || !r.readU64(epoch) || !r.readBool(vie)) {
        return false;
    }
    if (outApplied) *outApplied = applied;
    if (outEpoch) *outEpoch = epoch;
    if (outCurrentVie) *outCurrentVie = vie;
    return true;
}

bool SysdClient::getLanguageState(uint64_t& outEpoch, bool& outCurrentVie) {
    bool ok = false;
    std::vector<uint8_t> reply;
    if (!sendRequest(SysdMsgType::C2S_GetLanguageState, {}, ok, reply) || !ok) {
        return false;
    }
    SysdByteReader r(reply.data(), reply.size());
    return r.readU64(outEpoch) && r.readBool(outCurrentVie);
}

bool SysdClient::setSafeMode(bool safe) {
    SysdByteWriter w;
    w.writeBool(safe);
    bool ok = false;
    std::vector<uint8_t> reply;
    return sendRequest(SysdMsgType::C2S_SetSafeMode, w.data(), ok, reply) && ok;
}

bool SysdClient::notifyFocusChanged(const std::string& appClass, bool isPasswordDialog) {
    SysdByteWriter w;
    w.writeString(appClass);
    w.writeBool(isPasswordDialog);
    bool ok = false;
    std::vector<uint8_t> reply;
    return sendRequest(SysdMsgType::C2S_FocusChanged, w.data(), ok, reply) && ok;
}

bool SysdClient::setInputContext(bool hasContext, bool hasSelection, bool hasTextAfterCursor, bool isUrlBar) {
    SysdByteWriter w;
    w.writeBool(hasContext);
    w.writeBool(hasSelection);
    w.writeBool(hasTextAfterCursor);
    w.writeBool(isUrlBar);
    bool ok = false;
    std::vector<uint8_t> reply;
    return sendRequest(SysdMsgType::C2S_InputContext, w.data(), ok, reply) && ok;
}

bool SysdClient::setGameChatActive(bool chatActive, bool signalControlled) {
    SysdByteWriter w;
    w.writeBool(chatActive);
    w.writeBool(signalControlled);
    bool ok = false;
    std::vector<uint8_t> reply;
    return sendRequest(SysdMsgType::C2S_GameChatActive, w.data(), ok, reply) && ok;
}

bool SysdClient::setXkbFallbackMethod(int methodOrMinusOne) {
    SysdByteWriter w;
    w.writeI32(methodOrMinusOne);
    bool ok = false;
    std::vector<uint8_t> reply;
    return sendRequest(SysdMsgType::C2S_SetXkbFallbackMethod, w.data(), ok, reply) && ok;
}

bool SysdClient::setExternalCapsLockHint(std::optional<bool> lockOn) {
    SysdByteWriter w;
    w.writeBool(lockOn.has_value());
    w.writeBool(lockOn.value_or(false));
    bool ok = false;
    std::vector<uint8_t> reply;
    return sendRequest(SysdMsgType::C2S_SetExternalCapsLockHint, w.data(), ok, reply) && ok;
}

bool SysdClient::resyncAllModifiersFromKernel() {
    bool ok = false;
    std::vector<uint8_t> reply;
    return sendRequest(SysdMsgType::C2S_ResyncModifiers, {}, ok, reply) && ok;
}

bool SysdClient::queryStatus(SysdStatusSnapshot& outSnapshot) {
    bool ok = false;
    std::vector<uint8_t> reply;
    if (!sendRequest(SysdMsgType::C2S_QueryStatus, {}, ok, reply) || !ok) {
        return false;
    }
    SysdByteReader r(reply.data(), reply.size());
    return r.readStatusSnapshot(outSnapshot);
}

bool SysdClient::flushPendingOutput() {
    bool ok = false;
    std::vector<uint8_t> reply;
    return sendRequest(SysdMsgType::C2S_FlushOutput, {}, ok, reply) && ok;
}

} // namespace vnsnowkey

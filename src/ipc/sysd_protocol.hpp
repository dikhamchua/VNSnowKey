/*
 * VNSnowKey - Vietnamese Input Method for Linux (Wayland & X11)
 * IPC Protocol between privileged vnsnowkey-sysd and session vnsnowkeyd
 * Copyright (C) 2026 VNSnowKey Contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "../config/config.hpp"
#include "../engine/session_processor.hpp"
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace vnsnowkey {

constexpr uint32_t kSysdProtocolMagic = 0x564E534Bu; // 'VNSK'
constexpr uint16_t kSysdProtocolVersion = 1;
constexpr uint32_t kSysdMaxPayloadBytes = 1024u * 1024u; // 1 MiB strict bound
constexpr const char* kSysdDefaultSocketPath = "/run/vnsnowkey/sysd.sock";

enum class SysdMsgType : uint16_t {
    // Controller (vnsnowkeyd) -> System daemon (vnsnowkey-sysd)
    C2S_Configure = 1,
    C2S_SetVietnamese = 2,
    C2S_SetVietnameseFromFocus = 3,
    C2S_GetLanguageState = 4,
    C2S_SetSafeMode = 5,
    C2S_FocusChanged = 6,
    C2S_InputContext = 7,
    C2S_GameChatActive = 8,
    C2S_SetXkbFallbackMethod = 9,
    C2S_SetExternalCapsLockHint = 10,
    C2S_ResyncModifiers = 11,
    C2S_QueryStatus = 12,
    C2S_FlushOutput = 13,
    C2S_ClipboardReply = 14,

    // System daemon (vnsnowkey-sysd) -> Controller (vnsnowkeyd)
    S2C_Reply = 100,
    S2C_EventLanguageToggled = 101,
    S2C_EventPanicTriggered = 102,
    S2C_EventGameChatKey = 103,
    S2C_EventKeyboardHotplug = 104,
    S2C_ClipboardGetReq = 105,
    S2C_ClipboardSetReq = 106,
};

struct SysdPacketHeader {
    uint32_t magic = kSysdProtocolMagic;
    uint16_t type = 0;
    uint16_t flags = 0;
    uint32_t length = 0;
};
static_assert(sizeof(SysdPacketHeader) == 12, "SysdPacketHeader must be packed 12 bytes");

struct SysdDeviceSummary {
    std::string path;
    std::string name;
    bool isKeyboard = false;
    bool isMouse = false;
    bool isGrabbed = false;
};

struct SysdStatusSnapshot {
    bool uinputInitialized = false;
    bool captureRunning = false;
    bool safeMode = false;
    bool vietnameseEnabled = true;
    bool gameChatActive = false;
    int32_t xkbFallbackMethod = -1;
    uint64_t langToggleEpoch = 0;
    uint64_t stuckModRecoveries = 0;
    uint64_t synDropRecoveries = 0;
    bamboo::SessionStats stats{};
    std::vector<SysdDeviceSummary> devices;
};

class SysdByteWriter {
public:
    void writeU8(uint8_t v);
    void writeBool(bool v) { writeU8(v ? 1 : 0); }
    void writeU16(uint16_t v);
    void writeI32(int32_t v);
    void writeU32(uint32_t v);
    void writeU64(uint64_t v);
    void writeString(const std::string& s);
    void writeConfig(const Config& cfg);
    void writeStatusSnapshot(const SysdStatusSnapshot& st);

    std::vector<uint8_t> take() { return std::move(buf_); }
    const std::vector<uint8_t>& data() const { return buf_; }

private:
    std::vector<uint8_t> buf_;
};

class SysdByteReader {
public:
    SysdByteReader(const uint8_t* data, size_t size) : data_(data), size_(size) {}

    bool readU8(uint8_t& out);
    bool readBool(bool& out);
    bool readU16(uint16_t& out);
    bool readI32(int32_t& out);
    bool readU32(uint32_t& out);
    bool readU64(uint64_t& out);
    bool readString(std::string& out, size_t maxLen = 262144);
    bool readConfig(Config& out);
    bool readStatusSnapshot(SysdStatusSnapshot& out);

    size_t remaining() const { return size_ - pos_; }
    bool eof() const { return pos_ == size_; }

private:
    const uint8_t* data_ = nullptr;
    size_t size_ = 0;
    size_t pos_ = 0;
};

// Low-level framed socket I/O helpers (EINTR-safe, MSG_NOSIGNAL, bounded frame sizes)
bool sysdSendPacket(int fd, SysdMsgType type, uint16_t flags, const std::vector<uint8_t>& payload);
bool sysdRecvPacket(int fd, SysdMsgType& outType, uint16_t& outFlags, std::vector<uint8_t>& outPayload);
std::string resolveSysdSocketPath();

} // namespace vnsnowkey

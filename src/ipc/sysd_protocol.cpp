/*
 * VNSnowKey - Vietnamese Input Method for Linux (Wayland & X11)
 * IPC Protocol implementation
 * Copyright (C) 2026 VNSnowKey Contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "sysd_protocol.hpp"
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <sys/socket.h>
#include <unistd.h>

namespace vnsnowkey {

void SysdByteWriter::writeU8(uint8_t v) {
    buf_.push_back(v);
}

void SysdByteWriter::writeU16(uint16_t v) {
    const size_t off = buf_.size();
    buf_.resize(off + sizeof(v));
    std::memcpy(buf_.data() + off, &v, sizeof(v));
}

void SysdByteWriter::writeI32(int32_t v) {
    const size_t off = buf_.size();
    buf_.resize(off + sizeof(v));
    std::memcpy(buf_.data() + off, &v, sizeof(v));
}

void SysdByteWriter::writeU32(uint32_t v) {
    const size_t off = buf_.size();
    buf_.resize(off + sizeof(v));
    std::memcpy(buf_.data() + off, &v, sizeof(v));
}

void SysdByteWriter::writeU64(uint64_t v) {
    const size_t off = buf_.size();
    buf_.resize(off + sizeof(v));
    std::memcpy(buf_.data() + off, &v, sizeof(v));
}

void SysdByteWriter::writeString(const std::string& s) {
    const uint32_t len = static_cast<uint32_t>(std::min<size_t>(s.size(), kSysdMaxPayloadBytes));
    writeU32(len);
    if (len > 0) {
        buf_.insert(buf_.end(), s.data(), s.data() + len);
    }
}

void SysdByteWriter::writeConfig(const Config& cfg) {
    writeI32(cfg.configVersion);
    writeBool(cfg.vietnameseEnabled);
    writeString(cfg.inputMethod);
    writeString(cfg.outputCharset);
    writeBool(cfg.autostart);
    writeBool(cfg.osdEnabled);
    writeBool(cfg.rememberPerAppLang);
    writeBool(cfg.bypassPasswordDialogs);
    writeBool(cfg.safeMode);

    writeBool(cfg.freeToneMarking);
    writeBool(cfg.modernToneStyle);
    writeBool(cfg.spellCheckEnabled);
    writeBool(cfg.autoRestoreEnglish);
    writeBool(cfg.shorthandInitialConsonant);
    writeBool(cfg.shorthandFinalConsonant);
    writeBool(cfg.macroEnabled);
    writeBool(cfg.macroAutoCase);

    writeString(cfg.shortcuts.togglePrimary);
    writeString(cfg.shortcuts.toggleSecondary);
    writeString(cfg.shortcuts.toggleExtra);
    writeString(cfg.shortcuts.restoreWord);
    writeString(cfg.shortcuts.panicSafeMode);

    writeI32(static_cast<int32_t>(cfg.defaultOutputMethod));
    writeI32(cfg.defaultDelayUs);
    writeI32(cfg.clipboardRestoreDelayMs);
    writeBool(cfg.resetOnMouseClick);
    writeBool(cfg.resetOnFocusChange);
    writeBool(cfg.resetOnNavigationKeys);
    writeI32(cfg.bufferTimeoutMs);
    writeBool(cfg.statsEnabled);
    writeBool(cfg.debugRedacted);

    const uint32_t macroCount = static_cast<uint32_t>(std::min<size_t>(cfg.macros.size(), 16384));
    writeU32(macroCount);
    uint32_t writtenMacros = 0;
    for (const auto& [k, v] : cfg.macros) {
        if (writtenMacros++ >= macroCount) break;
        writeString(k);
        writeString(v);
    }

    const uint32_t profileCount = static_cast<uint32_t>(std::min<size_t>(cfg.appProfiles.size(), 4096));
    writeU32(profileCount);
    for (uint32_t i = 0; i < profileCount; ++i) {
        const auto& p = cfg.appProfiles[i];
        writeString(p.appClass);
        writeI32(static_cast<int32_t>(p.mode));
        writeI32(static_cast<int32_t>(p.outputMethod));
        writeBool(p.useCustomOutputMethod);
        writeI32(p.delayUs);
        writeBool(p.autocompleteFix);
    }
}

void SysdByteWriter::writeStatusSnapshot(const SysdStatusSnapshot& st) {
    writeBool(st.uinputInitialized);
    writeBool(st.captureRunning);
    writeBool(st.safeMode);
    writeBool(st.vietnameseEnabled);
    writeBool(st.gameChatActive);
    writeI32(st.xkbFallbackMethod);
    writeU64(st.langToggleEpoch);
    writeU64(st.stuckModRecoveries);
    writeU64(st.synDropRecoveries);

    writeU64(st.stats.totalKeysProcessed);
    writeU64(st.stats.vietnameseTransforms);
    writeU64(st.stats.backtracksCount);
    writeU64(st.stats.englishRestoresCount);
    writeU64(st.stats.macrosExpandedCount);

    const uint32_t devCount = static_cast<uint32_t>(std::min<size_t>(st.devices.size(), 256));
    writeU32(devCount);
    for (uint32_t i = 0; i < devCount; ++i) {
        const auto& d = st.devices[i];
        writeString(d.path);
        writeString(d.name);
        writeBool(d.isKeyboard);
        writeBool(d.isMouse);
        writeBool(d.isGrabbed);
    }
}

bool SysdByteReader::readU8(uint8_t& out) {
    if (remaining() < 1) return false;
    out = data_[pos_++];
    return true;
}

bool SysdByteReader::readBool(bool& out) {
    uint8_t b = 0;
    if (!readU8(b)) return false;
    out = (b != 0);
    return true;
}

bool SysdByteReader::readU16(uint16_t& out) {
    if (remaining() < sizeof(out)) return false;
    std::memcpy(&out, data_ + pos_, sizeof(out));
    pos_ += sizeof(out);
    return true;
}

bool SysdByteReader::readI32(int32_t& out) {
    if (remaining() < sizeof(out)) return false;
    std::memcpy(&out, data_ + pos_, sizeof(out));
    pos_ += sizeof(out);
    return true;
}

bool SysdByteReader::readU32(uint32_t& out) {
    if (remaining() < sizeof(out)) return false;
    std::memcpy(&out, data_ + pos_, sizeof(out));
    pos_ += sizeof(out);
    return true;
}

bool SysdByteReader::readU64(uint64_t& out) {
    if (remaining() < sizeof(out)) return false;
    std::memcpy(&out, data_ + pos_, sizeof(out));
    pos_ += sizeof(out);
    return true;
}

bool SysdByteReader::readString(std::string& out, size_t maxLen) {
    uint32_t len = 0;
    if (!readU32(len)) return false;
    if (len > maxLen || remaining() < len) return false;
    out.assign(reinterpret_cast<const char*>(data_ + pos_), len);
    pos_ += len;
    return true;
}

bool SysdByteReader::readConfig(Config& out) {
    int32_t outMethodRaw = 0;
    if (!readI32(out.configVersion) ||
        !readBool(out.vietnameseEnabled) ||
        !readString(out.inputMethod, 128) ||
        !readString(out.outputCharset, 128) ||
        !readBool(out.autostart) ||
        !readBool(out.osdEnabled) ||
        !readBool(out.rememberPerAppLang) ||
        !readBool(out.bypassPasswordDialogs) ||
        !readBool(out.safeMode) ||
        !readBool(out.freeToneMarking) ||
        !readBool(out.modernToneStyle) ||
        !readBool(out.spellCheckEnabled) ||
        !readBool(out.autoRestoreEnglish) ||
        !readBool(out.shorthandInitialConsonant) ||
        !readBool(out.shorthandFinalConsonant) ||
        !readBool(out.macroEnabled) ||
        !readBool(out.macroAutoCase) ||
        !readString(out.shortcuts.togglePrimary, 128) ||
        !readString(out.shortcuts.toggleSecondary, 128) ||
        !readString(out.shortcuts.toggleExtra, 128) ||
        !readString(out.shortcuts.restoreWord, 128) ||
        !readString(out.shortcuts.panicSafeMode, 128) ||
        !readI32(outMethodRaw) ||
        !readI32(out.defaultDelayUs) ||
        !readI32(out.clipboardRestoreDelayMs) ||
        !readBool(out.resetOnMouseClick) ||
        !readBool(out.resetOnFocusChange) ||
        !readBool(out.resetOnNavigationKeys) ||
        !readI32(out.bufferTimeoutMs) ||
        !readBool(out.statsEnabled) ||
        !readBool(out.debugRedacted)) {
        return false;
    }

    if (outMethodRaw < static_cast<int32_t>(OutputMethod::XkbKeymap) ||
        outMethodRaw > static_cast<int32_t>(OutputMethod::CtrlShiftU)) {
        outMethodRaw = static_cast<int32_t>(OutputMethod::XkbKeymap);
    }
    out.defaultOutputMethod = static_cast<OutputMethod>(outMethodRaw);

    uint32_t macroCount = 0;
    if (!readU32(macroCount) || macroCount > 16384) return false;
    out.macros.clear();
    for (uint32_t i = 0; i < macroCount; ++i) {
        std::string k;
        std::string v;
        if (!readString(k, 256) || !readString(v, 4096)) return false;
        out.macros.emplace(std::move(k), std::move(v));
    }

    uint32_t profileCount = 0;
    if (!readU32(profileCount) || profileCount > 4096) return false;
    out.appProfiles.clear();
    out.appProfiles.reserve(profileCount);
    for (uint32_t i = 0; i < profileCount; ++i) {
        AppProfile p;
        int32_t modeRaw = 0;
        int32_t omRaw = 0;
        if (!readString(p.appClass, 256) ||
            !readI32(modeRaw) ||
            !readI32(omRaw) ||
            !readBool(p.useCustomOutputMethod) ||
            !readI32(p.delayUs) ||
            !readBool(p.autocompleteFix)) {
            return false;
        }
        if (modeRaw < static_cast<int32_t>(AppMode::Default) ||
            modeRaw > static_cast<int32_t>(AppMode::GameMode)) {
            modeRaw = static_cast<int32_t>(AppMode::Default);
        }
        if (omRaw < static_cast<int32_t>(OutputMethod::XkbKeymap) ||
            omRaw > static_cast<int32_t>(OutputMethod::CtrlShiftU)) {
            omRaw = static_cast<int32_t>(OutputMethod::XkbKeymap);
        }
        p.mode = static_cast<AppMode>(modeRaw);
        p.outputMethod = static_cast<OutputMethod>(omRaw);
        out.appProfiles.push_back(std::move(p));
    }
    return true;
}

bool SysdByteReader::readStatusSnapshot(SysdStatusSnapshot& out) {
    if (!readBool(out.uinputInitialized) ||
        !readBool(out.captureRunning) ||
        !readBool(out.safeMode) ||
        !readBool(out.vietnameseEnabled) ||
        !readBool(out.gameChatActive) ||
        !readI32(out.xkbFallbackMethod) ||
        !readU64(out.langToggleEpoch) ||
        !readU64(out.stuckModRecoveries) ||
        !readU64(out.synDropRecoveries) ||
        !readU64(out.stats.totalKeysProcessed) ||
        !readU64(out.stats.vietnameseTransforms) ||
        !readU64(out.stats.backtracksCount) ||
        !readU64(out.stats.englishRestoresCount) ||
        !readU64(out.stats.macrosExpandedCount)) {
        return false;
    }

    uint32_t devCount = 0;
    if (!readU32(devCount) || devCount > 256) return false;
    out.devices.clear();
    out.devices.reserve(devCount);
    for (uint32_t i = 0; i < devCount; ++i) {
        SysdDeviceSummary d;
        if (!readString(d.path, 512) ||
            !readString(d.name, 512) ||
            !readBool(d.isKeyboard) ||
            !readBool(d.isMouse) ||
            !readBool(d.isGrabbed)) {
            return false;
        }
        out.devices.push_back(std::move(d));
    }
    return true;
}

namespace {

bool writeExact(int fd, const void* data, size_t len) {
    const auto* p = static_cast<const uint8_t*>(data);
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = ::send(fd, p + sent, len - sent, MSG_NOSIGNAL);
        if (n > 0) {
            sent += static_cast<size_t>(n);
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            return false;
        }
    }
    return true;
}

bool readExact(int fd, void* data, size_t len) {
    auto* p = static_cast<uint8_t*>(data);
    size_t recvd = 0;
    while (recvd < len) {
        ssize_t n = ::recv(fd, p + recvd, len - recvd, 0);
        if (n > 0) {
            recvd += static_cast<size_t>(n);
        } else if (n == 0) {
            return false;
        } else if (errno == EINTR) {
            continue;
        } else {
            return false;
        }
    }
    return true;
}

} // namespace

bool sysdSendPacket(int fd, SysdMsgType type, uint16_t flags, const std::vector<uint8_t>& payload) {
    if (fd < 0 || payload.size() > kSysdMaxPayloadBytes) {
        return false;
    }
    SysdPacketHeader hdr;
    hdr.magic = kSysdProtocolMagic;
    hdr.type = static_cast<uint16_t>(type);
    hdr.flags = flags;
    hdr.length = static_cast<uint32_t>(payload.size());
    if (!writeExact(fd, &hdr, sizeof(hdr))) {
        return false;
    }
    if (!payload.empty() && !writeExact(fd, payload.data(), payload.size())) {
        return false;
    }
    return true;
}

bool sysdRecvPacket(int fd, SysdMsgType& outType, uint16_t& outFlags, std::vector<uint8_t>& outPayload) {
    outPayload.clear();
    SysdPacketHeader hdr{};
    if (!readExact(fd, &hdr, sizeof(hdr))) {
        return false;
    }
    if (hdr.magic != kSysdProtocolMagic || hdr.length > kSysdMaxPayloadBytes) {
        errno = EPROTO;
        return false;
    }
    outType = static_cast<SysdMsgType>(hdr.type);
    outFlags = hdr.flags;
    if (hdr.length > 0) {
        outPayload.resize(hdr.length);
        if (!readExact(fd, outPayload.data(), hdr.length)) {
            return false;
        }
    }
    return true;
}

std::string resolveSysdSocketPath() {
    if (const char* env = std::getenv("VNSNOWKEY_SYSD_SOCKET")) {
        if (env[0] != '\0') {
            return std::string(env);
        }
    }
    return kSysdDefaultSocketPath;
}

} // namespace vnsnowkey

/*
 * VNSnowKey - Privilege Separation & IPC Security Test Suite
 * Tests SO_PEERCRED / binary verification, protocol bounds, single-controller locking,
 * full Vietnamese typing / hotkeys / panic / password bypass / clipboard relay via SysdServer<->SysdClient.
 * Copyright (C) 2026 VNSnowKey Contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "../src/config/config.hpp"
#include "../src/engine/bamboo_utils.hpp"
#include "../src/ipc/sysd_client.hpp"
#include "../src/ipc/sysd_protocol.hpp"
#include "../src/ipc/sysd_server.hpp"
#include "../src/output/xkb_overlay.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <linux/input.h>
#include <mutex>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>
#include <xkbcommon/xkbcommon.h>

using namespace vnsnowkey;

namespace {

int g_passed = 0;
int g_failed = 0;

void checkTrue(bool cond, const char* expr, int line) {
    if (cond) {
        ++g_passed;
    } else {
        ++g_failed;
        std::cerr << "[FAIL] Line " << line << ": expected true for (" << expr << ")\n";
    }
}

void checkStrEq(const std::string& actual, const std::string& expected, const char* expr, int line) {
    if (actual == expected) {
        ++g_passed;
    } else {
        ++g_failed;
        std::cerr << "[FAIL] Line " << line << " (" << expr << "): got [" << actual
                  << "], expected [" << expected << "]\n";
    }
}

#define EXPECT_TRUE(x) checkTrue(static_cast<bool>(x), #x, __LINE__)
#define EXPECT_STR_EQ(a, b) checkStrEq((a), (b), #a, __LINE__)

struct VirtualIn {
    int fd = -1;
    void emitKey(uint16_t code, int32_t value) {
        input_event ev{};
        ev.type = EV_KEY;
        ev.code = code;
        ev.value = value;
        ssize_t u1 = ::write(fd, &ev, sizeof(ev));
        (void)u1;
        input_event syn{};
        syn.type = EV_SYN;
        syn.code = SYN_REPORT;
        syn.value = 0;
        ssize_t u2 = ::write(fd, &syn, sizeof(syn));
        (void)u2;
    }
    void tap(uint16_t code) {
        emitKey(code, 1);
        emitKey(code, 0);
    }
    void typeAscii(const std::string& s) {
        for (char c : s) {
            uint16_t code = 0;
            bool shift = false;
            if (c >= 'a' && c <= 'z') {
                static constexpr uint16_t kMap[26] = {
                    KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I,
                    KEY_J, KEY_K, KEY_L, KEY_M, KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R,
                    KEY_S, KEY_T, KEY_U, KEY_V, KEY_W, KEY_X, KEY_Y, KEY_Z};
                code = kMap[c - 'a'];
            } else if (c >= 'A' && c <= 'Z') {
                static constexpr uint16_t kMap[26] = {
                    KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I,
                    KEY_J, KEY_K, KEY_L, KEY_M, KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R,
                    KEY_S, KEY_T, KEY_U, KEY_V, KEY_W, KEY_X, KEY_Y, KEY_Z};
                code = kMap[c - 'A'];
                shift = true;
            } else if (c == ' ') {
                code = KEY_SPACE;
            }
            if (code == 0) continue;
            if (shift) emitKey(KEY_LEFTSHIFT, 1);
            tap(code);
            if (shift) emitKey(KEY_LEFTSHIFT, 0);
        }
    }
};

struct XkbSim {
    xkb_context* ctx = nullptr;
    xkb_keymap* keymap = nullptr;
    xkb_state* state = nullptr;
    std::u32string text;
    int ctrlVCount = 0;

    bool initFromOverlay(const std::string& xdgConfigRoot) {
        std::string xkbDir = xdgConfigRoot + "/xkb";
        XkbOverlay ov;
        std::string err;
        if (!ov.installOverlayFiles(xkbDir, &err)) return false;
        ::setenv("XDG_CONFIG_HOME", xdgConfigRoot.c_str(), 1);
        ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
        if (!ctx) return false;
        xkb_rule_names names{"evdev", "pc105", "us", "", ""};
        keymap = xkb_keymap_new_from_names(ctx, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
        if (!keymap) return false;
        state = xkb_state_new(keymap);
        return state != nullptr;
    }

    ~XkbSim() {
        if (state) xkb_state_unref(state);
        if (keymap) xkb_keymap_unref(keymap);
        if (ctx) xkb_context_unref(ctx);
    }

    std::string drainUtf8(int fd, int settleMs = 150) {
        auto lastRead = std::chrono::steady_clock::now();
        while (true) {
            pollfd pfd{fd, POLLIN, 0};
            int rc = ::poll(&pfd, 1, 25);
            if (rc > 0 && (pfd.revents & POLLIN)) {
                input_event ev{};
                ssize_t n = ::read(fd, &ev, sizeof(ev));
                if (n == sizeof(ev)) {
                    lastRead = std::chrono::steady_clock::now();
                    if (ev.type == EV_KEY) {
                        xkb_keycode_t kc = static_cast<xkb_keycode_t>(ev.code + 8);
                        if (ev.value == 1) {
                            bool ctrl = xkb_state_mod_name_is_active(state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0;
                            if (ctrl && ev.code == KEY_V) {
                                ++ctrlVCount;
                            } else if (ev.code == KEY_BACKSPACE) {
                                if (!text.empty()) text.pop_back();
                            } else {
                                xkb_keysym_t sym = xkb_state_key_get_one_sym(state, kc);
                                uint32_t cp = xkb_keysym_to_utf32(sym);
                                if (cp >= 0x20) text.push_back(static_cast<char32_t>(cp));
                            }
                        }
                        if (ev.value == 1 || ev.value == 0) {
                            xkb_state_update_key(state, kc, ev.value ? XKB_KEY_DOWN : XKB_KEY_UP);
                        }
                    }
                    continue;
                }
            }
            if (std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - lastRead).count() >= settleMs) {
                break;
            }
        }
        return bamboo::u32ToUtf8(text);
    }
};

void testProtocolAndConfigSerialization() {
    Config cfg = Config::createDefault();
    cfg.inputMethod = "VNI";
    cfg.outputCharset = "TCVN3 (ABC)";
    cfg.defaultDelayUs = 400;
    cfg.clipboardRestoreDelayMs = 80;
    cfg.statsEnabled = true;
    cfg.macros["vn"] = "Việt Nam";
    cfg.macros["hcm"] = "Hồ Chí Minh";
    cfg.appProfiles.push_back(AppProfile{"firefox", AppMode::AlwaysVi, OutputMethod::XkbKeymap, true, 0, true});
    cfg.appProfiles.push_back(AppProfile{"keepassxc", AppMode::Excluded, OutputMethod::XkbKeymap, false, 0, false});

    SysdByteWriter w;
    w.writeConfig(cfg);
    auto bytes = w.take();

    Config decoded;
    SysdByteReader r(bytes.data(), bytes.size());
    EXPECT_TRUE(r.readConfig(decoded));
    EXPECT_TRUE(r.eof());
    EXPECT_STR_EQ(decoded.inputMethod, "VNI");
    EXPECT_STR_EQ(decoded.outputCharset, "TCVN3 (ABC)");
    EXPECT_TRUE(decoded.defaultDelayUs == 400);
    EXPECT_TRUE(decoded.clipboardRestoreDelayMs == 80);
    EXPECT_TRUE(decoded.statsEnabled);
    EXPECT_STR_EQ(decoded.macros.at("vn"), "Việt Nam");
    EXPECT_TRUE(decoded.appProfiles.size() >= cfg.appProfiles.size());
    EXPECT_TRUE(decoded.findProfileForApp("keepassxc") != nullptr);
    EXPECT_TRUE(decoded.findProfileForApp("keepassxc")->mode == AppMode::Excluded);

    // Reject bad magic / oversized frames
    int sp[2] = {-1, -1};
    EXPECT_TRUE(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sp) == 0);
    SysdPacketHeader badMagic{0xDEADBEEFu, 1, 0, 0};
    ssize_t u1 = ::write(sp[0], &badMagic, sizeof(badMagic));
    (void)u1;
    SysdMsgType outT{};
    uint16_t outF = 0;
    std::vector<uint8_t> outP;
    EXPECT_TRUE(!sysdRecvPacket(sp[1], outT, outF, outP));
    ::close(sp[0]);
    ::close(sp[1]);

    EXPECT_TRUE(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sp) == 0);
    SysdPacketHeader badLen{kSysdProtocolMagic, 1, 0, kSysdMaxPayloadBytes + 1};
    ssize_t u2 = ::write(sp[0], &badLen, sizeof(badLen));
    (void)u2;
    EXPECT_TRUE(!sysdRecvPacket(sp[1], outT, outF, outP));
    ::close(sp[0]);
    ::close(sp[1]);
}

void testPeerAuthorizationPolicy() {
    // Production path policy strictly allows ONLY official vnsnowkeyd binaries when sysd is in /usr/bin
    EXPECT_TRUE(SysdServer::isExecutableAllowed("/usr/bin/vnsnowkey-sysd", "/usr/bin/vnsnowkeyd", false));
    EXPECT_TRUE(SysdServer::isExecutableAllowed("/usr/bin/vnsnowkey-sysd", "/usr/local/bin/vnsnowkeyd", false));
    EXPECT_TRUE(!SysdServer::isExecutableAllowed("/usr/bin/vnsnowkey-sysd", "/tmp/vnsnowkeyd", false));
    EXPECT_TRUE(!SysdServer::isExecutableAllowed("/usr/bin/vnsnowkey-sysd", "/home/user/Downloads/vnsnowkeyd", false));
    EXPECT_TRUE(!SysdServer::isExecutableAllowed("/usr/bin/vnsnowkey-sysd", "/usr/bin/python3", false));
    EXPECT_TRUE(!SysdServer::isExecutableAllowed("/usr/bin/vnsnowkey-sysd", "", false));

    // Peer FD test with mismatched allowed UID must reject SO_PEERCRED
    std::string sockPath = "/tmp/vnsnowkey_auth_test_" + std::to_string(::getpid()) + ".sock";
    SysdServer srv(sockPath);
    srv.setTestMode(true, ::geteuid() + 12345);
    int sp[2] = {-1, -1};
    EXPECT_TRUE(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sp) == 0);
    PeerAuthResult denied = srv.authenticatePeerFd(sp[0]);
    EXPECT_TRUE(!denied.authorized);

    srv.setTestMode(true, ::geteuid());
    PeerAuthResult allowed = srv.authenticatePeerFd(sp[0]);
    EXPECT_TRUE(allowed.authorized);
    EXPECT_TRUE(allowed.uid == ::geteuid());
    ::close(sp[0]);
    ::close(sp[1]);
    std::error_code ec;
    std::filesystem::remove(sockPath, ec);
}

void testSplitDaemonIpcEndToEnd() {
    std::string tmpDir = "/tmp/vnsnowkey_sysd_e2e_" + std::to_string(::getpid());
    std::string sockPath = tmpDir + "/sysd.sock";
    std::filesystem::create_directories(tmpDir);

    XkbSim sim;
    EXPECT_TRUE(sim.initFromOverlay(tmpDir));

    int inPair[2] = {-1, -1};
    int outPair[2] = {-1, -1};
    EXPECT_TRUE(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, inPair) == 0);
    EXPECT_TRUE(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, outPair) == 0);

    SysdServer srv(sockPath);
    srv.setTestMode(true, ::geteuid());
    srv.setTestUinputFd(outPair[0]);
    srv.setTestInputPaths({"fd:" + std::to_string(inPair[1])});
    std::string err;
    EXPECT_TRUE(srv.bindAndListen(&err));
    std::thread srvThread([&]() { srv.run(); });

    std::atomic<int> toggledEvents{0};
    std::atomic<bool> lastToggledVie{true};
    std::atomic<int> panicEvents{0};

    std::mutex clipMtx;
    std::string mockClipboard = "ORIGINAL_CLIP";
    std::vector<std::string> clipWrites;

    SysdClient client;
    client.setOnLanguageToggled([&](bool newVie, uint64_t, const std::string&) {
        lastToggledVie.store(newVie);
        ++toggledEvents;
    });
    client.setOnPanicTriggered([&]() {
        ++panicEvents;
    });
    client.setClipboardHooks(
        [&]() {
            std::lock_guard<std::mutex> lk(clipMtx);
            return mockClipboard;
        },
        [&](const std::string& val) {
            std::lock_guard<std::mutex> lk(clipMtx);
            mockClipboard = val;
            clipWrites.push_back(val);
        });

    EXPECT_TRUE(client.connectToDaemon(sockPath));

    Config cfg = Config::createDefault();
    cfg.inputMethod = "Telex";
    cfg.macros["vn"] = "Việt Nam";
    cfg.appProfiles.clear();
    cfg.appProfiles.push_back(AppProfile{"keepassxc", AppMode::Excluded, OutputMethod::XkbKeymap, false, 0, false});
    cfg.appProfiles.push_back(AppProfile{"firefox", AppMode::AlwaysVi, OutputMethod::XkbKeymap, false, 0, false});
    cfg.appProfiles.push_back(AppProfile{"clipapp", AppMode::AlwaysVi, OutputMethod::ClipboardCtrlV, true, 0, false});

    EXPECT_TRUE(client.configure(false, "", cfg, true));

    // Concurrent second controller must be rejected by single-controller exclusive lock
    SysdClient hijackClient;
    if (hijackClient.connectToDaemon(sockPath)) {
        EXPECT_TRUE(!hijackClient.configure(false, "", cfg, true));
        hijackClient.disconnect();
    }

    VirtualIn vkbd{inPair[0]};

    // 1. Standard Vietnamese + Macro through split SysdServer
    vkbd.typeAscii("vieejt dd ");
    EXPECT_TRUE(client.flushPendingOutput());
    EXPECT_STR_EQ(sim.drainUtf8(outPair[1]), "việt đ ");

    sim.text.clear();
    vkbd.typeAscii("vn ");
    EXPECT_TRUE(client.flushPendingOutput());
    EXPECT_STR_EQ(sim.drainUtf8(outPair[1]), "Việt Nam ");

    // 2. Password dialog & excluded app bypass
    sim.text.clear();
    EXPECT_TRUE(client.notifyFocusChanged("keepassxc", true));
    vkbd.typeAscii("dd ");
    EXPECT_TRUE(client.flushPendingOutput());
    EXPECT_STR_EQ(sim.drainUtf8(outPair[1]), "dd ");

    sim.text.clear();
    EXPECT_TRUE(client.notifyFocusChanged("firefox", false));
    vkbd.typeAscii("dd ");
    EXPECT_TRUE(client.flushPendingOutput());
    EXPECT_STR_EQ(sim.drainUtf8(outPair[1]), "đ ");

    // 3. Hardware hotkey toggle pushed back to client
    vkbd.emitKey(KEY_LEFTCTRL, 1);
    vkbd.emitKey(KEY_LEFTSHIFT, 1);
    vkbd.emitKey(KEY_LEFTSHIFT, 0);
    vkbd.emitKey(KEY_LEFTCTRL, 0);
    EXPECT_TRUE(client.flushPendingOutput());
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    EXPECT_TRUE(toggledEvents.load() >= 1);
    EXPECT_TRUE(!lastToggledVie.load());

    sim.text.clear();
    (void)sim.drainUtf8(outPair[1], 30);
    sim.text.clear();
    vkbd.typeAscii("dd ");
    EXPECT_TRUE(client.flushPendingOutput());
    EXPECT_STR_EQ(sim.drainUtf8(outPair[1]), "dd ");

    // Re-enable VI from client
    EXPECT_TRUE(client.setVietnamese(true));

    // 4. Async Clipboard hook relay through SysdClient without deadlock
    sim.text.clear();
    sim.ctrlVCount = 0;
    EXPECT_TRUE(client.notifyFocusChanged("clipapp", false));
    vkbd.typeAscii("dd");
    EXPECT_TRUE(client.flushPendingOutput());
    (void)sim.drainUtf8(outPair[1]);
    for (int i = 0; i < 40; ++i) {
        {
            std::lock_guard<std::mutex> lk(clipMtx);
            if (clipWrites.size() >= 2 && mockClipboard == "ORIGINAL_CLIP") break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    EXPECT_TRUE(sim.ctrlVCount >= 1);
    {
        std::lock_guard<std::mutex> lk(clipMtx);
        EXPECT_TRUE(clipWrites.size() >= 2);
        EXPECT_STR_EQ(clipWrites[clipWrites.size() - 2], "đ");
        EXPECT_STR_EQ(mockClipboard, "ORIGINAL_CLIP");
    }

    // 5. Panic hotkey notifies client and engages SafeMode in sysd
    EXPECT_TRUE(client.notifyFocusChanged("firefox", false));
    vkbd.emitKey(KEY_LEFTCTRL, 1);
    vkbd.emitKey(KEY_LEFTALT, 1);
    vkbd.emitKey(KEY_PAUSE, 1);
    vkbd.emitKey(KEY_PAUSE, 0);
    vkbd.emitKey(KEY_LEFTALT, 0);
    vkbd.emitKey(KEY_LEFTCTRL, 0);
    EXPECT_TRUE(client.flushPendingOutput());
    for (int i = 0; i < 40; ++i) {
        if (panicEvents.load() >= 1) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_TRUE(panicEvents.load() >= 1);

    // 6. Query status & telemetry without raw keystroke leakage
    SysdStatusSnapshot snap;
    EXPECT_TRUE(client.queryStatus(snap));
    EXPECT_TRUE(snap.uinputInitialized);
    EXPECT_TRUE(snap.safeMode);
    EXPECT_TRUE(snap.stats.totalKeysProcessed > 0);
    EXPECT_TRUE(snap.stats.vietnameseTransforms > 0);

    // 7. Disconnect client #1 -> clean reconnect by client #2 succeeds
    client.disconnect();
    std::this_thread::sleep_for(std::chrono::milliseconds(40));

    SysdClient client2;
    EXPECT_TRUE(client2.connectToDaemon(sockPath));
    EXPECT_TRUE(client2.configure(false, "", cfg, true));
    client2.disconnect();

    srv.stop();
    if (srvThread.joinable()) srvThread.join();
    ::close(inPair[0]);
    ::close(inPair[1]);
    ::close(outPair[0]);
    ::close(outPair[1]);
    std::error_code ec;
    std::filesystem::remove_all(tmpDir, ec);
}

} // namespace

int main() {
    testProtocolAndConfigSerialization();
    testPeerAuthorizationPolicy();
    testSplitDaemonIpcEndToEnd();
    std::cout << "Privilege-Separated Sysd Security Tests Summary: "
              << g_passed << " passed, " << g_failed << " failed.\n";
    return g_failed == 0 ? 0 : 1;
}

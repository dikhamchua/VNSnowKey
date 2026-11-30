/*
 * VNSnowKey - Vietnamese Input Method for Linux (Wayland & X11)
 * End-to-End Daemon, D-Bus CLI, Global Shortcut, Mouse/Nav Reset & Clean Exit Integration Test
 * Copyright (C) 2026 VNSnowKey Contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "../src/config/config.hpp"
#include "../src/engine/bamboo_utils.hpp"
#include "../src/output/uinput_emitter.hpp"
#include "../src/output/xkb_overlay.hpp"

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <iostream>
#include <linux/input.h>
#include <linux/uinput.h>
#include <poll.h>
#include <set>
#include <string>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <systemd/sd-bus.h>
#include <thread>
#include <unistd.h>
#include <vector>
#include <xkbcommon/xkbcommon.h>

using namespace vnsnowkey;
using namespace vnsnowkey::bamboo;

namespace {

int g_passed = 0;
int g_failed = 0;

void checkEq(const std::string& actual, const std::string& expected, const char* expr, int line) {
    if (actual == expected) {
        ++g_passed;
    } else {
        ++g_failed;
        std::cerr << "[FAIL] Line " << line << " (" << expr << "): got [" << actual
                  << "], expected [" << expected << "]\n";
    }
}

void checkBool(bool actual, bool expected, const char* expr, int line) {
    if (actual == expected) {
        ++g_passed;
    } else {
        ++g_failed;
        std::cerr << "[FAIL] Line " << line << " (" << expr << "): got ["
                  << (actual ? "true" : "false") << "], expected ["
                  << (expected ? "true" : "false") << "]\n";
    }
}

#define EXPECT_STR_EQ(a, b) checkEq((a), (b), #a, __LINE__)
#define EXPECT_BOOL_EQ(a, b) checkBool((a), (b), #a, __LINE__)

struct VirtualInputDevice {
    int outFd = -1;

    void attachFd(int fd) {
        outFd = fd;
    }

    void emitKey(uint16_t code, int32_t value) {
        if (outFd < 0) return;
        input_event ev{};
        ev.type = EV_KEY;
        ev.code = code;
        ev.value = value;
        ssize_t u1 = ::write(outFd, &ev, sizeof(ev));
        (void)u1;
        input_event syn{};
        syn.type = EV_SYN;
        syn.code = SYN_REPORT;
        syn.value = 0;
        ssize_t u2 = ::write(outFd, &syn, sizeof(syn));
        (void)u2;
    }

    void tapKey(uint16_t code) {
        emitKey(code, 1);
        emitKey(code, 0);
    }

    void emitRel(uint16_t code, int32_t value) {
        if (outFd < 0) return;
        input_event ev{};
        ev.type = EV_REL;
        ev.code = code;
        ev.value = value;
        ssize_t u1 = ::write(outFd, &ev, sizeof(ev));
        (void)u1;
        input_event syn{};
        syn.type = EV_SYN;
        syn.code = SYN_REPORT;
        syn.value = 0;
        ssize_t u2 = ::write(outFd, &syn, sizeof(syn));
        (void)u2;
    }
};

struct XkbScreenSimulator {
    xkb_context* ctx = nullptr;
    xkb_keymap* keymap = nullptr;
    xkb_state* state = nullptr;
    std::u32string text;
    size_t cursorPos = 0;

    void clear() {
        text.clear();
        cursorPos = 0;
    }

    bool init(const std::string& xdgConfigHome) {
        ::setenv("XDG_CONFIG_HOME", xdgConfigHome.c_str(), 1);
        ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
        if (!ctx) return false;
        xkb_rule_names names{"evdev", "pc105", "us", "", ""};
        keymap = xkb_keymap_new_from_names(ctx, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
        if (!keymap) return false;
        state = xkb_state_new(keymap);
        return state != nullptr;
    }

    ~XkbScreenSimulator() {
        if (state) xkb_state_unref(state);
        if (keymap) xkb_keymap_unref(keymap);
        if (ctx) xkb_context_unref(ctx);
    }

    void onEvdevKey(uint16_t code, int32_t value) {
        xkb_keycode_t xkc = static_cast<xkb_keycode_t>(code + 8);
        if (value == 0) {
            xkb_state_update_key(state, xkc, XKB_KEY_UP);
            return;
        }
        if (cursorPos > text.size()) {
            cursorPos = text.size();
        }
        if (code == KEY_LEFT) {
            if (cursorPos > 0) --cursorPos;
            xkb_state_update_key(state, xkc, XKB_KEY_DOWN);
            return;
        }
        if (code == KEY_RIGHT) {
            if (cursorPos < text.size()) ++cursorPos;
            xkb_state_update_key(state, xkc, XKB_KEY_DOWN);
            return;
        }
        if (code == KEY_HOME) {
            cursorPos = 0;
            xkb_state_update_key(state, xkc, XKB_KEY_DOWN);
            return;
        }
        if (code == KEY_END) {
            cursorPos = text.size();
            xkb_state_update_key(state, xkc, XKB_KEY_DOWN);
            return;
        }
        if (code == KEY_DELETE) {
            if (cursorPos < text.size()) {
                text.erase(cursorPos, 1);
            }
            xkb_state_update_key(state, xkc, XKB_KEY_DOWN);
            return;
        }
        if (code == KEY_BACKSPACE) {
            if (cursorPos > 0) {
                text.erase(cursorPos - 1, 1);
                --cursorPos;
            }
            xkb_state_update_key(state, xkc, XKB_KEY_DOWN);
            return;
        }
        if (code == KEY_LEFTSHIFT || code == KEY_RIGHTSHIFT ||
            code == KEY_LEFTCTRL || code == KEY_RIGHTCTRL ||
            code == KEY_LEFTALT || code == KEY_RIGHTALT ||
            code == KEY_LEFTMETA || code == KEY_RIGHTMETA ||
            code == KEY_CAPSLOCK ||
            code == kVNSnowKeyLevel3Evdev || code == kVNSnowKeyLevel5Evdev) {
            xkb_state_update_key(state, xkc, XKB_KEY_DOWN);
            return;
        }
        char buf[64]{};
        int n = xkb_state_key_get_utf8(state, xkc, buf, sizeof(buf));
        if (n > 0) {
            std::u32string u32 = utf8ToU32(std::string_view(buf, static_cast<size_t>(n)));
            text.insert(cursorPos, u32);
            cursorPos += u32.size();
        }
        xkb_state_update_key(state, xkc, XKB_KEY_DOWN);
    }
};

std::string runCmd(const std::string& cmd) {
    FILE* pipe = ::popen(cmd.c_str(), "r");
    if (!pipe) return {};
    std::string out;
    char buf[256];
    while (::fgets(buf, sizeof(buf), pipe)) {
        out += buf;
    }
    ::pclose(pipe);
    return out;
}



uint16_t asciiToKeycode(char c, bool& shift) {
    shift = false;
    if (c >= 'A' && c <= 'Z') {
        shift = true;
        c = static_cast<char>(c - 'A' + 'a');
    }
    switch (c) {
        case 'a': return KEY_A;
        case 'b': return KEY_B;
        case 'c': return KEY_C;
        case 'd': return KEY_D;
        case 'e': return KEY_E;
        case 'f': return KEY_F;
        case 'g': return KEY_G;
        case 'h': return KEY_H;
        case 'i': return KEY_I;
        case 'j': return KEY_J;
        case 'k': return KEY_K;
        case 'l': return KEY_L;
        case 'm': return KEY_M;
        case 'n': return KEY_N;
        case 'o': return KEY_O;
        case 'p': return KEY_P;
        case 'q': return KEY_Q;
        case 'r': return KEY_R;
        case 's': return KEY_S;
        case 't': return KEY_T;
        case 'u': return KEY_U;
        case 'v': return KEY_V;
        case 'w': return KEY_W;
        case 'x': return KEY_X;
        case 'y': return KEY_Y;
        case 'z': return KEY_Z;
        case '1': return KEY_1;
        case '2': return KEY_2;
        case '3': return KEY_3;
        case '4': return KEY_4;
        case '5': return KEY_5;
        case '6': return KEY_6;
        case '7': return KEY_7;
        case '8': return KEY_8;
        case '9': return KEY_9;
        case '0': return KEY_0;
        case ' ': return KEY_SPACE;
        default: return 0;
    }
}

void drainDaemonOutput(int outEvFd, XkbScreenSimulator& screen, int waitMs = 15) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(waitMs);
    while (true) {
        auto now = std::chrono::steady_clock::now();
        int remMs = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        if (remMs < 0) remMs = 0;
        pollfd pfd{outEvFd, POLLIN, 0};
        if (::poll(&pfd, 1, remMs) <= 0) break;
        input_event evs[128];
        ssize_t rd = ::read(outEvFd, evs, sizeof(evs));
        if (rd <= 0) break;
        size_t count = static_cast<size_t>(rd) / sizeof(input_event);
        for (size_t i = 0; i < count; ++i) {
            if (evs[i].type == EV_KEY) {
                screen.onEvdevKey(evs[i].code, evs[i].value);
            }
        }
        auto afterActivity = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(15, std::min(waitMs, 40)));
        if (afterActivity > deadline) {
            deadline = afterActivity;
        }
    }
}

} // namespace

int main(int argc, char* argv[]) {
    if (!::getenv("VNSNOWKEY_ISOLATED_DBUS")) {
        ::setenv("VNSNOWKEY_ISOLATED_DBUS", "1", 1);
        ::execlp("dbus-run-session", "dbus-run-session", "--", argv[0], nullptr);
    }
    (void)argc;

    const std::string tmpDir = "/tmp/vnsnowkey_e2e_test_" + std::to_string(::getpid());
    std::filesystem::create_directories(tmpDir);

    XkbOverlay overlay;
    overlay.installOverlayFiles(tmpDir + "/xkb");

    Config cfg = Config::createDefault();
    cfg.autoRestoreEnglish = true;
    cfg.rememberPerAppLang = true;
    cfg.osdEnabled = false; // Avoid popping OSD during automated test
    bool updatedFf = false;
    for (auto& prof : cfg.appProfiles) {
        if (prof.appClass == "firefox") {
            prof.mode = AppMode::Default;
            prof.autocompleteFix = true;
            updatedFf = true;
            break;
        }
    }
    if (!updatedFf) {
        AppProfile ffProf;
        ffProf.appClass = "firefox";
        ffProf.mode = AppMode::Default;
        ffProf.autocompleteFix = true;
        cfg.appProfiles.push_back(ffProf);
    }
    cfg.saveToFile(tmpDir + "/vnsnowkey/config.toml");

    int inPair[2] = {-1, -1};
    int outPair[2] = {-1, -1};
    if (::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK, 0, inPair) < 0 ||
        ::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK, 0, outPair) < 0) {
        std::cerr << "[ERROR] socketpair failed: " << std::strerror(errno) << "\n";
        std::filesystem::remove_all(tmpDir);
        return 1;
    }

    VirtualInputDevice virtKbd;
    virtKbd.attachFd(inPair[1]);
    VirtualInputDevice virtMouse;
    virtMouse.attachFd(inPair[1]);

    // inPair[0] and outPair[0] must NOT have FD_CLOEXEC so child vnsnowkeyd inherits them across exec
    ::fcntl(inPair[0], F_SETFD, 0);
    ::fcntl(outPair[0], F_SETFD, 0);

    ::setenv("XDG_CONFIG_HOME", tmpDir.c_str(), 1);
    ::setenv("VNSNOWKEY_TEST_IN_FD", std::to_string(inPair[0]).c_str(), 1);
    ::setenv("VNSNOWKEY_TEST_OUT_FD", std::to_string(outPair[0]).c_str(), 1);
    ::setenv("VNSNOWKEY_ISOLATED_TEST", "1", 1);
    ::unsetenv("DISPLAY");
    ::unsetenv("WAYLAND_DISPLAY");
    ::unsetenv("XDG_CURRENT_DESKTOP");
    ::unsetenv("XDG_SESSION_TYPE");

    pid_t daemonPid = ::fork();
    if (daemonPid == 0) {
        ::close(inPair[1]);
        ::close(outPair[1]);
        ::execl("./build/vnsnowkeyd", "./build/vnsnowkeyd", nullptr);
        std::exit(127);
    }

    // Parent closes the child-side ends
    ::close(inPair[0]);
    ::close(outPair[0]);

    int outEvFd = outPair[1];

    // Wait briefly for D-Bus registration
    std::this_thread::sleep_for(std::chrono::milliseconds(150));

    // 1. Verify CLI D-Bus status
    std::string statusOut = runCmd("./build/vnsnowkey ctl status");
    EXPECT_BOOL_EQ(statusOut.find("\"vietnamese_enabled\":true") != std::string::npos, true);
    EXPECT_BOOL_EQ(statusOut.find("\"input_method\":\"Telex\"") != std::string::npos, true);

    XkbScreenSimulator screen;
    EXPECT_BOOL_EQ(screen.init(tmpDir), true);

    auto typePhysicalString = [&](const std::string& s) {
        for (char c : s) {
            bool shift = false;
            uint16_t kc = asciiToKeycode(c, shift);
            if (kc == 0) continue;
            if (shift) virtKbd.emitKey(KEY_LEFTSHIFT, 1);
            virtKbd.tapKey(kc);
            if (shift) virtKbd.emitKey(KEY_LEFTSHIFT, 0);
            drainDaemonOutput(outEvFd, screen, 10);
        }
        drainDaemonOutput(outEvFd, screen, 30);
    };

    // 2. Test full E2E pipeline: Virtual Physical Keyboard -> vnsnowkeyd (EvdevCapture -> BambooEngine -> UinputEmitter) -> Screen
    screen.text.clear();
    typePhysicalString("Tieengs Vieetj ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "Tiếng Việt ");

    // 3. Test Global Shortcut Ctrl+Shift via evdev (VI -> EN)
    virtKbd.emitKey(KEY_LEFTCTRL, 1);
    virtKbd.emitKey(KEY_LEFTSHIFT, 1);
    virtKbd.emitKey(KEY_LEFTSHIFT, 0);
    virtKbd.emitKey(KEY_LEFTCTRL, 0);
    drainDaemonOutput(outEvFd, screen, 40);

    statusOut = runCmd("./build/vnsnowkey ctl status");
    EXPECT_BOOL_EQ(statusOut.find("\"vietnamese_enabled\":false") != std::string::npos, true);

    screen.text.clear();
    typePhysicalString("Tieengs ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "Tieengs ");

    // 4. Test Global Shortcut Super+Space via evdev (EN -> VI)
    virtKbd.emitKey(KEY_LEFTMETA, 1);
    virtKbd.tapKey(KEY_SPACE);
    virtKbd.emitKey(KEY_LEFTMETA, 0);
    drainDaemonOutput(outEvFd, screen, 40);

    statusOut = runCmd("./build/vnsnowkey ctl status");
    EXPECT_BOOL_EQ(statusOut.find("\"vietnamese_enabled\":true") != std::string::npos, true);

    // 5. Test Mouse Click Buffer Reset via evdev
    screen.text.clear();
    typePhysicalString("hoa");
    virtMouse.emitKey(BTN_LEFT, 1);
    virtMouse.emitKey(BTN_LEFT, 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    typePhysicalString("s");
    // Because mouse click reset the buffer after "hoa", 's' must NOT add sắc tone to "hoa"!
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "hoas");

    // 6. Test Navigation Key (Up Arrow) Buffer Reset via evdev
    screen.clear();
    typePhysicalString("hoa");
    virtKbd.tapKey(KEY_UP);
    drainDaemonOutput(outEvFd, screen, 15);
    typePhysicalString("f");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "hoaf");
    typePhysicalString(" ");

    // 7. Test LỖI 2 E2E Backspace & Tone Editing via real evdev -> vnsnowkeyd -> uinput
    // Switch back to Telex first just in case
    runCmd("./build/vnsnowkey ctl im Telex");
    std::this_thread::sleep_for(std::chrono::milliseconds(30));

    auto pressBackspace = [&](int count = 1, bool burst = false) {
        for (int i = 0; i < count; ++i) {
            virtKbd.tapKey(KEY_BACKSPACE);
            if (!burst) drainDaemonOutput(outEvFd, screen, 12);
        }
        if (!burst) drainDaemonOutput(outEvFd, screen, 20);
    };

    // Repro A: "toans" -> "toán", Backspace -> "toá", "f" -> "toà", "n" -> "toàn"
    screen.text.clear();
    typePhysicalString("toans");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "toán");
    pressBackspace(1);
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "toá");
    typePhysicalString("f");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "toà");
    typePhysicalString("n ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "toàn ");

    // Repro B: "vieets" -> "viết", Backspace -> "viế", "j" -> "việ", "t" -> "việt"
    screen.text.clear();
    typePhysicalString("vieets");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "viết");
    pressBackspace(1);
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "viế");
    typePhysicalString("j");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "việ");
    typePhysicalString("t ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "việt ");

    // Repro B2: "yeens" -> "yến", Backspace -> "yế", "fn" -> "yền"
    screen.text.clear();
    typePhysicalString("yeens");
    pressBackspace(1);
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "yế");
    typePhysicalString("fn ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "yền ");

    // Consecutive Backspaces + continue typing
    screen.text.clear();
    typePhysicalString("tieengs");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "tiếng");
    pressBackspace(3);
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "ti");
    typePhysicalString("nhj ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "tịnh ");

    // Backspace until word empty (+ extra Backspace), then type new word in fresh field
    virtKbd.tapKey(KEY_UP);
    drainDaemonOutput(outEvFd, screen, 15);
    screen.clear();
    typePhysicalString("toans");
    pressBackspace(5);
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "");
    typePhysicalString("mowis ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "mới ");

    // Backspace with uppercase / Shift
    screen.text.clear();
    typePhysicalString("TOANS");
    pressBackspace(1);
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "TOÁ");
    typePhysicalString("FN ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "TOÀN ");

    screen.text.clear();
    typePhysicalString("Vieets");
    pressBackspace(1);
    typePhysicalString("Jt");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "Việt");
    typePhysicalString(" ");

    // Fast burst typing (>= 25 keys/s; ~500 keys/s) + Backspace + tone change while keeping evdev out queue drained
    auto drainNow = [&]() {
        input_event evs[128];
        while (true) {
            ssize_t rd = ::read(outEvFd, evs, sizeof(evs));
            if (rd <= 0) break;
            size_t count = static_cast<size_t>(rd) / sizeof(input_event);
            for (size_t i = 0; i < count; ++i) {
                if (evs[i].type == EV_KEY) {
                    screen.onEvdevKey(evs[i].code, evs[i].value);
                }
            }
        }
    };
    auto tapAsciiFast = [&](char c) {
        bool shift = false;
        uint16_t kc = asciiToKeycode(c, shift);
        if (kc == 0) return;
        if (shift) virtKbd.emitKey(KEY_LEFTSHIFT, 1);
        virtKbd.tapKey(kc);
        if (shift) virtKbd.emitKey(KEY_LEFTSHIFT, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        drainNow();
    };
    screen.text.clear();
    for (char c : std::string("toans")) tapAsciiFast(c);
    pressBackspace(1, true);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    drainNow();
    tapAsciiFast('f');
    tapAsciiFast('n');
    tapAsciiFast(' ');
    for (char c : std::string("vieets")) tapAsciiFast(c);
    pressBackspace(1, true);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    drainNow();
    tapAsciiFast('j');
    tapAsciiFast('t');
    tapAsciiFast(' ');
    drainDaemonOutput(outEvFd, screen, 120);
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "toàn việt ");

    // 7b. Test Browser URL bar autocompleteFix on Backspace via D-Bus Firefox focus + real uinput
    runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
           "org.vnsnowkey.Daemon.NotifyWindowFocus string:\"firefox\" string:\"firefox\" "
           "string:\"Mozilla Firefox\" string:\"w_firefox\"");
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    screen.text.clear();
    typePhysicalString("vie");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "vie");
    // Now press physical Backspace and verify raw emitted keycodes start with SPACE + BACKSPACE + BACKSPACE!
    virtKbd.tapKey(KEY_BACKSPACE);
    std::vector<uint16_t> bsKeySequence;
    auto bsDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(80);
    while (std::chrono::steady_clock::now() < bsDeadline) {
        pollfd pfd{outEvFd, POLLIN, 0};
        if (::poll(&pfd, 1, 20) <= 0) break;
        input_event evs[64];
        ssize_t rd = ::read(outEvFd, evs, sizeof(evs));
        if (rd <= 0) break;
        size_t count = static_cast<size_t>(rd) / sizeof(input_event);
        for (size_t i = 0; i < count; ++i) {
            if (evs[i].type == EV_KEY) {
                screen.onEvdevKey(evs[i].code, evs[i].value);
                if (evs[i].value == 1) {
                    bsKeySequence.push_back(evs[i].code);
                }
            }
        }
        bsDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(15);
    }
    EXPECT_BOOL_EQ(bsKeySequence.size() == 2 &&
                   bsKeySequence[0] == KEY_DELETE &&
                   bsKeySequence[1] == KEY_BACKSPACE,
                   true);
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "vi");
    // Continue typing "eets" + Backspace + "jt" in Firefox profile -> must yield "việt "!
    typePhysicalString("eets");
    pressBackspace(1);
    typePhysicalString("jt ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "việt ");
    // Return focus to a neutral app
    runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
           "org.vnsnowkey.Daemon.NotifyWindowFocus string:\"org.kde.kate\" string:\"kate\" "
           "string:\"Kate\" string:\"w_kate\"");
    std::this_thread::sleep_for(std::chrono::milliseconds(30));

    // 7c. Test auto-restored English Backspace + hold-repeat (value == 2) + Shift rollover via evdev
    screen.text.clear();
    typePhysicalString("windows");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "windows");
    pressBackspace(3);
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "wind");
    typePhysicalString("ows ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "windows ");

    screen.text.clear();
    typePhysicalString("autocomplete");
    pressBackspace(1);
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "autocomplet");
    typePhysicalString(" ");

    // Hold Backspace (press -> repeat value=2 across buffered word into empty buffer -> release) in a fresh field
    virtKbd.tapKey(KEY_UP);
    drainDaemonOutput(outEvFd, screen, 15);
    screen.clear();
    typePhysicalString("abcde");
    virtKbd.emitKey(KEY_BACKSPACE, 1);
    drainDaemonOutput(outEvFd, screen, 15);
    virtKbd.emitKey(KEY_BACKSPACE, 2);
    drainDaemonOutput(outEvFd, screen, 15);
    virtKbd.emitKey(KEY_BACKSPACE, 2);
    drainDaemonOutput(outEvFd, screen, 15);
    virtKbd.emitKey(KEY_BACKSPACE, 2);
    drainDaemonOutput(outEvFd, screen, 15);
    virtKbd.emitKey(KEY_BACKSPACE, 0);
    drainDaemonOutput(outEvFd, screen, 20);
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "a");

    // Continue holding/crossing from buffered word ("a"+"xy" -> "ãy", 2 displayed chars) past empty buffer natively
    typePhysicalString("xy");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "ãy");
    virtKbd.emitKey(KEY_BACKSPACE, 1);
    drainDaemonOutput(outEvFd, screen, 15); // "ã" (1 displayed char left)
    virtKbd.emitKey(KEY_BACKSPACE, 2);
    drainDaemonOutput(outEvFd, screen, 15); // "" (buffer now empty)
    virtKbd.emitKey(KEY_BACKSPACE, 2);
    drainDaemonOutput(outEvFd, screen, 15); // "" (crossed into empty buffer cleanly with no history)
    virtKbd.emitKey(KEY_BACKSPACE, 0);
    drainDaemonOutput(outEvFd, screen, 15);
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "");

    // Shift held slightly overlapping Backspace (uppercase rollover)
    screen.text.clear();
    typePhysicalString("TOANS");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "TOÁN");
    virtKbd.emitKey(KEY_LEFTSHIFT, 1);
    virtKbd.tapKey(KEY_BACKSPACE);
    virtKbd.emitKey(KEY_LEFTSHIFT, 0);
    drainDaemonOutput(outEvFd, screen, 20);
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "TOÁ");
    typePhysicalString("FN ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "TOÀN ");

    // 7d. E2E Cross-Space / Multi-word Backspace to re-tone previous word ("xoá lùi về sửa dấu")
    screen.text.clear();
    typePhysicalString("toans ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "toán ");
    pressBackspace(1); // delete ' ' -> active buffer restored to "toán"
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "toán");
    typePhysicalString("f "); // re-tone "toán" -> "toàn "
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "toàn ");

    screen.text.clear();
    typePhysicalString("vieets hocj");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "viết học");
    pressBackspace(4); // delete 'j','c','o','h',' ', restoring "viết" into active buffer!
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "viết");
    typePhysicalString("j "); // immediately re-tone "viết" -> "việt "
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "việt ");

    // Verify Up Arrow Key STILL resets history completely (Left/Right navigate inside tracked words)
    screen.clear();
    typePhysicalString("toans ");
    virtKbd.tapKey(KEY_UP);
    drainDaemonOutput(outEvFd, screen, 15);
    pressBackspace(2);
    typePhysicalString("f");
    EXPECT_BOOL_EQ(u32ToUtf8(screen.text) != "toàn", true);
    typePhysicalString(" ");

    // 7e. Arrow-key Left/Right/Delete editing + Custom Hotkeys via evdev & D-Bus ReloadConfig
    screen.clear();
    typePhysicalString("toans ");
    virtKbd.tapKey(KEY_LEFT); // Move left before Space ("toán| ")
    drainDaemonOutput(outEvFd, screen, 15);
    pressBackspace(1); // deletes 'n' -> "toá| "
    typePhysicalString("fn"); // "toàn| "
    virtKbd.tapKey(KEY_RIGHT); // "toàn |"
    drainDaemonOutput(outEvFd, screen, 15);
    typePhysicalString("nay ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "toàn nay ");

    screen.clear();
    typePhysicalString("toans hocj");
    for (int i = 0; i < 4; ++i) {
        virtKbd.tapKey(KEY_LEFT);
        drainDaemonOutput(outEvFd, screen, 12);
    }
    pressBackspace(1); // delete 'n' of "toán" before " học" -> "toá| học"
    typePhysicalString("fn"); // "toàn| học"
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "toàn học");

    // Mid-word Left + Delete + re-tone
    virtKbd.tapKey(KEY_UP);
    drainDaemonOutput(outEvFd, screen, 15);
    screen.clear();
    typePhysicalString("toans");
    virtKbd.tapKey(KEY_LEFT); // "toá|n"
    drainDaemonOutput(outEvFd, screen, 15);
    virtKbd.tapKey(KEY_DELETE); // deletes 'n' -> "toá|"
    drainDaemonOutput(outEvFd, screen, 15);
    typePhysicalString("f ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "toà ");

    // Mid-word arrow Left x2 + tone edit via XKB over uinput ("to|án" + 'f' -> "to|àn", "đư|ợc" + 's' -> "đư|ớc")
    screen.clear();
    typePhysicalString("toans");
    virtKbd.tapKey(KEY_LEFT);
    virtKbd.tapKey(KEY_LEFT);
    drainDaemonOutput(outEvFd, screen, 15);
    typePhysicalString("f");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "toàn");
    virtKbd.tapKey(KEY_RIGHT);
    virtKbd.tapKey(KEY_RIGHT);
    typePhysicalString(" hocj");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "toàn học");
    for (int i = 0; i < 6; ++i) virtKbd.tapKey(KEY_LEFT); // into "to|àn"
    drainDaemonOutput(outEvFd, screen, 15);
    typePhysicalString("s");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "toán học");

    virtKbd.tapKey(KEY_UP);
    drainDaemonOutput(outEvFd, screen, 15);
    screen.clear();
    typePhysicalString("dduwowcj");
    virtKbd.tapKey(KEY_LEFT);
    virtKbd.tapKey(KEY_LEFT);
    drainDaemonOutput(outEvFd, screen, 15);
    typePhysicalString("s");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "đước");

    // Held KEY_LEFT repeat (value == 2) on non-EV_REP fd resets safely without corrupting text
    virtKbd.tapKey(KEY_UP);
    drainDaemonOutput(outEvFd, screen, 15);
    screen.clear();
    typePhysicalString("toan ");
    virtKbd.emitKey(KEY_LEFT, 1);
    virtKbd.emitKey(KEY_LEFT, 2);
    virtKbd.emitKey(KEY_LEFT, 0);
    drainDaemonOutput(outEvFd, screen, 15);
    // Must not emit rogue Backspaces over stale word after repeat reset
    typePhysicalString("f");
    EXPECT_BOOL_EQ(u32ToUtf8(screen.text).find("ò") == std::string::npos, true);

    // Custom Hotkeys: update config to Alt+Shift, F8, Ctrl+Alt+F12 and ReloadConfig via CLI/D-Bus
    Config customHkCfg = Config::loadFromFile(tmpDir + "/vnsnowkey/config.toml");
    customHkCfg.shortcuts.togglePrimary = "Alt+Shift";
    customHkCfg.shortcuts.toggleSecondary = "F8";
    customHkCfg.shortcuts.panicSafeMode = "Ctrl+Alt+F12";
    customHkCfg.saveToFile(tmpDir + "/vnsnowkey/config.toml");
    runCmd("./build/vnsnowkey ctl reload");
    std::this_thread::sleep_for(std::chrono::milliseconds(30));

    // Tap Alt+Shift modifier-only chord -> must toggle VI -> EN
    virtKbd.emitKey(KEY_LEFTALT, 1);
    virtKbd.emitKey(KEY_LEFTSHIFT, 1);
    virtKbd.emitKey(KEY_LEFTSHIFT, 0);
    virtKbd.emitKey(KEY_LEFTALT, 0);
    drainDaemonOutput(outEvFd, screen, 30);
    EXPECT_BOOL_EQ(runCmd("./build/vnsnowkey ctl status").find("\"vietnamese_enabled\":false") != std::string::npos, true);

    // Tap custom F8 -> must toggle EN -> VI
    virtKbd.tapKey(KEY_F8);
    drainDaemonOutput(outEvFd, screen, 30);
    EXPECT_BOOL_EQ(runCmd("./build/vnsnowkey ctl status").find("\"vietnamese_enabled\":true") != std::string::npos, true);

    // Tap custom Ctrl+Alt+F12 -> must activate Safe Mode
    virtKbd.emitKey(KEY_LEFTCTRL, 1);
    virtKbd.emitKey(KEY_LEFTALT, 1);
    virtKbd.tapKey(KEY_F12);
    virtKbd.emitKey(KEY_LEFTALT, 0);
    virtKbd.emitKey(KEY_LEFTCTRL, 0);
    drainDaemonOutput(outEvFd, screen, 30);
    EXPECT_BOOL_EQ(runCmd("./build/vnsnowkey ctl status").find("\"safe_mode\":true") != std::string::npos, true);
    runCmd("./build/vnsnowkey ctl resume");
    std::this_thread::sleep_for(std::chrono::milliseconds(20));

    // 7f. E2E undo-backspace parity ("chaanss" + Backspace -> "chân", "ddd" + Backspace -> "d", etc.) & moder/shader/shift
    screen.clear();
    typePhysicalString("chaanss");
    pressBackspace(1);
    typePhysicalString(" ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "chân ");

    screen.clear();
    typePhysicalString("chaanss");
    pressBackspace(1);
    typePhysicalString("f ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "chần ");

    screen.clear();
    typePhysicalString("ddd");
    pressBackspace(1);
    typePhysicalString("a ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "da ");

    screen.clear();
    typePhysicalString("ddd");
    pressBackspace(1);
    typePhysicalString("d ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "đ ");

    screen.clear();
    typePhysicalString("taasns");
    pressBackspace(1);
    typePhysicalString(" ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "tân ");

    screen.clear();
    typePhysicalString("taasns ");
    pressBackspace(2);
    typePhysicalString(" ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "tấn ");

    screen.clear();
    typePhysicalString("moder shader shift ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "moder shader shift ");

    // Unlock spellcheck-locked words on Backspace (vowel-initial, >=2 typo chars, plain-ASCII prefix, and oă onsetless)
    screen.clear();
    typePhysicalString("uoongsk");
    pressBackspace(1);
    typePhysicalString(" ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "uống ");

    screen.clear();
    typePhysicalString("tieengskkk");
    pressBackspace(3);
    typePhysicalString(" ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "tiếng ");

    screen.clear();
    typePhysicalString("moters");
    pressBackspace(5);
    typePhysicalString("of ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "mò ");

    screen.clear();
    typePhysicalString("oawts ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "oắt ");

    // Even with auto_restore_english = false (spellcheck still ON), moder/shader/shift must not get bogus tones
    customHkCfg.autoRestoreEnglish = false;
    customHkCfg.saveToFile(tmpDir + "/vnsnowkey/config.toml");
    runCmd("./build/vnsnowkey ctl reload");
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    screen.clear();
    typePhysicalString("moder shader shift ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "moder shader shift ");
    customHkCfg.autoRestoreEnglish = true;
    customHkCfg.saveToFile(tmpDir + "/vnsnowkey/config.toml");
    runCmd("./build/vnsnowkey ctl reload");
    std::this_thread::sleep_for(std::chrono::milliseconds(20));

    // 7g. Test Ctrl never gets stuck on Ctrl+Alt+Super or Ctrl+Space hotkeys & Simple Telex w->w
    customHkCfg.inputMethod = "SimpleTelex"; // Legacy/GUI alias must normalize cleanly to "Simple Telex"
    customHkCfg.shortcuts.togglePrimary = "Ctrl+Alt+Super";
    customHkCfg.shortcuts.toggleSecondary = "Ctrl+Space";
    customHkCfg.saveToFile(tmpDir + "/vnsnowkey/config.toml");
    runCmd("./build/vnsnowkey ctl reload");
    std::this_thread::sleep_for(std::chrono::milliseconds(30));

    // Simple Telex in VI mode: standalone 'w' stays 'w', "uow" -> "ươ"
    screen.clear();
    typePhysicalString("w window uow ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "w window ươ ");

    // Hold Ctrl + Alt + Super, release Super first -> must toggle VI->EN AND immediately release Ctrl/Alt on uinput
    virtKbd.emitKey(KEY_LEFTCTRL, 1);
    virtKbd.emitKey(KEY_LEFTALT, 1);
    virtKbd.emitKey(KEY_LEFTMETA, 1);
    virtKbd.emitKey(KEY_LEFTMETA, 0);
    drainDaemonOutput(outEvFd, screen, 30);
    EXPECT_BOOL_EQ(runCmd("./build/vnsnowkey ctl status").find("\"vietnamese_enabled\":false") != std::string::npos, true);
    EXPECT_BOOL_EQ(xkb_state_mod_name_is_active(screen.state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) == 0, true);
    EXPECT_BOOL_EQ(xkb_state_mod_name_is_active(screen.state, XKB_MOD_NAME_ALT, XKB_STATE_MODS_EFFECTIVE) == 0, true);
    virtKbd.emitKey(KEY_LEFTALT, 0);
    virtKbd.emitKey(KEY_LEFTCTRL, 0);
    drainDaemonOutput(outEvFd, screen, 15);
    EXPECT_BOOL_EQ(xkb_state_mod_name_is_active(screen.state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) == 0, true);

    // Hold Ctrl, tap Space (Ctrl+Space hotkey) -> toggles EN->VI AND releases Ctrl immediately BEFORE Ctrl UP arrives!
    virtKbd.emitKey(KEY_LEFTCTRL, 1);
    virtKbd.tapKey(KEY_SPACE);
    drainDaemonOutput(outEvFd, screen, 30);
    EXPECT_BOOL_EQ(runCmd("./build/vnsnowkey ctl status").find("\"vietnamese_enabled\":true") != std::string::npos, true);
    EXPECT_BOOL_EQ(xkb_state_mod_name_is_active(screen.state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) == 0, true);
    screen.clear();
    virtKbd.tapKey(KEY_A);
    drainDaemonOutput(outEvFd, screen, 15);
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "a");
    virtKbd.emitKey(KEY_LEFTCTRL, 0);
    drainDaemonOutput(outEvFd, screen, 15);
    typePhysicalString(" ");

    // Normal Ctrl press after releasing must still activate Ctrl modifier as usual
    virtKbd.emitKey(KEY_LEFTCTRL, 1);
    drainDaemonOutput(outEvFd, screen, 15);
    EXPECT_BOOL_EQ(xkb_state_mod_name_is_active(screen.state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) != 0, true);
    virtKbd.emitKey(KEY_LEFTCTRL, 0);
    drainDaemonOutput(outEvFd, screen, 15);

    // 7h. E2E CapsLock ON: both ASCII and Vietnamese letters stay 100% uppercase (no chÀO / CHÀo / TẤn bug!)
    virtKbd.tapKey(KEY_CAPSLOCK);
    drainDaemonOutput(outEvFd, screen, 20);
    screen.clear();
    typePhysicalString("xin chaof hoof taans truyeefn ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "XIN CHÀO HỒ TẤN TRUYỀN ");
    virtKbd.tapKey(KEY_CAPSLOCK);
    drainDaemonOutput(outEvFd, screen, 20);
    screen.clear();
    typePhysicalString("xin chaof ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "xin chào ");
    drainDaemonOutput(outEvFd, screen, 15);
    EXPECT_BOOL_EQ(xkb_state_mod_name_is_active(screen.state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) == 0, true);

    customHkCfg.inputMethod = "Telex";
    customHkCfg.autoRestoreEnglish = true;
    customHkCfg.saveToFile(tmpDir + "/vnsnowkey/config.toml");
    runCmd("./build/vnsnowkey ctl reload");
    std::this_thread::sleep_for(std::chrono::milliseconds(20));

    // Verify default config uses zero per-SYN delay (eliminates multi-frame flicker) and enables clean browser autocompleteFix
    Config defCfg = Config::createDefault();
    const AppProfile* defFf = defCfg.findProfileForApp("org.mozilla.firefox");
    const AppProfile* defBrave = defCfg.findProfileForApp("brave-browser");
    EXPECT_BOOL_EQ(defCfg.defaultDelayUs == 0, true);
    EXPECT_BOOL_EQ(defFf != nullptr && defFf->autocompleteFix && defFf->delayUs == 0, true);
    EXPECT_BOOL_EQ(defBrave != nullptr && defBrave->autocompleteFix && defBrave->delayUs == 0, true);
    Config v5Cfg = Config::fromToml(
        "[general]\nconfig_version = 5\n"
        "[[app_profiles]]\napp_class = \"firefox\"\nmode = \"default\"\ndelay_us = 0\nautocomplete_fix = true\n");
    const AppProfile* v5Ff = v5Cfg.findProfileForApp("firefox");
    EXPECT_BOOL_EQ(v5Cfg.configVersion == Config::kCurrentConfigVersion &&
                       v5Ff != nullptr && v5Ff->delayUs == 0,
                   true);

    // 8. Test switching Input Method to VNI via CLI D-Bus
    runCmd("./build/vnsnowkey ctl im VNI");
    screen.text.clear();
    typePhysicalString("Viet65 Nam ");
    EXPECT_STR_EQ(u32ToUtf8(screen.text), "Việt Nam ");

    // 8. Test Panic Stop / Safe Mode & Resume via CLI D-Bus
    runCmd("./build/vnsnowkey ctl panic");
    statusOut = runCmd("./build/vnsnowkey ctl status");
    EXPECT_BOOL_EQ(statusOut.find("\"safe_mode\":true") != std::string::npos, true);
    runCmd("./build/vnsnowkey ctl resume");
    statusOut = runCmd("./build/vnsnowkey ctl status");
    EXPECT_BOOL_EQ(statusOut.find("\"safe_mode\":false") != std::string::npos, true);

    // 8b. Test AppMode::GameMode E2E: raw hold pass-through (W press/repeat/release) for allowed game only
    {
        AppProfile mcProf;
        mcProf.appClass = "minecraft";
        mcProf.mode = AppMode::GameMode;
        customHkCfg.appProfiles.push_back(mcProf);
        customHkCfg.vietnameseEnabled = true;
        customHkCfg.inputMethod = "Telex";
        customHkCfg.saveToFile(tmpDir + "/vnsnowkey/config.toml");
        runCmd("./build/vnsnowkey ctl reload");
        std::this_thread::sleep_for(std::chrono::milliseconds(20));

        runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
               "org.vnsnowkey.Daemon.NotifyWindowFocus string:\"minecraft\" string:\"minecraft\" "
               "string:\"Minecraft* 1.21\" string:\"w_mc\"");
        std::this_thread::sleep_for(std::chrono::milliseconds(30));

        std::string mcStatus = runCmd("./build/vnsnowkey ctl status");
        EXPECT_BOOL_EQ(mcStatus.find("\"game_mode_active\":true") != std::string::npos, true);
        EXPECT_BOOL_EQ(mcStatus.find("\"game_chat_active\":false") != std::string::npos, true);

        // Drain any stale output, then hold KEY_W: press(1), repeat(2), release(0)
        drainDaemonOutput(outEvFd, screen, 15);
        virtKbd.emitKey(KEY_W, 1);
        virtKbd.emitKey(KEY_W, 2);
        virtKbd.emitKey(KEY_W, 0);

        std::vector<int32_t> wValues;
        auto mcDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(80);
        while (std::chrono::steady_clock::now() < mcDeadline) {
            pollfd pfd{outEvFd, POLLIN, 0};
            if (::poll(&pfd, 1, 20) <= 0) break;
            input_event evs[64];
            ssize_t rd = ::read(outEvFd, evs, sizeof(evs));
            if (rd <= 0) break;
            size_t count = static_cast<size_t>(rd) / sizeof(input_event);
            for (size_t i = 0; i < count; ++i) {
                if (evs[i].type == EV_KEY && evs[i].code == KEY_W) {
                    wValues.push_back(evs[i].value);
                }
            }
        }
        EXPECT_BOOL_EQ(wValues.size() == 3, true);
        if (wValues.size() == 3) {
            EXPECT_BOOL_EQ(wValues[0] == 1 && wValues[1] == 2 && wValues[2] == 0, true);
        }

        // Signal-only detection: 't' and '/' must NOT force game_chat_active on their own
        customHkCfg.inputMethod = "Simple Telex";
        customHkCfg.saveToFile(tmpDir + "/vnsnowkey/config.toml");
        runCmd("./build/vnsnowkey ctl reload");
        std::this_thread::sleep_for(std::chrono::milliseconds(20));

        screen.clear();
        virtKbd.tapKey(KEY_T);
        virtKbd.tapKey(KEY_SLASH);
        drainDaemonOutput(outEvFd, screen, 20);
        EXPECT_BOOL_EQ(runCmd("./build/vnsnowkey ctl status").find("\"game_chat_active\":false") != std::string::npos, true);

        // Compositor signal (Wayland IM bridge or cursor visibility) activates Vietnamese chat cleanly.
        // Keep the D-Bus connection open across the active window just like vnsnowkey-im does,
        // otherwise DaemonServer's imBridgeWatcher_ treats an immediate disconnect as bridge exit.
        sd_bus* imBus = nullptr;
        EXPECT_BOOL_EQ(sd_bus_open_user(&imBus) >= 0 && imBus != nullptr, true);
        auto callImState = [&](bool active, bool alive) {
            if (!imBus) {
                return false;
            }
            sd_bus_error err = SD_BUS_ERROR_NULL;
            sd_bus_message* reply = nullptr;
            int rc = sd_bus_call_method(
                imBus,
                "org.vnsnowkey.Daemon",
                "/org/vnsnowkey/Daemon",
                "org.vnsnowkey.Daemon",
                "NotifyInputMethodState",
                &err,
                &reply,
                "bb",
                active ? 1 : 0,
                alive ? 1 : 0);
            sd_bus_error_free(&err);
            sd_bus_message_unref(reply);
            sd_bus_flush(imBus);
            return rc >= 0;
        };

        EXPECT_BOOL_EQ(callImState(true, true), true);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        EXPECT_BOOL_EQ(runCmd("./build/vnsnowkey ctl status").find("\"game_chat_active\":true") != std::string::npos, true);
        screen.clear();
        typePhysicalString("taasn truyeefn");
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "tấn truyền");

        EXPECT_BOOL_EQ(callImState(false, false), true);
        if (imBus) {
            sd_bus_flush_close_unref(imBus);
            imBus = nullptr;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        EXPECT_BOOL_EQ(runCmd("./build/vnsnowkey ctl status").find("\"game_chat_active\":false") != std::string::npos, true);

        // Stuck-visible DesktopCursor (Mutter/QEMU/mouse-click menu close): Esc or held KEY_W repeat (value == 2)
        // must never deadlock and must restore raw WASD pass-through.
        runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
               "org.vnsnowkey.Daemon.NotifyDesktopCursorVisible boolean:false");
        runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
               "org.vnsnowkey.Daemon.NotifyDesktopCursorVisible boolean:true");
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        EXPECT_BOOL_EQ(runCmd("./build/vnsnowkey ctl status").find("\"game_chat_active\":true") != std::string::npos, true);

        // 1) Pressing Esc while cursor stays visible overrides stuck cursor cleanly without deadlocking
        virtKbd.tapKey(KEY_ESC);
        drainDaemonOutput(outEvFd, screen, 20);
        EXPECT_BOOL_EQ(runCmd("./build/vnsnowkey ctl status").find("\"game_chat_active\":false") != std::string::npos, true);

        // 2) After sustained hidden cursor (>= 300ms) -> visible cursor re-arms chat, holding KEY_W repeat (value == 2) rescues movement
        runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
               "org.vnsnowkey.Daemon.NotifyDesktopCursorVisible boolean:false");
        std::this_thread::sleep_for(std::chrono::milliseconds(330));
        runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
               "org.vnsnowkey.Daemon.NotifyDesktopCursorVisible boolean:true");
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        EXPECT_BOOL_EQ(runCmd("./build/vnsnowkey ctl status").find("\"game_chat_active\":true") != std::string::npos, true);
        drainDaemonOutput(outEvFd, screen, 10);
        virtKbd.emitKey(KEY_W, 1);
        virtKbd.emitKey(KEY_W, 2);
        virtKbd.emitKey(KEY_W, 0);
        drainDaemonOutput(outEvFd, screen, 25);
        EXPECT_BOOL_EQ(runCmd("./build/vnsnowkey ctl status").find("\"game_chat_active\":false") != std::string::npos, true);

        // 3) Sneaking (Shift+W repeat) also rescues out of stuck-cursor chat mode, and Flatpak PrismLauncher matches Minecraft
        runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
               "org.vnsnowkey.Daemon.NotifyDesktopCursorVisible boolean:false");
        std::this_thread::sleep_for(std::chrono::milliseconds(330));
        runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
               "org.vnsnowkey.Daemon.NotifyDesktopCursorVisible boolean:true");
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        EXPECT_BOOL_EQ(runCmd("./build/vnsnowkey ctl status").find("\"game_chat_active\":true") != std::string::npos, true);
        virtKbd.emitKey(KEY_LEFTSHIFT, 1);
        virtKbd.emitKey(KEY_W, 1);
        virtKbd.emitKey(KEY_W, 2);
        virtKbd.emitKey(KEY_W, 0);
        virtKbd.emitKey(KEY_LEFTSHIFT, 0);
        drainDaemonOutput(outEvFd, screen, 25);
        EXPECT_BOOL_EQ(runCmd("./build/vnsnowkey ctl status").find("\"game_chat_active\":false") != std::string::npos, true);

        runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
               "org.vnsnowkey.Daemon.NotifyWindowFocus string:\"org.prismlauncher.PrismLauncher\" "
               "string:\"org.prismlauncher.PrismLauncher\" string:\"Minecraft* 26.3 - Multiplayer\" string:\"99\"");
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        EXPECT_BOOL_EQ(runCmd("./build/vnsnowkey ctl status").find("\"game_mode_active\":true") != std::string::npos, true);

        // Switch back to Telex before kate test
        customHkCfg.inputMethod = "Telex";
        customHkCfg.saveToFile(tmpDir + "/vnsnowkey/config.toml");
        runCmd("./build/vnsnowkey ctl reload");
        std::this_thread::sleep_for(std::chrono::milliseconds(20));

        // Focus a regular app -> GameMode turns off and Vietnamese typing resumes immediately
        runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
               "org.vnsnowkey.Daemon.NotifyWindowFocus string:\"org.kde.kate\" string:\"kate\" "
               "string:\"Notes.txt\" string:\"w_kate\"");
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        std::string kateStatus = runCmd("./build/vnsnowkey ctl status");
        EXPECT_BOOL_EQ(kateStatus.find("\"game_mode_active\":false") != std::string::npos, true);
        screen.clear();
        typePhysicalString("tooi ");
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "tôi ");

        // 8b. Test resetOnMouseClick = false via real evdev mouse + kbd (no lost Vietnamese, no "eejtnam" jump)
        customHkCfg.resetOnMouseClick = false;
        customHkCfg.saveToFile(tmpDir + "/vnsnowkey/config.toml");
        runCmd("./build/vnsnowkey ctl reload");
        std::this_thread::sleep_for(std::chrono::milliseconds(20));

        // 8b-1. English/invalid word before click must NOT lock Vietnamese in new field
        screen.clear();
        typePhysicalString("fedora");
        virtMouse.emitKey(BTN_LEFT, 1);
        virtMouse.emitKey(BTN_LEFT, 0);
        drainDaemonOutput(outEvFd, screen, 15);
        screen.clear();
        typePhysicalString("tieengs vieejt ");
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "tiếng việt ");

        // 8b-2. Uncommitted Vietnamese word before click + diverging new word must NOT concatenate or jump
        screen.clear();
        typePhysicalString("vieejt");
        virtMouse.emitKey(BTN_LEFT, 1);
        virtMouse.emitKey(BTN_LEFT, 0);
        drainDaemonOutput(outEvFd, screen, 15);
        screen.clear();
        typePhysicalString("nam ");
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "nam ");

        // 8b-3. Clicking in place still allows continuing the active word ("hoa" + click + "s" => "hoá")
        screen.clear();
        typePhysicalString("hoa");
        virtMouse.emitKey(BTN_LEFT, 1);
        virtMouse.emitKey(BTN_LEFT, 0);
        drainDaemonOutput(outEvFd, screen, 15);
        typePhysicalString("s ");
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "hoá ");

        // 8b-4. BTN_RIGHT resets safely even with resetOnMouseClick = false
        screen.clear();
        typePhysicalString("hoa");
        virtMouse.emitKey(BTN_RIGHT, 1);
        virtMouse.emitKey(BTN_RIGHT, 0);
        drainDaemonOutput(outEvFd, screen, 15);
        typePhysicalString("s ");
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "hoas ");

        // 8b-5. resetOnNavigationKeys=false must STILL reset buffer on Enter/Tab/Esc and browser autocompleteFix
        customHkCfg.resetOnNavigationKeys = false;
        customHkCfg.autoRestoreEnglish = false;
        customHkCfg.saveToFile(tmpDir + "/vnsnowkey/config.toml");
        runCmd("./build/vnsnowkey ctl reload");
        std::this_thread::sleep_for(std::chrono::milliseconds(20));

        screen.clear();
        typePhysicalString("ok");
        virtKbd.tapKey(KEY_ENTER);
        drainDaemonOutput(outEvFd, screen, 15);
        screen.clear();
        typePhysicalString("tieengs vieejt ");
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "tiếng việt ");

        screen.clear();
        typePhysicalString("ok");
        virtKbd.tapKey(KEY_TAB);
        drainDaemonOutput(outEvFd, screen, 15);
        screen.clear();
        typePhysicalString("chaof ");
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "chào ");

        // Browser (autocompleteFix=true) + resetOnNavigationKeys=false: Left/Enter must reset safely
        runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
               "org.vnsnowkey.Daemon.NotifyWindowFocus string:\"org.mozilla.firefox\" string:\"firefox\" "
               "string:\"Firefox\" string:\"w_ff_nav\"");
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        screen.clear();
        typePhysicalString("google");
        virtKbd.tapKey(KEY_LEFT);
        drainDaemonOutput(outEvFd, screen, 15);
        screen.clear();
        typePhysicalString("tooi ");
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "tôi ");

        // 8b-6. Ctrl+Alt + mouse wheel scroll (or BTN_SIDE) must NOT trigger Ctrl+Alt toggle VI->EN
        customHkCfg.shortcuts.togglePrimary = "Ctrl+Alt";
        customHkCfg.saveToFile(tmpDir + "/vnsnowkey/config.toml");
        runCmd("./build/vnsnowkey ctl reload");
        std::this_thread::sleep_for(std::chrono::milliseconds(20));

        virtKbd.emitKey(KEY_LEFTCTRL, 1);
        virtKbd.emitKey(KEY_LEFTALT, 1);
        virtMouse.emitRel(REL_WHEEL, 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        virtKbd.emitKey(KEY_LEFTALT, 0);
        virtKbd.emitKey(KEY_LEFTCTRL, 0);
        drainDaemonOutput(outEvFd, screen, 25);
        EXPECT_BOOL_EQ(runCmd("./build/vnsnowkey ctl status").find("\"vietnamese_enabled\":true") != std::string::npos, true);

        // Ctrl+Alt + BTN_SIDE must also cancel pending Ctrl+Alt chord
        virtKbd.emitKey(KEY_LEFTCTRL, 1);
        virtKbd.emitKey(KEY_LEFTALT, 1);
        virtMouse.emitKey(BTN_SIDE, 1);
        virtMouse.emitKey(BTN_SIDE, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        virtKbd.emitKey(KEY_LEFTALT, 0);
        virtKbd.emitKey(KEY_LEFTCTRL, 0);
        drainDaemonOutput(outEvFd, screen, 25);
        EXPECT_BOOL_EQ(runCmd("./build/vnsnowkey ctl status").find("\"vietnamese_enabled\":true") != std::string::npos, true);

        // Plain Ctrl+Alt (without wheel/side button) still toggles VI -> EN, and unseen app stays VI!
        virtKbd.emitKey(KEY_LEFTCTRL, 1);
        virtKbd.emitKey(KEY_LEFTALT, 1);
        virtKbd.emitKey(KEY_LEFTALT, 0);
        virtKbd.emitKey(KEY_LEFTCTRL, 0);
        drainDaemonOutput(outEvFd, screen, 25);
        EXPECT_BOOL_EQ(runCmd("./build/vnsnowkey ctl status").find("\"vietnamese_enabled\":false") != std::string::npos, true);

        // Switching to a brand-new unseen Default app must still get VI despite Konsole/Firefox toggled EN!
        runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
               "org.vnsnowkey.Daemon.NotifyWindowFocus string:\"org.kde.kwrite\" string:\"kwrite\" "
               "string:\"Untitled\" string:\"w_kwrite\"");
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        EXPECT_BOOL_EQ(runCmd("./build/vnsnowkey ctl status").find("\"vietnamese_enabled\":true") != std::string::npos, true);

        // 8b-7. Fast burst typing in Brave & Firefox with unified 1200us pacing and no Space+Bksp autocompleteFix
        Config fastCfg = Config::createDefault();
        fastCfg.autoRestoreEnglish = true;
        fastCfg.rememberPerAppLang = true;
        fastCfg.osdEnabled = false;
        fastCfg.saveToFile(tmpDir + "/vnsnowkey/config.toml");
        runCmd("./build/vnsnowkey ctl reload");
        std::this_thread::sleep_for(std::chrono::milliseconds(25));

        auto typeBurstWords = [&](const std::vector<std::string>& words) {
            for (const std::string& w : words) {
                for (char c : w) {
                    bool shift = false;
                    uint16_t kc = asciiToKeycode(c, shift);
                    if (kc == 0) continue;
                    if (shift) virtKbd.emitKey(KEY_LEFTSHIFT, 1);
                    virtKbd.tapKey(kc);
                    if (shift) virtKbd.emitKey(KEY_LEFTSHIFT, 0);
                }
                drainDaemonOutput(outEvFd, screen, 40);
            }
        };

        runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
               "org.vnsnowkey.Daemon.NotifyWindowFocus string:\"Brave-browser\" string:\"brave-browser\" "
               "string:\"Google Search - Brave\" string:\"w_brave\"");
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        screen.clear();
        typeBurstWords({"Tieengs ", "Vieetj ", "trinhf ", "duyeetj ", "gox ", "nhanh "});
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "Tiếng Việt trình duyệt gõ nhanh ");

        runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
               "org.vnsnowkey.Daemon.NotifyWindowFocus string:\"org.mozilla.firefox\" string:\"firefox\" "
               "string:\"Mozilla Firefox\" string:\"w_ff_fast\"");
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        runCmd("./build/vnsnowkey ctl vi");
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        screen.clear();
        typeBurstWords({"Ddoongf ", "booj ", "X11 ", "vaf ", "Wayland "});
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "Đồng bộ X11 và Wayland ");

        // 8b-8. Continuous zero-pause multi-word burst through Async OutputWorker + PassTap micro-pacing
        // + Anti-Loss telemetry fields ("xkb_auto_heals", "stuck_mod_recoveries", "vi_inactive_reason")
        const std::string statusViJson = runCmd("./build/vnsnowkey ctl status");
        EXPECT_BOOL_EQ(statusViJson.find("\"xkb_auto_heals\":") != std::string::npos, true);
        EXPECT_BOOL_EQ(statusViJson.find("\"stuck_mod_recoveries\":") != std::string::npos, true);
        EXPECT_BOOL_EQ(statusViJson.find("\"vi_inactive_reason\":\"none\"") != std::string::npos, true);

        screen.clear();
        const std::string continuousBurst = "Tieengs Vieetj ddoongf booj khoong maast chuwx khoong maast daasu ";
        std::atomic<bool> burstReaderStop{false};
        std::thread burstReader([&]() {
            while (!burstReaderStop.load(std::memory_order_acquire)) {
                pollfd pfd{outEvFd, POLLIN, 0};
                if (::poll(&pfd, 1, 2) > 0) {
                    input_event evs[128];
                    ssize_t rd = ::read(outEvFd, evs, sizeof(evs));
                    if (rd > 0) {
                        size_t cnt = static_cast<size_t>(rd) / sizeof(input_event);
                        for (size_t i = 0; i < cnt; ++i) {
                            if (evs[i].type == EV_KEY) {
                                screen.onEvdevKey(evs[i].code, evs[i].value);
                            }
                        }
                    }
                }
            }
        });
        for (char c : continuousBurst) {
            bool shift = false;
            uint16_t kc = asciiToKeycode(c, shift);
            if (kc == 0) continue;
            if (shift) virtKbd.emitKey(KEY_LEFTSHIFT, 1);
            virtKbd.tapKey(kc);
            if (shift) virtKbd.emitKey(KEY_LEFTSHIFT, 0);
            // ~166 keys/sec (~2,000 WPM) uninterrupted continuous burst
            std::this_thread::sleep_for(std::chrono::milliseconds(6));
        }
        // Wait for async outputThread_ to emit all queued Vietnamese transforms + tail taps
        std::this_thread::sleep_for(std::chrono::milliseconds(350));
        burstReaderStop.store(true, std::memory_order_release);
        burstReader.join();
        drainDaemonOutput(outEvFd, screen, 40);
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "Tiếng Việt đồng bộ không mất chữ không mất dấu ");

        runCmd("./build/vnsnowkey ctl en");
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        EXPECT_BOOL_EQ(runCmd("./build/vnsnowkey ctl status").find("\"vi_inactive_reason\":\"user_or_per_app_en\"") != std::string::npos, true);

        // 8b-9. Test defaults: rememberPerAppLang = true and test synchronization when rememberPerAppLang = false
        Config defaultSyncCfg = Config::createDefault();
        EXPECT_BOOL_EQ(defaultSyncCfg.rememberPerAppLang == true, true);
        EXPECT_BOOL_EQ(defaultSyncCfg.autoRestoreEnglish == false, true);
        defaultSyncCfg.rememberPerAppLang = false; // explicitly test global sync
        defaultSyncCfg.osdEnabled = false;
        defaultSyncCfg.saveToFile(tmpDir + "/vnsnowkey/config.toml");
        runCmd("./build/vnsnowkey ctl reload");
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        runCmd("./build/vnsnowkey ctl en");
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        // Switching to any other app keeps EN because it's globally synchronized!
        runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
               "org.vnsnowkey.Daemon.NotifyWindowFocus string:\"org.kde.kwrite\" string:\"kwrite\" "
               "string:\"Untitled\" string:\"w_kwrite\"");
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        EXPECT_BOOL_EQ(runCmd("./build/vnsnowkey ctl status").find("\"vietnamese_enabled\":false") != std::string::npos, true);
        runCmd("./build/vnsnowkey ctl vi");
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        EXPECT_BOOL_EQ(runCmd("./build/vnsnowkey ctl status").find("\"vietnamese_enabled\":true") != std::string::npos, true);

        // 8b-10. Browser mid-sentence editing must NOT lose trailing characters via KEY_DELETE
        Config midCfg = Config::createDefault();
        midCfg.autoRestoreEnglish = false;
        midCfg.resetOnNavigationKeys = false;
        midCfg.resetOnMouseClick = false;
        midCfg.osdEnabled = false;
        midCfg.saveToFile(tmpDir + "/vnsnowkey/config.toml");
        runCmd("./build/vnsnowkey ctl reload");
        std::this_thread::sleep_for(std::chrono::milliseconds(25));

        runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
               "org.vnsnowkey.Daemon.NotifyWindowFocus string:\"org.mozilla.firefox\" string:\"firefox\" "
               "string:\"Mozilla Firefox\" string:\"w_ff_mid\"");
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        runCmd("./build/vnsnowkey ctl vi");
        std::this_thread::sleep_for(std::chrono::milliseconds(15));

        // 8b-10a. Arrow Left in browser: "xin chaof" -> Left 4 -> insert "tooi " => "xin tôi chào" (NO 'c' lost!)
        screen.clear();
        typePhysicalString("xin chaof");
        for (int i = 0; i < 4; ++i) {
            virtKbd.tapKey(KEY_LEFT);
            drainDaemonOutput(outEvFd, screen, 12);
        }
        typePhysicalString("tooi ");
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "xin tôi chào");

        // 8b-10b. Mouse click in browser: "xin chaof" -> click before "chaof" -> insert multi-word "tooi raatj " => "xin tôi rất chào"
        screen.clear();
        typePhysicalString("xin chaof");
        virtMouse.emitKey(BTN_LEFT, 1);
        virtMouse.emitKey(BTN_LEFT, 0);
        drainDaemonOutput(outEvFd, screen, 15);
        screen.cursorPos = 4; // simulate cursor placed right before "chào"
        typePhysicalString("tooi raats ");
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "xin tôi rất chào");

        // 8b-10c. Home key in browser: "chaof" -> Home -> type "xin " => "xin chào"
        midCfg.resetOnNavigationKeys = true;
        midCfg.saveToFile(tmpDir + "/vnsnowkey/config.toml");
        runCmd("./build/vnsnowkey ctl reload");
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        screen.clear();
        typePhysicalString("chaof");
        virtKbd.tapKey(KEY_HOME);
        drainDaemonOutput(outEvFd, screen, 15);
        typePhysicalString("xin ");
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "xin chào");
        // Verify typing "tooi " after Home + "xin " still preserves 'c' of "chào" ("xin tôi chào")
        virtKbd.tapKey(KEY_HOME);
        drainDaemonOutput(outEvFd, screen, 15);
        typePhysicalString("tooi ");
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "tôi xin chào");

        // 8b-10d. Wayland NotifyInputContext: selection (d[ocs.google.com]) allows KEY_DELETE, mid-text forbids it
        virtKbd.tapKey(KEY_ENTER);
        drainDaemonOutput(outEvFd, screen, 15);
        runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
               "org.vnsnowkey.Daemon.NotifyInputContext boolean:true boolean:true boolean:false boolean:true");
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        screen.clear();
        typePhysicalString("dd");
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "đ");

        // Clear selection -> mid-sentence context (hasTextAfterCursor = true) blocks KEY_DELETE even after BTN_LEFT
        virtMouse.emitKey(BTN_LEFT, 1);
        virtMouse.emitKey(BTN_LEFT, 0);
        drainDaemonOutput(outEvFd, screen, 15);
        runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
               "org.vnsnowkey.Daemon.NotifyInputContext boolean:true boolean:false boolean:true boolean:false");
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        screen.clear();
        screen.text = utf8ToU32("chào");
        screen.cursorPos = 0;
        typePhysicalString("tooi ");
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "tôi chào");

        // Reset IM context before shutdown
        runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
               "org.vnsnowkey.Daemon.NotifyInputContext boolean:false boolean:false boolean:false boolean:false");
        std::this_thread::sleep_for(std::chrono::milliseconds(15));

        // 8b-10e. Explicit autocomplete_fix = false in Firefox profile must be honored (no KEY_DELETE emitted)
        Config noFixCfg = Config::createDefault();
        noFixCfg.osdEnabled = false;
        for (auto& p : noFixCfg.appProfiles) {
            if (p.appClass == "firefox") {
                p.autocompleteFix = false;
            }
        }
        noFixCfg.saveToFile(tmpDir + "/vnsnowkey/config.toml");
        runCmd("./build/vnsnowkey ctl reload");
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        screen.clear();
        typePhysicalString("vie");
        virtKbd.tapKey(KEY_BACKSPACE);
        std::vector<uint16_t> noFixKeys;
        auto nfDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(80);
        while (std::chrono::steady_clock::now() < nfDeadline) {
            pollfd pfd{outEvFd, POLLIN, 0};
            if (::poll(&pfd, 1, 20) <= 0) break;
            input_event evs[64];
            ssize_t rd = ::read(outEvFd, evs, sizeof(evs));
            if (rd <= 0) break;
            size_t count = static_cast<size_t>(rd) / sizeof(input_event);
            for (size_t i = 0; i < count; ++i) {
                if (evs[i].type == EV_KEY) {
                    screen.onEvdevKey(evs[i].code, evs[i].value);
                    if (evs[i].value == 1) noFixKeys.push_back(evs[i].code);
                }
            }
            nfDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(15);
        }
        EXPECT_BOOL_EQ(std::find(noFixKeys.begin(), noFixKeys.end(), KEY_DELETE) == noFixKeys.end(), true);
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "vi");

        // 8b-10f. Mouse click (BTN_LEFT) in Firefox URL/Search bar -> SpaceBackspace cancels inline
        // autocomplete (no "dđ"), while Ctrl+L uses KeyDelete (no Space)!
        Config urlCfg = Config::createDefault();
        urlCfg.osdEnabled = false;
        urlCfg.saveToFile(tmpDir + "/vnsnowkey/config.toml");
        runCmd("./build/vnsnowkey ctl reload");
        std::this_thread::sleep_for(std::chrono::milliseconds(20));

        // After BTN_LEFT click: second 'd' must emit KEY_SPACE + KEY_BACKSPACE + KEY_BACKSPACE (not KEY_DELETE)
        virtMouse.emitKey(BTN_LEFT, 1);
        virtMouse.emitKey(BTN_LEFT, 0);
        drainDaemonOutput(outEvFd, screen, 15);
        screen.clear();
        typePhysicalString("d");
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "d");
        virtKbd.tapKey(KEY_D);
        std::vector<uint16_t> clickUrlKeys;
        auto clickDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(80);
        while (std::chrono::steady_clock::now() < clickDeadline) {
            pollfd pfd{outEvFd, POLLIN, 0};
            if (::poll(&pfd, 1, 20) <= 0) break;
            input_event evs[64];
            ssize_t rd = ::read(outEvFd, evs, sizeof(evs));
            if (rd <= 0) break;
            size_t count = static_cast<size_t>(rd) / sizeof(input_event);
            for (size_t i = 0; i < count; ++i) {
                if (evs[i].type == EV_KEY) {
                    screen.onEvdevKey(evs[i].code, evs[i].value);
                    if (evs[i].value == 1) clickUrlKeys.push_back(evs[i].code);
                }
            }
            clickDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(15);
        }
        EXPECT_BOOL_EQ(clickUrlKeys.size() >= 3 &&
                       clickUrlKeys[0] == KEY_SPACE &&
                       clickUrlKeys[1] == KEY_BACKSPACE &&
                       clickUrlKeys[2] == KEY_BACKSPACE,
                       true);
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "đ");

        // After Ctrl+L: returns to FreshEnd and uses atomic KEY_DELETE (not KEY_SPACE)
        virtKbd.emitKey(KEY_LEFTCTRL, 1);
        virtKbd.tapKey(KEY_L);
        virtKbd.emitKey(KEY_LEFTCTRL, 0);
        drainDaemonOutput(outEvFd, screen, 15);
        screen.clear();
        typePhysicalString("d");
        virtKbd.tapKey(KEY_D);
        std::vector<uint16_t> ctrlLKeys;
        auto ctrlLDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(80);
        while (std::chrono::steady_clock::now() < ctrlLDeadline) {
            pollfd pfd{outEvFd, POLLIN, 0};
            if (::poll(&pfd, 1, 20) <= 0) break;
            input_event evs[64];
            ssize_t rd = ::read(outEvFd, evs, sizeof(evs));
            if (rd <= 0) break;
            size_t count = static_cast<size_t>(rd) / sizeof(input_event);
            for (size_t i = 0; i < count; ++i) {
                if (evs[i].type == EV_KEY) {
                    screen.onEvdevKey(evs[i].code, evs[i].value);
                    if (evs[i].value == 1) ctrlLKeys.push_back(evs[i].code);
                }
            }
            ctrlLDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(15);
        }
        EXPECT_BOOL_EQ(ctrlLKeys.size() >= 2 &&
                       ctrlLKeys[0] == KEY_DELETE &&
                       ctrlLKeys[1] == KEY_BACKSPACE,
                       true);
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "đ");

        // 8b-10g. Physical Shift held ("D" + "D" -> "Đ") after BTN_LEFT click in Firefox URL bar
        // must use SpaceBackspace without leaking Shift and yield exact uppercase "Đ".
        virtMouse.emitKey(BTN_LEFT, 1);
        virtMouse.emitKey(BTN_LEFT, 0);
        drainDaemonOutput(outEvFd, screen, 15);
        screen.clear();
        virtKbd.emitKey(KEY_LEFTSHIFT, 1);
        virtKbd.tapKey(KEY_D);
        drainDaemonOutput(outEvFd, screen, 15);
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "D");
        virtKbd.tapKey(KEY_D);
        virtKbd.emitKey(KEY_LEFTSHIFT, 0);
        drainDaemonOutput(outEvFd, screen, 40);
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "Đ");

        // 8b-10h. Firefox Ctrl+E (focus search box) / Alt+D / Ctrl+K reset cleanly to FreshEnd (KEY_DELETE)
        virtKbd.emitKey(KEY_LEFTCTRL, 1);
        virtKbd.tapKey(KEY_E);
        virtKbd.emitKey(KEY_LEFTCTRL, 0);
        drainDaemonOutput(outEvFd, screen, 15);
        screen.clear();
        typePhysicalString("d");
        virtKbd.tapKey(KEY_D);
        std::vector<uint16_t> ctrlEKeys;
        auto ctrlEDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(80);
        while (std::chrono::steady_clock::now() < ctrlEDeadline) {
            pollfd pfd{outEvFd, POLLIN, 0};
            if (::poll(&pfd, 1, 20) <= 0) break;
            input_event evs[64];
            ssize_t rd = ::read(outEvFd, evs, sizeof(evs));
            if (rd <= 0) break;
            size_t count = static_cast<size_t>(rd) / sizeof(input_event);
            for (size_t i = 0; i < count; ++i) {
                if (evs[i].type == EV_KEY) {
                    screen.onEvdevKey(evs[i].code, evs[i].value);
                    if (evs[i].value == 1) ctrlEKeys.push_back(evs[i].code);
                }
            }
            ctrlEDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(15);
        }
        EXPECT_BOOL_EQ(ctrlEKeys.size() >= 2 &&
                       ctrlEKeys[0] == KEY_DELETE &&
                       ctrlEKeys[1] == KEY_BACKSPACE,
                       true);
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "đ");

        // 8b-10i. Ubuntu Snap ("firefox_firefox") & GNOME Web ("org.gnome.Epiphany") focus parity:
        // both must resolve browser profile (SpaceBackspace after BTN_LEFT, KeyDelete after Ctrl+L).
        runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
               "org.vnsnowkey.Daemon.NotifyWindowFocus string:\"firefox_firefox\" string:\"firefox\" "
               "string:\"Mozilla Firefox\" string:\"w_snap_ff\"");
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        virtMouse.emitKey(BTN_LEFT, 1);
        virtMouse.emitKey(BTN_LEFT, 0);
        drainDaemonOutput(outEvFd, screen, 15);
        screen.clear();
        typePhysicalString("timf");
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "tìm");

        runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
               "org.vnsnowkey.Daemon.NotifyWindowFocus string:\"org.gnome.Epiphany\" string:\"epiphany\" "
               "string:\"GNOME Web\" string:\"w_epiphany\"");
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        virtMouse.emitKey(BTN_LEFT, 1);
        virtMouse.emitKey(BTN_LEFT, 0);
        drainDaemonOutput(outEvFd, screen, 15);
        screen.clear();
        typePhysicalString("vieetj");
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "việt");

        // 8b-10j. Fedora KDE Flatpak Chrome ("com.google.Chrome") + Ctrl+W after MidText:
        // must still recover PostClickFirstWord SpaceBackspace and resolve to browser profile (no "dđ").
        runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
               "org.vnsnowkey.Daemon.NotifyWindowFocus string:\"com.google.Chrome\" string:\"chrome\" "
               "string:\"Google Chrome\" string:\"w_chrome_fp\"");
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        // Move to MidText via Down arrow, then Ctrl+W (close tab) -> must allow SpaceBackspace on next word!
        virtKbd.tapKey(KEY_DOWN);
        virtKbd.emitKey(KEY_LEFTCTRL, 1);
        virtKbd.tapKey(KEY_W);
        virtKbd.emitKey(KEY_LEFTCTRL, 0);
        drainDaemonOutput(outEvFd, screen, 15);
        screen.clear();
        typePhysicalString("d");
        virtKbd.tapKey(KEY_D);
        std::vector<uint16_t> chromeFpKeys;
        auto fpDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(80);
        while (std::chrono::steady_clock::now() < fpDeadline) {
            pollfd pfd{outEvFd, POLLIN, 0};
            if (::poll(&pfd, 1, 20) <= 0) break;
            input_event evs[64];
            ssize_t rd = ::read(outEvFd, evs, sizeof(evs));
            if (rd <= 0) break;
            size_t count = static_cast<size_t>(rd) / sizeof(input_event);
            for (size_t i = 0; i < count; ++i) {
                if (evs[i].type == EV_KEY) {
                    screen.onEvdevKey(evs[i].code, evs[i].value);
                    if (evs[i].value == 1) chromeFpKeys.push_back(evs[i].code);
                }
            }
            fpDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(15);
        }
        EXPECT_BOOL_EQ(chromeFpKeys.size() >= 3 &&
                       chromeFpKeys[0] == KEY_SPACE &&
                       chromeFpKeys[1] == KEY_BACKSPACE &&
                       chromeFpKeys[2] == KEY_BACKSPACE,
                       true);
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "đ");

        // 8b-10k. Post-click "tim " (Space transitions to MidText) followed by full Backspace
        // erase back to start recovers PostClickFirstWord SpaceBackspace for the next search word ("dd" -> "đ").
        virtMouse.emitKey(BTN_LEFT, 1);
        virtMouse.emitKey(BTN_LEFT, 0);
        drainDaemonOutput(outEvFd, screen, 15);
        screen.clear();
        typePhysicalString("tim ");
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "tim ");
        for (int b = 0; b < 4; ++b) {
            virtKbd.tapKey(KEY_BACKSPACE);
        }
        drainDaemonOutput(outEvFd, screen, 20);
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "");
        typePhysicalString("d");
        virtKbd.tapKey(KEY_D);
        std::vector<uint16_t> recoveredKeys;
        auto recDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(80);
        while (std::chrono::steady_clock::now() < recDeadline) {
            pollfd pfd{outEvFd, POLLIN, 0};
            if (::poll(&pfd, 1, 20) <= 0) break;
            input_event evs[64];
            ssize_t rd = ::read(outEvFd, evs, sizeof(evs));
            if (rd <= 0) break;
            size_t count = static_cast<size_t>(rd) / sizeof(input_event);
            for (size_t i = 0; i < count; ++i) {
                if (evs[i].type == EV_KEY) {
                    screen.onEvdevKey(evs[i].code, evs[i].value);
                    if (evs[i].value == 1) recoveredKeys.push_back(evs[i].code);
                }
            }
            recDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(15);
        }
        EXPECT_BOOL_EQ(recoveredKeys.size() >= 3 &&
                       recoveredKeys[0] == KEY_SPACE &&
                       recoveredKeys[1] == KEY_BACKSPACE &&
                       recoveredKeys[2] == KEY_BACKSPACE,
                       true);
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "đ");

        // 8b-10l. NotifyGnomePanelTray D-Bus state sync across GNOME extension & GUI tray controller
        runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
               "org.vnsnowkey.Daemon.NotifyGnomePanelTray boolean:true");
        std::string gnomeTrayOn = runCmd("./build/vnsnowkey ctl status");
        EXPECT_BOOL_EQ(gnomeTrayOn.find("\"gnome_panel_tray_active\":true") != std::string::npos, true);
        runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
               "org.vnsnowkey.Daemon.NotifyGnomePanelTray boolean:false");
        std::string gnomeTrayOff = runCmd("./build/vnsnowkey ctl status");
        EXPECT_BOOL_EQ(gnomeTrayOff.find("\"gnome_panel_tray_active\":false") != std::string::npos, true);

        // 8b-11. Comprehensive Mid-Typing Vietnamese Continuity (Focus Noise, Shortcuts, CapsLock, VNI/Telex)
        Config contCfg = Config::createDefault();
        contCfg.inputMethod = "Simple Telex";
        contCfg.rememberPerAppLang = true;
        contCfg.autoRestoreEnglish = false;
        contCfg.osdEnabled = false;
        contCfg.shortcuts.togglePrimary = "Ctrl+Alt";
        contCfg.shortcuts.toggleSecondary = "Alt+Z";
        contCfg.saveToFile(tmpDir + "/vnsnowkey/config.toml");
        runCmd("./build/vnsnowkey ctl reload");
        std::this_thread::sleep_for(std::chrono::milliseconds(25));

        // Focus Firefox with auth-like web titles -> must NOT trigger password bypass or drop VI
        runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
               "org.vnsnowkey.Daemon.NotifyWindowFocus string:\"firefox\" string:\"firefox\" "
               "string:\"Sign in - Google Accounts\" string:\"w_cont_ff\"");
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        runCmd("./build/vnsnowkey ctl vi");
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        screen.clear();
        typePhysicalString("Tieengs ");
        // Transient empty notification popup + Password Manager tab caption mid-sentence
        runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
               "org.vnsnowkey.Daemon.NotifyWindowFocus string:\"\" string:\"\" "
               "string:\"Notification\" string:\"w_pop\"");
        runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
               "org.vnsnowkey.Daemon.NotifyWindowFocus string:\"firefox\" string:\"firefox\" "
               "string:\"Password Manager & Passkey\" string:\"w_cont_ff\"");
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        typePhysicalString("Vieetj ");
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "Tiếng Việt ");

        // Interleave Ctrl+S, Ctrl+Alt+Scroll, BTN_SIDE, and KEY_VOLUMEUP while typing -> VI stays ON
        runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
               "org.vnsnowkey.Daemon.NotifyWindowFocus string:\"antigravity\" string:\"antigravity\" "
               "string:\"Editor\" string:\"w_cont_ed\"");
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        runCmd("./build/vnsnowkey ctl vi");
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        screen.clear();
        typePhysicalString("ddang ");
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "đang ");
        virtKbd.emitKey(KEY_LEFTCTRL, 1);
        virtKbd.tapKey(KEY_S);
        virtKbd.emitKey(KEY_LEFTCTRL, 0);
        virtKbd.emitKey(KEY_LEFTCTRL, 1);
        virtKbd.emitKey(KEY_LEFTALT, 1);
        virtMouse.emitRel(REL_WHEEL, 1);
        virtKbd.emitKey(KEY_LEFTALT, 0);
        virtKbd.emitKey(KEY_LEFTCTRL, 0);
        virtMouse.emitKey(BTN_SIDE, 1);
        virtMouse.emitKey(BTN_SIDE, 0);
        virtKbd.tapKey(KEY_VOLUMEUP);
        drainDaemonOutput(outEvFd, screen, 20);
        screen.clear();
        typePhysicalString("gox hoaf ");
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "gõ hoà ");
        EXPECT_BOOL_EQ(runCmd("./build/vnsnowkey ctl status").find("\"vi_inactive_reason\":\"none\"") != std::string::npos, true);

        // CapsLock ON -> OFF mid-session Vietnamese continuity
        virtKbd.tapKey(KEY_CAPSLOCK);
        drainDaemonOutput(outEvFd, screen, 20);
        screen.clear();
        typePhysicalString("vieetj nam ");
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "VIỆT NAM ");
        virtKbd.tapKey(KEY_CAPSLOCK);
        drainDaemonOutput(outEvFd, screen, 20);
        screen.clear();
        typePhysicalString("dduowcj ");
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "được ");

        // Runtime input method hot-switch (Simple Telex -> VNI -> Simple Telex) without losing VI
        runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
               "org.vnsnowkey.Daemon.SetInputMethod string:\"VNI\"");
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        screen.clear();
        typePhysicalString("tie6ng3 d9uong72 ");
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "tiểng đường ");
        runCmd("dbus-send --session --type=method_call --dest=org.vnsnowkey.Daemon /org/vnsnowkey/Daemon "
               "org.vnsnowkey.Daemon.SetInputMethod string:\"Simple Telex\"");
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        screen.clear();
        typePhysicalString("nguwowif ");
        EXPECT_STR_EQ(u32ToUtf8(screen.text), "người ");
    }

    // 9. Test SIGTERM Clean Exit (daemon must exit cleanly)
    ::kill(daemonPid, SIGTERM);
    int wstatus = 0;
    ::waitpid(daemonPid, &wstatus, 0);
    EXPECT_BOOL_EQ(WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 0, true);

    ::close(inPair[1]);
    if (outEvFd >= 0) {
        ::close(outEvFd);
    }
    std::filesystem::remove_all(tmpDir);

    std::cout << "E2E Daemon & D-Bus Integration Tests Summary: "
              << g_passed << " passed, " << g_failed << " failed.\n";
    return g_failed == 0 ? 0 : 1;
}

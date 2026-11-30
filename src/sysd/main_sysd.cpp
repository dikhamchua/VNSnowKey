/*
 * VNSnowKey - Privileged Input/Engine System Daemon (vnsnowkey-sysd)
 * Runs under dedicated unprivileged system user 'vnsnowkey' (group 'input') with strict systemd sandboxing.
 * Copyright (C) 2026 VNSnowKey Contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "../ipc/sysd_server.hpp"
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <string>
#include <sys/prctl.h>
#include <unistd.h>

namespace {

vnsnowkey::SysdServer* g_sysdPtr = nullptr;

void handleSignal(int sig) {
    if (g_sysdPtr) {
        g_sysdPtr->stop();
    }
    if (sig == SIGSEGV || sig == SIGABRT || sig == SIGBUS || sig == SIGFPE) {
        std::signal(sig, SIG_DFL);
        std::raise(sig);
    }
}

} // namespace

int main(int argc, char* argv[]) {
    std::string socketPath;
    for (int i = 1; i < argc; ++i) {
        std::string arg(argv[i]);
        if (arg == "--socket" && i + 1 < argc) {
            socketPath = argv[++i];
        } else if (arg == "--help" || arg == "-h") {
            std::cout << "VNSnowKey Privileged Input/Engine Daemon (vnsnowkey-sysd) v3.0.0\n"
                      << "Usage: vnsnowkey-sysd [--socket <path>]\n";
            return 0;
        }
    }

    // Disallow ptrace / core dumps by other same-UID processes unless explicitly testing under ASan
    if (std::getenv("ASAN_OPTIONS") == nullptr && std::getenv("VNSNOWKEY_SYSD_TEST_MODE") == nullptr) {
        ::prctl(PR_SET_DUMPABLE, 0);
    }

    vnsnowkey::SysdServer server(socketPath);
    g_sysdPtr = &server;

    struct sigaction sa{};
    sa.sa_handler = handleSignal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT,  &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGHUP,  &sa, nullptr);
    sigaction(SIGQUIT, &sa, nullptr);
    sigaction(SIGSEGV, &sa, nullptr);
    sigaction(SIGABRT, &sa, nullptr);
    sigaction(SIGBUS,  &sa, nullptr);
    sigaction(SIGFPE,  &sa, nullptr);
    std::signal(SIGPIPE, SIG_IGN);

    std::string err;
    if (!server.bindAndListen(&err)) {
        std::cerr << "vnsnowkey-sysd error: " << err << "\n";
        return 1;
    }

    int rc = server.run();
    g_sysdPtr = nullptr;
    return rc;
}

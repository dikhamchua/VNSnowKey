/*
 * VNSnowKey - Vietnamese Input Method for Linux (Wayland & X11)
 * Shared diagnostic severity classification and ANSI formatting
 * Copyright (C) 2026 VNSnowKey Contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <cstdlib>
#include <sstream>
#include <string>
#include <string_view>

namespace vnsnowkey {

enum class DiagSeverity {
    Normal,
    Header,
    Ok,
    Warning,
    Error,
    Muted
};

struct DiagnosticsSummary {
    int errorCount = 0;
    int warningCount = 0;
    int okCount = 0;
};

inline bool containsAny(std::string_view hay, std::initializer_list<std::string_view> needles) {
    for (std::string_view n : needles) {
        if (hay.find(n) != std::string_view::npos) {
            return true;
        }
    }
    return false;
}

inline DiagSeverity classifyDiagnosticLine(std::string_view rawLine) {
    while (!rawLine.empty() && (rawLine.back() == '\r' || rawLine.back() == '\n')) {
        rawLine.remove_suffix(1);
    }
    std::string_view trimmed = rawLine;
    while (!trimmed.empty() && (trimmed.front() == ' ' || trimmed.front() == '\t')) {
        trimmed.remove_prefix(1);
    }
    if (trimmed.empty()) {
        return DiagSeverity::Normal;
    }

    // Explicit remediation header or critical error banners
    if (trimmed.rfind("[!]", 0) == 0 || trimmed.rfind("[LỖI]", 0) == 0 || trimmed.rfind("[CẢNH BÁO]", 0) == 0) {
        return DiagSeverity::Error;
    }

    // Section headers: === ... === or [0] ... / [1] ...
    if (trimmed.rfind("===", 0) == 0 ||
        (trimmed.size() >= 3 && trimmed[0] == '[' && trimmed[1] >= '0' && trimmed[1] <= '9' && trimmed[2] == ']')) {
        return DiagSeverity::Header;
    }

    // Device listing lines
    if (trimmed.rfind("* ", 0) == 0) {
        if (trimmed.find("ĐÃ GRAB") != std::string_view::npos) {
            return DiagSeverity::Ok;
        }
        if (trimmed.find("CHƯA GRAB") != std::string_view::npos) {
            return DiagSeverity::Warning;
        }
        return DiagSeverity::Muted;
    }

    // Hard errors / security leaks / missing required pieces
    if (containsAny(trimmed, {
            ": LỖI",
            "LỖI (",
            ": CẢNH BÁO",
            "CẢNH BÁO (",
            ": MỞ (",
            "Tồn tại: KHÔNG",
            "CHƯA KHỞI TẠO",
            "CÒN NẰM TRONG 'input'",
            "safe_mode=true",
            "Failed",
            "Không kết nối được"
        })) {
        return DiagSeverity::Error;
    }

    // Special check for grabbed keyboard count ("Bàn phím đang chiếm quyền ...: 0" vs "> 0")
    if (trimmed.find("Bàn phím đang chiếm quyền") != std::string_view::npos) {
        size_t colon = trimmed.rfind(':');
        if (colon != std::string_view::npos) {
            std::string_view val = trimmed.substr(colon + 1);
            while (!val.empty() && val.front() == ' ') val.remove_prefix(1);
            if (!val.empty() && val[0] == '0') {
                return DiagSeverity::Error;
            }
            return DiagSeverity::Ok;
        }
    }

    // Special check for user-readable /dev/input/event* count
    if (trimmed.find("user thường đọc được:") != std::string_view::npos) {
        if (trimmed.find("user thường đọc được: 0)") != std::string_view::npos) {
            return DiagSeverity::Ok;
        }
        return DiagSeverity::Error;
    }

    // Optional KDE Virtual Keyboard bridge not enabled is informational, not an error
    if (trimmed.find("Wayland Virtual Keyboard Bridge") != std::string_view::npos &&
        trimmed.find("CHƯA BẬT") != std::string_view::npos) {
        return DiagSeverity::Muted;
    }

    // Warnings / pending / non-fatal notices
    if (trimmed.rfind("[CHÚ Ý]", 0) == 0 ||
        containsAny(trimmed, {
            "CHÚ Ý (",
            "CHỜ KẾT NỐI",
            "CHƯA RÕ",
            "CHƯA CÀI ĐẶT",
            "(Chưa kích hoạt)",
            "XWayland fallback",
            "chưa bật)",
            "chưa dùng chế độ tách quyền",
            "Trực tiếp trong user session",
            "ĐÃ CHỌN TRONG KWIN"
        })) {
        return DiagSeverity::Warning;
    }

    // Healthy / verified OK lines
    if (trimmed.rfind("[OK]", 0) == 0 ||
        containsAny(trimmed, {
            ": OK",
            "(OK",
            ": CÓ",
            ": SẠCH",
            "safe_mode=false",
            "mode=vi"
        })) {
        return DiagSeverity::Ok;
    }

    return DiagSeverity::Normal;
}

inline DiagnosticsSummary summarizeDiagnosticsText(std::string_view text) {
    DiagnosticsSummary sum;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t nl = text.find('\n', pos);
        std::string_view line = (nl == std::string_view::npos)
            ? text.substr(pos)
            : text.substr(pos, nl - pos);
        switch (classifyDiagnosticLine(line)) {
            case DiagSeverity::Error:   ++sum.errorCount; break;
            case DiagSeverity::Warning: ++sum.warningCount; break;
            case DiagSeverity::Ok:      ++sum.okCount; break;
            default: break;
        }
        if (nl == std::string_view::npos) break;
        pos = nl + 1;
    }
    return sum;
}

inline const char* ansiCodeForSeverity(DiagSeverity sev) {
    switch (sev) {
        case DiagSeverity::Header:  return "\033[1;36m"; // Bold Cyan
        case DiagSeverity::Ok:      return "\033[1;32m"; // Bold Green
        case DiagSeverity::Warning: return "\033[1;33m"; // Bold Yellow
        case DiagSeverity::Error:   return "\033[1;31m"; // Bold Red
        case DiagSeverity::Muted:   return "\033[2;37m"; // Dim Gray
        case DiagSeverity::Normal:
        default:                    return "";
    }
}

inline std::string formatDiagnosticsWithAnsi(std::string_view text, bool enableColor) {
    if (!enableColor) {
        return std::string(text);
    }
    std::ostringstream oss;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t nl = text.find('\n', pos);
        bool hasNl = (nl != std::string_view::npos);
        std::string_view line = hasNl ? text.substr(pos, nl - pos) : text.substr(pos);
        DiagSeverity sev = classifyDiagnosticLine(line);
        const char* code = ansiCodeForSeverity(sev);
        if (code[0] != '\0' && !line.empty()) {
            oss << code << line << "\033[0m";
        } else {
            oss << line;
        }
        if (hasNl) {
            oss << '\n';
        } else {
            break;
        }
        pos = nl + 1;
    }

    DiagnosticsSummary sum = summarizeDiagnosticsText(text);
    oss << "\n";
    if (sum.errorCount > 0) {
        oss << "\033[1;31m[TỔNG KẾT] Phát hiện " << sum.errorCount
            << " lỗi/cảnh báo nghiêm trọng"
            << (sum.warningCount > 0 ? (" và " + std::to_string(sum.warningCount) + " mục chú ý") : "")
            << " (" << sum.okCount << " mục OK).\033[0m\n";
    } else if (sum.warningCount > 0) {
        oss << "\033[1;33m[TỔNG KẾT] Không có lỗi nghiêm trọng — có " << sum.warningCount
            << " mục cần chú ý (" << sum.okCount << " mục OK).\033[0m\n";
    } else {
        oss << "\033[1;32m[TỔNG KẾT] Hệ thống hoạt động bình thường (" << sum.okCount
            << " mục OK, 0 lỗi).\033[0m\n";
    }
    return oss.str();
}

} // namespace vnsnowkey

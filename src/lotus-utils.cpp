/*
 * SPDX-FileCopyrightText: 2025 Võ Ngô Hoàng Thành <thanhpy2009@gmail.com>
 * SPDX-FileCopyrightText: 2026 Nguyễn Hoàng Kỳ  <nhktmdzhg@gmail.com>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 */
#include "lotus-utils.h"
#include "common-socket-name.h"
#include "lotus-log.h"

#include <cstddef>
#include <cstring>
#include <fcitx-utils/key.h>
#include <fcitx-utils/keysym.h>
#include <fcitx-utils/log.h>
#include <fcitx-utils/standardpath.h>
#include <fcitx-utils/utf8.h>
#include <fcitx/inputcontext.h>
#include <pwd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>

std::atomic<fcitx::LotusMode> g_realMode{fcitx::LotusMode::Smooth};
std::atomic<bool>             g_mouseClicked{false};
std::atomic<bool>             g_isDeleting{false};
std::atomic<bool>             g_stopFlagMonitor{false};
std::atomic<int>              g_mouseSocketFd{-1};
std::atomic<int64_t>          g_lastInjectionMs{0};

void                          noteBackendInjection() {
    g_lastInjectionMs.store(nowMs(), std::memory_order_release);
}

namespace fcitx {
    FCITX_DEFINE_LOG_CATEGORY(lotusLog, "lotus", fcitx::LogLevel::NoLog);
} // namespace fcitx

void setRealMode(fcitx::LotusMode mode) {
    g_realMode.store(mode, std::memory_order_release);
}

std::string buildSocketPath(std::string_view base_path_suffix) {
    struct passwd  pwd{};
    struct passwd* result  = nullptr;
    long           bufSize = sysconf(_SC_GETPW_R_SIZE_MAX);
    if (bufSize == -1) {
        bufSize = 16384;
    }
    std::vector<char> buf(bufSize);
    std::string       username;
    int               res = getpwuid_r(getuid(), &pwd, buf.data(), bufSize, &result);
    if (res == 0 && result != nullptr) {
        username = result->pw_name;
    } else {
        username = "unknown";
    }
    std::string path;
    path.reserve(32);
    path += "lotussocket-";
    path += lotusSocketNamespace(username);
    path += '-';
    path += base_path_suffix;
    const size_t maxSocketPathLength = UNIX_PATH_MAX - 1;
    path.resize(std::min(path.length(), maxSocketPathLength));
    return path;
}

int makeAbstractUnixSocket(std::string_view name, struct sockaddr_un& addr, socklen_t& len) {
    const int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK, 0);
    if (fd < 0) {
        return -1;
    }
    addr.sun_family  = AF_UNIX;
    addr.sun_path[0] = '\0';
    memcpy(&addr.sun_path[1], name.data(), name.size());
    len = offsetof(struct sockaddr_un, sun_path) + name.size() + 1;
    return fd;
}

std::string lotusConfigDir() {
#if LOTUS_USE_MODERN_FCITX_API
    return (fcitx::StandardPaths::global().userDirectory(fcitx::StandardPathsType::Config) / "fcitx5" / "conf").string();
#else
    return fcitx::StandardPath::global().userDirectory(fcitx::StandardPath::Type::Config) + "/fcitx5/conf";
#endif
}

int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool isBackspace(uint32_t sym) {
    return sym == 65288 || sym == 8 || sym == FcitxKey_BackSpace;
}

uint32_t engineKeyValue(uint32_t sym) {
    const uint32_t codePoint = fcitx::Key::keySymToUnicode(static_cast<fcitx::KeySym>(sym));
    return codePoint >= 0x20U ? codePoint : sym;
}

bool isUinputMode(fcitx::LotusMode mode) {
    // Constant set, so unlike the configurable shortcuts elsewhere a static
    // table stays correct.
    static const auto modes = std::to_array<fcitx::LotusMode>({
        fcitx::LotusMode::Smooth,
        fcitx::LotusMode::SuperSmooth,
    });
    return std::ranges::find(modes, mode) != modes.end();
}

MouseClickAction mouseClickAction(fcitx::LotusMode mode) {
    if (mode == fcitx::LotusMode::Preedit) {
        return MouseClickAction::DeferToClient;
    }
    return MouseClickAction::ClearBuffers;
}

std::string programForPid(int pid) {
    if (pid <= 0) {
        return {};
    }
    std::array<char, 64> path{};
    std::array<char, 64> name{};
    std::snprintf(path.data(), path.size(), "/proc/%d/comm", pid);
    std::unique_ptr<FILE, int (*)(FILE*)> file(std::fopen(path.data(), "r"), &std::fclose);
    if (!file || std::fgets(name.data(), static_cast<int>(name.size()), file.get()) == nullptr) {
        return {};
    }
    name.at(std::strcspn(name.data(), "\r\n")) = '\0';
    return name.data();
}

std::string resolveProgramName(std::string_view icProgram, std::string_view focusedProgram) {
    if (!icProgram.empty() && icProgram != "wayland" && icProgram != "x11" && icProgram != "gnome-shell") {
        return std::string(icProgram);
    }
    return std::string(focusedProgram);
}

namespace {
    std::string lowerAscii(std::string_view input) {
        std::string out(input);
        for (char& ch : out) {
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        return out;
    }

    bool processIsChromiumFamily(int pid) {
        std::array<char, 64> path{};
        std::snprintf(path.data(), path.size(), "/proc/%d/maps", pid);
        std::unique_ptr<FILE, int (*)(FILE*)> file(std::fopen(path.data(), "r"), &std::fclose);
        if (!file) {
            return false;
        }
        std::array<char, 4096> line{};
        while (std::fgets(line.data(), static_cast<int>(line.size()), file.get()) != nullptr) {
            const std::string_view entry(line.data());
            // Chromium/Electron/QtWebEngine memory-map icudtl.dat; CEF maps libcef.so.
            if (entry.find("icudtl.dat") != std::string_view::npos || entry.find("libcef.so") != std::string_view::npos) {
                return true;
            }
        }
        return false;
    }

    // Electron apps share the `electron` comm, so the desktop app id only appears in the
    // executable path or the command line (e.g. `electron /usr/lib/obsidian/app.asar`).
    std::string processAppNames(int pid) {
        std::string names = programForPid(pid);
        std::array<char, 64> path{};
        std::snprintf(path.data(), path.size(), "/proc/%d/exe", pid);
        std::array<char, 1024> target{};
        const ssize_t          exeLen = ::readlink(path.data(), target.data(), target.size() - 1);
        if (exeLen > 0) {
            names.push_back(' ');
            names.append(target.data(), static_cast<size_t>(exeLen));
        }
        std::snprintf(path.data(), path.size(), "/proc/%d/cmdline", pid);
        std::unique_ptr<FILE, int (*)(FILE*)> file(std::fopen(path.data(), "r"), &std::fclose);
        if (file) {
            std::array<char, 4096> cmdline{};
            const size_t           read = std::fread(cmdline.data(), 1, cmdline.size() - 1, file.get());
            cmdline[read]               = '\0';
            names.push_back(' ');
            names.append(cmdline.data(), read);
        }
        return lowerAscii(names);
    }
} // namespace

bool isChromiumFamilyProgram(std::string_view program) {
    if (program.empty()) {
        return false;
    }
    const std::string name = lowerAscii(program);
    std::array<std::string_view, 2> candidates{name};
    size_t                          candidateCount = 1;
    if (const auto dot = name.rfind('.'); dot != std::string::npos && dot + 1 < name.size()) {
        candidates[candidateCount++] = std::string_view(name).substr(dot + 1);
    }
    std::error_code ec;
    for (std::filesystem::directory_iterator it("/proc", ec), end; !ec && it != end; it.increment(ec)) {
        const std::string entry = it->path().filename().string();
        if (entry.empty() || !std::ranges::all_of(entry, [](unsigned char ch) { return std::isdigit(ch) != 0; })) {
            continue;
        }
        const int         pid    = std::atoi(entry.c_str());
        const std::string names  = processAppNames(pid);
        if (names.empty()) {
            continue;
        }
        const bool matches = std::ranges::any_of(candidates.begin(), candidates.begin() + candidateCount, [&names](std::string_view candidate) {
            return candidate.size() >= 4 && names.find(candidate) != std::string_view::npos;
        });
        if (matches && processIsChromiumFamily(pid)) {
            return true;
        }
    }
    return false;
}

bool isCombiningMark(char32_t codePoint) {
    return codePoint >= 0x0300 && codePoint <= 0x036F;
}

size_t graphemeClusterCount(std::u32string_view text) {
    size_t clusters = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        if (i == 0 || !isCombiningMark(text[i])) {
            ++clusters;
        }
    }
    return clusters;
}

DiffPart compareAndSplitU32(std::u32string_view oldText, std::u32string_view newText) {
    auto [itA, itB]     = std::ranges::mismatch(oldText, newText);
    size_t     offset   = std::distance(oldText.begin(), itA);
    const auto isMarkAt = [](std::u32string_view text, size_t index) { return index < text.size() && isCombiningMark(text[index]); };
    while (offset > 0 && (isMarkAt(oldText, offset) || isMarkAt(newText, offset))) {
        --offset;
    }
    return {.deletedPart = oldText.substr(offset), .addedPart = newText.substr(offset)};
}

std::string getFrontendName(fcitx::InputContext* ic) {
    if (ic == nullptr) {
        return "unknown";
    }
    return ic->frontend();
}

std::string getEnv(const std::string& name) {
    const char* value = std::getenv(name.c_str());
    return ((value != nullptr) && ((*value) != 0)) ? value : "";
}

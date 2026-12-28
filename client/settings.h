#pragma once

#include <windows.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include "../server/mode.h"

struct Settings {
    std::wstring board = L"k3";
    int width = 1280, height = 720, fps = 30;
    std::wstring codec = L"h264";
    bool fullscreen = false;
    bool wan = false;
    int targetKbps = 0, maxKbps = 0;
    bool udp = false;
};

inline bool validBoardName(const std::wstring &name) {
    return !name.empty() && name.size() <= 255 && name.front() != L'-' &&
        std::all_of(name.begin(), name.end(), [](wchar_t c) {
            return IsCharAlphaNumericW(c) || wcschr(L"._:@-", c);
        });
}

inline std::wstring validateSettings(const Settings &s) {
    if (!validBoardName(s.board)) return L"请输入有效的 SSH 设备名称。";
    if (!valid_mode(s.width, s.height, 1)) {
        if (s.width < 360 || s.width > 4096 || s.height < 360 || s.height > 4096 ||
            ((s.width | s.height) & 1))
            return L"宽和高都必须是 360～4096 的偶数。";
        return L"单帧像素数必须在 640×360 到 4096×2160 之间。";
    }
    if (s.codec != L"h264" && s.codec != L"h265" && s.codec != L"vp8" &&
        s.codec != L"vp9" && s.codec != L"mjpeg")
        return L"请选择视频编码。";
    if (s.wan && s.udp && s.codec != L"h264" && s.codec != L"h265")
        return L"请选择 H.264、H.265 或取消勾选 UDP 音视频纠错。";
    if (s.codec == L"vp8" && !valid_codec(K3_VP8, s.width, s.height))
        return L"VP8 的宽和高都不能超过 2048。";
    if (!valid_mode(s.width, s.height, s.fps)) {
        int limit = std::min(240, 4096 * 2160 * 60 / (s.width * s.height));
        return L"当前分辨率下的帧率必须是 1～" + std::to_wstring(limit) + L" 的整数。";
    }
    if (s.wan) {
        if (s.codec == L"mjpeg") return L"广域网自适应不支持 MJPEG，请选择其他编码。";
        int target = s.targetKbps, maximum = s.maxKbps;
        if (!wan_rates(s.width, s.height, s.fps, &target, &maximum))
            return L"码率请填 0 或 128～200000 的整数，目标不能超过上限。";
    }
    return {};
}

inline std::wstring bitrateHint(const Settings &s) {
    if (s.codec == L"mjpeg") return L"MJPEG 码率随画面内容变化，带宽占用可能较高。";
    if (!valid_mode(s.width, s.height, s.fps)) return {};
    if (s.wan) {
        int target = s.targetKbps, maximum = s.maxKbps;
        if (!wan_rates(s.width, s.height, s.fps, &target, &maximum)) return {};
        return L"初始目标 " + std::to_wstring(target) + L" kbps · 上限 " +
               std::to_wstring(maximum) + L" kbps";
    }
    // 与板端 venc.c 的 CVBR 目标值及下限保持一致。
    int mbps = int(int64_t(s.width) * s.height * (s.fps + 60) * 20 / (1920 * 1080 * 120));
    mbps = std::max(mbps, (s.fps + 30) * 4 / 30);
    return L"目标码率 " + std::to_wstring(mbps) + L" Mbps · 上限 " +
           std::to_wstring(mbps * 2) + L" Mbps";
}

inline std::vector<std::wstring> boardNames() {
    std::vector<std::wstring> names;
    const auto *profile = _wgetenv(L"USERPROFILE");
    if (!profile) return names;
    std::ifstream file(std::filesystem::path(profile) / ".ssh" / "config");
    for (std::string line; std::getline(file, line);) {
        if (line.starts_with("\xef\xbb\xbf")) line.erase(0, 3);
        std::replace(line.begin(), line.end(), '=', ' ');
        std::istringstream words(line);
        std::string key, alias;
        if (!(words >> key) || _stricmp(key.c_str(), "Host")) continue;
        while (words >> alias) {
            if (alias[0] == '#') break;
            if (alias.size() >= 2 && alias.front() == '"' && alias.back() == '"')
                alias = alias.substr(1, alias.size() - 2);
            wchar_t buffer[256];
            if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, alias.c_str(), -1,
                                     buffer, 256)) continue;
            if (validBoardName(buffer) && std::none_of(names.begin(), names.end(),
                [&](const auto &name) { return !_wcsicmp(name.c_str(), buffer); }))
                names.emplace_back(buffer);
        }
    }
    return names;
}

inline constexpr wchar_t settingsKey[] = L"Software\\K3Remote";
inline constexpr wchar_t boardsKey[] = L"Software\\K3Remote\\Boards";

inline Settings loadSettings(std::wstring board = L"") {
    wchar_t buffer[256];
    DWORD bytes = sizeof(buffer);
    if (board.empty() && RegGetValueW(HKEY_CURRENT_USER, settingsKey, L"LastBoard",
        RRF_RT_REG_SZ, nullptr, buffer, &bytes) == ERROR_SUCCESS && validBoardName(buffer))
        board = buffer;
    Settings s;
    if (board.empty()) board = s.board;
    s.board = board;
    bytes = sizeof(buffer);
    if (RegGetValueW(HKEY_CURRENT_USER, boardsKey, board.c_str(), RRF_RT_REG_SZ,
                     nullptr, buffer, &bytes) == ERROR_SUCCESS) {
        std::wistringstream values(buffer);
        if (values >> s.width >> s.height >> s.fps >> s.codec >> s.fullscreen &&
            ((values >> std::ws).eof() || values >> s.wan >> s.targetKbps >> s.maxKbps) &&
            ((values >> std::ws).eof() || values >> s.udp) &&
            validateSettings(s).empty()) return s;
    }
    return Settings{board};
}

inline void saveSettings(const Settings &s) {
    if (!validateSettings(s).empty()) return;
    std::wostringstream values;
    values << s.width << L' ' << s.height << L' ' << s.fps << L' ' << s.codec << L' ' << s.fullscreen
           << L' ' << s.wan << L' ' << s.targetKbps << L' ' << s.maxKbps << L' ' << s.udp;
    auto write = [](const wchar_t *key, const wchar_t *name, const std::wstring &value) {
        return RegSetKeyValueW(HKEY_CURRENT_USER, key, name, REG_SZ, value.c_str(),
                               DWORD((value.size() + 1) * sizeof(wchar_t)));
    };
    if (write(boardsKey, s.board.c_str(), values.str()) == ERROR_SUCCESS)
        write(settingsKey, L"LastBoard", s.board);
}

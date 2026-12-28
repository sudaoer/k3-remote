#pragma once

#include <atomic>
#include <string>
#include "settings.h"

namespace ssh {
static constexpr char started[] = "K3_REMOTE_STARTED";

static bool run(const std::wstring &board, const std::wstring &command,
                const std::atomic_bool *cancel, std::wstring &output, DWORD timeoutMs = 20000) {
    if (!validBoardName(board)) {
        output = L"请输入有效的 SSH 设备别名。";
        return false;
    }
    if (cancel && *cancel) return false;
    wchar_t system[MAX_PATH];
    GetSystemDirectoryW(system, MAX_PATH);
    std::wstring exe = std::wstring(system) + L"\\OpenSSH\\ssh.exe";
    std::wstring args = L"\"" + exe + L"\" -T -o BatchMode=yes -o ConnectTimeout=6 ";
    if (command.empty()) args += L"-G ";
    args += L"-- \"" + board + L"\"";
    if (!command.empty()) {
        args += L" \"";
        for (auto c : command) {
            if (c == L'"') args += L'\\';
            args += c;
        }
        args += L'"';
    }

    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE reader, writer;
    if (!CreatePipe(&reader, &writer, &sa, 0)) {
        output = L"无法创建 SSH 输出管道。";
        return false;
    }
    SetHandleInformation(reader, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               &sa, OPEN_EXISTING, 0, nullptr);
    si.hStdOutput = si.hStdError = writer;
    PROCESS_INFORMATION pi{};
    BOOL launched = CreateProcessW(exe.c_str(), args.data(), nullptr, nullptr, TRUE,
                                   CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    DWORD error = GetLastError();
    CloseHandle(writer);
    CloseHandle(si.hStdInput);
    if (!launched) {
        CloseHandle(reader);
        output = L"无法启动 Windows OpenSSH 客户端，错误码 " + std::to_wstring(error);
        return false;
    }
    CloseHandle(pi.hThread);
    std::string bytes;
    auto drain = [&] {
        char buffer[4096];
        DWORD available, n;
        while (PeekNamedPipe(reader, nullptr, 0, nullptr, &available, nullptr) && available &&
               ReadFile(reader, buffer, sizeof(buffer), &n, nullptr) && n)
            bytes.append(buffer, n);
    };
    auto deadline = GetTickCount64() + timeoutMs;
    bool timeout = false;
    while (WaitForSingleObject(pi.hProcess, 25) == WAIT_TIMEOUT) {
        drain();
        timeout = GetTickCount64() >= deadline;
        // 等待 systemd-run 确认服务归属后再处理中途取消。
        if (timeout || (cancel && *cancel &&
                        (command.empty() || bytes.find(started) != std::string::npos))) {
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, INFINITE);
            break;
        }
    }
    drain();
    CloseHandle(reader);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    int size = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), int(bytes.size()), nullptr, 0);
    output.resize(size);
    if (size) MultiByteToWideChar(CP_UTF8, 0, bytes.data(), int(bytes.size()), output.data(), size);
    if (timeout) output += L"\r\nSSH 操作超时。";
    return !timeout && code == 0 && !(cancel && *cancel);
}
}

static std::wstring resolveBoard(const std::wstring &board, std::atomic_bool &cancel,
                                 std::wstring &log, DWORD timeoutMs = 20000) {
    std::wstring output;
    if (!ssh::run(board, L"", &cancel, output, timeoutMs)) {
        log += output;
        return {};
    }
    auto pos = output.find(L"\nhostname ");
    if (pos != std::wstring::npos || output.starts_with(L"hostname ")) {
        pos = pos == std::wstring::npos ? 9 : pos + 10;
        auto ip = output.substr(pos, output.find_first_of(L"\r\n", pos) - pos);
        IN_ADDR address{};
        if (InetPtonW(AF_INET, ip.c_str(), &address) == 1) return ip;
    }
    log += L"请在 SSH 配置中指定板端 IPv4 地址。";
    return {};
}

static bool stopService(const std::wstring &board, std::wstring &log) {
    std::wstring output;
    bool ok = ssh::run(board, L"sudo -n systemctl stop k3-remote || "
                             L"test \"$(systemctl show k3-remote -p LoadState --value)\" = not-found",
                       nullptr, output);
    log += output;
    if (!ok) log += L"\r\n请在板端检查 k3-remote 服务是否已停止。";
    return ok;
}

static bool startService(const Settings &s, const std::wstring &ip, std::atomic_bool &cancel,
                         std::wstring &log, std::wstring &error) {
    std::wstring command =
        L"cd ~/k3-remote && sh load-vkms.sh && sudo -n systemd-run --collect --unit=k3-remote "
        L"-p PAMName=k3-remote -E XDG_SESSION_CLASS=background "
        L"-p KillMode=mixed -p TimeoutStopSec=12s -p OpenFile=/dev/uinput:keyboard "
        L"-p OpenFile=/dev/uinput:mouse -p User=\"$(id -un)\" -p SupplementaryGroups=video "
        L"-p WorkingDirectory=\"$PWD\" \"$PWD/k3-remote\" " + ip + L" " +
        std::to_wstring(s.width) + L"x" + std::to_wstring(s.height) + L" " +
        std::to_wstring(s.fps) + L" " + s.codec;
    if (s.wan)
        command += (s.udp ? L" udp " : L" wan ") + std::to_wstring(s.targetKbps) + L" " + std::to_wstring(s.maxKbps);
    command +=
        L" && echo K3_REMOTE_STARTED && { for i in $(seq 1 50); do "
        L"ss -H4ltn 'sport = :5733' | grep -q LISTEN && exit 0; sleep 0.1; done; exit 1; }";
    std::wstring output;
    bool ok = ssh::run(s.board, command, &cancel, output);
    auto marker = output.find(L"K3_REMOTE_STARTED");
    if (marker != std::wstring::npos) output.erase(marker, sizeof(ssh::started) - 1);
    log += output;
    if (marker == std::wstring::npos) {
        if (!cancel) error = L"板端启动失败，请检查 SSH 和服务状态。";
        return false;
    }
    if (ok) return true;
    if (!cancel) error = L"板端串流服务未就绪。";
    if (!stopService(s.board, log)) error = L"无法确认板端服务已停止。";
    return false;
}

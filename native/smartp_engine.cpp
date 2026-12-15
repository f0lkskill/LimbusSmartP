/* smartp_engine.cpp —— 通过临时文件 + 管道调用 SmartPEngine.exe。
 *
 * 为什么 stdin 走临时文件而不是管道：快照 JSON 可能超过管道缓冲区，
 * 子进程不开始读时父进程 WriteFile 会阻塞。落盘后把文件句柄交给
 * STARTUPINFO，写入和等待彻底解耦。
 */
#include "smartp_engine.h"

#include <cstdio>
#include <cstring>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace smartp {

namespace {

bool WriteAll(HANDLE file, const char *data, size_t size) {
    size_t offset = 0;
    while (offset < size) {
        size_t remain = size - offset;
        DWORD chunk = (DWORD)(remain > (1u << 20) ? (1u << 20) : remain);
        DWORD written = 0;
        if (!WriteFile(file, data + offset, chunk, &written, NULL) ||
            written == 0)
            return false;
        offset += written;
    }
    return true;
}

/* 带超时的读取：子进程卡住时不能让游戏线程/工作线程永远阻塞。 */
bool ReadAll(HANDLE pipe, std::string &out, int timeout_ms) {
    char buffer[8192];
    DWORD start = GetTickCount();
    for (;;) {
        DWORD available = 0;
        if (!PeekNamedPipe(pipe, NULL, 0, NULL, &available, NULL)) {
            DWORD error = GetLastError();
            return error == ERROR_BROKEN_PIPE;
        }
        if (available) {
            DWORD got = 0;
            if (!ReadFile(pipe, buffer, sizeof(buffer), &got, NULL)) {
                DWORD error = GetLastError();
                return error == ERROR_BROKEN_PIPE;
            }
            if (got == 0)
                return true;
            out.append(buffer, got);
            if (out.size() > (8u << 20))
                return false;
            continue;
        }
        if (GetTickCount() - start > (DWORD)timeout_ms)
            return false;
        Sleep(5);
    }
}

/* 复制当前环境块，去掉旧的 SMARTP_*，再追加两个权重变量。 */
std::vector<wchar_t> BuildEnvironment(double index_weight,
                                      double marked_weight) {
    std::vector<wchar_t> block;
    LPWCH current = GetEnvironmentStringsW();
    if (current) {
        for (const wchar_t *p = current; *p; p += wcslen(p) + 1) {
            if (wcsncmp(p, L"SMARTP_", 7) == 0)
                continue;
            size_t len = wcslen(p);
            block.insert(block.end(), p, p + len);
            block.push_back(L'\0');
        }
        FreeEnvironmentStringsW(current);
    }
    wchar_t pair[128];
    swprintf(pair, 128, L"SMARTP_INDEX_TARGET_WEIGHT=%.17g", index_weight);
    block.insert(block.end(), pair, pair + wcslen(pair) + 1);
    swprintf(pair, 128, L"SMARTP_MARKED_SKILL_WEIGHT=%.17g", marked_weight);
    block.insert(block.end(), pair, pair + wcslen(pair) + 1);
    block.push_back(L'\0');
    return block;
}

std::wstring Quote(const std::wstring &text) {
    return L"\"" + text + L"\"";
}

}  // namespace

EngineOutcome RunEngine(const std::wstring &engine_path,
                        const std::wstring &rules_path,
                        const std::string &payload, double index_weight,
                        double marked_weight, int timeout_ms) {
    EngineOutcome outcome;
    if (GetFileAttributesW(engine_path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        outcome.error = "SmartPEngine.exe not found";
        return outcome;
    }

    wchar_t temp_dir[MAX_PATH];
    DWORD temp_len = GetTempPathW(MAX_PATH, temp_dir);
    if (temp_len == 0 || temp_len >= MAX_PATH) {
        outcome.error = "GetTempPath failed";
        return outcome;
    }
    wchar_t temp_file[MAX_PATH];
    if (!GetTempFileNameW(temp_dir, L"smk", 0, temp_file)) {
        outcome.error = "GetTempFileName failed";
        return outcome;
    }
    std::wstring input_path = temp_file;

    SECURITY_ATTRIBUTES security;
    security.nLength = sizeof(security);
    security.lpSecurityDescriptor = NULL;
    security.bInheritHandle = TRUE;

    HANDLE input_file = CreateFileW(input_path.c_str(), GENERIC_WRITE,
                                    FILE_SHARE_READ, &security, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_TEMPORARY, NULL);
    if (input_file == INVALID_HANDLE_VALUE) {
        DeleteFileW(input_path.c_str());
        outcome.error = "create snapshot temp file failed";
        return outcome;
    }
    bool written = WriteAll(input_file, payload.data(), payload.size());
    CloseHandle(input_file);
    if (!written) {
        DeleteFileW(input_path.c_str());
        outcome.error = "write snapshot temp file failed";
        return outcome;
    }
    input_file = CreateFileW(input_path.c_str(), GENERIC_READ,
                             FILE_SHARE_READ | FILE_SHARE_WRITE, &security,
                             OPEN_EXISTING, FILE_ATTRIBUTE_TEMPORARY, NULL);
    if (input_file == INVALID_HANDLE_VALUE) {
        DeleteFileW(input_path.c_str());
        outcome.error = "open snapshot temp file failed";
        return outcome;
    }

    SECURITY_ATTRIBUTES pipe_security;
    pipe_security.nLength = sizeof(pipe_security);
    pipe_security.lpSecurityDescriptor = NULL;
    pipe_security.bInheritHandle = TRUE;
    HANDLE read_pipe = NULL;
    HANDLE write_pipe = NULL;
    if (!CreatePipe(&read_pipe, &write_pipe, &pipe_security, 0)) {
        CloseHandle(input_file);
        DeleteFileW(input_path.c_str());
        outcome.error = "CreatePipe failed";
        return outcome;
    }
    SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_WRITE,
                             FILE_SHARE_READ | FILE_SHARE_WRITE, &security,
                             OPEN_EXISTING, 0, NULL);

    STARTUPINFOW startup;
    std::memset(&startup, 0, sizeof(startup));
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = input_file;
    startup.hStdOutput = write_pipe;
    startup.hStdError = (nul != INVALID_HANDLE_VALUE) ? nul : write_pipe;
    PROCESS_INFORMATION process;
    std::memset(&process, 0, sizeof(process));

    std::wstring command = Quote(engine_path) + L" win";
    if (!rules_path.empty() &&
        GetFileAttributesW(rules_path.c_str()) != INVALID_FILE_ATTRIBUTES)
        command += L" --rules " + Quote(rules_path);
    std::vector<wchar_t> env = BuildEnvironment(index_weight, marked_weight);

    BOOL created = CreateProcessW(
        NULL, const_cast<wchar_t *>(command.c_str()), NULL, NULL, TRUE,
        CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, env.data(), NULL,
        &startup, &process);
    CloseHandle(write_pipe);
    CloseHandle(input_file);
    if (nul != INVALID_HANDLE_VALUE)
        CloseHandle(nul);
    if (!created) {
        CloseHandle(read_pipe);
        DeleteFileW(input_path.c_str());
        outcome.error = "CreateProcess failed (" +
                        std::to_string((long long)GetLastError()) + ")";
        return outcome;
    }

    std::string output;
    bool read_ok = ReadAll(read_pipe, output, timeout_ms);
    DWORD wait = WaitForSingleObject(process.hProcess, 1000);
    if (wait == WAIT_TIMEOUT) {
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, 500);
        if (outcome.error.empty())
            outcome.error = "SmartPEngine timeout";
    }
    DWORD exit_code = 1;
    GetExitCodeProcess(process.hProcess, &exit_code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    CloseHandle(read_pipe);
    DeleteFileW(input_path.c_str());

    if (!outcome.error.empty())
        return outcome;
    if (!read_ok || exit_code != 0 || output.empty()) {
        outcome.error = "SmartPEngine failed rc=" +
                        std::to_string((long long)exit_code);
        return outcome;
    }
    std::string parse_error;
    if (!ParsePlanJson(output, outcome.plan, parse_error)) {
        outcome.error = "plan parse: " + parse_error;
        return outcome;
    }
    outcome.ok = true;
    return outcome;
}

}  // namespace smartp

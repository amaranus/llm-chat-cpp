#include "mcp_stdio_client.h"
#include "utils.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <errno.h>
#endif

namespace mcp {

#ifdef _WIN32

static std::wstring to_wide(const std::string& s) {
    if (s.empty()) return L"";
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (len <= 0) return L"";
    std::wstring w(static_cast<size_t>(len) - 1, L' ');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], len);
    return w;
}

static std::wstring quote_cmdline_arg(const std::wstring& s) {
    if (s.find(L' ') == std::wstring::npos && s.find(L'"') == std::wstring::npos && s.find(L'\\') == std::wstring::npos) {
        return s;
    }
    std::wstring q = L"\"";
    for (wchar_t c : s) {
        if (c == L'"' || c == L'\\') q += L'\\';
        q += c;
    }
    q += L"\"";
    return q;
}

void MCPStdioClient::start_process() {
    std::wstring cmdline = to_wide(command_);
    for (const auto& a : args_) {
        cmdline += L" ";
        cmdline += quote_cmdline_arg(to_wide(a));
    }

    // The child inherits the parent environment at CreateProcess time, so
    // set the server's env vars temporarily, then restore them.
    struct OldEnv {
        std::string key;
        bool existed;
        std::string old_value;
    };
    std::vector<OldEnv> old_env;
    for (const auto& [k, v] : env_) {
        char buf[32767];
        DWORD n = GetEnvironmentVariableA(k.c_str(), buf, sizeof(buf));
        bool existed = n > 0 && n < sizeof(buf);
        old_env.push_back({k, existed, existed ? std::string(buf) : ""});
        SetEnvironmentVariableA(k.c_str(), v.c_str());
    }

    HANDLE in_r = nullptr, in_w = nullptr;
    HANDLE out_r = nullptr, out_w = nullptr;
    HANDLE err_r = nullptr, err_w = nullptr;

    auto restore_env = [&]() {
        for (const auto& oe : old_env) {
            if (oe.existed) SetEnvironmentVariableA(oe.key.c_str(), oe.old_value.c_str());
            else SetEnvironmentVariableA(oe.key.c_str(), nullptr);
        }
    };

    SECURITY_ATTRIBUTES sa = {};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    if (!CreatePipe(&in_r, &in_w, &sa, 0) ||
        !CreatePipe(&out_r, &out_w, &sa, 0) ||
        !CreatePipe(&err_r, &err_w, &sa, 0)) {
        restore_env();
        throw std::runtime_error("Failed to create pipes for MCP server: " + command_);
    }

    // Job object: killing the job terminates the whole process tree.
    HANDLE job = nullptr;
    job = CreateJobObject(nullptr, nullptr);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jli = {};
        jli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jli, sizeof(jli));
    }

    STARTUPINFO si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in_r;
    si.hStdOutput = out_w;
    si.hStdError = err_w;

    PROCESS_INFORMATION pi = {};
    BOOL created = CreateProcessW(
        nullptr, const_cast<LPWSTR>(cmdline.c_str()), nullptr, &sa, TRUE,
        CREATE_SUSPENDED | CREATE_BREAKAWAY_FROM_JOB | CREATE_NEW_PROCESS_GROUP,
        nullptr, nullptr, &si, &pi);

    if (!created) {
        CloseHandle(in_r); CloseHandle(in_w);
        CloseHandle(out_r); CloseHandle(out_w);
        CloseHandle(err_r); CloseHandle(err_w);
        if (job) CloseHandle(job);
        restore_env();
        throw std::runtime_error("Failed to start MCP server process: " + command_ +
                                 " (error " + std::to_string(GetLastError()) + ")");
    }

    if (job) {
        AssignProcessToJobObject(job, pi.hProcess);
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    process_ = pi.hProcess;
    pid_ = pi.dwProcessId;
    job_ = job;
    stdin_pipe_ = in_w;
    stdout_pipe_ = out_r;
    stderr_pipe_ = err_r;

    CloseHandle(in_r);
    CloseHandle(out_w);
    CloseHandle(err_w);

    restore_env();
    connected_ = true;
    reader_thread_ = std::thread(&MCPStdioClient::reader_loop, this);
}

bool MCPStdioClient::write_line(const std::string& line) {
    const char* p = line.data();
    size_t remaining = line.size();
    while (remaining > 0) {
        DWORD n = 0;
        if (!WriteFile(stdin_pipe_, p, static_cast<DWORD>(remaining), &n, nullptr)) {
            return false;
        }
        p += n;
        remaining -= n;
    }
    return true;
}

void MCPStdioClient::reader_loop() {
    std::string line_out, line_err;
    for (;;) {
        HANDLE handles[2] = {stdout_pipe_, stderr_pipe_};
        DWORD result = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
        if (result == WAIT_FAILED || result == WAIT_TIMEOUT) break;
        if (result == WAIT_OBJECT_0) {
            char buf[8192];
            DWORD n = 0;
            if (!ReadFile(stdout_pipe_, buf, sizeof(buf), &n, nullptr) || n == 0) break;
            for (DWORD i = 0; i < n; ++i) {
                if (buf[i] == '\n') {
                    dispatch_line(line_out);
                    line_out.clear();
                } else if (buf[i] != '\r') {
                    line_out += buf[i];
                }
            }
        } else {
            char buf[8192];
            DWORD n = 0;
            if (!ReadFile(stderr_pipe_, buf, sizeof(buf), &n, nullptr) || n == 0) break;
            for (DWORD i = 0; i < n; ++i) {
                if (buf[i] == '\n') {
                    append_stderr(line_err);
                    line_err.clear();
                } else {
                    line_err += buf[i];
                }
            }
        }
    }
    if (!line_out.empty()) dispatch_line(line_out);
    if (!line_err.empty()) append_stderr(line_err);
    connected_ = false;
}

void MCPStdioClient::append_stderr(const std::string& s) {
    std::lock_guard<std::mutex> lock(mtx_);
    stderr_buffer_ += s;
    if (stderr_buffer_.size() > 16384) {
        stderr_buffer_.erase(0, stderr_buffer_.size() - 16384);
    }
}

void MCPStdioClient::kill_process() {
    if (job_) {
        TerminateJobObject(job_, 1);
        CloseHandle(job_);
        job_ = nullptr;
    }
    if (process_) {
        CloseHandle(process_);
        process_ = nullptr;
    }
}

void MCPStdioClient::close_handles() {
    if (stdin_pipe_) { CloseHandle(stdin_pipe_); stdin_pipe_ = nullptr; }
    if (stdout_pipe_) { CloseHandle(stdout_pipe_); stdout_pipe_ = nullptr; }
    if (stderr_pipe_) { CloseHandle(stderr_pipe_); stderr_pipe_ = nullptr; }
}

#else // POSIX

void MCPStdioClient::start_process() {
    int in_r = -1, in_w = -1, out_r = -1, out_w = -1, err_r = -1, err_w = -1;
    if (pipe(&in_r, &in_w) != 0 || pipe(&out_r, &out_w) != 0 || pipe(&err_r, &err_w) != 0) {
        close(in_r); close(in_w); close(out_r); close(out_w); close(err_r); close(err_w);
        throw std::runtime_error("Failed to create pipes for MCP server: " + command_);
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(in_r); close(in_w); close(out_r); close(out_w); close(err_r); close(err_w);
        throw std::runtime_error("Failed to fork MCP server process: " + command_);
    }
    if (pid == 0) {
        // Child process
        close(in_w); close(out_r); close(err_r);
        if (dup2(in_r, 0) == -1 || dup2(out_w, 1) == -1 || dup2(err_w, 2) == -1) {
            _exit(127);
        }
        close(in_r); close(out_w); close(err_w);
        if (setpgid(getpid(), getpid()) != 0) {
            // Ignore: we fall back to killing the single process
        }

        // Build envp: inherit parent env, override with server env
        std::vector<std::string> envp;
        if (environ) {
            for (char* e : environ) {
                std::string entry = e;
                auto eq = entry.find('=');
                if (eq == std::string::npos) continue;
                std::string name = entry.substr(0, eq);
                if (env_.count(name)) continue;
                envp.push_back(entry);
            }
        }
        for (const auto& [k, v] : env_) {
            envp.push_back(k + "=" + v);
        }

        std::vector<const char*> argv;
        argv.push_back(command_.c_str());
        for (const auto& a : args_) argv.push_back(a.c_str());

        execve(command_.c_str(), argv.data(), envp.data());
        _exit(127);
    }

    // Parent process
    close(in_r); close(out_w); close(err_w);
    pid_ = pid;
    stdin_fd_ = in_w;
    stdout_fd_ = out_r;
    stderr_fd_ = err_r;
    connected_ = true;
    reader_thread_ = std::thread(&MCPStdioClient::reader_loop, this);
}

bool MCPStdioClient::write_line(const std::string& line) {
    const char* p = line.data();
    size_t remaining = line.size();
    while (remaining > 0) {
        ssize_t n = write(stdin_fd_, p, remaining);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        p += n;
        remaining -= n;
    }
    return true;
}

void MCPStdioClient::reader_loop() {
    std::string line_out, line_err;
    for (;;) {
        fd_set rfds;
        FD_ZERO(&rfds);
        int maxfd = -1;
        if (stdout_fd_ >= 0) {
            FD_SET(stdout_fd_, &rfds);
            if (stdout_fd_ > maxfd) maxfd = stdout_fd_;
        }
        if (stderr_fd_ >= 0) {
            FD_SET(stderr_fd_, &rfds);
            if (stderr_fd_ > maxfd) maxfd = stderr_fd_;
        }
        if (maxfd < 0) break;

        int r = select(maxfd + 1, &rfds, nullptr, nullptr, nullptr);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }

        if (stdout_fd_ >= 0 && FD_ISSET(stdout_fd_, &rfds)) {
            char buf[8192];
            ssize_t n = read(stdout_fd_, buf, sizeof(buf));
            if (n <= 0) {
                stdout_fd_ = -1;
            } else {
                for (ssize_t i = 0; i < n; ++i) {
                    if (buf[i] == '\n') {
                        dispatch_line(line_out);
                        line_out.clear();
                    } else if (buf[i] != '\r') {
                        line_out += buf[i];
                    }
                }
            }
        }
        if (stderr_fd_ >= 0 && FD_ISSET(stderr_fd_, &rfds)) {
            char buf[8192];
            ssize_t n = read(stderr_fd_, buf, sizeof(buf));
            if (n <= 0) {
                stderr_fd_ = -1;
            } else {
                for (ssize_t i = 0; i < n; ++i) {
                    if (buf[i] == '\n') {
                        append_stderr(line_err);
                        line_err.clear();
                    } else {
                        line_err += buf[i];
                    }
                }
            }
        }
        if (stdout_fd_ < 0 && stderr_fd_ < 0) break;
    }
    if (!line_out.empty()) dispatch_line(line_out);
    if (!line_err.empty()) append_stderr(line_err);
    connected_ = false;
}

void MCPStdioClient::append_stderr(const std::string& s) {
    std::lock_guard<std::mutex> lock(mtx_);
    stderr_buffer_ += s;
    if (stderr_buffer_.size() > 16384) {
        stderr_buffer_.erase(0, stderr_buffer_.size() - 16384);
    }
}

void MCPStdioClient::kill_process() {
    if (pid_ > 0) {
        if (kill(-pid_, SIGKILL) != 0) {
            kill(pid_, SIGKILL);
        }
        int status = 0;
        pid_t w;
        while ((w = waitpid(pid_, &status, WNOHANG)) == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        pid_ = -1;
    }
}

void MCPStdioClient::close_handles() {
    if (stdin_fd_ >= 0) { close(stdin_fd_); stdin_fd_ = -1; }
    if (stdout_fd_ >= 0) { close(stdout_fd_); stdout_fd_ = -1; }
    if (stderr_fd_ >= 0) { close(stderr_fd_); stderr_fd_ = -1; }
}

#endif

MCPStdioClient::MCPStdioClient(const std::string& command,
                               const std::vector<std::string>& args,
                               const std::map<std::string, std::string>& env)
    : command_(command), args_(args), env_(env) {
    if (command_.empty()) {
        throw std::runtime_error("MCP server command is empty");
    }
    start_process();
}

MCPStdioClient::~MCPStdioClient() {
    disconnect();
}

http::HttpClient::json MCPStdioClient::initialize() {
    http::HttpClient::json req = {
        {"jsonrpc", "2.0"},
        {"id", next_id_++},
        {"method", "initialize"},
        {"params", {
            {"protocolVersion", "2024-11-05"},
            {"capabilities", http::HttpClient::json::object()},
            {"clientInfo", {{"name", "llm-chat"}, {"version", "1.0.0"}}}
        }}
    };
    auto resp = send_request(req);

    if (resp.contains("error")) {
        throw std::runtime_error(
            "MCP error " + resp["error"]["code"].dump() + ": "
            + resp["error"].value("message", "unknown"));
    }

    // Notify the server that initialization is complete. This is a
    // notification (no id), so do not wait for a response.
    http::HttpClient::json initialized = {
        {"jsonrpc", "2.0"},
        {"method", "notifications/initialized"}
    };
    write_line(initialized.dump() + "\n");

    if (session_id_.empty()) {
        session_id_ = "stdio-" + std::to_string(pid_);
    }
    return resp;
}

std::vector<MCPTool> MCPStdioClient::list_tools() {
    http::HttpClient::json req = {
        {"jsonrpc", "2.0"},
        {"id", next_id_++},
        {"method", "tools/list"},
        {"params", http::HttpClient::json::object()}
    };
    auto resp = send_request(req);

    if (resp.contains("error")) {
        throw std::runtime_error(
            "MCP error " + resp["error"]["code"].dump() + ": "
            + resp["error"].value("message", "unknown"));
    }

    if (!resp.contains("result") || !resp["result"].contains("tools")) {
        return {};
    }

    std::vector<MCPTool> tools;
    for (const auto& t : resp["result"]["tools"]) {
        MCPTool tool;
        tool.name = t.value("name", "");
        tool.description = t.value("description", "");
        tool.input_schema = t.value("inputSchema", http::HttpClient::json::object());
        tools.push_back(std::move(tool));
    }
    return tools;
}

http::HttpClient::json MCPStdioClient::call_tool(const std::string& name, const http::HttpClient::json& arguments) {
    http::HttpClient::json req = {
        {"jsonrpc", "2.0"},
        {"id", next_id_++},
        {"method", "tools/call"},
        {"params", {
            {"name", name},
            {"arguments", arguments}
        }}
    };
    auto resp = send_request(req);

    if (resp.contains("error")) {
        throw std::runtime_error(
            "MCP tool error " + resp["error"]["code"].dump() + ": "
            + resp["error"].value("message", "unknown"));
    }

    return resp;
}

const std::string& MCPStdioClient::session_id() const {
    return session_id_;
}

bool MCPStdioClient::is_connected() const {
    return connected_.load();
}

void MCPStdioClient::disconnect() {
    std::lock_guard<std::mutex> lock(mtx_);
    pending_.clear();
    session_id_.clear();
    connected_ = false;
    kill_process();
    if (reader_thread_.joinable()) {
        reader_thread_.join();
    }
    close_handles();
}

std::string MCPStdioClient::display_url() const {
    std::string s = command_;
    for (const auto& a : args_) s += " " + a;
    return s;
}

std::string MCPStdioClient::last_stderr() {
    std::lock_guard<std::mutex> lock(mtx_);
    return stderr_buffer_;
}

void MCPStdioClient::dispatch_line(const std::string& line) {
    http::HttpClient::json msg;
    try {
        msg = http::HttpClient::json::parse(line);
    } catch (const std::exception&) {
        // Non-JSON output from the server (e.g. a log line on stdout).
        return;
    }

    if (!msg.is_object() || !msg.contains("id") || msg["id"].is_null()) {
        return;
    }

    int id = 0;
    try {
        id = msg["id"].get<int>();
    } catch (const std::exception&) {
        return;
    }

    std::shared_ptr<std::promise<http::HttpClient::json>> pr;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        auto it = pending_.find(id);
        if (it == pending_.end()) return;
        pr = it->second;
        pending_.erase(it);
    }
    pr->set_value(std::move(msg));
}

http::HttpClient::json MCPStdioClient::send_request(const http::HttpClient::json& req) {
    if (!connected_) {
        throw std::runtime_error("MCP server is not running");
    }

    int id = req.contains("id") ? req["id"].get<int>() : next_id_++;
    auto pr = std::make_shared<std::promise<http::HttpClient::json>>();
    std::future<http::HttpClient::json> fut = pr->get_future();
    {
        std::lock_guard<std::mutex> lock(mtx_);
        pending_[id] = pr;
    }

    if (!write_line(req.dump() + "\n")) {
        {
            std::lock_guard<std::mutex> lock(mtx_);
            pending_.erase(id);
        }
        throw std::runtime_error("Failed to write to MCP server");
    }

    if (fut.wait_for(std::chrono::milliseconds(timeout_ms_)) == std::future_status::ready) {
        return fut.get();
    }

    {
        std::lock_guard<std::mutex> lock(mtx_);
        pending_.erase(id);
        std::string err = "MCP server did not respond in time";
        if (!stderr_buffer_.empty()) {
            std::string tail = stderr_buffer_.size() > 300
                ? stderr_buffer_.substr(stderr_buffer_.size() - 300)
                : stderr_buffer_;
            err += " | stderr: " + tail;
        }
        throw std::runtime_error(err);
    }
}

} // namespace mcp

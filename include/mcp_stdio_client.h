#pragma once

#include <string>
#include <vector>
#include <map>
#include <memory>
#include <thread>
#include <mutex>
#include <future>
#include <atomic>
#include <chrono>
#include "mcp_client.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/types.h>
#endif

namespace mcp {

// MCP client for command-based (stdio) MCP servers.
// Launches the process, communicates over stdin/stdout using
// newline-delimited JSON-RPC, and kills the whole process tree on disconnect.
class MCPStdioClient : public IMCPClient {
public:
    MCPStdioClient(const std::string& command,
                   const std::vector<std::string>& args,
                   const std::map<std::string, std::string>& env = {});
    ~MCPStdioClient();

    http::HttpClient::json initialize() override;
    std::vector<MCPTool> list_tools() override;
    http::HttpClient::json call_tool(const std::string& name, const http::HttpClient::json& arguments) override;
    const std::string& session_id() const override;
    bool is_connected() const override;
    void disconnect() override;
    std::string display_url() const override;

    // Tail of stderr captured from the server (useful for diagnostics).
    std::string last_stderr();

private:
    void start_process();
    bool write_line(const std::string& line);
    void reader_loop();
    void dispatch_line(const std::string& line);
    void append_stderr(const std::string& s);
    void kill_process();
    void close_handles();
    http::HttpClient::json send_request(const http::HttpClient::json& req);

    std::string command_;
    std::vector<std::string> args_;
    std::map<std::string, std::string> env_;

#ifdef _WIN32
    HANDLE process_ = nullptr;
    HANDLE job_ = nullptr;
    HANDLE stdin_pipe_ = nullptr;
    HANDLE stdout_pipe_ = nullptr;
    HANDLE stderr_pipe_ = nullptr;
    DWORD pid_ = 0;
#else
    pid_t pid_ = -1;
    int stdin_fd_ = -1;
    int stdout_fd_ = -1;
    int stderr_fd_ = -1;
#endif

    std::thread reader_thread_;
    std::mutex mtx_;
    std::map<int, std::shared_ptr<std::promise<http::HttpClient::json>>> pending_;
    std::atomic<bool> connected_{false};
    std::string session_id_;
    std::string stderr_buffer_;
    int next_id_ = 1;
    long timeout_ms_ = 60000;
};

} // namespace mcp

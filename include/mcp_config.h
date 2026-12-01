#pragma once

#include <string>
#include <vector>
#include <map>
#include "http_client.h"

namespace mcp {

struct MCPServerConfig {
    std::string name;
    std::string url;
    std::string type = "http";
    std::string command;
    std::vector<std::string> args;
    std::map<std::string, std::string> env;
    http::HttpClient::json headers = http::HttpClient::json::object();
    bool enabled = true;

    bool is_http() const { return !url.empty(); }
    bool is_stdio() const { return !command.empty(); }
    bool is_enabled() const { return enabled && (is_http() || is_stdio()); }

    std::string display_url() const {
        if (!url.empty()) return url;
        if (!command.empty()) {
            std::string s = command;
            for (const auto& a : args) s += " " + a;
            return s;
        }
        return name;
    }
};

class MCPConfig {
public:
    static std::vector<MCPServerConfig> load_from_file(const std::string& path);
    static std::vector<MCPServerConfig> load_from_exe_dir();
    static std::vector<MCPServerConfig> load_from_cwd();
    static std::string find_config_file();
    static std::string find_config_file(const std::string& name);
};

} // namespace mcp

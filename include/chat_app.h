#pragma once

#include <string>
#include <vector>
#include <memory>
#include <map>
#include "http_client.h"
#include "mcp_client.h"
#include "mcp_stdio_client.h"
#include "mcp_config.h"
#include "llm_client.h"

struct FileAttachment {
    std::string path;
    std::string filename;
    std::string content;
    std::string mime_type;
    bool is_image;
};

class ChatApp {
public:
    ChatApp(std::string llm_url, std::string mcp_url, int max_context = 8192);
    ChatApp(std::string llm_url, std::string mcp_url, const std::vector<mcp::MCPServerConfig>& mcp_configs, int max_context = 8192);
    void run();

private:
    void print_logo();
    void print_help();
    void print_stats(const llm::LLMClient::ChatResult& r);

    using json = llm::LLMClient::json;

    bool handle_command(const std::string& input,
                        json& messages,
                        std::vector<mcp::MCPTool>& tools,
                        llm::LLMClient& llm);
    void add_file(const std::string& path);
    void remove_file(const std::string& path);
    void list_files();
    void clear_files();

    llm::LLMClient::json build_user_message(const std::string& text);

    void show_mcp_status();
    bool connect_server(const mcp::MCPServerConfig& cfg);
    void disconnect_all();
    bool disconnect_server(const std::string& name);
    void rebuild_tools(std::vector<mcp::MCPTool>& tools);
    mcp::IMCPClient* client_for_tool(const std::string& name);

    struct ServerConnection {
        std::string name;
        std::string url;
        std::unique_ptr<mcp::IMCPClient> client;
        std::vector<mcp::MCPTool> tools;
    };

    std::string llm_url_;
    std::string mcp_url_;
    int max_context_;
    std::string selected_model_ = "default";
    std::vector<FileAttachment> files_;
    std::vector<mcp::MCPServerConfig> mcp_configs_;
    bool mcp_available_ = false;
    http::HttpClient http_;
    std::vector<ServerConnection> servers_;
    std::map<std::string, size_t> tool_to_server_;
    std::map<std::string, std::string> tool_original_name_;
};
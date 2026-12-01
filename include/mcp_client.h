#pragma once

#include <string>
#include <vector>
#include "http_client.h"

namespace mcp {

struct MCPTool {
    std::string name;
    std::string description;
    http::HttpClient::json input_schema;
};

class IMCPClient {
public:
    virtual ~IMCPClient() = default;
    virtual http::HttpClient::json initialize() = 0;
    virtual std::vector<MCPTool> list_tools() = 0;
    virtual http::HttpClient::json call_tool(const std::string& name, const http::HttpClient::json& arguments) = 0;
    virtual const std::string& session_id() const = 0;
    virtual bool is_connected() const = 0;
    virtual void disconnect() = 0;
    virtual std::string display_url() const = 0;
};

class MCPClient : public IMCPClient {
public:
    MCPClient(std::string base_url, const http::HttpClient& http);

    http::HttpClient::json initialize() override;
    std::vector<MCPTool> list_tools() override;
    http::HttpClient::json call_tool(const std::string& name, const http::HttpClient::json& arguments) override;
    const std::string& session_id() const override;
    bool is_connected() const override;
    void disconnect() override;
    std::string display_url() const override;

    void set_url(const std::string& url);
    const std::string& url() const;

private:
    std::string base_url_;
    const http::HttpClient& http_;
    std::string session_id_;
    int next_id_ = 1;

    http::HttpClient::json send_request(const http::HttpClient::json& req);
};

} // namespace mcp

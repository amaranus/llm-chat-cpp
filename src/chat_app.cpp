#include "chat_app.h"
#include "utils.h"
#include "completion.h"
#include <iostream>
#include <atomic>
#include <thread>
#include <mutex>
#include <csignal>
#include <sstream>
#include <iomanip>
#include <cstdlib>
#include <fstream>
#include <filesystem>
#include <algorithm>
#include "readline_compat.h"

namespace fs = std::filesystem;

static std::atomic<bool> g_running{true};
static std::mutex g_print_mutex;

static void signal_handler(int) {
    g_running = false;
}

static std::string to_lower(const std::string& s) {
    std::string result = s;
    std::transform(result.begin(), result.end(), result.begin(), ::tolower);
    return result;
}

static std::string detect_mime(const std::string& path) {
    std::string ext = to_lower(fs::path(path).extension().string());
    if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
    if (ext == ".png") return "image/png";
    if (ext == ".gif") return "image/gif";
    if (ext == ".webp") return "image/webp";
    if (ext == ".svg") return "image/svg+xml";
    if (ext == ".bmp") return "image/bmp";
    if (ext == ".pdf") return "application/pdf";
    if (ext == ".json") return "application/json";
    if (ext == ".md" || ext == ".markdown") return "text/markdown";
    if (ext == ".txt" || ext == ".log") return "text/plain";
    if (ext == ".cpp" || ext == ".cc" || ext == ".cxx") return "text/x-c++src";
    if (ext == ".c" || ext == ".h" || ext == ".hpp") return "text/x-csrc";
    if (ext == ".py") return "text/x-python";
    if (ext == ".js" || ext == ".ts") return "text/javascript";
    if (ext == ".rs") return "text/x-rust";
    if (ext == ".go") return "text/x-go";
    if (ext == ".java") return "text/x-java";
    if (ext == ".sh" || ext == ".bash") return "text/x-shellscript";
    if (ext == ".yaml" || ext == ".yml") return "text/yaml";
    if (ext == ".xml") return "text/xml";
    if (ext == ".html" || ext == ".htm") return "text/html";
    if (ext == ".css") return "text/css";
    if (ext == ".csv") return "text/csv";
    if (ext == ".toml") return "text/plain";
    return "text/plain";
}

static bool is_image_mime(const std::string& mime) {
    return mime.find("image/") == 0;
}

static std::string base64_encode(const std::string& input) {
    static const char table[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string result;
    result.reserve(((input.size() + 2) / 3) * 4);
    for (size_t i = 0; i < input.size(); i += 3) {
        unsigned int n = static_cast<unsigned char>(input[i]) << 16;
        if (i + 1 < input.size()) n |= static_cast<unsigned char>(input[i + 1]) << 8;
        if (i + 2 < input.size()) n |= static_cast<unsigned char>(input[i + 2]);
        result += table[(n >> 18) & 0x3F];
        result += table[(n >> 12) & 0x3F];
        result += (i + 1 < input.size()) ? table[(n >> 6) & 0x3F] : '=';
        result += (i + 2 < input.size()) ? table[n & 0x3F] : '=';
    }
    return result;
}

static std::string read_file_binary(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) return "";
    std::ostringstream ss;
    ss << file.rdbuf();
    return ss.str();
}

static std::string read_file_text(const std::string& path) {
    std::ifstream file(path);
    if (!file.is_open()) return "";
    std::ostringstream ss;
    ss << file.rdbuf();
    return ss.str();
}

ChatApp::ChatApp(std::string llm_url, std::string mcp_url, int max_context)
    : llm_url_(std::move(llm_url)), mcp_url_(std::move(mcp_url)), max_context_(max_context) {}

ChatApp::ChatApp(std::string llm_url, std::string mcp_url, const std::vector<mcp::MCPServerConfig>& mcp_configs, int max_context)
    : llm_url_(std::move(llm_url)), mcp_url_(std::move(mcp_url)), max_context_(max_context),
      mcp_configs_(mcp_configs) {}

void ChatApp::add_file(const std::string& path) {
    fs::file_status status;
    try {
        status = fs::status(path);
    } catch (const fs::filesystem_error& e) {
        std::cout << utils::color("Error: ", 31) << e.what() << "\n";
        return;
    }

    if (!fs::exists(status)) {
        std::cout << utils::color("Error: ", 31) << "File not found: " << path << "\n";
        return;
    }

    if (fs::is_directory(status)) {
        std::cout << utils::color("Error: ", 31) << "Path is a directory: " << path << "\n";
        return;
    }

    std::string abs_path = fs::absolute(path).string();
    std::string filename = fs::path(path).filename().string();
    std::string mime = detect_mime(abs_path);
    bool is_image = is_image_mime(mime);

    std::string content;
    if (is_image) {
        content = base64_encode(read_file_binary(abs_path));
    } else {
        content = read_file_text(abs_path);
    }

    if (content.empty()) {
        std::cout << utils::color("Error: ", 31) << "Could not read file: " << path << "\n";
        return;
    }

    FileAttachment fa;
    fa.path = abs_path;
    fa.filename = filename;
    fa.content = content;
    fa.mime_type = mime;
    fa.is_image = is_image;

    files_.push_back(std::move(fa));

    std::cout << utils::color("File added: ", 32) << filename
              << " (" << mime;
    if (is_image) {
        std::cout << ", " << (content.size() * 100 / 1024 / 1024 + 1) << " KB encoded";
    } else {
        std::cout << ", " << content.size() << " bytes";
    }
    std::cout << ")\n";
}

void ChatApp::remove_file(const std::string& path) {
    std::string abs_path;
    try {
        abs_path = fs::absolute(path).string();
    } catch (...) {
        abs_path = path;
    }

    for (auto it = files_.begin(); it != files_.end(); ++it) {
        if (it->path == abs_path || it->filename == path) {
            std::cout << utils::color("File removed: ", 33) << it->filename << "\n";
            files_.erase(it);
            return;
        }
    }
    std::cout << utils::color("File not found in attachments: ", 33) << path << "\n";
}

void ChatApp::list_files() {
    if (files_.empty()) {
        std::cout << "No files attached.\n";
        return;
    }
    std::cout << "Attached files (" << files_.size() << "):\n";
    for (size_t i = 0; i < files_.size(); ++i) {
        const auto& f = files_[i];
        std::cout << "  " << (i + 1) << ". " << utils::color(f.filename, 36)
                  << " (" << f.mime_type;
        if (f.is_image) {
            std::cout << ", image";
        } else {
            std::cout << ", " << f.content.size() << " bytes";
        }
        std::cout << ")\n";
    }
}

void ChatApp::clear_files() {
    files_.clear();
    std::cout << "All files removed.\n";
}

llm::LLMClient::json ChatApp::build_user_message(const std::string& text) {
    if (files_.empty()) {
        return {{"role", "user"}, {"content", text}};
    }

    llm::LLMClient::json content = llm::LLMClient::json::array();

    for (const auto& f : files_) {
        if (f.is_image) {
            content.push_back({
                {"type", "image_url"},
                {"image_url", {
                    {"url", "data:" + f.mime_type + ";base64," + f.content}
                }}
            });
        } else {
            std::string file_block = "[" + f.filename + "]\n" + f.content;
            content.push_back({{"type", "text"}, {"text", file_block}});
        }
    }

    if (!text.empty()) {
        content.push_back({{"type", "text"}, {"text", text}});
    }

    return {{"role", "user"}, {"content", content}};
}

bool ChatApp::connect_server(const mcp::MCPServerConfig& cfg) {
    for (const auto& s : servers_) {
        if (s.name == cfg.name) {
            return true; // already connected
        }
    }

    std::unique_ptr<mcp::IMCPClient> client;
    try {
        if (cfg.is_http()) {
            client = std::make_unique<mcp::MCPClient>(cfg.url, http_);
        } else if (cfg.is_stdio()) {
            client = std::make_unique<mcp::MCPStdioClient>(cfg.command, cfg.args, cfg.env);
        } else {
            return false;
        }

        client->initialize();
        std::string sid = client->session_id();
        if (sid.empty()) {
            return false;
        }

        ServerConnection conn;
        conn.name = cfg.name;
        conn.url = client->display_url();
        conn.client = std::move(client);

        size_t server_index = servers_.size();
        try {
            auto server_tools = conn.client->list_tools();
            for (auto& t : server_tools) {
                std::string original_name = t.name;
                // Namespace colliding tool names so every server stays reachable.
                if (tool_to_server_.count(t.name)) {
                    t.name = cfg.name + "__" + t.name;
                }
                tool_to_server_[t.name] = server_index;
                tool_original_name_[t.name] = original_name;
                conn.tools.push_back(std::move(t));
            }
        } catch (const std::exception& e) {
            std::cout << utils::color("failed to list tools: ", 33) << e.what() << " ";
        }

        mcp_url_ = conn.url;
        servers_.push_back(std::move(conn));
        mcp_available_ = true;
        return true;
    } catch (const std::exception& e) {
        std::cout << utils::color("failed", 31) << " (" << e.what() << ")";
        return false;
    }
}

void ChatApp::disconnect_all() {
    for (auto& s : servers_) {
        if (s.client) s.client->disconnect();
    }
    servers_.clear();
    tool_to_server_.clear();
    tool_original_name_.clear();
    mcp_available_ = false;
}

bool ChatApp::disconnect_server(const std::string& name) {
    auto it = std::find_if(servers_.begin(), servers_.end(),
                           [&](const ServerConnection& s) { return s.name == name; });
    if (it == servers_.end()) {
        return false;
    }

    if (it->client) it->client->disconnect();
    servers_.erase(it);

    // Re-index the remaining tools after the erase.
    tool_to_server_.clear();
    for (size_t i = 0; i < servers_.size(); ++i) {
        for (const auto& t : servers_[i].tools) {
            tool_to_server_[t.name] = i;
        }
    }

    mcp_available_ = !servers_.empty();
    return true;
}

void ChatApp::rebuild_tools(std::vector<mcp::MCPTool>& tools) {
    tools.clear();
    for (const auto& s : servers_) {
        for (const auto& t : s.tools) {
            tools.push_back(t);
        }
    }
}

mcp::IMCPClient* ChatApp::client_for_tool(const std::string& name) {
    auto it = tool_to_server_.find(name);
    if (it == tool_to_server_.end() || it->second >= servers_.size()) {
        return nullptr;
    }
    return servers_[it->second].client.get();
}

void ChatApp::show_mcp_status() {
    if (!servers_.empty()) {
        std::cout << utils::color("MCP Status: ", 32)
                  << utils::color(std::to_string(servers_.size()) + " server(s) connected", 32) << "\n";
        for (const auto& s : servers_) {
            std::cout << "  - " << utils::color(s.name, 36) << ": " << s.url
                      << " (" << s.tools.size() << " tools)\n";
        }
    } else {
        std::cout << utils::color("MCP Status: ", 33) << utils::color("Disconnected", 33) << "\n";
        if (!mcp_url_.empty()) {
            std::cout << "  Last URL: " << mcp_url_ << "\n";
        }
        if (!mcp_configs_.empty()) {
            std::cout << "  Available servers:\n";
            for (const auto& cfg : mcp_configs_) {
                std::cout << "    - " << utils::color(cfg.name, 36) << ": " << cfg.display_url() << "\n";
            }
        }
    }
}

bool ChatApp::handle_command(const std::string& input, json& messages,
                             std::vector<mcp::MCPTool>& tools,
                             llm::LLMClient& llm) {
    if (input == "/quit" || input == "/exit") {
        std::cout << "Bye.\n";
        return false;
    }
    if (input == "/help") {
        print_help();
        return true;
    }
    if (input == "/clear") {
        messages = llm::LLMClient::json::array();
        std::cout << "Chat history cleared.\n";
        return true;
    }
    if (input == "/mcp" || input == "/mcp status") {
        show_mcp_status();
        return true;
    }
    if (input == "/mcp connect" || input.rfind("/mcp connect ", 0) == 0) {
        std::string only_name = input.size() > 12 ? utils::trim(input.substr(12)) : "";
        std::cout << "Attempting MCP connection...\n";

        auto try_connect = [this](const mcp::MCPServerConfig& cfg) -> bool {
            std::cout << "  " << cfg.name << ": " << cfg.display_url() << " ... ";
            std::cout.flush();
            if (!connect_server(cfg)) {
                std::cout << "\n";
                return false;
            }
            std::cout << utils::color("ok", 32)
                      << " (" << servers_.back().tools.size() << " tools)\n";
            return true;
        };

        bool any = false;
        if (!mcp_configs_.empty()) {
            bool found_cfg = false;
            for (const auto& cfg : mcp_configs_) {
                if (!cfg.is_enabled()) continue;
                if (!only_name.empty() && cfg.name != only_name) continue;
                found_cfg = true;
                if (try_connect(cfg)) any = true;
            }
            if (!only_name.empty() && !found_cfg) {
                std::cout << utils::color("No MCP server named '" + only_name + "' in config.\n", 33);
            }
        } else if (!mcp_url_.empty()) {
            mcp::MCPServerConfig cfg;
            cfg.name = "mcp-url";
            cfg.url = mcp_url_;
            any = try_connect(cfg);
        } else {
            std::cout << utils::color("No MCP server configured. Create mcp.json in the exe directory or working directory.\n", 33);
        }

        mcp_available_ = !servers_.empty();
        rebuild_tools(tools);
        std::cout << "MCP tools (" << tools.size() << "): ";
        for (size_t i = 0; i < tools.size(); ++i) {
            if (i > 0) std::cout << ", ";
            std::cout << utils::color(tools[i].name, 36);
        }
        std::cout << "\n";
        (void)any;
        return true;
    }
    if (input == "/mcp disconnect" || input.rfind("/mcp disconnect ", 0) == 0) {
        std::string only_name = input.size() > 15 ? utils::trim(input.substr(15)) : "";
        if (only_name.empty()) {
            disconnect_all();
            tools.clear();
            std::cout << utils::color("MCP disconnected.\n", 33);
        } else if (disconnect_server(only_name)) {
            rebuild_tools(tools);
            std::cout << utils::color("Disconnected MCP server: ", 33)
                      << utils::color(only_name, 36) << "\n";
        } else {
            std::cout << utils::color("No connected MCP server named '" + only_name + "'.\n", 33);
            if (!servers_.empty()) {
                std::cout << "  Connected: ";
                for (size_t i = 0; i < servers_.size(); ++i) {
                    if (i > 0) std::cout << ", ";
                    std::cout << servers_[i].name;
                }
                std::cout << "\n";
            }
        }
        return true;
    }
    if (input == "/tools") {
        if (tools.empty()) {
            std::cout << "No MCP tools available.\n";
        } else {
            std::cout << "MCP tools (" << tools.size() << "): ";
            for (size_t i = 0; i < tools.size(); ++i) {
                if (i > 0) std::cout << ", ";
                std::cout << utils::color(tools[i].name, 36);
            }
            std::cout << "\n";
        }
        return true;
    }
    if (input == "/files") {
        list_files();
        return true;
    }
    if (input == "/clearfiles") {
        clear_files();
        return true;
    }
    if (input.substr(0, 6) == "/read ") {
        std::string path = utils::trim(input.substr(6));
        if (path.empty()) {
            std::cout << utils::color("Usage: ", 33) << "/read <file_path>\n";
        } else {
            add_file(path);
        }
        return true;
    }
    if (input.substr(0, 8) == "/remove ") {
        std::string path = utils::trim(input.substr(8));
        if (path.empty()) {
            std::cout << utils::color("Usage: ", 33) << "/remove <file_path>\n";
        } else {
            remove_file(path);
        }
        return true;
    }
    if (input == "/models") {
        auto models = llm.fetch_models_with_status();
        if (models.empty()) {
            std::cout << utils::color("No models found.\n", 33);
            return true;
        }
        std::cout << utils::color("Router Models:\n", 90);
        for (size_t i = 0; i < models.size(); ++i) {
            std::cout << "  " << utils::color(std::to_string(i + 1), 33) << ". " << models[i].id;
            if (models[i].status == "loaded") {
                std::cout << utils::color(" (loaded", 32) << utils::color(" ✓)", 32);
                if (models[i].id == selected_model_) {
                    std::cout << utils::color(" ← current", 36);
                }
            } else if (models[i].status == "loading") {
                std::cout << utils::color(" (loading...)", 33);
            } else {
                std::cout << utils::color(" (unloaded)", 90);
            }
            if (models[i].max_context > 0) {
                std::cout << utils::color(" [ctx: " + std::to_string(models[i].max_context) + "]", 32);
            }
            std::cout << "\n";
        }
        std::cout << "  " << utils::color(std::to_string(models.size() + 1), 31) << ". "
                  << utils::color("Unload all models", 31) << "\n";
        std::cout << utils::color("Select [1-" + std::to_string(models.size() + 1)
                                  + "]: ", 36);
        std::cout.flush();

        std::string line;
        std::getline(std::cin, line);
        if (!line.empty()) {
            try {
                int idx = std::stoi(line);
                if (idx >= 1 && idx <= static_cast<int>(models.size())) {
                    selected_model_ = models[idx - 1].id;
                    if (models[idx - 1].max_context > 0) {
                        max_context_ = models[idx - 1].max_context;
                    }
                    std::cout << utils::color("Switched to: ", 32) << selected_model_
                              << utils::color(", context: ", 90) << max_context_ << "\n";
                } else if (idx == static_cast<int>(models.size() + 1)) {
                    for (const auto& m : models) {
                        if (m.status == "loaded") {
                            if (llm.unload_model(m.id)) {
                                std::cout << utils::color("Unloaded: ", 33) << m.id << "\n";
                            } else {
                                std::cout << utils::color("Failed: ", 31) << m.id << "\n";
                            }
                        }
                    }
                    selected_model_.clear();
                }
            } catch (...) {}
        }
        return true;
    }
    return true;
}

void ChatApp::run() {
    signal(SIGINT, signal_handler);
    signal(SIGTERM, signal_handler);

    completion::setup();

    print_logo();
    std::cout << "\n";

    llm::LLMClient llm(llm_url_, http_);
    llm.set_abort_check([&]() { return !g_running; });

    {
        auto info = llm.fetch_model_info();
        if (info.max_context > 0) {
            max_context_ = info.max_context;
        }
        std::cout << utils::color("Server: ", 90) << llm_url_ << "\n";

        auto models = llm.fetch_models_with_status();
        if (models.empty()) {
            selected_model_ = "default";
            std::cout << utils::color("Model: ", 90) << info.name
                      << utils::color(", context: ", 90) << max_context_ << "\n";
        } else {
            std::cout << utils::color("Models:\n", 90);
            for (size_t i = 0; i < models.size(); ++i) {
                std::cout << "  " << utils::color(std::to_string(i + 1), 33)
                          << ". " << models[i].id;
                if (models[i].status == "loaded") {
                    std::cout << utils::color(" (loaded", 32) << utils::color(" ✓)", 32);
                    if (models[i].id == info.name) {
                        std::cout << utils::color(" ← current", 36);
                    }
                } else if (models[i].status == "loading") {
                    std::cout << utils::color(" (loading...)", 33);
                } else {
                    std::cout << utils::color(" (unloaded)", 90);
                }
                int ctx = models[i].max_context > 0 ? models[i].max_context : max_context_;
                if (ctx > 0) {
                    std::cout << utils::color(" [ctx: " + std::to_string(ctx) + "]", 32);
                }
                std::cout << "\n";
            }
            std::cout << utils::color("Select model [1-" + std::to_string(models.size()) + "]: ", 36);
            std::cout.flush();

            std::string input;
            std::getline(std::cin, input);
            if (!input.empty()) {
                try {
                    int idx = std::stoi(input);
                    if (idx >= 1 && idx <= static_cast<int>(models.size())) {
                        selected_model_ = models[idx - 1].id;
                    }
                } catch (...) {}
            }

            if (selected_model_.empty()) {
                selected_model_ = models[0].id;
            }

            for (const auto& m : models) {
                if (m.id == selected_model_) {
                    if (m.max_context > 0) {
                        max_context_ = m.max_context;
                    }
                    break;
                }
            }
            std::cout << utils::color("Using: ", 32) << selected_model_
                      << utils::color(", context: ", 90) << max_context_ << "\n";
        }
    }

    std::vector<mcp::MCPTool> tools;

    if (!mcp_configs_.empty()) {
        for (const auto& cfg : mcp_configs_) {
            if (!cfg.is_enabled()) continue;
            std::cout << "Connecting to MCP: " << utils::color(cfg.name, 36) << " ... ";
            std::cout.flush();
            if (connect_server(cfg)) {
                std::cout << utils::color("ok", 32)
                          << " (" << servers_.back().tools.size() << " tools)\n";
            } else {
                std::cout << "\n";
            }
        }
        if (servers_.empty()) {
            std::cout << utils::color("Continuing without MCP tools. Use /mcp to reconnect.\n", 33);
        }
    } else if (!mcp_url_.empty()) {
        std::cout << "Connecting to MCP: " << mcp_url_ << " ... ";
        std::cout.flush();
        mcp::MCPServerConfig cfg;
        cfg.name = "mcp-url";
        cfg.url = mcp_url_;
        if (connect_server(cfg)) {
            std::cout << utils::color("ok", 32) << "\n";
        } else {
            std::cout << "\n" << utils::color("Continuing without MCP tools. Use /mcp to reconnect.\n", 33);
        }
    } else {
        std::cout << utils::color("No MCP server configured. Create mcp.json in the exe directory or working directory.\n", 90);
    }

    if (!servers_.empty()) {
        rebuild_tools(tools);
        std::cout << "MCP tools (" << tools.size() << "): ";
        for (size_t i = 0; i < tools.size(); ++i) {
            if (i > 0) std::cout << ", ";
            std::cout << utils::color(tools[i].name, 36);
        }
        std::cout << "\n";
    } else if (!mcp_configs_.empty()) {
        std::cout << utils::color("Available MCP servers (use /mcp to connect):\n", 90);
        for (const auto& cfg : mcp_configs_) {
            std::cout << "  - " << utils::color(cfg.name, 36) << ": " << cfg.display_url() << "\n";
        }
    }

    std::cout << utils::color(std::string(utils::get_terminal_width(), '-'), 90) << "\n";
    print_help();
    std::cout << "\n";

    llm::LLMClient::json messages = llm::LLMClient::json::array();
    llm::LLMClient::json openai_tools = llm::LLMClient::json::array();

    auto build_openai_tools = [&]() {
        openai_tools = llm::LLMClient::json::array();
        for (const auto& t : tools) {
            llm::LLMClient::json ot = {
                {"type", "function"},
                {"function", {
                    {"name", t.name},
                    {"description", t.description},
                    {"parameters", t.input_schema}
                }}
            };
            openai_tools.push_back(std::move(ot));
        }
    };
    build_openai_tools();

    while (g_running) {
        char* line = readline(utils::rl_prompt(utils::color(utils::bold(">> "), 32)).c_str());
        if (!line) {
            std::cout << "\n";
            break;
        }

        std::string input(line);
        std::free(line);

        if (input.empty()) continue;
        add_history(input.c_str());

        if (input[0] == '/') {
            bool handled = handle_command(input, messages, tools, llm);
            if (handled) continue;
            break;
        }

        messages.push_back(build_user_message(input));

        build_openai_tools();

        bool tool_loop = true;
        int tool_call_count = 0;
        const int max_tool_calls = 20;

        while (tool_loop && g_running && tool_call_count < max_tool_calls) {
            std::string full_content;
            bool stream_started = false;
            bool is_reasoning = false;
            std::atomic<bool> thinking_done{false};
            std::thread thinking_thread;

            try {
                thinking_thread = std::thread([&]() {
                    const char spinner[] = "|/-\\";
                    int i = 0;
                    while (!thinking_done && g_running) {
                        {
                            std::lock_guard<std::mutex> lock(g_print_mutex);
                            std::cout << "\r" << utils::color(std::string(" ") + spinner[i % 4] + " Thinking...", 90) << std::flush;
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(80));
                        i++;
                    }
                });

                auto result = llm.chat_stream(messages,
                    [&](const std::string& token, bool reasoning) {
                        if (!stream_started) {
                            stream_started = true;
                            thinking_done = true;
                            thinking_thread.join();
                            std::lock_guard<std::mutex> lock(g_print_mutex);
                            std::cout << "\r" << std::string(utils::get_terminal_width(), ' ') << "\r";
                            std::cout << utils::color(std::string(utils::get_terminal_width(), '-'), 90) << "\n";
                            std::cout.flush();

                            if (reasoning) {
                                is_reasoning = true;
                                std::cout << utils::color("── Thinking ──", 90) << "\n";
                                std::cout.flush();
                            } else {
                                std::cout << utils::color(utils::bold("Response: "), 36);
                                std::cout.flush();
                            }
                        }

                        if (reasoning && !is_reasoning) {
                            is_reasoning = true;
                            std::cout << "\n" << utils::color("── Thinking ──", 90) << "\n";
                            std::cout.flush();
                        } else if (!reasoning && is_reasoning) {
                            is_reasoning = false;
                            std::cout << "\n" << utils::color("── Response ──", 90) << "\n";
                            std::cout.flush();
                        }

                        if (reasoning) {
                            std::lock_guard<std::mutex> lock(g_print_mutex);
                            std::cout << utils::color(token, 90) << std::flush;
                        } else {
                            std::cout << token << std::flush;
                            full_content += token;
                        }
                    },
                    openai_tools,
                    selected_model_);

                if (!stream_started) {
                    thinking_done = true;
                    if (thinking_thread.joinable()) thinking_thread.join();
                    std::lock_guard<std::mutex> lock(g_print_mutex);
                    std::cout << "\r" << std::string(utils::get_terminal_width(), ' ') << "\r" << std::flush;
                }

                if (stream_started) {
                    std::cout << "\n";
                    std::cout << utils::color(std::string(utils::get_terminal_width(), '-'), 90) << "\n";
                }

                result.content = full_content;

                if (result.content.empty() && result.tool_calls.empty()) {
                    std::cout << utils::color("[Model returned empty response]", 33) << "\n";
                    break;
                }

                print_stats(result);

                if (!result.tool_calls.empty()) {
                    llm::LLMClient::json assistant_msg = {
                        {"role", "assistant"},
                        {"content", full_content.empty() ? llm::LLMClient::json() : llm::LLMClient::json(full_content)}
                    };
                    assistant_msg["tool_calls"] = result.tool_calls;
                    messages.push_back(assistant_msg);

                    for (const auto& tc : result.tool_calls) {
                        tool_call_count++;

                        auto& func = tc["function"];
                        std::string tool_name = func["name"];
                        llm::LLMClient::json tool_args = llm::LLMClient::json::parse(func["arguments"].get<std::string>());
                        std::string tool_call_id = tc["id"];

                        std::cout << utils::color("  ⚡ Tool call: ", 33)
                                  << utils::color(utils::bold(tool_name), 33) << "(";
                        bool first = true;
                        for (auto& [key, val] : tool_args.items()) {
                            if (!first) std::cout << ", ";
                            std::cout << key << "=" << val.dump();
                            first = false;
                        }
                        std::cout << ")\n";
                        std::cout.flush();

                        llm::LLMClient::json mcp_result;
                        try {
                            auto* tool_client = client_for_tool(tool_name);
                            if (!tool_client) {
                                throw std::runtime_error("no MCP server provides tool '" + tool_name + "'");
                            }
                            std::string actual_name = tool_name;
                            auto name_it = tool_original_name_.find(tool_name);
                            if (name_it != tool_original_name_.end()) {
                                actual_name = name_it->second;
                            }
                            mcp_result = tool_client->call_tool(actual_name, tool_args);
                        } catch (const std::exception& e) {
                            mcp_result = {
                                {"result", {
                                    {"content", llm::LLMClient::json::array({{{"type", "text"}, {"text", std::string("Error: ") + e.what()}}})}
                                }}
                            };
                        }

                        std::string tool_result_str;
                        if (mcp_result.contains("result") &&
                            mcp_result["result"].contains("content")) {
                            for (const auto& c : mcp_result["result"]["content"]) {
                                if (c.value("type", "") == "text") {
                                    if (!tool_result_str.empty()) tool_result_str += "\n";
                                    tool_result_str += c.value("text", "");
                                }
                            }
                        } else {
                            tool_result_str = mcp_result.dump(2);
                        }

                        std::cout << utils::color("  ← Result: ", 32)
                                  << tool_result_str << "\n\n";
                        std::cout.flush();

                        messages.push_back({
                            {"role", "tool"},
                            {"content", tool_result_str},
                            {"tool_call_id", tool_call_id}
                        });
                    }
                } else {
                    messages.push_back({{"role", "assistant"}, {"content", result.content}});
                    tool_loop = false;
                }

            } catch (const std::exception& e) {
                thinking_done = true;
                if (thinking_thread.joinable()) thinking_thread.join();
                std::lock_guard<std::mutex> lock(g_print_mutex);
                std::cout << "\r" << std::string(utils::get_terminal_width(), ' ') << "\r" << std::flush;
                std::cout << utils::color(utils::bold("ERROR: "), 31) << e.what() << "\n";
                break;
            }
        }

        if (tool_call_count >= max_tool_calls) {
            std::cout << utils::color("Maximum tool call count reached.", 33) << "\n";
        }
    }
}

void ChatApp::print_logo() {
    std::cout << R"(██╗     ██╗     ███╗   ███╗       ██████╗██╗  ██╗ █████╗ ████████╗ )" "\n";
    std::cout << R"(██║     ██║     ████╗ ████║      ██╔════╝██║  ██║██╔══██╗╚══██╔══╝ )" "\n";
    std::cout << R"(██║     ██║     ██╔████╔██║█████╗██║     ███████║███████║   ██║    )" "\n";
    std::cout << R"(██║     ██║     ██║╚██╔╝██║╚════╝██║     ██╔══██║██╔══██║   ██║    )" "\n";
    std::cout << R"(███████╗███████╗██║ ╚═╝ ██║      ╚██████╗██║  ██║██║  ██║   ██║    )" "\n";
    std::cout << R"(╚══════╝╚══════╝╚═╝     ╚═╝       ╚═════╝╚═╝  ╚═╝╚═╝  ╚═╝   ╚═╝    )" "\n";
}

void ChatApp::print_help() {
    std::cout << "Commands:\n";
    std::cout << "  " << utils::color("/quit", 33) << " or " << utils::color("/exit", 33) << " — Exit\n";
    std::cout << "  " << utils::color("/help", 33) << " — Show this help\n";
    std::cout << "  " << utils::color("/tools", 33) << " — List MCP tools\n";
    std::cout << "  " << utils::color("/mcp", 33) << " — MCP status / connect / disconnect\n";
    std::cout << "  " << utils::color("/clear", 33) << " — Clear chat history\n";
    std::cout << "  " << utils::color("/read <path>", 33) << " — Add file to context (text, image, pdf)\n";
    std::cout << "  " << utils::color("/files", 33) << " — List attached files\n";
    std::cout << "  " << utils::color("/remove <path>", 33) << " — Remove attached file\n";
    std::cout << "  " << utils::color("/clearfiles", 33) << " — Remove all attached files\n";
    std::cout << "  " << utils::color("/models", 33) << " — List / switch / unload models\n";
    std::cout << utils::color(std::string(utils::get_terminal_width(), '-'), 90) << "\n";
}

void ChatApp::print_stats(const llm::LLMClient::ChatResult& r) {
    std::ostringstream line;
    line << utils::color(" ─ ", 90);

    if (r.usage.completion_tokens > 0) {
        int total = r.usage.total_tokens > 0 ? r.usage.total_tokens : r.usage.completion_tokens;
        line << r.usage.prompt_tokens << " → " << r.usage.completion_tokens
             << " tokens - ";
        double ts = r.tokens_per_second > 0.0
            ? r.tokens_per_second
            : (r.duration_ms > 0 ? (r.usage.completion_tokens * 1000.0 / r.duration_ms) : 0.0);
        line << std::fixed << std::setprecision(1) << ts << " t/s - ";
        if (max_context_ > 0) {
            line << "%" << (total * 100 / max_context_)
                 << " context (" << total << "/" << max_context_ << ") - ";
        }
    }
    line << r.duration_ms << "ms";

    if (!r.model_name.empty()) {
        line << " - ";
        int cols = utils::get_terminal_width();
        std::string raw = line.str();
        size_t visible = 0;
        bool in_escape = false;
        for (char c : raw) {
            if (c == '\033') { in_escape = true; continue; }
            if (in_escape) { if (c == 'm') in_escape = false; continue; }
            visible++;
        }
        int pad = (cols > static_cast<int>(visible) + 2) ? cols - visible - r.model_name.size() - 1 : 2;
        for (int i = 0; i < pad; ++i) line << " ";
        line << r.model_name;
    }

    std::cout << line.str() << "\n";
}

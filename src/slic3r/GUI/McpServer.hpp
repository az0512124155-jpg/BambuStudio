#pragma once

#include <atomic>
#include <memory>
#include <string>
#include <thread>

namespace Slic3r {
namespace GUI {

/**
 * Embedded local HTTP/JSON-RPC server inside Bambu Studio for MCP integration.
 * Listens on 127.0.0.1:<port> (default 18765 or BAMBU_MCP_PORT) and dispatches
 * operations safely onto the wxWidgets main thread.
 */
class McpServer
{
public:
    static McpServer& instance();

    void start(int port = 18765);
    void stop();
    bool is_running() const { return m_running.load(); }
    int  port() const { return m_port; }

private:
    McpServer() = default;
    ~McpServer();

    McpServer(const McpServer&) = delete;
    McpServer& operator=(const McpServer&) = delete;

    void run_loop();

    std::atomic<bool>        m_running{false};
    int                      m_port{18765};
    std::unique_ptr<std::thread> m_thread;
};

} // namespace GUI
} // namespace Slic3r

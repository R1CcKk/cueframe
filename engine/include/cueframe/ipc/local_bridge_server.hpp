#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace cueframe::ipc {

struct ClientCommandMessage {
  std::string type; // "load_slide", "set_freeze", "set_auto_advance", "set_language", "set_blackout", "select_audio_device", "calibrate_noise_floor", "manual_focus", "manual_reset", "calibrate_target"
  std::string slide_id;
  std::string target_id;
  std::string device_uid;
  std::string language;
  bool frozen{false};
  bool enabled{true};
};

struct HttpPostRequest {
  std::string path;      // e.g. "/api/import", "/api/detect-pdf", "/api/save-deck"
  std::string query;     // raw query string after '?'
  std::string filename;  // optional X-Cueframe-Filename header
  std::vector<std::uint8_t> body;
};

struct HttpPostResponse {
  std::string status{"200 OK"};
  std::string content_type{"application/json; charset=utf-8"};
  std::string body{"{}"};
};

struct BridgeServerConfig {
  std::string bind_host{"127.0.0.1"};
  std::uint16_t port{9070U}; // Use 0 for OS-assigned ephemeral port in tests
  std::filesystem::path ui_root_dir;
  std::filesystem::path deck_root_dir;
};

// Zero-dependency non-blocking POSIX loopback server (127.0.0.1 only) serving:
//   1) Confined UI files (GET /, /src/...) & confined deck assets (GET /deck-asset/...)
//   2) Authenticated RFC 6455 WebSocket endpoint (GET /ws) enforcing Origin check and
//      constant-time 256-bit CSPRNG token authentication before exchanging events.
//   3) Authenticated POST /api/* endpoints enforcing Origin + constant-time X-Cueframe-Token.
// Designed to be polled on Thread 2 (poll_once) so zero mutexes are needed with Matcher/FSM.
class LocalBridgeServer {
public:
  using CommandCallback = std::function<void(const ClientCommandMessage&)>;
  using ClientAuthenticatedCallback = std::function<void(int client_id)>;
  using HttpPostCallback = std::function<HttpPostResponse(const HttpPostRequest&)>;

  explicit LocalBridgeServer(BridgeServerConfig config);
  ~LocalBridgeServer();

  LocalBridgeServer(const LocalBridgeServer&) = delete;
  LocalBridgeServer& operator=(const LocalBridgeServer&) = delete;

  // Binds strictly to 127.0.0.1 and starts listening. Returns empty string on success.
  [[nodiscard]] std::string start();
  void stop() noexcept;

  // Non-blocking I/O tick (timeout_ms = 0 in hot loop). Accepts clients, serves HTTP assets,
  // completes WebSocket handshakes, verifies auth tokens, and dispatches client commands.
  void poll_once(int timeout_ms = 0);

  // Sends a raw UTF-8 JSON payload to a specific authenticated client or all authenticated clients.
  void send_to_client(int client_id, std::string_view json_payload);
  void broadcast_json(std::string_view json_payload);

  void set_on_command(CommandCallback cb);
  void set_on_client_authenticated(ClientAuthenticatedCallback cb);
  void set_on_http_post(HttpPostCallback cb);

  [[nodiscard]] std::uint16_t bound_port() const noexcept;
  [[nodiscard]] const std::string& session_token() const noexcept;
  [[nodiscard]] std::string launch_url() const;
  [[nodiscard]] std::size_t authenticated_client_count() const noexcept;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// JSON escaping helper for building compact, valid UTF-8 JSON messages without external bloat.
[[nodiscard]] std::string json_escape(std::string_view raw);

} // namespace cueframe::ipc

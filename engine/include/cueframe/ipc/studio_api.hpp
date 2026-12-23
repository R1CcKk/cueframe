#pragma once

#include "cueframe/deck/deck_loader.hpp"
#include "cueframe/ipc/local_bridge_server.hpp"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <string>

namespace cueframe::ipc {

struct StudioApiContext {
  deck::Deck& deck;
  std::string& raw_deck_json;
  std::filesystem::path& deck_file_path;
  std::size_t& slide_idx;
  std::function<void(std::size_t)> activate_slide;
  std::function<void(int, bool)> send_full_sync;
  std::function<void()> on_deck_changed{};
};

// Authenticated POST /api/* dispatcher for Studio EDIT & Project Hub endpoints
// (/api/projects*, /api/detect-pdf, /api/import, /api/sync-deck, /api/save-deck).
[[nodiscard]] HttpPostResponse handle_studio_api_post(const HttpPostRequest& req,
                                                      StudioApiContext& ctx);

} // namespace cueframe::ipc

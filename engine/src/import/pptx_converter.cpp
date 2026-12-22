#include "cueframe/import/pptx_converter.hpp"

#include <chrono>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

extern char** environ;

namespace cueframe::import {

namespace {

struct SpawnResult {
  bool launched{false};
  int exit_code{-1};
  bool timed_out{false};
};

// Spawns a process directly via posix_spawn (zero shell parsing) with a hard wall-clock timeout.
SpawnResult run_process_with_timeout(const std::string& exe_path,
                                     const std::vector<std::string>& args, int timeout_sec) {
  std::vector<char*> argv;
  argv.reserve(args.size() + 2U);
  std::string exe_copy = exe_path;
  argv.push_back(exe_copy.data());
  std::vector<std::string> arg_copies = args;
  for (std::string& a : arg_copies) {
    argv.push_back(a.data());
  }
  argv.push_back(nullptr);

  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
  posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
  posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);

  pid_t pid = -1;
  const int rc = posix_spawn(&pid, exe_path.c_str(), &actions, nullptr, argv.data(), environ);
  posix_spawn_file_actions_destroy(&actions);
  if (rc != 0 || pid <= 0) {
    return {.launched = false, .exit_code = -1, .timed_out = false};
  }

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_sec);
  int status = 0;
  while (true) {
    const pid_t w = waitpid(pid, &status, WNOHANG);
    if (w == pid) {
      const int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
      return {.launched = true, .exit_code = code, .timed_out = false};
    }
    if (w < 0) {
      return {.launched = true, .exit_code = -1, .timed_out = false};
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      (void)kill(pid, SIGTERM);
      std::this_thread::sleep_for(std::chrono::milliseconds(150));
      (void)kill(pid, SIGKILL);
      (void)waitpid(pid, &status, 0);
      return {.launched = true, .exit_code = -1, .timed_out = true};
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
}

std::string find_soffice_binary() {
  const std::vector<std::string> candidates = {
      "/Applications/LibreOffice.app/Contents/MacOS/soffice",
      "/opt/homebrew/bin/soffice",
      "/usr/local/bin/soffice",
      "/usr/bin/soffice",
  };
  std::error_code ec;
  for (const auto& p : candidates) {
    if (std::filesystem::exists(p, ec)) {
      return p;
    }
  }
  return {};
}

} // namespace

PptxConversionResult convert_pptx_to_pdf_native(const std::filesystem::path& pptx_abs_path,
                                                const std::filesystem::path& pdf_out_abs_path) {
  std::error_code ec;
  if (!std::filesystem::exists(pptx_abs_path, ec)) {
    return {.ok = false, .renderer = {}, .error = "PPTX file not found on disk"};
  }

  const std::filesystem::path out_dir = pdf_out_abs_path.parent_path();
  std::filesystem::create_directories(out_dir, ec);
  std::filesystem::remove(pdf_out_abs_path, ec);

#ifdef __APPLE__
  // 1. Priority 1 on macOS: Apple Keynote (uses native macOS CoreText fonts like Georgia &
  // Helvetica Neue without LibreOffice's FrankRuhlHofshi font-substitution glyph bugs).
  if (std::filesystem::exists("/Applications/Keynote.app", ec) &&
      std::filesystem::exists("/usr/bin/osascript", ec)) {
    const std::vector<std::string> args = {
        "-e", "on run argv",
        "-e", "set inFile to POSIX file (item 1 of argv)",
        "-e", "set outFile to POSIX file (item 2 of argv)",
        "-e", "tell application \"Keynote\"",
        "-e", "set doc to open inFile",
        "-e", "export doc to outFile as PDF with properties {PDF image quality:Best}",
        "-e", "close doc saving no",
        "-e", "end tell",
        "-e", "end run",
        pptx_abs_path.string(),
        pdf_out_abs_path.string(),
    };
    const auto r = run_process_with_timeout("/usr/bin/osascript", args, 45);
    if (r.launched && r.exit_code == 0 && std::filesystem::exists(pdf_out_abs_path, ec) &&
        std::filesystem::file_size(pdf_out_abs_path, ec) > 0U) {
      return {.ok = true, .renderer = "Keynote", .error = {}};
    }
  }

  // 2. Priority 2 on macOS: Microsoft PowerPoint for Mac (100% Office font & layout fidelity).
  if (std::filesystem::exists("/Applications/Microsoft PowerPoint.app", ec) &&
      std::filesystem::exists("/usr/bin/osascript", ec)) {
    const std::vector<std::string> args = {
        "-e", "on run argv",
        "-e", "set inPath to item 1 of argv",
        "-e", "set outPath to item 2 of argv",
        "-e", "tell application \"Microsoft PowerPoint\"",
        "-e", "open POSIX file inPath",
        "-e", "save active presentation in outPath as save as PDF",
        "-e", "close active presentation saving no",
        "-e", "end tell",
        "-e", "end run",
        pptx_abs_path.string(),
        pdf_out_abs_path.string(),
    };
    const auto r = run_process_with_timeout("/usr/bin/osascript", args, 45);
    if (r.launched && r.exit_code == 0 && std::filesystem::exists(pdf_out_abs_path, ec) &&
        std::filesystem::file_size(pdf_out_abs_path, ec) > 0U) {
      return {.ok = true, .renderer = "PowerPoint", .error = {}};
    }
  }
#endif

  // 3. Fallback: LibreOffice headless (cross-platform & works if Automation permission is denied).
  if (const std::string soffice = find_soffice_binary(); !soffice.empty()) {
    const auto r = run_process_with_timeout(
        soffice,
        {"--headless", "--convert-to", "pdf", "--outdir", out_dir.string(), pptx_abs_path.string()},
        35);
    const std::filesystem::path expected =
        out_dir / (pptx_abs_path.stem().string() + ".pdf");
    if (r.launched && r.exit_code == 0 && std::filesystem::exists(expected, ec) &&
        std::filesystem::file_size(expected, ec) > 0U) {
      if (expected != pdf_out_abs_path) {
        std::filesystem::rename(expected, pdf_out_abs_path, ec);
      }
      return {.ok = true, .renderer = "LibreOffice", .error = {}};
    }
  }

  return {
      .ok = false,
      .renderer = {},
      .error = "Unable to render original PPTX graphics automatically. Grant Keynote automation "
               "permission in macOS System Settings -> Privacy -> Automation, export your slides "
               "as PDF from PowerPoint, or install LibreOffice (brew install --cask libreoffice).",
  };
}

} // namespace cueframe::import

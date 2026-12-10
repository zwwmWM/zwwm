#pragma once

#include <vw/app.hpp>

#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

class Loop;

// A fixed pool of vw surfaces that portal dialogs take turns drawing into;
// each dialog builds its own window.
class Dialogs {
 public:
  using Build = std::function<void(vw::Ui&)>;

  explicit Dialogs(Loop& loop) : loop_(loop) {}
  void install(vw::App& app, std::size_t slots = 6);
  std::uint64_t show(Build build);
  // Deferred: the dialog may be closing from one of its own handlers.
  void close(std::uint64_t id);

 private:
  struct Entry {
    std::uint64_t id = 0;
    Build build;
  };
  void place();

  Loop& loop_;
  std::vector<std::optional<Entry>> slots_;
  std::deque<Entry> waiting_;
  std::uint64_t next_ = 1;
};

std::string file_uri(const std::filesystem::path& path);
// A private temporary file in $XDG_RUNTIME_DIR; empty on failure.
std::filesystem::path write_temporary(std::string_view bytes, std::string_view extension);

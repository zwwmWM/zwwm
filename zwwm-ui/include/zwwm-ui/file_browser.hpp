#pragma once

#include "zwwm-ui/controls.hpp"

#include <vw/ui.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace zwui {

struct FileFilter {
  std::string name;
  std::vector<std::string> globs;
  std::vector<std::string> mime_types;
};

struct FileRequest {
  enum class Mode { open, save, save_files };
  Mode mode = Mode::open;
  std::string title;
  std::string accept_label;
  bool multiple = false;
  bool directory = false;
  std::filesystem::path folder;
  // Save: the suggested name, or an existing file to replace.
  std::string name;
  std::filesystem::path file;
  std::vector<FileFilter> filters;
  std::optional<std::size_t> filter;
  std::vector<Choice> choices;
  // SaveFiles: the names written into the chosen folder.
  std::vector<std::string> files;
};

struct FileResult {
  std::vector<std::filesystem::path> paths;
  std::optional<std::size_t> filter;
  std::vector<Choice> choices;
};

// A file dialog drawn as its own window.
class FileBrowser {
 public:
  using Done = std::function<void(std::optional<FileResult>)>;

  FileBrowser(FileRequest request, Done done);

  bool finished() const { return finished_; }
  void cancel() { finish(std::nullopt); }
  void build(vw::Ui& ui);

 private:
  struct Entry {
    std::string name;
    bool directory = false;
    std::uintmax_t size = 0;
  };

  void navigate(const std::filesystem::path& folder);
  void reload();
  bool visible(const Entry& entry) const;
  void activate(std::size_t index);
  void click(std::size_t index, bool ctrl);
  void accept();
  void submit_location(const std::string& text);
  void finish(std::optional<FileResult> result);
  FileResult result(std::vector<std::filesystem::path> paths) const;
  vw::Widget build_row(vw::Ui& ui, std::size_t index, float width);

  FileRequest request_;
  Done done_;
  bool finished_ = false;
  std::uint64_t serial_ = 0;
  std::filesystem::path folder_;
  std::vector<Entry> entries_;
  std::set<std::size_t> selected_;
  std::string name_;
  std::string error_;
  std::optional<std::filesystem::path> confirm_;
  bool show_hidden_ = false;
  std::optional<std::size_t> last_click_;
  std::chrono::steady_clock::time_point last_click_time_{};
};

}  // namespace zwui

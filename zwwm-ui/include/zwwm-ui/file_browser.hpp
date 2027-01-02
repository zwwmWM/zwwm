#pragma once

#include "zwwm-ui/controls.hpp"
#include "zwwm-ui/file_scan.hpp"
#include "zwwm-ui/file_types.hpp"

#include <vw/ui.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace zwui {

struct FileRequest {
  enum class Mode { open, save, save_files };
  Mode mode = Mode::open;
  std::string title;
  std::string accept_label = {};
  bool multiple = false;
  bool directory = false;
  std::filesystem::path folder = {};
  // Save: the suggested name, or an existing file to replace.
  std::string name = {};
  std::filesystem::path file = {};
  std::vector<FileFilter> filters = {};
  std::optional<std::size_t> filter = {};
  std::vector<Choice> choices = {};
  // SaveFiles: the names written into the chosen folder.
  std::vector<std::string> files = {};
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
  // Runs a task on the UI thread; called from other threads.
  using Post = std::function<void(std::function<void()>)>;

  FileBrowser(FileRequest request, Post post, Done done);
  FileBrowser(const FileBrowser&) = delete;
  FileBrowser& operator=(const FileBrowser&) = delete;

  bool finished() const { return finished_; }
  void cancel() { finish(std::nullopt); }
  void build(vw::Ui& ui);

 private:
  void navigate(const std::filesystem::path& folder);
  void reload();
  void refresh();
  void reset_fields();
  void search(const std::string& text);
  void submit_search();
  void activate(std::size_t index);
  void click(std::size_t index, bool ctrl);
  void accept();
  void submit_location(const std::string& text);
  void finish(std::optional<FileResult> result);
  FileResult result(std::vector<std::filesystem::path> paths) const;
  vw::Widget build_row(vw::Ui& ui, std::size_t index, float width);

  FileRequest request_;
  Post post_;
  Done done_;
  bool finished_ = false;
  std::uint64_t serial_ = 0;
  std::filesystem::path folder_;
  std::string query_;
  std::vector<FileEntry> entries_;
  bool scanning_ = false;
  // entries_ still answer the previous query.
  bool stale_ = false;
  std::set<std::size_t> selected_;
  std::string name_;
  std::string error_;
  std::optional<std::filesystem::path> confirm_;
  bool show_hidden_ = false;
  std::optional<std::size_t> last_click_;
  std::chrono::steady_clock::time_point last_click_time_{};
  std::optional<std::size_t> reveal_;
  std::shared_ptr<FileBrowser*> self_;
  std::unique_ptr<FileScan> scan_;
};

}  // namespace zwui

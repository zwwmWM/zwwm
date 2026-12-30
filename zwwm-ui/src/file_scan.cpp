#include "zwwm-ui/file_scan.hpp"

#include "zwwm-ui/fuzzy.hpp"

#include <algorithm>
#include <deque>
#include <exception>
#include <system_error>
#include <utility>

namespace zwui {
namespace fs = std::filesystem;
namespace {

constexpr std::size_t most_results = 500;
constexpr std::chrono::milliseconds publish_interval(100);

struct Folder {
  fs::path path;
  std::string relative;
  int depth = 0;
};

bool kernel_files(const fs::path& path) { return path == "/proc" || path == "/sys" || path == "/dev"; }

}  // namespace

FileScan::FileScan(ScanRequest request, std::function<void()> notify)
    : request_(std::move(request)), notify_(std::move(notify)), thread_([this] { run(); }) {}

FileScan::~FileScan() {
  stop_ = true;
  thread_.join();
}

void FileScan::wait(std::chrono::milliseconds most) {
  std::unique_lock lock(mutex_);
  done_.wait_for(lock, most, [this] { return finished_; });
}

std::optional<ScanResult> FileScan::take() {
  std::lock_guard lock(mutex_);
  return std::exchange(latest_, std::nullopt);
}

void FileScan::run() {
  std::string error;
  try {
    walk();
  } catch (const std::exception& failure) {
    error = failure.what();
  }
  if (!stop_) publish(true, std::move(error));
}

void FileScan::walk() {
  const FuzzyQuery query(request_.query);
  searching_ = !query.empty();
  std::optional<FileTypeFilter> filter;
  if (request_.filter && !request_.folders_only) filter.emplace(*request_.filter);

  auto published = std::chrono::steady_clock::now();
  std::deque<Folder> folders;
  folders.push_back({.path = request_.folder});
  // Breadth first, so nearby files turn up before deep ones.
  while (!folders.empty()) {
    const Folder folder = std::move(folders.front());
    folders.pop_front();
    std::error_code error;
    fs::directory_iterator it(folder.path, fs::directory_options::skip_permission_denied, error);
    if (error && folder.depth == 0) throw std::system_error(error);
    if (error) continue;
    for (; it != fs::directory_iterator(); it.increment(error)) {
      if (stop_) return;
      if (const auto now = std::chrono::steady_clock::now(); now - published >= publish_interval) {
        if (!found_.empty()) publish(false);
        published = now;
      }
      std::string name = it->path().filename().string();
      if (!request_.hidden && name.starts_with('.')) continue;
      std::error_code status;
      const bool directory = it->is_directory(status);
      const std::string relative = folder.relative.empty() ? name : folder.relative + "/" + name;
      if (searching_ && directory && !it->is_symlink(status) && !kernel_files(it->path()))
        folders.push_back({.path = it->path(), .relative = relative, .depth = folder.depth + 1});
      if (request_.folders_only && !directory) continue;

      const std::optional<int> score = query.score(name, relative);
      if (!score || (found_.size() >= most_results && searching_ && *score < worst_score_)) continue;
      if (!directory && filter && !filter->accepts(it->path())) continue;
      std::uintmax_t size = directory ? 0 : it->file_size(status);
      if (status) size = 0;
      std::string key = ascii_lower(name);
      found_.push_back({.entry = {.path = it->path(), .name = std::move(name), .location = folder.relative,
                                  .directory = directory, .size = size},
                        .key = std::move(key), .score = *score, .depth = folder.depth});
      if (searching_ && found_.size() >= 2 * most_results) sort();
    }
  }
}

void FileScan::sort() {
  std::ranges::sort(found_, [this](const Found& a, const Found& b) {
    if (searching_) {
      if (a.score != b.score) return a.score > b.score;
      if (a.depth != b.depth) return a.depth < b.depth;
      if (a.key.size() != b.key.size()) return a.key.size() < b.key.size();
    } else if (a.entry.directory != b.entry.directory) {
      return a.entry.directory;
    }
    if (a.key != b.key) return a.key < b.key;
    return a.entry.path < b.entry.path;
  });
  if (!searching_ || found_.size() < most_results) return;
  found_.resize(most_results);
  worst_score_ = found_.back().score;
}

void FileScan::publish(bool finished, std::string error) {
  sort();
  ScanResult result{.error = std::move(error), .finished = finished};
  result.entries.reserve(found_.size());
  for (const Found& found : found_) result.entries.push_back(found.entry);
  {
    std::lock_guard lock(mutex_);
    latest_ = std::move(result);
    finished_ = finished;
  }
  done_.notify_all();
  notify_();
}

}  // namespace zwui

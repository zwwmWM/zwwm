#pragma once

#include "zwwm-ui/file_types.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace zwui {

struct FileEntry {
  std::filesystem::path path;
  std::string name;
  // The containing folder, relative to the one searched.
  std::string location = {};
  bool directory = false;
  std::uintmax_t size = 0;
};

struct ScanRequest {
  std::filesystem::path folder;
  // Empty lists the folder; anything else searches it and its subfolders.
  std::string query = {};
  std::optional<FileFilter> filter = {};
  bool hidden = false;
  bool folders_only = false;
};

struct ScanResult {
  std::vector<FileEntry> entries = {};
  std::string error = {};
  bool finished = false;
};

// Lists or searches a folder on its own thread; destroying it cancels the scan.
class FileScan {
 public:
  // `notify` runs on the scan's thread whenever take() has something.
  FileScan(ScanRequest request, std::function<void()> notify);
  ~FileScan();
  FileScan(const FileScan&) = delete;
  FileScan& operator=(const FileScan&) = delete;

  void wait(std::chrono::milliseconds most);
  // Everything found so far, sorted; nullopt when nothing changed since the last call.
  std::optional<ScanResult> take();

 private:
  struct Found {
    FileEntry entry;
    std::string key;
    int score = 0;
    int depth = 0;
  };

  void run();
  void walk();
  void sort();
  void publish(bool finished, std::string error = {});

  const ScanRequest request_;
  const std::function<void()> notify_;
  std::atomic<bool> stop_ = false;
  std::vector<Found> found_;
  bool searching_ = false;
  int worst_score_ = 0;

  std::mutex mutex_;
  std::condition_variable done_;
  std::optional<ScanResult> latest_;
  bool finished_ = false;

  // Last: it uses everything above.
  std::thread thread_;
};

}  // namespace zwui

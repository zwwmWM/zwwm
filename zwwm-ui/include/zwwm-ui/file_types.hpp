#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace zwui {

struct FileFilter {
  std::string name;
  std::vector<std::string> globs;
  std::vector<std::string> mime_types;
};

std::string ascii_lower(std::string text);

// Matches files by their contents, through the shared-mime-info database.
class FileTypeFilter {
 public:
  explicit FileTypeFilter(const FileFilter& filter);

  // Reads the start of the file, so keep it off the UI thread.
  bool accepts(const std::filesystem::path& file) const;

 private:
  struct Pattern {
    std::string glob;
    std::vector<std::string> types;
  };

  std::vector<Pattern> patterns_;
  std::vector<std::string> mime_types_;
  bool everything_ = false;
};

}  // namespace zwui

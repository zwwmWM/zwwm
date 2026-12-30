#include "zwwm-ui/file_types.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <fcntl.h>
#include <fnmatch.h>
#include <fstream>
#include <iterator>
#include <optional>
#include <span>
#include <string_view>
#include <system_error>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace zwui {
namespace fs = std::filesystem;
namespace {

constexpr std::string_view unknown_type = "application/octet-stream";
constexpr std::string_view text_type = "text/plain";
constexpr std::size_t most_read = 32768;

struct FileType {
  std::string name;
  // Recognised by content, not guessed from the name.
  bool certain = false;
};

struct Glob {
  std::string type;
  std::string pattern;
  int weight = 50;
  bool case_sensitive = false;
};

struct MagicRule {
  std::uint32_t indent = 0;
  std::uint32_t offset = 0;
  std::uint32_t range = 1;
  std::string value;
  std::string mask;
};

struct Magic {
  std::string type;
  int priority = 50;
  std::vector<MagicRule> rules;
};

std::string read_all(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

std::vector<fs::path> mime_directories() {
  std::vector<fs::path> result;
  const auto add = [&result](const fs::path& data) {
    const fs::path directory = data / "mime";
    if (std::ranges::find(result, directory) == result.end()) result.push_back(directory);
  };
  const char* home = std::getenv("HOME");
  if (const char* data = std::getenv("XDG_DATA_HOME"); data != nullptr && *data != '\0') add(data);
  else if (home != nullptr && *home != '\0') add(fs::path(home) / ".local/share");
  const char* value = std::getenv("XDG_DATA_DIRS");
  std::string_view rest = value != nullptr && *value != '\0' ? value : "/usr/local/share:/usr/share";
  while (!rest.empty()) {
    const std::size_t colon = rest.find(':');
    if (colon != 0) add(rest.substr(0, colon));
    rest = colon == std::string_view::npos ? std::string_view{} : rest.substr(colon + 1);
  }
  return result;
}

template <typename Handler>
void each_line(const fs::path& path, Handler handler) {
  std::ifstream input(path);
  for (std::string line; std::getline(input, line);)
    if (!line.empty() && line.front() != '#') handler(std::string_view(line));
}

bool read_number(std::string_view data, std::size_t& at, std::uint32_t& value) {
  const char* begin = data.data() + at;
  const auto [end, error] = std::from_chars(begin, data.data() + data.size(), value);
  if (error != std::errc{}) return false;
  at += static_cast<std::size_t>(end - begin);
  return true;
}

void swap_words(std::string& bytes, std::size_t word) {
  if (std::endian::native != std::endian::little || word < 2) return;
  for (std::size_t at = 0; at + word <= bytes.size(); at += word)
    std::ranges::reverse(std::span(bytes).subspan(at, word));
}

// [indent]>offset=<u16 length><value>[&mask][~word size][+range]\n
std::optional<MagicRule> read_rule(std::string_view data, std::size_t& at) {
  MagicRule rule;
  if (data[at] != '>' && !read_number(data, at, rule.indent)) return std::nullopt;
  if (at >= data.size() || data[at++] != '>' || !read_number(data, at, rule.offset)) return std::nullopt;
  if (at + 3 > data.size() || data[at] != '=') return std::nullopt;
  const std::size_t length = static_cast<std::size_t>(static_cast<unsigned char>(data[at + 1])) << 8U |
                             static_cast<unsigned char>(data[at + 2]);
  at += 3;
  if (length == 0 || length > data.size() - at) return std::nullopt;
  rule.value = data.substr(at, length);
  at += length;
  std::uint32_t word = 1;
  while (at < data.size()) {
    switch (data[at++]) {
      case '\n':
        swap_words(rule.value, word);
        swap_words(rule.mask, word);
        return rule;
      case '&':
        if (length > data.size() - at) return std::nullopt;
        rule.mask = data.substr(at, length);
        at += length;
        break;
      case '~':
        if (!read_number(data, at, word)) return std::nullopt;
        break;
      case '+':
        if (!read_number(data, at, rule.range)) return std::nullopt;
        break;
      default: return std::nullopt;
    }
  }
  return std::nullopt;
}

bool rule_matches(const MagicRule& rule, std::string_view data) {
  if (rule.offset >= data.size()) return false;
  const std::string_view window =
      data.substr(rule.offset, static_cast<std::size_t>(rule.range) + rule.value.size() - 1);
  if (rule.mask.empty()) return window.find(rule.value) != std::string_view::npos;
  for (std::size_t start = 0; start + rule.value.size() <= window.size(); ++start) {
    std::size_t index = 0;
    while (index < rule.value.size() && ((window[start + index] ^ rule.value[index]) & rule.mask[index]) == 0) ++index;
    if (index == rule.value.size()) return true;
  }
  return false;
}

// Siblings are alternatives; a rule with deeper rules below it also needs one of those.
bool rules_match(const std::vector<MagicRule>& rules, std::size_t begin, std::size_t end, std::string_view data) {
  while (begin < end) {
    std::size_t next = begin + 1;
    while (next < end && rules[next].indent > rules[begin].indent) ++next;
    if (rule_matches(rules[begin], data) && (next == begin + 1 || rules_match(rules, begin + 1, next, data)))
      return true;
    begin = next;
  }
  return false;
}

bool looks_like_text(std::string_view data) {
  return std::ranges::none_of(data.substr(0, 512), [](unsigned char c) {
    return (c < 0x20 && (c < '\b' || c > '\r') && c != 0x1b) || c == 0x7f;
  });
}

// One container for audio and video: its magic often can't tell which is inside.
bool mp4_family(std::string_view type) {
  constexpr std::array<std::string_view, 7> types{"audio/mp4", "audio/x-m4b", "video/mp4", "video/x-m4v",
                                                  "video/quicktime", "video/3gpp", "video/3gpp2"};
  return std::ranges::find(types, type) != types.end();
}

std::optional<std::string> read_head(const fs::path& path, std::size_t size) {
  std::error_code error;
  // Opening a FIFO or a device can block or have side effects.
  if (!fs::is_regular_file(path, error)) return std::nullopt;
  const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
  if (fd < 0) return std::nullopt;
  std::string head(size, '\0');
  std::size_t done = 0;
  ssize_t count = 0;
  while (done < size && (count = read(fd, head.data() + done, size - done)) > 0)
    done += static_cast<std::size_t>(count);
  close(fd);
  if (count < 0) return std::nullopt;
  head.resize(done);
  return head;
}

class MimeDatabase {
 public:
  static const MimeDatabase& get() {
    static const MimeDatabase database;
    return database;
  }

  bool loaded() const { return !suffixes_.empty(); }
  bool known(const std::string& type) const { return type.ends_with("/*") || known_.contains(type); }

  std::string canonical(const std::string& type) const {
    const auto found = aliases_.find(type);
    return found == aliases_.end() ? type : found->second;
  }

  bool is_a(std::string_view type, std::string_view wanted, int depth = 0) const {
    if (type == wanted || wanted == unknown_type) return true;
    if (wanted.ends_with("/*") && type.starts_with(wanted.substr(0, wanted.size() - 1))) return true;
    if (wanted == text_type && type.starts_with("text/")) return true;
    const auto parents = parents_.find(std::string(type));
    if (parents == parents_.end() || depth == 8) return false;
    return std::ranges::any_of(parents->second,
                               [&](const std::string& parent) { return is_a(parent, wanted, depth + 1); });
  }

  // The types a "*.ext" glob stands for; none when the glob is anything else.
  std::vector<std::string> types_of_glob(std::string_view glob) const {
    std::vector<std::string> types;
    if (!glob.starts_with("*.")) return types;
    const auto found = suffixes_.find(std::string(glob.substr(1)));
    if (found == suffixes_.end()) return types;
    for (const Glob& known : found->second) types.push_back(known.type);
    return types;
  }

  FileType type_of(const fs::path& path) const {
    const std::vector<std::string> named = types_of_name(path.filename().string());
    const auto by_name = [&named](std::string_view fallback) {
      return FileType{.name = named.empty() ? std::string(fallback) : named.front()};
    };
    const std::optional<std::string> head = read_head(path, extent_);
    if (!head) return by_name(unknown_type);
    if (head->empty()) return by_name("application/x-zerosize");

    std::vector<std::string_view> matches;
    for (const Magic& magic : magic_)
      if (rules_match(magic.rules, 0, magic.rules.size(), *head)) matches.push_back(magic.type);
    for (const std::string& name : named) {
      for (const std::string_view match : matches) {
        if (is_a(match, name)) return {.name = std::string(match), .certain = true};
        if (is_a(name, match) || (is_a(name, text_type) && is_a(match, text_type)) ||
            (mp4_family(name) && mp4_family(match)))
          return {.name = name, .certain = true};
      }
    }
    if (!matches.empty()) return {.name = std::string(matches.front()), .certain = true};

    const bool text = looks_like_text(*head);
    for (const std::string& name : named) {
      const bool text_name = is_a(name, text_type);
      if (text_name == text || (!text_name && !sniffable_.contains(name))) return {.name = name};
    }
    return {.name = std::string(text ? text_type : unknown_type)};
  }

 private:
  MimeDatabase() {
    std::unordered_set<std::string> sections;
    for (const fs::path& directory : mime_directories()) {
      each_line(directory / "globs2", [this](std::string_view line) { add_glob(line); });
      each_line(directory / "aliases", [this](std::string_view line) {
        if (const std::size_t space = line.find(' '); space != std::string_view::npos)
          aliases_.try_emplace(std::string(line.substr(0, space)), line.substr(space + 1));
      });
      each_line(directory / "subclasses", [this](std::string_view line) {
        const std::size_t space = line.find(' ');
        if (space == std::string_view::npos) return;
        const std::string type(line.substr(0, space));
        const std::string parent(line.substr(space + 1));
        known_.insert(type);
        known_.insert(parent);
        std::vector<std::string>& parents = parents_[type];
        if (std::ranges::find(parents, parent) == parents.end()) parents.push_back(parent);
      });
      add_magic(read_all(directory / "magic"), sections);
    }
    std::ranges::stable_sort(magic_, std::ranges::greater{}, &Magic::priority);
  }

  // weight:type:glob[:flags]
  void add_glob(std::string_view line) {
    const std::size_t first = line.find(':');
    const std::size_t second = first == std::string_view::npos ? first : line.find(':', first + 1);
    if (second == std::string_view::npos) return;
    std::string_view pattern = line.substr(second + 1);
    std::string_view flags;
    if (const std::size_t third = pattern.find(':'); third != std::string_view::npos) {
      flags = pattern.substr(third + 1);
      pattern = pattern.substr(0, third);
    }
    if (pattern.empty() || pattern == "__NOGLOBS__") return;
    Glob glob{.type = std::string(line.substr(first + 1, second - first - 1)), .pattern = std::string(pattern),
              .case_sensitive = flags.contains("cs")};
    std::from_chars(line.data(), line.data() + first, glob.weight);
    if (!glob.case_sensitive) glob.pattern = ascii_lower(std::move(glob.pattern));
    known_.insert(glob.type);
    constexpr std::string_view special = "*?[";
    std::vector<Glob>* target = &patterns_;
    if (pattern.find_first_of(special) == std::string_view::npos) target = &names_[glob.pattern];
    else if (pattern.starts_with("*.") && pattern.find_first_of(special, 1) == std::string_view::npos)
      target = &suffixes_[glob.pattern.substr(1)];
    if (std::ranges::none_of(*target, [&glob](const Glob& other) {
          return other.type == glob.type && other.pattern == glob.pattern;
        }))
      target->push_back(std::move(glob));
  }

  void add_magic(std::string_view data, std::unordered_set<std::string>& sections) {
    constexpr std::string_view header("MIME-Magic\0\n", 12);
    if (!data.starts_with(header)) return;
    std::size_t at = header.size();
    while (at < data.size() && data[at] == '[') {
      const std::size_t begin = at++;
      std::uint32_t priority = 0;
      if (!read_number(data, at, priority) || at >= data.size() || data[at++] != ':') return;
      const std::size_t end = data.find("]\n", at);
      if (end == std::string_view::npos) return;
      Magic magic{.type = std::string(data.substr(at, end - at)), .priority = static_cast<int>(priority)};
      at = end + 2;
      while (at < data.size() && data[at] != '[') {
        std::optional<MagicRule> rule = read_rule(data, at);
        if (!rule) return;
        extent_ = std::max(extent_, std::min(most_read, static_cast<std::size_t>(rule->offset) + rule->range +
                                                            rule->value.size()));
        magic.rules.push_back(std::move(*rule));
      }
      // Profiles and the system often carry the same sections.
      if (!sections.emplace(data.substr(begin, at - begin)).second) continue;
      known_.insert(magic.type);
      sniffable_.insert(magic.type);
      magic_.push_back(std::move(magic));
    }
  }

  // The best globs for a name: highest weight, then longest pattern.
  std::vector<std::string> types_of_name(const std::string& name) const {
    std::vector<std::string> types;
    int weight = -1;
    std::size_t length = 0;
    const auto consider = [&](const Glob& glob) {
      const std::pair rank{glob.weight, glob.pattern.size()};
      if (rank < std::pair{weight, length}) return;
      if (rank > std::pair{weight, length}) types.clear();
      weight = glob.weight;
      length = glob.pattern.size();
      if (std::ranges::find(types, glob.type) == types.end()) types.push_back(glob.type);
    };
    const auto look_up = [&](const std::unordered_map<std::string, std::vector<Glob>>& globs, const std::string& key,
                             bool case_sensitive) {
      const auto found = globs.find(key);
      if (found == globs.end()) return;
      for (const Glob& glob : found->second)
        if (glob.case_sensitive == case_sensitive) consider(glob);
    };
    const std::string lowered = ascii_lower(name);
    for (const bool case_sensitive : {true, false}) {
      const std::string& text = case_sensitive ? name : lowered;
      look_up(names_, text, case_sensitive);
      for (std::size_t dot = text.find('.'); dot != std::string::npos; dot = text.find('.', dot + 1))
        look_up(suffixes_, text.substr(dot), case_sensitive);
      for (const Glob& glob : patterns_)
        if (glob.case_sensitive == case_sensitive && fnmatch(glob.pattern.c_str(), text.c_str(), 0) == 0)
          consider(glob);
    }
    return types;
  }

  std::unordered_map<std::string, std::vector<Glob>> suffixes_;
  std::unordered_map<std::string, std::vector<Glob>> names_;
  std::vector<Glob> patterns_;
  std::unordered_map<std::string, std::string> aliases_;
  std::unordered_map<std::string, std::vector<std::string>> parents_;
  std::unordered_set<std::string> known_;
  std::unordered_set<std::string> sniffable_;
  std::vector<Magic> magic_;
  std::size_t extent_ = 512;
};

// Extensions for common MIME filters, for systems without shared-mime-info.
std::vector<std::string> mime_globs(std::string_view type) {
  static constexpr std::array<std::pair<std::string_view, std::string_view>, 24> table{{
      {"image/png", "*.png"}, {"image/jpeg", "*.jpg *.jpeg"}, {"image/gif", "*.gif"}, {"image/webp", "*.webp"},
      {"image/svg+xml", "*.svg"}, {"image/bmp", "*.bmp"}, {"image/tiff", "*.tif *.tiff"},
      {"image/*", "*.png *.jpg *.jpeg *.gif *.webp *.svg *.bmp *.tif *.tiff *.avif *.heic"},
      {"text/plain", "*.txt *.text *.log *.md"}, {"text/html", "*.html *.htm"}, {"text/csv", "*.csv"},
      {"text/*", "*.txt *.md *.csv *.html *.htm *.log *.xml *.json"},
      {"application/pdf", "*.pdf"}, {"application/zip", "*.zip"}, {"application/json", "*.json"},
      {"application/x-tar", "*.tar"}, {"application/gzip", "*.gz *.tgz"},
      {"audio/*", "*.mp3 *.ogg *.oga *.opus *.flac *.wav *.m4a"}, {"audio/mpeg", "*.mp3"},
      {"video/*", "*.mp4 *.mkv *.webm *.mov *.avi"}, {"video/mp4", "*.mp4"}, {"video/webm", "*.webm"},
      {"application/vnd.oasis.opendocument.text", "*.odt"},
      {"application/vnd.openxmlformats-officedocument.wordprocessingml.document", "*.docx"},
  }};
  for (const auto& [mime, globs] : table) {
    if (mime != type) continue;
    std::vector<std::string> result;
    std::string_view rest = globs;
    while (!rest.empty()) {
      const std::size_t space = rest.find(' ');
      result.emplace_back(rest.substr(0, space));
      rest = space == std::string_view::npos ? std::string_view{} : rest.substr(space + 1);
    }
    return result;
  }
  return {"*"};
}

// Applications spell case-insensitive globs as "*.[pP][nN][gG]".
std::string plain_glob(const std::string& glob) {
  const std::string text = ascii_lower(glob);
  std::string result;
  for (std::size_t at = 0; at < text.size(); ++at) {
    if (text[at] == '[' && at + 3 < text.size() && text[at + 1] == text[at + 2] && text[at + 3] == ']') {
      result += text[at + 1];
      at += 3;
    } else {
      result += text[at];
    }
  }
  return result;
}

}  // namespace

std::string ascii_lower(std::string text) {
  std::ranges::transform(text, text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return text;
}

FileTypeFilter::FileTypeFilter(const FileFilter& filter)
    : everything_(filter.globs.empty() && filter.mime_types.empty()) {
  const MimeDatabase& database = MimeDatabase::get();
  for (const std::string& glob : filter.globs) {
    std::string plain = plain_glob(glob);
    std::vector<std::string> types = database.types_of_glob(plain);
    patterns_.push_back({.glob = std::move(plain), .types = std::move(types)});
  }
  for (const std::string& mime : filter.mime_types) {
    const std::string type = ascii_lower(mime);
    if (!database.loaded()) {
      for (std::string& glob : mime_globs(type)) patterns_.push_back({.glob = std::move(glob)});
      continue;
    }
    mime_types_.push_back(database.canonical(type));
    if (type == "*/*" || type == unknown_type || !database.known(mime_types_.back())) everything_ = true;
  }
}

bool FileTypeFilter::accepts(const fs::path& file) const {
  if (everything_) return true;
  const std::string name = ascii_lower(file.filename().string());
  const auto named = [&name](const Pattern& pattern) { return fnmatch(pattern.glob.c_str(), name.c_str(), 0) == 0; };
  bool typed = !mime_types_.empty();
  for (const Pattern& pattern : patterns_) {
    if (!pattern.types.empty()) typed = true;
    else if (named(pattern)) return true;
  }
  if (!typed) return false;

  const MimeDatabase& database = MimeDatabase::get();
  const FileType type = database.type_of(file);
  if (std::ranges::any_of(mime_types_, [&](const std::string& wanted) { return database.is_a(type.name, wanted); }))
    return true;
  // Plain text and unknown data are too broad to pull in files with other names.
  const bool specific = type.name != text_type && type.name != unknown_type;
  return std::ranges::any_of(patterns_, [&](const Pattern& pattern) {
    if (specific && std::ranges::find(pattern.types, type.name) != pattern.types.end()) return true;
    if (!named(pattern)) return false;
    return !type.certain || std::ranges::any_of(pattern.types, [&](const std::string& wanted) {
      return database.is_a(type.name, wanted);
    });
  });
}

}  // namespace zwui

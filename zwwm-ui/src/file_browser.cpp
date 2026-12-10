#include "zwwm-ui/file_browser.hpp"

#include "zwwm-ui/pixels.hpp"
#include "zwwm-ui/theme.hpp"

#include <vw/host.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fnmatch.h>
#include <iterator>
#include <system_error>
#include <utility>

namespace zwui {
namespace fs = std::filesystem;
namespace {

std::uint64_t next_serial = 1;

fs::path home_directory() {
  const char* home = std::getenv("HOME");
  return home != nullptr && *home != '\0' ? fs::path(home) : fs::path("/");
}

fs::path expand(const std::string& text, const fs::path& base) {
  if (text == "~") return home_directory();
  if (text.starts_with("~/")) return home_directory() / text.substr(2);
  const fs::path path(text);
  return path.is_absolute() ? path : base / path;
}

std::string lower(std::string text) {
  std::ranges::transform(text, text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return text;
}

// Extensions for common MIME filters; other types let everything through.
std::vector<std::string> mime_globs(const std::string& type) {
  static const std::array<std::pair<std::string_view, std::string_view>, 24> table{{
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

std::string human_size(std::uintmax_t bytes) {
  constexpr std::array<const char*, 5> units{"B", "KB", "MB", "GB", "TB"};
  double value = static_cast<double>(bytes);
  std::size_t unit = 0;
  while (value >= 1024.0 && unit + 1 < units.size()) { value /= 1024.0; ++unit; }
  char text[32];
  std::snprintf(text, sizeof(text), unit == 0 ? "%.0f %s" : "%.1f %s", value, units[unit]);
  return text;
}

struct Place {
  std::string label;
  std::string icon;
  fs::path path;
};

std::vector<Place> places() {
  const fs::path home = home_directory();
  std::vector<Place> result{{"Home", "user-home", home}};
  const fs::path pictures = pictures_directory();
  const std::array<Place, 6> folders{{{"Desktop", "user-desktop", home / "Desktop"},
                                      {"Documents", "folder-documents", home / "Documents"},
                                      {"Downloads", "folder-download", home / "Downloads"},
                                      {"Pictures", "folder-pictures", pictures},
                                      {"Music", "folder-music", home / "Music"},
                                      {"Videos", "folder-videos", home / "Videos"}}};
  std::error_code error;
  for (const Place& place : folders)
    if (fs::is_directory(place.path, error)) result.push_back(place);
  result.push_back({"File System", "drive-harddisk", "/"});
  return result;
}

}  // namespace

FileBrowser::FileBrowser(FileRequest request, Done done)
    : request_(std::move(request)), done_(std::move(done)), serial_(next_serial++) {
  if (request_.filter && *request_.filter >= request_.filters.size()) request_.filter.reset();
  if (!request_.filter && !request_.filters.empty()) request_.filter = 0;
  name_ = request_.name;
  fs::path start = request_.folder;
  if (!request_.file.empty()) {
    if (start.empty()) start = request_.file.parent_path();
    if (name_.empty()) name_ = request_.file.filename().string();
  }
  std::error_code error;
  if (start.empty() || !fs::is_directory(start, error)) start = home_directory();
  navigate(start);
}

void FileBrowser::navigate(const fs::path& folder) {
  std::error_code error;
  const fs::path canonical = fs::weakly_canonical(folder, error);
  folder_ = error ? folder : canonical;
  selected_.clear();
  last_click_.reset();
  confirm_.reset();
  vw::reset_text_field("location-" + std::to_string(serial_));
  vw::set_scroll_offset("files-" + std::to_string(serial_), 0.0F);
  reload();
}

bool FileBrowser::visible(const Entry& entry) const {
  if (!show_hidden_ && entry.name.starts_with('.')) return false;
  if (entry.directory) return true;
  if (request_.directory || request_.mode == FileRequest::Mode::save_files) return false;
  if (!request_.filter) return true;
  const FileFilter& filter = request_.filters[*request_.filter];
  std::vector<std::string> globs = filter.globs;
  for (const std::string& mime : filter.mime_types) std::ranges::copy(mime_globs(mime), std::back_inserter(globs));
  if (globs.empty()) return true;
  const std::string name = lower(entry.name);
  return std::ranges::any_of(globs, [&](const std::string& glob) {
    return fnmatch(lower(glob).c_str(), name.c_str(), 0) == 0;
  });
}

void FileBrowser::reload() {
  entries_.clear();
  error_.clear();
  std::error_code error;
  fs::directory_iterator it(folder_, fs::directory_options::skip_permission_denied, error);
  if (error) {
    error_ = error.message();
    return;
  }
  for (; it != fs::directory_iterator(); it.increment(error)) {
    if (error) break;
    std::error_code status;
    Entry entry{.name = it->path().filename().string(), .directory = it->is_directory(status)};
    if (!entry.directory) entry.size = it->file_size(status);
    if (visible(entry)) entries_.push_back(std::move(entry));
  }
  std::ranges::sort(entries_, [](const Entry& a, const Entry& b) {
    if (a.directory != b.directory) return a.directory;
    return lower(a.name) < lower(b.name);
  });
}

FileResult FileBrowser::result(std::vector<fs::path> paths) const {
  return FileResult{.paths = std::move(paths), .filter = request_.filter, .choices = request_.choices};
}

void FileBrowser::finish(std::optional<FileResult> outcome) {
  if (finished_) return;
  finished_ = true;
  Done done = std::move(done_);
  if (done) done(std::move(outcome));
}

void FileBrowser::activate(std::size_t index) {
  if (index >= entries_.size()) return;
  const Entry entry = entries_[index];
  if (entry.directory) {
    navigate(folder_ / entry.name);
    return;
  }
  if (request_.mode == FileRequest::Mode::open) {
    finish(result({folder_ / entry.name}));
    return;
  }
  name_ = entry.name;
  vw::reset_text_field("name-" + std::to_string(serial_));
  accept();
}

void FileBrowser::click(std::size_t index, bool ctrl) {
  const auto now = std::chrono::steady_clock::now();
  if (last_click_ == index && now - last_click_time_ < std::chrono::milliseconds(400)) {
    last_click_.reset();
    activate(index);
    return;
  }
  last_click_ = index;
  last_click_time_ = now;
  confirm_.reset();
  if (ctrl && request_.multiple && request_.mode == FileRequest::Mode::open) {
    if (!selected_.erase(index)) selected_.insert(index);
  } else {
    selected_ = {index};
  }
  if (request_.mode == FileRequest::Mode::save && index < entries_.size() && !entries_[index].directory) {
    name_ = entries_[index].name;
    vw::reset_text_field("name-" + std::to_string(serial_));
  }
}

void FileBrowser::accept() {
  std::error_code error;
  switch (request_.mode) {
    case FileRequest::Mode::open: {
      if (request_.directory) {
        if (selected_.size() == 1 && entries_[*selected_.begin()].directory)
          finish(result({folder_ / entries_[*selected_.begin()].name}));
        else
          finish(result({folder_}));
        return;
      }
      std::vector<fs::path> paths;
      for (const std::size_t index : selected_) {
        if (entries_[index].directory) {
          if (selected_.size() == 1) navigate(folder_ / entries_[index].name);
          return;
        }
        paths.push_back(folder_ / entries_[index].name);
      }
      if (!paths.empty()) finish(result(std::move(paths)));
      return;
    }
    case FileRequest::Mode::save: {
      if (name_.empty() || name_.find('/') != std::string::npos) return;
      const fs::path target = folder_ / name_;
      if (fs::is_directory(target, error)) {
        navigate(target);
        return;
      }
      if (fs::exists(target, error) && confirm_ != target) {
        confirm_ = target;
        return;
      }
      finish(result({target}));
      return;
    }
    case FileRequest::Mode::save_files: {
      fs::path target = folder_;
      if (selected_.size() == 1 && entries_[*selected_.begin()].directory)
        target /= entries_[*selected_.begin()].name;
      std::vector<fs::path> paths;
      for (const std::string& file : request_.files) paths.push_back(target / fs::path(file).filename());
      finish(result(std::move(paths)));
      return;
    }
  }
}

void FileBrowser::submit_location(const std::string& text) {
  if (text.empty()) return;
  const fs::path path = expand(text, folder_);
  std::error_code error;
  if (fs::is_directory(path, error)) {
    navigate(path);
  } else if (request_.mode == FileRequest::Mode::open && !request_.directory && fs::is_regular_file(path, error)) {
    finish(result({path}));
  } else if (request_.mode == FileRequest::Mode::save && fs::is_directory(path.parent_path(), error)) {
    name_ = path.filename().string();
    vw::reset_text_field("name-" + std::to_string(serial_));
    navigate(path.parent_path());
  } else {
    error_ = "No such folder: " + path.string();
  }
}

vw::Widget FileBrowser::build_row(vw::Ui& ui, std::size_t index, float width) {
  const Entry& entry = entries_[index];
  const bool selected = selected_.contains(index);
  const vw::Widget background = ui.rectangle({
      .width = width, .height = 30.0F, .radius = 15.0F,
      .color = selected ? theme().selection : vw::rgba(0x00000000),
      .input = {.on_click = [this, index](const vw::ClickEvent& event) { if (event.left()) click(index, false); },
                .hover = vw::Hover{.color = selected ? theme().selection : theme().raised}}});
  std::string extension = fs::path(entry.name).extension().string();
  if (!extension.empty()) extension.erase(0, 1);
  const vw::Widget glyph = entry.directory ? folder_glyph(ui, 20.0F) : file_glyph(ui, 20.0F, extension);
  const float detail_width = entry.directory ? 0.0F : 90.0F;
  const vw::Widget name = label(ui, {.text = entry.name, .max_width = width - 60.0F - detail_width});
  std::vector<vw::Widget> cells{glyph, name};
  const vw::Widget left = ui.row(cells, {.gap = 10.0F});
  ui.move(left, 10.0F, std::round((30.0F - left.height) / 2.0F));
  std::size_t end = left.end;
  if (!entry.directory) {
    const vw::Widget size = label(ui, {.text = human_size(entry.size), .size = 12.0F, .color = theme().muted});
    ui.move(size, width - size.width - 12.0F, std::round((30.0F - size.height) / 2.0F));
    end = size.end;
  }
  return vw::Widget{.begin = background.begin, .end = end, .width = width, .height = 30.0F};
}

void FileBrowser::build(vw::Ui& ui) {
  if (finished_) return;
  const std::string id = std::to_string(serial_);
  const vw::Size configured = vw::surface_size();
  const float width = std::max(560.0F, configured.width != 0 ? static_cast<float>(configured.width) : 780.0F);
  const float height = std::max(380.0F, configured.height != 0 ? static_cast<float>(configured.height) : 540.0F);
  constexpr float pad = 16.0F;
  const bool save = request_.mode == FileRequest::Mode::save;

  ui.rectangle({.width = width, .height = height, .color = theme().window});

  // Top bar: parent, home, location, hidden files.
  float x = pad;
  const auto place_at = [&](vw::Widget widget, float top) {
    ui.move(widget, x, top);
    x += widget.width + 8.0F;
    return widget;
  };
  place_at(button(ui, {.text = "↑", .min_width = 36.0F, .on_click = [this] {
             if (folder_.has_parent_path() && folder_ != folder_.root_path()) navigate(folder_.parent_path());
           }}), pad);
  const float location_width = width - x - pad - 120.0F;
  place_at(ui.text_field({.id = "location-" + id, .value = folder_.string(), .placeholder = "Type a path",
                          .width = location_width, .height = 34.0F, .radius = 17.0F,
                          .color = theme().panel, .border_color = theme().panel, .focus_color = theme().accent,
                          .text_color = theme().text, .placeholder_color = theme().muted, .font = theme().font,
                          .on_submit = [this](const std::string& text) { submit_location(text); }}),
           pad);
  place_at(button(ui, {.text = show_hidden_ ? "Hide hidden" : "Show hidden", .min_width = 112.0F,
                       .on_click = [this] { show_hidden_ = !show_hidden_; selected_.clear(); reload(); }}),
           pad);

  // Bottom area, built upward from the window's bottom edge.
  float bottom = height - pad;
  {
    std::vector<vw::Widget> actions;
    actions.push_back(button(ui, {.text = "Cancel", .on_click = [this] { cancel(); }}));
    std::string accept_text = request_.accept_label;
    if (accept_text.empty())
      accept_text = save ? "Save" : request_.mode == FileRequest::Mode::save_files || request_.directory ? "Select" : "Open";
    if (confirm_) accept_text = "Replace";
    actions.push_back(button(ui, {.text = accept_text, .primary = true, .on_click = [this] { accept(); }}));
    const vw::Widget row = ui.row(actions, {.gap = 8.0F});
    ui.move(row, width - pad - row.width, bottom - row.height);
    if (!request_.filters.empty() && request_.mode == FileRequest::Mode::open && !request_.directory) {
      const std::string filter_name = request_.filters[request_.filter.value_or(0)].name;
      const vw::Widget filter = button(ui, {.text = filter_name + "  ▾", .min_width = 160.0F, .on_click = [this] {
        request_.filter = (request_.filter.value_or(0) + 1) % request_.filters.size();
        selected_.clear();
        reload();
      }});
      ui.move(filter, pad, bottom - filter.height);
    }
    bottom -= row.height + 12.0F;
  }
  for (auto it = request_.choices.rbegin(); it != request_.choices.rend(); ++it) {
    const vw::Widget widget = choice(ui, *it);
    ui.move(widget, pad, bottom - widget.height);
    bottom -= widget.height + 8.0F;
  }
  if (save) {
    const vw::Widget caption = label(ui, {.text = "Name", .color = theme().muted});
    const vw::Widget field = ui.text_field({.id = "name-" + id, .value = name_, .placeholder = "File name",
                                            .width = width - 2 * pad - caption.width - 12.0F, .height = 34.0F,
                                            .radius = 17.0F, .color = theme().panel, .border_color = theme().panel,
                                            .focus_color = theme().accent, .text_color = theme().text,
                                            .placeholder_color = theme().muted, .font = theme().font,
                                            .autofocus = true,
                                            .on_change = [this](const std::string& text) { name_ = text; confirm_.reset(); },
                                            .on_submit = [this](const std::string& text) { name_ = text; accept(); }});
    ui.move(caption, pad, bottom - 34.0F + (34.0F - caption.height) / 2.0F);
    ui.move(field, pad + caption.width + 12.0F, bottom - 34.0F);
    bottom -= 34.0F + 12.0F;
  }
  std::string status = error_;
  if (confirm_) status = "“" + confirm_->filename().string() + "” already exists. Replace it?";
  if (!status.empty()) {
    const vw::Widget message = label(ui, {.text = status, .color = confirm_ ? theme().text : theme().danger,
                                          .max_width = width - 2 * pad});
    ui.move(message, pad, bottom - message.height);
    bottom -= message.height + 10.0F;
  }

  // Places on the left, entries on the right.
  const float top = pad + 34.0F + 12.0F;
  const float body = std::max(80.0F, bottom - top);
  constexpr float sidebar = 170.0F;
  ui.move(ui.rectangle({.width = sidebar, .height = body, .radius = theme().radius, .color = theme().panel}), pad, top);
  float place_y = top + 8.0F;
  for (const Place& place : places()) {
    const bool current = folder_ == place.path;
    const vw::Widget row_background = ui.rectangle({
        .width = sidebar - 12.0F, .height = 30.0F, .radius = 15.0F,
        .color = current ? theme().selection : vw::rgba(0x00000000),
        .input = {.on_click = [this, path = place.path](const vw::ClickEvent& event) { if (event.left()) navigate(path); },
                  .hover = vw::Hover{.color = current ? theme().selection : theme().raised}}});
    ui.move(row_background, pad + 6.0F, place_y);
    const vw::Widget glyph = place.path == "/" ? monitor_glyph(ui, 18.0F) : folder_glyph(ui, 18.0F);
    const vw::Widget name = label(ui, {.text = place.label, .size = 13.0F, .max_width = sidebar - 50.0F});
    const vw::Widget row = ui.row({glyph, name}, {.gap = 8.0F});
    ui.move(row, pad + 16.0F, place_y + std::round((30.0F - row.height) / 2.0F));
    place_y += 32.0F;
    if (place_y + 30.0F > top + body) break;
  }

  const float list_x = pad + sidebar + 12.0F;
  const float list_width = width - list_x - pad;
  ui.move(ui.rectangle({.width = list_width, .height = body, .radius = theme().radius, .color = theme().panel}), list_x, top);
  if (entries_.empty()) {
    const vw::Widget empty = label(ui, {.text = error_.empty() ? "This folder is empty" : "Cannot open this folder",
                                        .color = theme().muted});
    ui.move(empty, list_x + (list_width - empty.width) / 2.0F, top + (body - empty.height) / 2.0F);
  } else {
    const vw::Widget list = ui.listview({.id = "files-" + id, .width = list_width - 12.0F, .height = body - 12.0F,
                                         .item_height = 30.0F, .gap = 2.0F, .count = entries_.size(),
                                         .render = [this, list_width, &ui](std::size_t index) -> std::optional<vw::Widget> {
                                           return build_row(ui, index, list_width - 12.0F);
                                         }});
    ui.move(list, list_x + 6.0F, top + 6.0F);
  }

  ui.keyboard([this](const vw::KeyEvent& key) {
    if (key.name == "Escape") { cancel(); return true; }
    if (key.alt && key.name == "Up") {
      if (folder_ != folder_.root_path()) navigate(folder_.parent_path());
      return true;
    }
    if (key.ctrl && key.name == "h") { show_hidden_ = !show_hidden_; selected_.clear(); reload(); return true; }
    if ((key.name == "Down" || key.name == "Up") && !entries_.empty()) {
      std::size_t index = selected_.empty() ? 0 : *selected_.begin();
      if (!selected_.empty()) {
        if (key.name == "Down" && index + 1 < entries_.size()) ++index;
        if (key.name == "Up" && index > 0) --index;
      }
      selected_ = {index};
      return true;
    }
    if (key.ctrl && key.name == "Return") { accept(); return true; }
    return false;
  });

  std::string title = request_.title;
  if (title.empty()) title = save ? "Save File" : request_.directory ? "Choose Folder" : "Open File";
  ui.toplevel({.width = width, .height = height, .refresh_interval = 5.0, .title = title,
               .app_id = "xdg-desktop-portal-zwwm", .on_close = [this] { cancel(); }});
}

}  // namespace zwui

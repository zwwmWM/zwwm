#include "file_chooser_portal.hpp"

#include "dialogs.hpp"
#include "loop.hpp"

#include <utility>

namespace {

int version_four(sd_bus*, const char*, const char*, const char*, sd_bus_message* reply, void*, sd_bus_error*) {
  return sd_bus_message_append(reply, "u", 4U);
}

const sd_bus_vtable file_chooser_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("OpenFile", "osssa{sv}", "ua{sv}", FileChooserPortal::open_file_method, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SaveFile", "osssa{sv}", "ua{sv}", FileChooserPortal::save_file_method, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SaveFiles", "osssa{sv}", "ua{sv}", FileChooserPortal::save_files_method, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_PROPERTY("version", "u", version_four, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_VTABLE_END,
};

// One (sa(us)) filter, with the message inside the struct's container.
bool read_filter_body(sd_bus_message* message, zwui::FileFilter& filter) {
  const char* name = nullptr;
  if (sd_bus_message_read(message, "s", &name) < 0) return false;
  filter.name = name == nullptr ? "" : name;
  if (sd_bus_message_enter_container(message, 'a', "(us)") < 0) return false;
  std::uint32_t type = 0;
  const char* pattern = nullptr;
  int r = 0;
  while ((r = sd_bus_message_read(message, "(us)", &type, &pattern)) > 0) {
    if (type == 0) filter.globs.emplace_back(pattern);
    else if (type == 1) filter.mime_types.emplace_back(pattern);
  }
  return r >= 0 && sd_bus_message_exit_container(message) >= 0;
}

bool read_filters(sd_bus_message* message, std::string_view contents, std::vector<zwui::FileFilter>& filters) {
  if (contents != "a(sa(us))" || sd_bus_message_enter_container(message, 'a', "(sa(us))") < 0) return false;
  int r = 0;
  while ((r = sd_bus_message_enter_container(message, 'r', "sa(us)")) > 0) {
    zwui::FileFilter filter;
    if (!read_filter_body(message, filter) || sd_bus_message_exit_container(message) < 0) return false;
    filters.push_back(std::move(filter));
  }
  return r >= 0 && sd_bus_message_exit_container(message) >= 0;
}

bool read_filter(sd_bus_message* message, std::string_view contents, zwui::FileFilter& filter) {
  if (contents != "(sa(us))" || sd_bus_message_enter_container(message, 'r', "sa(us)") < 0) return false;
  return read_filter_body(message, filter) && sd_bus_message_exit_container(message) >= 0;
}

bool read_byte_strings(sd_bus_message* message, std::string_view contents, std::vector<std::string>& values) {
  if (contents != "aay" || sd_bus_message_enter_container(message, 'a', "ay") < 0) return false;
  while (sd_bus_message_at_end(message, 0) == 0) {
    const void* data = nullptr;
    std::size_t size = 0;
    if (sd_bus_message_read_array(message, 'y', &data, &size) < 0) return false;
    std::string value(static_cast<const char*>(data), size);
    while (!value.empty() && value.back() == '\0') value.pop_back();
    values.push_back(std::move(value));
  }
  return sd_bus_message_exit_container(message) >= 0;
}

dbus::Appender filter_value(zwui::FileFilter filter) {
  return [filter = std::move(filter)](sd_bus_message* m) {
    int r = sd_bus_message_open_container(m, 'v', "(sa(us))");
    if (r >= 0) r = sd_bus_message_open_container(m, 'r', "sa(us)");
    if (r >= 0) r = sd_bus_message_append(m, "s", filter.name.c_str());
    if (r >= 0) r = sd_bus_message_open_container(m, 'a', "(us)");
    for (const std::string& glob : filter.globs)
      if (r >= 0) r = sd_bus_message_append(m, "(us)", 0U, glob.c_str());
    for (const std::string& mime : filter.mime_types)
      if (r >= 0) r = sd_bus_message_append(m, "(us)", 1U, mime.c_str());
    if (r >= 0) r = sd_bus_message_close_container(m);
    if (r >= 0) r = sd_bus_message_close_container(m);
    if (r >= 0) r = sd_bus_message_close_container(m);
    return r;
  };
}

}  // namespace

FileChooserPortal::FileChooserPortal(dbus::Bus& bus, Dialogs& dialogs) : bus_(bus), dialogs_(dialogs) {}

bool FileChooserPortal::export_object() {
  sd_bus_slot* slot = nullptr;
  if (sd_bus_add_object_vtable(bus_.get(), &slot, dbus::object_path, "org.freedesktop.impl.portal.FileChooser",
                               file_chooser_vtable, this) < 0)
    return false;
  object_ = dbus::Slot(slot);
  return true;
}

int FileChooserPortal::open_file_method(sd_bus_message* message, void* data, sd_bus_error*) {
  return static_cast<FileChooserPortal*>(data)->handle(message, zwui::FileRequest::Mode::open);
}

int FileChooserPortal::save_file_method(sd_bus_message* message, void* data, sd_bus_error*) {
  return static_cast<FileChooserPortal*>(data)->handle(message, zwui::FileRequest::Mode::save);
}

int FileChooserPortal::save_files_method(sd_bus_message* message, void* data, sd_bus_error*) {
  return static_cast<FileChooserPortal*>(data)->handle(message, zwui::FileRequest::Mode::save_files);
}

int FileChooserPortal::handle(sd_bus_message* message, zwui::FileRequest::Mode mode) {
  dbus::Call call(message);
  if (!bus_.authorized(call)) {
    bus_.reply_error(call, SD_BUS_ERROR_ACCESS_DENIED, "caller is not xdg-desktop-portal");
    return 1;
  }
  const char *handle = nullptr, *app = nullptr, *parent = nullptr, *title = nullptr;
  int r = sd_bus_message_read(message, "osss", &handle, &app, &parent, &title);
  if (r < 0) return r;
  zwui::FileRequest request{.mode = mode, .title = title == nullptr ? "" : title};
  std::optional<zwui::FileFilter> current;
  r = dbus::read_options(message, [&](std::string_view key, std::string_view contents) {
    std::string text;
    if (key == "accept_label") return dbus::read_string(message, contents, request.accept_label) ? 1 : 0;
    if (key == "multiple") return dbus::read_bool(message, contents, request.multiple) ? 1 : 0;
    if (key == "directory") return dbus::read_bool(message, contents, request.directory) ? 1 : 0;
    if (key == "filters") return read_filters(message, contents, request.filters) ? 1 : 0;
    if (key == "current_filter") {
      zwui::FileFilter filter;
      if (!read_filter(message, contents, filter)) return 0;
      current = std::move(filter);
      return 1;
    }
    if (key == "choices") return dbus::read_choices(message, contents, request.choices) ? 1 : 0;
    if (key == "current_name") return dbus::read_string(message, contents, request.name) ? 1 : 0;
    if (key == "current_folder") {
      if (!dbus::read_bytes(message, contents, text)) return 0;
      request.folder = text;
      return 1;
    }
    if (key == "current_file") {
      if (!dbus::read_bytes(message, contents, text)) return 0;
      request.file = text;
      return 1;
    }
    if (key == "files") return read_byte_strings(message, contents, request.files) ? 1 : 0;
    return 0;
  });
  if (r < 0) return r;
  if (current) {
    std::size_t index = 0;
    while (index < request.filters.size() && request.filters[index].name != current->name) ++index;
    if (index == request.filters.size()) request.filters.push_back(*current);
    request.filter = index;
  }

  if (!dbus::valid_handle(handle == nullptr ? "" : handle)) {
    bus_.reply(call, 2);
    return 1;
  }
  const std::uint64_t id = next_++;
  auto pending = std::make_unique<Pending>();
  pending->call = call;
  pending->filters = request.filters;
  pending->request = std::make_unique<dbus::Request>(bus_, handle, call.sender(), [this, id] { complete(id, 1); },
                                                     [this, id] { complete(id, 2); });
  if (!pending->request->valid()) {
    bus_.reply(call, 2);
    return 1;
  }
  pending->browser = std::make_shared<zwui::FileBrowser>(
      std::move(request), [&loop = bus_.loop()](Loop::Task task) { loop.post(std::move(task)); },
      [this, id](std::optional<zwui::FileResult> result) { complete(id, result ? 0U : 1U, std::move(result)); });
  pending->dialog = dialogs_.show([browser = pending->browser](vw::Ui& ui) { browser->build(ui); });
  pending_.emplace(id, std::move(pending));
  return 1;
}

void FileChooserPortal::complete(std::uint64_t id, std::uint32_t response, std::optional<zwui::FileResult> result) {
  const auto found = pending_.find(id);
  if (found == pending_.end()) return;
  std::unique_ptr<Pending> pending = std::move(found->second);
  pending_.erase(found);
  if (pending->dialog != 0) dialogs_.close(pending->dialog);
  dbus::Results results;
  if (response == 0 && result) {
    std::vector<std::string> uris;
    for (const auto& path : result->paths) uris.push_back(file_uri(path));
    results.emplace_back("uris", dbus::strings_value(std::move(uris)));
    if (!result->choices.empty()) results.emplace_back("choices", dbus::choices_value(result->choices));
    if (result->filter && *result->filter < pending->filters.size())
      results.emplace_back("current_filter", filter_value(pending->filters[*result->filter]));
  }
  bus_.reply(pending->call, response, results);
  // The browser may be finishing inside its own handler; release it on the loop.
  bus_.loop().post([request = std::shared_ptr<dbus::Request>(std::move(pending->request)),
                    browser = std::move(pending->browser)] {});
}

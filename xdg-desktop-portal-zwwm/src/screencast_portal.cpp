#include "screencast_portal.hpp"

#include "captures.hpp"
#include "dialogs.hpp"
#include "loop.hpp"

#include <zwwm-ui/controls.hpp>
#include <zwwm-ui/theme.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

namespace {

constexpr std::uint32_t kMonitor = 1;
constexpr std::uint32_t kWindow = 2;
constexpr std::uint32_t kHiddenCursor = 1;
constexpr std::uint32_t kEmbeddedCursor = 2;

int source_types(sd_bus*, const char*, const char*, const char*, sd_bus_message* reply, void*, sd_bus_error*) {
  return sd_bus_message_append(reply, "u", kMonitor | kWindow);
}

int version_five(sd_bus*, const char*, const char*, const char*, sd_bus_message* reply, void*, sd_bus_error*) {
  return sd_bus_message_append(reply, "u", 5U);
}

const sd_bus_vtable screencast_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("CreateSession", "oosa{sv}", "ua{sv}", ScreenCastPortal::create_session_method,
                  SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SelectSources", "oosa{sv}", "ua{sv}", ScreenCastPortal::select_sources_method,
                  SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Start", "oossa{sv}", "ua{sv}", ScreenCastPortal::start_method, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_PROPERTY("AvailableSourceTypes", "u", source_types, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("AvailableCursorModes", "u", ScreenCastPortal::cursor_modes_property, 0, 0),
    SD_BUS_PROPERTY("version", "u", version_five, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_VTABLE_END,
};

std::string last_segment(const std::string& path) {
  const std::size_t slash = path.rfind('/');
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

}  // namespace

ScreenCastPortal::ScreenCastPortal(dbus::Bus& bus, Captures& captures, Dialogs& dialogs)
    : bus_(bus), captures_(captures), dialogs_(dialogs) {}

ScreenCastPortal::~ScreenCastPortal() {
  while (!sessions_.empty()) close_session(sessions_.begin()->first, true);
  while (!requests_.empty()) complete_request(requests_.begin()->first, 2);
}

bool ScreenCastPortal::export_object() {
  sd_bus_slot* slot = nullptr;
  if (sd_bus_add_object_vtable(bus_.get(), &slot, dbus::object_path, "org.freedesktop.impl.portal.ScreenCast",
                               screencast_vtable, this) < 0)
    return false;
  object_ = dbus::Slot(slot);
  return true;
}

std::uint32_t ScreenCastPortal::available_cursor_modes() const {
  return captures_.client().cursor_modes() & (kHiddenCursor | kEmbeddedCursor);
}

int ScreenCastPortal::cursor_modes_property(sd_bus*, const char*, const char*, const char*, sd_bus_message* reply,
                                            void* data, sd_bus_error*) {
  return sd_bus_message_append(reply, "u", static_cast<ScreenCastPortal*>(data)->available_cursor_modes());
}

bool ScreenCastPortal::check_call(sd_bus_message* message, dbus::Call& call) {
  call = dbus::Call(message);
  if (bus_.authorized(call)) return true;
  bus_.reply_error(call, SD_BUS_ERROR_ACCESS_DENIED, "caller is not xdg-desktop-portal");
  return false;
}

int ScreenCastPortal::create_session_method(sd_bus_message* message, void* data, sd_bus_error*) {
  auto* self = static_cast<ScreenCastPortal*>(data);
  dbus::Call call;
  if (!self->check_call(message, call)) return 1;
  const char *handle = nullptr, *session = nullptr, *app = nullptr;
  if (const int r = sd_bus_message_read(message, "oos", &handle, &session, &app); r < 0) return r;
  self->create_session(std::move(call), handle, session, app == nullptr ? "" : app);
  return 1;
}

int ScreenCastPortal::select_sources_method(sd_bus_message* message, void* data, sd_bus_error*) {
  auto* self = static_cast<ScreenCastPortal*>(data);
  dbus::Call call;
  if (!self->check_call(message, call)) return 1;
  const char *handle = nullptr, *session = nullptr, *app = nullptr;
  if (const int r = sd_bus_message_read(message, "oos", &handle, &session, &app); r < 0) return r;
  std::uint32_t types = kMonitor, cursor = kHiddenCursor, persist = 0;
  const int r = dbus::read_options(message, [&](std::string_view key, std::string_view contents) {
    if (key == "types") return dbus::read_uint32(message, contents, types) ? 1 : 0;
    if (key == "cursor_mode") return dbus::read_uint32(message, contents, cursor) ? 1 : 0;
    if (key == "persist_mode") return dbus::read_uint32(message, contents, persist) ? 1 : 0;
    return 0;
  });
  if (r < 0) return r;
  self->select_sources(std::move(call), handle, session, app == nullptr ? "" : app, types, cursor, persist);
  return 1;
}

int ScreenCastPortal::start_method(sd_bus_message* message, void* data, sd_bus_error*) {
  auto* self = static_cast<ScreenCastPortal*>(data);
  dbus::Call call;
  if (!self->check_call(message, call)) return 1;
  const char *handle = nullptr, *session = nullptr, *app = nullptr, *parent = nullptr;
  if (const int r = sd_bus_message_read(message, "ooss", &handle, &session, &app, &parent); r < 0) return r;
  self->start(std::move(call), handle, session, app == nullptr ? "" : app);
  return 1;
}

std::uint64_t ScreenCastPortal::add_request(const dbus::Call& call, const std::string& handle,
                                            const std::string& session_path) {
  if (!dbus::valid_handle(handle)) return 0;
  const std::uint64_t id = next_request_++;
  auto request = std::make_unique<Request>();
  request->call = call;
  request->session_path = session_path;
  request->object = std::make_unique<dbus::Request>(
      bus_, handle, call.sender(),
      [this, id] {
        const auto it = requests_.find(id);
        if (it != requests_.end() && !it->second->session_path.empty()) close_session(it->second->session_path, false);
        complete_request(id, 1);
      },
      [this, id] {
        const auto it = requests_.find(id);
        if (it != requests_.end() && !it->second->session_path.empty()) close_session(it->second->session_path, true);
        complete_request(id, 2);
      });
  if (!request->object->valid()) return 0;
  requests_.emplace(id, std::move(request));
  return id;
}

void ScreenCastPortal::complete_request(std::uint64_t id, std::uint32_t response, const dbus::Results& results) {
  const auto found = requests_.find(id);
  if (found == requests_.end()) return;
  std::unique_ptr<Request> request = std::move(found->second);
  requests_.erase(found);
  bus_.reply(request->call, response, results);
  bus_.loop().post([object = std::shared_ptr<dbus::Request>(std::move(request->object))] {});
}

void ScreenCastPortal::create_session(dbus::Call call, const std::string& handle, const std::string& path,
                                      std::string app_id) {
  const std::uint64_t request = add_request(call, handle, path);
  if (request == 0) return bus_.reply(call, 2);
  if (!dbus::valid_handle(path) || sessions_.contains(path)) return complete_request(request, 2);
  auto session = std::make_unique<Session>();
  session->path = path;
  session->owner = call.sender();
  session->app_id = std::move(app_id);
  session->object = std::make_unique<dbus::Session>(bus_, path, session->owner,
                                                    [this, path] { close_session(path, false); },
                                                    [this, path] { close_session(path, true); });
  if (!session->object->valid()) return complete_request(request, 2);
  sessions_.emplace(path, std::move(session));
  bus_.loop().post([this, request, path] {
    complete_request(request, 0, {{"session_id", dbus::string_value(last_segment(path))}});
  });
}

void ScreenCastPortal::select_sources(dbus::Call call, const std::string& handle, const std::string& path,
                                      const std::string& app_id, std::uint32_t types, std::uint32_t cursor,
                                      std::uint32_t persist) {
  const std::uint64_t request = add_request(call, handle, path);
  if (request == 0) return bus_.reply(call, 2);
  const auto found = sessions_.find(path);
  types &= kMonitor | kWindow;
  const bool valid = found != sessions_.end() && found->second->owner == call.sender() &&
                     found->second->app_id == app_id && found->second->stage == Stage::created && types != 0 &&
                     persist <= 2U;
  if (!valid) return complete_request(request, 2);
  Session& session = *found->second;
  session.types = types;
  session.cursor_mode = (available_cursor_modes() & cursor) != 0 ? cursor : kHiddenCursor;
  session.persist_mode = persist;
  session.stage = Stage::selected;
  bus_.loop().post([this, request] { complete_request(request, 0); });
}

void ScreenCastPortal::start(dbus::Call call, const std::string& handle, const std::string& path,
                             const std::string& app_id) {
  const std::uint64_t request = add_request(call, handle, path);
  if (request == 0) return bus_.reply(call, 2);
  const auto found = sessions_.find(path);
  if (found == sessions_.end() || found->second->owner != call.sender() || found->second->app_id != app_id ||
      found->second->stage != Stage::selected)
    return complete_request(request, 2);
  found->second->stage = Stage::starting;
  found->second->start_request = request;
  show_picker(path);
}

void ScreenCastPortal::show_picker(const std::string& path) {
  Session& session = *sessions_.at(path);
  session.dialog = dialogs_.show([this, path](vw::Ui& ui) {
    const auto found = sessions_.find(path);
    if (found == sessions_.end() || found->second->stage != Stage::starting) return;
    Session& current = *found->second;

    struct Source {
      std::uint32_t type;
      std::uint64_t id;
      std::string title, detail, icon;
    };
    std::vector<Source> sources;
    if ((current.types & kMonitor) != 0)
      for (const MonitorSource& monitor : captures_.client().monitors())
        sources.push_back({kMonitor, monitor.id, monitor.name,
                           std::to_string(monitor.width) + " × " + std::to_string(monitor.height) +
                               (monitor.description.empty() ? "" : "  ·  " + monitor.description),
                           "video-display"});
    if ((current.types & kWindow) != 0)
      for (const ToplevelSource& window : captures_.client().toplevels())
        sources.push_back({kWindow, window.id, window.title.empty() ? "Untitled window" : window.title,
                           window.app_id.empty() ? "Unknown application" : window.app_id,
                           window.app_id.empty() ? "application-x-executable" : window.app_id});
    const bool chosen_exists = std::ranges::any_of(sources, [&](const Source& source) {
      return source.type == current.source_type && source.id == current.source_id;
    });
    if (!chosen_exists && !sources.empty()) {
      current.source_type = sources.front().type;
      current.source_id = sources.front().id;
    }

    constexpr float row_width = 452.0F;
    constexpr float row_height = 58.0F;
    const auto build_content = [&](vw::Ui& ui) {
      std::vector<vw::Widget> rows;
      for (const Source& source : sources) {
        const bool selected = source.type == current.source_type && source.id == current.source_id;
        const vw::Widget background = ui.rectangle({
            .width = row_width, .height = row_height, .radius = 20.0F,
            .color = selected ? zwui::theme().selection : zwui::theme().panel,
            .input = {.on_click = [this, path, type = source.type, id = source.id](const vw::ClickEvent& event) {
                        const auto it = sessions_.find(path);
                        if (!event.left() || it == sessions_.end()) return;
                        it->second->source_type = type;
                        it->second->source_id = id;
                      },
                      .hover = vw::Hover{.color = selected ? zwui::theme().selection : zwui::theme().raised}}});
        const vw::Widget glyph = source.type == kMonitor ? zwui::monitor_glyph(ui, 30.0F)
                                                         : zwui::icon(ui, source.icon, 30.0F, source.detail);
        const vw::Widget title = zwui::label(ui, {.text = source.title, .weight = vw::weight::medium,
                                                  .max_width = row_width - 76.0F});
        const vw::Widget detail = zwui::label(ui, {.text = source.detail, .size = 12.0F, .color = zwui::theme().muted,
                                                   .max_width = row_width - 76.0F});
        const vw::Widget text = ui.column({title, detail}, {.gap = 2.0F, .align = vw::Align::start});
        const vw::Widget inner = ui.row({glyph, text}, {.gap = 14.0F});
        ui.move(inner, 14.0F, std::round((row_height - inner.height) / 2.0F));
        rows.push_back(vw::Widget{.begin = background.begin, .end = inner.end, .width = row_width, .height = row_height});
      }
      std::vector<vw::Widget> content;
      if (rows.empty()) {
        content.push_back(zwui::label(ui, {.text = "Nothing to share.", .color = zwui::theme().muted}));
      } else {
        // At most six rows show; more scroll.
        const float height = std::min(6.0F, static_cast<float>(rows.size())) * (row_height + 6.0F) - 6.0F;
        content.push_back(ui.scrollbox(rows, {.id = "screencast-" + path, .width = row_width, .height = height,
                                              .gap = 6.0F, .radius = 20.0F}));
      }
      const bool embedded = (available_cursor_modes() & kEmbeddedCursor) != 0;
      content.push_back(zwui::checkbox(ui, {.text = "Include mouse cursor",
                                            .checked = current.cursor_mode == kEmbeddedCursor, .enabled = embedded,
                                            .on_toggle = [this, path](bool on) {
                                              const auto it = sessions_.find(path);
                                              if (it != sessions_.end())
                                                it->second->cursor_mode = on ? kEmbeddedCursor : kHiddenCursor;
                                            }}));
      return content;
    };
    const bool shareable = !sources.empty();
    const std::string who = current.app_id.empty() ? "An application" : current.app_id;
    const vw::Widget card = zwui::dialog(
        ui, {.width = row_width + 48.0F, .title = who + " wants to share your screen",
             .body = "Choose a monitor or a window to share."},
        build_content,
        [this, path, shareable](vw::Ui& ui) {
          return std::vector<vw::Widget>{
              zwui::button(ui, {.text = "Cancel", .on_click = [this, path] { close_session(path, false); }}),
              zwui::button(ui, {.text = "Share", .primary = true, .enabled = shareable,
                                .on_click = [this, path] { picked(path); }})};
        });
    ui.keyboard([this, path](const vw::KeyEvent& key) {
      if (key.name == "Escape") { close_session(path, false); return true; }
      if (key.name == "Return") { picked(path); return true; }
      return false;
    });
    zwui::fixed_toplevel(ui, {.refresh_interval = 2.0, .title = "Share your screen", .app_id = "xdg-desktop-portal-zwwm",
                              .on_close = [this, path] { close_session(path, false); }}, card);
  });
}

void ScreenCastPortal::picked(const std::string& path) {
  const auto found = sessions_.find(path);
  if (found == sessions_.end() || found->second->stage != Stage::starting || found->second->source_type == 0) return;
  Session& session = *found->second;
  if (session.dialog != 0) dialogs_.close(session.dialog);
  session.dialog = 0;
  if (session.source_type == kWindow) {
    const auto windows = captures_.client().toplevels();
    const auto window = std::ranges::find(windows, session.source_id, &ToplevelSource::id);
    if (window == windows.end()) return close_session(path, false);
    session.window = *window;
  }
  // The picker is in the captured scene; let it unmap first.
  bus_.loop().after(std::chrono::milliseconds(350), [this, path] {
    const auto current = sessions_.find(path);
    if (current == sessions_.end() || current->second->stage != Stage::starting) return;
    if (!request_frame(*current->second)) close_session(path, true);
  });
}

bool ScreenCastPortal::request_frame(Session& session) {
  const std::string path = session.path;
  const auto done = [this, path](std::optional<CaptureFrame> frame) { captured(path, std::move(frame)); };
  const bool cursor = session.cursor_mode == kEmbeddedCursor;
  session.target.reset();
  if (session.stream != nullptr && session.stream->dmabuf()) {
    session.target = session.stream->acquire();
    // Every buffer is with the consumer; its next process callback asks again.
    if (!session.target) return true;
    if (std::ranges::find(session.target_keys, session.target->key) == session.target_keys.end())
      session.target_keys.push_back(session.target->key);
  }
  session.capture = session.source_type == kWindow ? captures_.toplevel(session.source_id, cursor, done, session.target)
                                                   : captures_.output(session.source_id, cursor, done, session.target);
  return session.capture != 0;
}

void ScreenCastPortal::maybe_capture(Session& session) {
  if (session.stage != Stage::active || !session.pipewire_ready || !session.presentation_pending ||
      session.capture != 0)
    return;
  session.presentation_pending = false;
  if (!request_frame(session)) close_session(session.path, true);
}

void ScreenCastPortal::presented() {
  for (auto& [path, session] : sessions_) {
    if (session->stage != Stage::active) continue;
    session->presentation_pending = true;
    session->pipewire_ready = true;
    maybe_capture(*session);
  }
}

void ScreenCastPortal::disconnected() {
  while (!sessions_.empty()) close_session(sessions_.begin()->first, true);
}

void ScreenCastPortal::captured(const std::string& path, std::optional<CaptureFrame> frame) {
  const auto found = sessions_.find(path);
  if (found == sessions_.end()) return;
  Session& session = *found->second;
  session.capture = 0;
  const auto target = std::exchange(session.target, std::nullopt);
  // Rendering into the DMA-BUF failed and was printed; there is no CPU fallback. The buffer
  // stays held and the next presentation tries the GPU again.
  if (!frame && target && session.stage == Stage::active) return;
  if (!frame) return close_session(path, true);
  if (session.stage == Stage::starting) return begin_pipewire(session, std::move(*frame));
  if (session.stage != Stage::active) return;
  if (frame->width != session.width || frame->height != session.height) return close_session(path, true);
  if (frame->hdr != session.stream->hdr() || (frame->hdr && frame->reference_luminance != session.reference_luminance)) {
    session.reference_luminance = frame->reference_luminance;
    session.stream->set_hdr(frame->hdr, frame->hdr ? frame->reference_luminance : 203U);
  }
  // The source now renders on another GPU or with other layouts, as when a window moves
  // between outputs: buffers are renegotiated there.
  if (frame->unrendered) {
    session.stream->set_source(frame->dmabuf_device, frame->dmabuf_modifiers);
    return;
  }
  if (frame->dmabuf) {
    if (target) session.stream->present(target->key, frame->seconds, frame->nanoseconds);
  } else {
    session.stream->submit(frame->xrgb, frame->ten_bit, frame->seconds, frame->nanoseconds);
  }
  session.pipewire_ready = false;
  maybe_capture(session);
}

void ScreenCastPortal::begin_pipewire(Session& session, CaptureFrame frame) {
  const std::string path = session.path;
  session.width = frame.width;
  session.height = frame.height;
  session.first_frame = std::move(frame);
  session.reference_luminance = session.first_frame.reference_luminance;
  Loop& loop = bus_.loop();
  const CaptureFrame& first = session.first_frame;
  PipeWireStream::Options options{.deep = first.ten_bit || first.hdr, .hdr = first.hdr, .ten_bit = first.ten_bit,
                                  .reference_luminance = first.hdr ? first.reference_luminance : 203U,
                                  .device = first.dmabuf_device, .dmabuf_modifiers = first.dmabuf_modifiers};
  session.stream = std::make_unique<PipeWireStream>(session.width, session.height, std::move(options),
                                                    [&loop](std::function<void()> task) { loop.post(std::move(task)); });
  session.stream->on_buffer_removed = [this, path](std::uint64_t key) {
    captures_.client().forget_target(key);
    if (const auto it = sessions_.find(path); it != sessions_.end()) std::erase(it->second->target_keys, key);
  };
  session.stream->on_ready = [this, path] { stream_ready(path); };
  session.stream->on_failed = [this, path] { close_session(path, true); };
  session.stream->on_frame_needed = [this, path] {
    const auto it = sessions_.find(path);
    if (it == sessions_.end()) return;
    Session& current = *it->second;
    current.pipewire_ready = true;
    current.presentation_pending = true;
    // The first frame came through shared memory to size the stream. A DMA-BUF stream drops it:
    // the compositor renders a fresh one into the buffer once the stream is active.
    if (!current.first_frame.xrgb.empty() && current.stream->dmabuf()) {
      current.first_frame = {};
    } else if (!current.first_frame.xrgb.empty()) {
      if (current.stream->submit(current.first_frame.xrgb, current.first_frame.ten_bit, current.first_frame.seconds,
                                 current.first_frame.nanoseconds))
        current.first_frame = {};
      current.pipewire_ready = false;
      current.presentation_pending = false;
    }
    maybe_capture(current);
  };
  if (!session.stream->start()) return close_session(path, true);
  session.timeout = loop.after(std::chrono::seconds(5), [this, path] {
    const auto it = sessions_.find(path);
    if (it != sessions_.end() && it->second->stage == Stage::starting) close_session(path, true);
  });
}

void ScreenCastPortal::stream_ready(const std::string& path) {
  const auto found = sessions_.find(path);
  if (found == sessions_.end()) return;
  Session& session = *found->second;
  if (session.stage != Stage::starting || session.stream->node_id() == UINT32_MAX) return;
  int width = static_cast<int>(session.width), height = static_cast<int>(session.height), x = 0, y = 0;
  if (session.source_type == kWindow) {
    x = session.window.x;
    y = session.window.y;
  } else if (const MonitorSource* monitor = captures_.client().monitor(session.source_id); monitor != nullptr) {
    width = monitor->width;
    height = monitor->height;
    x = monitor->x;
    y = monitor->y;
  }
  const std::uint32_t node = session.stream->node_id();
  const std::uint32_t type = session.source_type;
  dbus::Results results{{"streams", [=](sd_bus_message* m) {
    int r = sd_bus_message_open_container(m, 'v', "a(ua{sv})");
    if (r >= 0) r = sd_bus_message_open_container(m, 'a', "(ua{sv})");
    if (r >= 0) r = sd_bus_message_open_container(m, 'r', "ua{sv}");
    if (r >= 0) r = sd_bus_message_append(m, "u", node);
    if (r >= 0) r = sd_bus_message_append(m, "a{sv}", 3, "source_type", "u", type, "size", "(ii)", width, height,
                                          "position", "(ii)", x, y);
    if (r >= 0) r = sd_bus_message_close_container(m);
    if (r >= 0) r = sd_bus_message_close_container(m);
    if (r >= 0) r = sd_bus_message_close_container(m);
    return r;
  }}};
  if (session.persist_mode != 0) results.emplace_back("persist_mode", dbus::uint32_value(0));
  session.stage = Stage::active;
  if (session.timeout != 0) bus_.loop().cancel(session.timeout);
  session.timeout = 0;
  complete_request(session.start_request, 0, results);
}

void ScreenCastPortal::close_session(const std::string& path, bool notify) {
  auto found = sessions_.find(path);
  if (found == sessions_.end()) return;
  std::unique_ptr<Session> session = std::move(found->second);
  sessions_.erase(found);
  if (session->capture != 0) captures_.cancel(session->capture);
  if (session->dialog != 0) dialogs_.close(session->dialog);
  if (session->timeout != 0) bus_.loop().cancel(session->timeout);
  std::vector<std::uint64_t> pending;
  for (const auto& [id, request] : requests_)
    if (request->session_path == path) pending.push_back(id);
  for (const std::uint64_t id : pending) complete_request(id, notify ? 2 : 1);
  if (notify) session->object->emit_closed();
  session->stream.reset();
  for (const std::uint64_t key : session->target_keys) captures_.client().forget_target(key);
  bus_.loop().post([object = std::shared_ptr<dbus::Session>(std::move(session->object))] {});
}

#pragma once

#include "bus.hpp"
#include "capture_client.hpp"
#include "pipewire_stream.hpp"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

class Captures;
class Dialogs;

// org.freedesktop.impl.portal.ScreenCast: one monitor or window per session.
class ScreenCastPortal {
 public:
  ScreenCastPortal(dbus::Bus& bus, Captures& captures, Dialogs& dialogs);
  ~ScreenCastPortal();
  bool export_object();
  void presented();
  void toplevels_changed() {}
  void disconnected();

  static int create_session_method(sd_bus_message* message, void* data, sd_bus_error* error);
  static int select_sources_method(sd_bus_message* message, void* data, sd_bus_error* error);
  static int start_method(sd_bus_message* message, void* data, sd_bus_error* error);
  static int cursor_modes_property(sd_bus* bus, const char* path, const char* interface, const char* property,
                                   sd_bus_message* reply, void* data, sd_bus_error* error);

 private:
  enum class Stage { created, selected, starting, active };
  struct Session {
    std::string path, owner, app_id;
    std::unique_ptr<dbus::Session> object;
    Stage stage = Stage::created;
    std::uint32_t types = 1;
    std::uint32_t cursor_mode = 1;
    std::uint32_t persist_mode = 0;
    // Chosen source: kMonitor or kWindow, with its id.
    std::uint32_t source_type = 0;
    std::uint64_t source_id = 0;
    ToplevelSource window;
    CaptureFrame first_frame;
    std::uint32_t width = 0, height = 0;
    std::uint64_t capture = 0;
    std::uint64_t start_request = 0;
    std::uint64_t dialog = 0;
    std::uint64_t timeout = 0;
    std::unique_ptr<PipeWireStream> stream;
    // The stream buffer the in-flight capture renders into.
    std::optional<DmabufTarget> target;
    // Keys of stream buffers that got a wl_buffer, released with the stream.
    std::vector<std::uint64_t> target_keys;
    std::uint32_t reference_luminance = 0;
    bool pipewire_ready = false;
    bool presentation_pending = false;
  };
  struct Request {
    dbus::Call call;
    std::string session_path;
    std::unique_ptr<dbus::Request> object;
  };

  bool check_call(sd_bus_message* message, dbus::Call& call);
  std::uint64_t add_request(const dbus::Call& call, const std::string& handle, const std::string& session_path);
  void complete_request(std::uint64_t id, std::uint32_t response, const dbus::Results& results = {});
  void close_session(const std::string& path, bool notify);
  void show_picker(const std::string& path);
  void picked(const std::string& path);
  bool request_frame(Session& session);
  void maybe_capture(Session& session);
  void captured(const std::string& path, std::optional<CaptureFrame> frame);
  void begin_pipewire(Session& session, CaptureFrame frame);
  void stream_ready(const std::string& path);
  std::uint32_t available_cursor_modes() const;

  void create_session(dbus::Call call, const std::string& handle, const std::string& session, std::string app_id);
  void select_sources(dbus::Call call, const std::string& handle, const std::string& session,
                      const std::string& app_id, std::uint32_t types, std::uint32_t cursor, std::uint32_t persist);
  void start(dbus::Call call, const std::string& handle, const std::string& session, const std::string& app_id);

  dbus::Bus& bus_;
  Captures& captures_;
  Dialogs& dialogs_;
  dbus::Slot object_;
  std::map<std::string, std::unique_ptr<Session>> sessions_;
  std::unordered_map<std::uint64_t, std::unique_ptr<Request>> requests_;
  std::uint64_t next_request_ = 1;
};

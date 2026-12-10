#pragma once

#if defined(ZWWM_SD_BUS_BASU)
#include <basu/sd-bus.h>
#else
#include <systemd/sd-bus.h>
#endif

#include <zwwm-ui/controls.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class Loop;

namespace dbus {

inline constexpr const char* service = "org.freedesktop.impl.portal.desktop.zwwm";
inline constexpr const char* object_path = "/org/freedesktop/portal/desktop";

// A held method call, answered later.
class Call {
 public:
  Call() = default;
  explicit Call(sd_bus_message* message) : message_(sd_bus_message_ref(message)) {}
  Call(const Call& other) : message_(other.message_ ? sd_bus_message_ref(other.message_) : nullptr) {}
  Call(Call&& other) noexcept : message_(std::exchange(other.message_, nullptr)) {}
  Call& operator=(Call other) noexcept { std::swap(message_, other.message_); return *this; }
  ~Call() { if (message_ != nullptr) sd_bus_message_unref(message_); }

  sd_bus_message* get() const { return message_; }
  std::string sender() const;
  explicit operator bool() const { return message_ != nullptr; }

 private:
  sd_bus_message* message_ = nullptr;
};

// Entries of an a{sv} reply.
using Appender = std::function<int(sd_bus_message*)>;
using Results = std::vector<std::pair<std::string, Appender>>;
Appender string_value(std::string value);
Appender uint32_value(std::uint32_t value);
Appender strings_value(std::vector<std::string> values);

// Visits each option of an a{sv} argument; visit reads the value (inside its
// variant, of signature `contents`) and returns 1, or returns 0 to skip it.
int read_options(sd_bus_message* message,
                 const std::function<int(std::string_view key, std::string_view contents)>& visit);
bool read_bool(sd_bus_message* message, std::string_view contents, bool& value);
bool read_uint32(sd_bus_message* message, std::string_view contents, std::uint32_t& value);
bool read_string(sd_bus_message* message, std::string_view contents, std::string& value);
// ay without its trailing NUL.
bool read_bytes(sd_bus_message* message, std::string_view contents, std::string& value);

class Bus {
 public:
  explicit Bus(Loop& loop);
  ~Bus();
  Bus(const Bus&) = delete;
  Bus& operator=(const Bus&) = delete;

  sd_bus* get() const { return bus_; }
  Loop& loop() const { return loop_; }
  int fd() const;
  bool drain();
  void flush();

  // The caller owns org.freedesktop.portal.Desktop.
  bool authorized(const Call& call);
  void reply(const Call& call, std::uint32_t response, const Results& results = {});
  void reply_error(const Call& call, const char* name, const char* message);

 private:
  Loop& loop_;
  sd_bus* bus_ = nullptr;
};

// Owns an sd_bus_slot: an exported object, a match or a pending call.
class Slot {
 public:
  Slot() = default;
  explicit Slot(sd_bus_slot* slot) : slot_(slot) {}
  Slot(Slot&& other) noexcept : slot_(std::exchange(other.slot_, nullptr)) {}
  Slot& operator=(Slot&& other) noexcept { std::swap(slot_, other.slot_); return *this; }
  ~Slot() { if (slot_ != nullptr) sd_bus_slot_unref(slot_); }
  explicit operator bool() const { return slot_ != nullptr; }

 private:
  sd_bus_slot* slot_ = nullptr;
};

// org.freedesktop.impl.portal.Request at a handle path, plus a watch on the
// caller's name. Destroying it unexports both.
class Request {
 public:
  Request(Bus& bus, const std::string& path, const std::string& sender, std::function<void()> on_close,
          std::function<void()> on_vanished);
  Request(const Request&) = delete;
  Request& operator=(const Request&) = delete;
  bool valid() const { return static_cast<bool>(object_) && static_cast<bool>(watch_); }

 private:
  static int close_method(sd_bus_message* message, void* data, sd_bus_error* error);
  static int name_changed(sd_bus_message* message, void* data, sd_bus_error* error);
  Loop& loop_;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
  std::function<void()> on_close_;
  std::function<void()> on_vanished_;
  Slot object_;
  Slot watch_;
};

// org.freedesktop.impl.portal.Session at a session handle.
class Session {
 public:
  Session(Bus& bus, std::string path, const std::string& sender, std::function<void()> on_close,
          std::function<void()> on_vanished);
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;
  bool valid() const { return static_cast<bool>(object_) && static_cast<bool>(watch_); }
  void emit_closed();
  const std::string& path() const { return path_; }

 private:
  static int close_method(sd_bus_message* message, void* data, sd_bus_error* error);
  static int name_changed(sd_bus_message* message, void* data, sd_bus_error* error);
  Bus& bus_;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
  std::string path_;
  std::function<void()> on_close_;
  std::function<void()> on_vanished_;
  Slot object_;
  Slot watch_;
};

bool valid_handle(std::string_view path);

// Portal "choices" (a(ssa(ss)s)) in, and the answers (a(ss)) out.
bool read_choices(sd_bus_message* message, std::string_view contents, std::vector<zwui::Choice>& choices);
Appender choices_value(const std::vector<zwui::Choice>& choices);

}  // namespace dbus

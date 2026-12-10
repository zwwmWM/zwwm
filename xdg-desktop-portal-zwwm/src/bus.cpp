#include "bus.hpp"

#include "loop.hpp"

#include <cerrno>
#include <cstring>
#include <stdexcept>

namespace dbus {
namespace {

constexpr const char* frontend = "org.freedesktop.portal.Desktop";

std::string owner_rule(const std::string& name) {
  return "type='signal',sender='org.freedesktop.DBus',path='/org/freedesktop/DBus',"
         "interface='org.freedesktop.DBus',member='NameOwnerChanged',arg0='" + name + "'";
}

// True when a NameOwnerChanged signal says the name lost its owner.
bool vanished(sd_bus_message* message) {
  const char* name = nullptr;
  const char* old_owner = nullptr;
  const char* new_owner = nullptr;
  if (sd_bus_message_read(message, "sss", &name, &old_owner, &new_owner) < 0) return false;
  return new_owner == nullptr || *new_owner == '\0';
}

int version_one(sd_bus*, const char*, const char*, const char*, sd_bus_message* reply, void*, sd_bus_error*) {
  return sd_bus_message_append(reply, "u", 1U);
}

const sd_bus_vtable request_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Close", "", "", nullptr, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END,
};

const sd_bus_vtable session_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Close", "", "", nullptr, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("Closed", "", 0),
    SD_BUS_PROPERTY("version", "u", version_one, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_VTABLE_END,
};

// The vtables above leave handlers null so they can stay constant; these
// copies carry the real ones.
std::vector<sd_bus_vtable> with_close(const sd_bus_vtable* source, sd_bus_message_handler_t handler) {
  std::vector<sd_bus_vtable> table;
  for (const sd_bus_vtable* entry = source;; ++entry) {
    table.push_back(*entry);
    if (entry->type == _SD_BUS_VTABLE_METHOD) table.back().x.method.handler = handler;
    if (entry->type == _SD_BUS_VTABLE_END) break;
  }
  return table;
}

}  // namespace

std::string Call::sender() const {
  const char* value = message_ == nullptr ? nullptr : sd_bus_message_get_sender(message_);
  return value == nullptr ? std::string{} : value;
}

Appender string_value(std::string value) {
  return [value = std::move(value)](sd_bus_message* m) { return sd_bus_message_append(m, "v", "s", value.c_str()); };
}

Appender uint32_value(std::uint32_t value) {
  return [value](sd_bus_message* m) { return sd_bus_message_append(m, "v", "u", value); };
}

Appender strings_value(std::vector<std::string> values) {
  return [values = std::move(values)](sd_bus_message* m) {
    int r = sd_bus_message_open_container(m, 'v', "as");
    if (r >= 0) r = sd_bus_message_open_container(m, 'a', "s");
    for (const std::string& value : values)
      if (r >= 0) r = sd_bus_message_append(m, "s", value.c_str());
    if (r >= 0) r = sd_bus_message_close_container(m);
    if (r >= 0) r = sd_bus_message_close_container(m);
    return r;
  };
}

int read_options(sd_bus_message* message,
                 const std::function<int(std::string_view, std::string_view)>& visit) {
  int r = sd_bus_message_enter_container(message, 'a', "{sv}");
  if (r < 0) return r;
  while ((r = sd_bus_message_enter_container(message, 'e', "sv")) > 0) {
    const char* key = nullptr;
    if ((r = sd_bus_message_read(message, "s", &key)) < 0) return r;
    const std::string name = key;
    const char* contents = nullptr;
    if ((r = sd_bus_message_peek_type(message, nullptr, &contents)) < 0) return r;
    const std::string signature = contents == nullptr ? "" : contents;
    if ((r = sd_bus_message_enter_container(message, 'v', signature.c_str())) < 0) return r;
    r = visit(name, signature);
    if (r < 0) return r;
    if (r == 0 && (r = sd_bus_message_skip(message, signature.c_str())) < 0) return r;
    if ((r = sd_bus_message_exit_container(message)) < 0) return r;
    if ((r = sd_bus_message_exit_container(message)) < 0) return r;
  }
  if (r < 0) return r;
  return sd_bus_message_exit_container(message);
}

bool read_bool(sd_bus_message* message, std::string_view contents, bool& value) {
  int flag = 0;
  if (contents != "b" || sd_bus_message_read(message, "b", &flag) < 0) return false;
  value = flag != 0;
  return true;
}

bool read_uint32(sd_bus_message* message, std::string_view contents, std::uint32_t& value) {
  return contents == "u" && sd_bus_message_read(message, "u", &value) >= 0;
}

bool read_string(sd_bus_message* message, std::string_view contents, std::string& value) {
  const char* text = nullptr;
  if (contents != "s" || sd_bus_message_read(message, "s", &text) < 0) return false;
  value = text == nullptr ? "" : text;
  return true;
}

bool read_bytes(sd_bus_message* message, std::string_view contents, std::string& value) {
  const void* data = nullptr;
  std::size_t size = 0;
  if (contents != "ay" || sd_bus_message_read_array(message, 'y', &data, &size) < 0) return false;
  value.assign(static_cast<const char*>(data), size);
  while (!value.empty() && value.back() == '\0') value.pop_back();
  return true;
}

Bus::Bus(Loop& loop) : loop_(loop) {
  if (sd_bus_open_user(&bus_) < 0) throw std::runtime_error("could not connect to the session bus");
}

Bus::~Bus() {
  if (bus_ != nullptr) sd_bus_flush_close_unref(bus_);
}

int Bus::fd() const { return sd_bus_get_fd(bus_); }

bool Bus::drain() {
  int r = 0;
  while ((r = sd_bus_process(bus_, nullptr)) > 0) {}
  flush();
  return true;
}

void Bus::flush() { (void)sd_bus_flush(bus_); }

bool Bus::authorized(const Call& call) {
  const std::string sender = call.sender();
  if (sender.empty()) return false;
  sd_bus_error error = SD_BUS_ERROR_NULL;
  sd_bus_message* reply = nullptr;
  const int r = sd_bus_call_method(bus_, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                                   "GetNameOwner", &error, &reply, "s", frontend);
  sd_bus_error_free(&error);
  if (r < 0) return false;
  const char* owner = nullptr;
  const bool same = sd_bus_message_read(reply, "s", &owner) >= 0 && owner != nullptr && sender == owner;
  sd_bus_message_unref(reply);
  return same;
}

void Bus::reply(const Call& call, std::uint32_t response, const Results& results) {
  if (!call) return;
  sd_bus_message* reply = nullptr;
  int r = sd_bus_message_new_method_return(call.get(), &reply);
  if (r >= 0) r = sd_bus_message_append(reply, "u", response);
  if (r >= 0) r = sd_bus_message_open_container(reply, 'a', "{sv}");
  for (const auto& [key, append] : results) {
    if (r >= 0) r = sd_bus_message_open_container(reply, 'e', "sv");
    if (r >= 0) r = sd_bus_message_append(reply, "s", key.c_str());
    if (r >= 0) r = append(reply);
    if (r >= 0) r = sd_bus_message_close_container(reply);
  }
  if (r >= 0) r = sd_bus_message_close_container(reply);
  if (r >= 0) r = sd_bus_send(bus_, reply, nullptr);
  if (reply != nullptr) sd_bus_message_unref(reply);
  if (r < 0) reply_error(call, SD_BUS_ERROR_FAILED, std::strerror(-r));
  flush();
}

void Bus::reply_error(const Call& call, const char* name, const char* message) {
  if (!call) return;
  (void)sd_bus_reply_method_errorf(call.get(), name, "%s", message);
  flush();
}

bool valid_handle(std::string_view path) {
  return path.size() > 1 && path.front() == '/' && sd_bus_object_path_is_valid(std::string(path).c_str());
}

Request::Request(Bus& bus, const std::string& path, const std::string& sender, std::function<void()> on_close,
                 std::function<void()> on_vanished)
    : loop_(bus.loop()), on_close_(std::move(on_close)), on_vanished_(std::move(on_vanished)) {
  static const std::vector<sd_bus_vtable> table = with_close(request_vtable, close_method);
  sd_bus_slot* object = nullptr;
  if (sd_bus_add_object_vtable(bus.get(), &object, path.c_str(), "org.freedesktop.impl.portal.Request",
                               table.data(), this) >= 0)
    object_ = Slot(object);
  sd_bus_slot* watch = nullptr;
  if (sd_bus_add_match(bus.get(), &watch, owner_rule(sender).c_str(), name_changed, this) >= 0) watch_ = Slot(watch);
}

int Request::close_method(sd_bus_message* message, void* data, sd_bus_error*) {
  auto* self = static_cast<Request*>(data);
  self->loop_.post([alive = std::weak_ptr<bool>(self->alive_), self] {
    if (!alive.expired() && self->on_close_) self->on_close_();
  });
  return sd_bus_reply_method_return(message, "");
}

int Request::name_changed(sd_bus_message* message, void* data, sd_bus_error*) {
  auto* self = static_cast<Request*>(data);
  if (vanished(message))
    self->loop_.post([alive = std::weak_ptr<bool>(self->alive_), self] {
      if (!alive.expired() && self->on_vanished_) self->on_vanished_();
    });
  return 0;
}

Session::Session(Bus& bus, std::string path, const std::string& sender, std::function<void()> on_close,
                 std::function<void()> on_vanished)
    : bus_(bus), path_(std::move(path)), on_close_(std::move(on_close)), on_vanished_(std::move(on_vanished)) {
  static const std::vector<sd_bus_vtable> table = with_close(session_vtable, close_method);
  sd_bus_slot* object = nullptr;
  if (sd_bus_add_object_vtable(bus.get(), &object, path_.c_str(), "org.freedesktop.impl.portal.Session",
                               table.data(), this) >= 0)
    object_ = Slot(object);
  sd_bus_slot* watch = nullptr;
  if (sd_bus_add_match(bus.get(), &watch, owner_rule(sender).c_str(), name_changed, this) >= 0) watch_ = Slot(watch);
}

void Session::emit_closed() {
  (void)sd_bus_emit_signal(bus_.get(), path_.c_str(), "org.freedesktop.impl.portal.Session", "Closed", "");
  bus_.flush();
}

int Session::close_method(sd_bus_message* message, void* data, sd_bus_error*) {
  auto* self = static_cast<Session*>(data);
  self->bus_.loop().post([alive = std::weak_ptr<bool>(self->alive_), self] {
    if (!alive.expired() && self->on_close_) self->on_close_();
  });
  return sd_bus_reply_method_return(message, "");
}

int Session::name_changed(sd_bus_message* message, void* data, sd_bus_error*) {
  auto* self = static_cast<Session*>(data);
  if (vanished(message))
    self->bus_.loop().post([alive = std::weak_ptr<bool>(self->alive_), self] {
      if (!alive.expired() && self->on_vanished_) self->on_vanished_();
    });
  return 0;
}

bool read_choices(sd_bus_message* message, std::string_view contents, std::vector<zwui::Choice>& choices) {
  if (contents != "a(ssa(ss)s)" || sd_bus_message_enter_container(message, 'a', "(ssa(ss)s)") < 0) return false;
  int r = 0;
  while ((r = sd_bus_message_enter_container(message, 'r', "ssa(ss)s")) > 0) {
    const char* id = nullptr;
    const char* label = nullptr;
    if (sd_bus_message_read(message, "ss", &id, &label) < 0) return false;
    zwui::Choice choice{.id = id, .label = label};
    if (sd_bus_message_enter_container(message, 'a', "(ss)") < 0) return false;
    const char* key = nullptr;
    const char* value = nullptr;
    while ((r = sd_bus_message_read(message, "(ss)", &key, &value)) > 0) choice.options.emplace_back(key, value);
    if (r < 0 || sd_bus_message_exit_container(message) < 0) return false;
    const char* initial = nullptr;
    if (sd_bus_message_read(message, "s", &initial) < 0) return false;
    choice.selected = initial == nullptr ? "" : initial;
    if (choice.options.empty() && choice.selected != "true") choice.selected = "false";
    if (sd_bus_message_exit_container(message) < 0) return false;
    choices.push_back(std::move(choice));
  }
  return r >= 0 && sd_bus_message_exit_container(message) >= 0;
}

Appender choices_value(const std::vector<zwui::Choice>& choices) {
  std::vector<std::pair<std::string, std::string>> answers;
  for (const zwui::Choice& choice : choices) answers.emplace_back(choice.id, choice.selected);
  return [answers = std::move(answers)](sd_bus_message* m) {
    int r = sd_bus_message_open_container(m, 'v', "a(ss)");
    if (r >= 0) r = sd_bus_message_open_container(m, 'a', "(ss)");
    for (const auto& [id, value] : answers)
      if (r >= 0) r = sd_bus_message_append(m, "(ss)", id.c_str(), value.c_str());
    if (r >= 0) r = sd_bus_message_close_container(m);
    if (r >= 0) r = sd_bus_message_close_container(m);
    return r;
  };
}

}  // namespace dbus

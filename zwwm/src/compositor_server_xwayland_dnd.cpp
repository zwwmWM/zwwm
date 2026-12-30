#include "compositor_server_xwayland_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace protocol = zwayland::generated;

namespace zwwm::detail {

namespace {

constexpr std::uint32_t kXdndVersion = 5;
constexpr std::uint32_t kProxyUnmapDelayMs = 500;
// Covers every output of any X11 screen; window sizes stop at 32767.
constexpr std::uint16_t kProxySize = 32767;
constexpr std::uint32_t kCopy = protocol::WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY;
constexpr std::uint32_t kMove = protocol::WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE;
constexpr std::uint32_t kAsk = protocol::WL_DATA_DEVICE_MANAGER_DND_ACTION_ASK;

SeatState* seat_of(const XwaylandRuntime* runtime) {
  return runtime == nullptr || runtime->observer == nullptr ? nullptr : runtime->observer->seat;
}

XwaylandRuntime* runtime_for(const SeatState* seat) {
  auto* runtime = active_xwayland;
  return runtime != nullptr && runtime->connection != nullptr && seat_of(runtime) == seat ? runtime : nullptr;
}

xcb_atom_t action_atom(const XwaylandRuntime* runtime, std::uint32_t action) {
  if (action == kMove) return runtime->xdnd_action_move;
  if (action == kAsk) return runtime->xdnd_action_ask;
  return action == kCopy ? runtime->xdnd_action_copy : static_cast<xcb_atom_t>(XCB_ATOM_NONE);
}

std::uint32_t atom_action(const XwaylandRuntime* runtime, xcb_atom_t atom) {
  if (atom == XCB_ATOM_NONE) return protocol::WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE;
  if (atom == runtime->xdnd_action_move) return kMove;
  if (atom == runtime->xdnd_action_ask) return kAsk;
  return kCopy;
}

void send_message(XwaylandRuntime* runtime, xcb_window_t destination, xcb_window_t window, xcb_atom_t type,
                  const std::array<std::uint32_t, 5>& data) {
  xcb_client_message_event_t message{};
  message.response_type = XCB_CLIENT_MESSAGE;
  message.format = 32;
  message.window = window;
  message.type = type;
  std::ranges::copy(data, message.data.data32);
  xcb_send_event(runtime->connection, 0, destination, XCB_EVENT_MASK_NO_EVENT,
                 reinterpret_cast<const char*>(&message));
  xcb_flush(runtime->connection);
}

std::vector<std::uint32_t> read_property(XwaylandRuntime* runtime, xcb_window_t window, xcb_atom_t property,
                                         xcb_atom_t type) {
  const auto cookie = xcb_get_property(runtime->connection, 0, window, property, type, 0, 1024);
  auto* reply = xcb_get_property_reply(runtime->connection, cookie, nullptr);
  std::vector<std::uint32_t> values;
  if (reply != nullptr && reply->type == type && reply->format == 32) {
    const auto* data = static_cast<const std::uint32_t*>(xcb_get_property_value(reply));
    values.assign(data, data + reply->value_len);
  }
  std::free(reply);
  return values;
}

void set_proxy_mapped(XwaylandRuntime* runtime, bool mapped) {
  auto& drag = runtime->drag_in;
  if (drag.unmap_timer >= 0) { runtime->loop->remove(drag.unmap_timer); drag.unmap_timer = -1; }
  if (drag.proxy == XCB_WINDOW_NONE || drag.proxy_mapped == mapped) return;
  drag.proxy_mapped = mapped;
  if (mapped) {
    const std::uint32_t above = XCB_STACK_MODE_ABOVE;
    xcb_configure_window(runtime->connection, drag.proxy, XCB_CONFIG_WINDOW_STACK_MODE, &above);
    xcb_map_window(runtime->connection, drag.proxy);
  } else {
    xcb_unmap_window(runtime->connection, drag.proxy);
  }
  xcb_flush(runtime->connection);
}

void leave_wayland(XwaylandRuntime* runtime) {
  auto* seat = seat_of(runtime);
  auto* source = runtime->dnd.source;
  if (seat != nullptr && source != nullptr && seat->drag_source == source) {
    clear_drag_target(seat);
    seat->drag_source = nullptr;
  }
  runtime->drag_in.positioned = false;
}

void delete_x11_source(XwaylandRuntime* runtime) {
  leave_wayland(runtime);
  auto* source = std::exchange(runtime->dnd.source, nullptr);
  if (source == nullptr) return;
  for (auto* offer : source->seat->data_offers) if (offer->source == source) offer->source = nullptr;
  delete source;
}

void end_drag_in(XwaylandRuntime* runtime) {
  leave_wayland(runtime);
  set_proxy_mapped(runtime, false);
  runtime->drag_in.active = false;
  runtime->drag_in.released = false;
}

const DataOfferState* accepting_offer(const SeatState* seat, const DataSourceState* source) {
  const auto found = std::ranges::find_if(seat->data_offers, [source](const auto* offer) {
    return offer->source == source && offer->drag && offer->accepted && offer->action != 0;
  });
  return found == seat->data_offers.end() ? nullptr : *found;
}

void send_status(XwaylandRuntime* runtime) {
  const auto& drag = runtime->drag_in;
  if (drag.source == XCB_WINDOW_NONE) return;
  const auto* offer = runtime->dnd.source == nullptr ? nullptr : accepting_offer(seat_of(runtime), runtime->dnd.source);
  constexpr std::uint32_t accept = 1U, want_every_position = 2U;
  send_message(runtime, drag.source, drag.source, runtime->xdnd_status,
               {drag.proxy, want_every_position | (offer == nullptr ? 0U : accept), 0, 0,
                offer == nullptr ? static_cast<xcb_atom_t>(XCB_ATOM_NONE) : action_atom(runtime, offer->action)});
}

void hover_wayland(XwaylandRuntime* runtime, std::uint32_t time) {
  auto* seat = seat_of(runtime);
  auto* source = runtime->dnd.source;
  if (source == nullptr || !runtime->drag_in.positioned) return;
  auto* hit = seat->hit_target;
  if (hit != nullptr && hit->resource->client == runtime->client) hit = nullptr;
  std::int32_t x = 0, y = 0;
  if (hit != nullptr) surface_local_from_global(hit, seat->pointer_x, seat->pointer_y, &x, &y);
  seat->drag_source = source;
  drag_target_motion(seat, time, hit, x, y);
}

void handle_enter(XwaylandRuntime* runtime, const xcb_client_message_event_t& event) {
  delete_x11_source(runtime);
  auto& drag = runtime->drag_in;
  const auto* data = event.data.data32;
  drag.source = data[0];
  drag.version = data[1] >> 24U;
  std::vector<xcb_atom_t> atoms;
  if ((data[1] & 1U) != 0) atoms = read_property(runtime, drag.source, runtime->xdnd_type_list, XCB_ATOM_ATOM);
  else std::ranges::copy_if(std::span(data + 2, 3), std::back_inserter(atoms), [](auto atom) { return atom != XCB_ATOM_NONE; });
  auto* source = new DataSourceState;
  source->seat = seat_of(runtime);
  source->role = DataSourceRole::drag;
  source->actions = kCopy;
  source->xwayland_selection = &runtime->dnd;
  runtime->dnd.targets.clear();
  for (const auto atom : atoms) {
    auto mime = xwayland_atom_mime(runtime, atom);
    if (mime.empty() || std::ranges::contains(source->mime_types, mime)) continue;
    runtime->dnd.targets.emplace_back(mime, atom);
    source->mime_types.push_back(std::move(mime));
  }
  runtime->dnd.source = source;
}

void handle_position(XwaylandRuntime* runtime, const xcb_client_message_event_t& event) {
  auto& drag = runtime->drag_in;
  auto* source = runtime->dnd.source;
  if (source == nullptr || event.data.data32[0] != drag.source) return;
  runtime->dnd.timestamp = event.data.data32[3];
  const auto actions = kCopy | (drag.version >= 2 ? atom_action(runtime, event.data.data32[4]) : 0U);
  const bool changed = actions != source->actions;
  source->actions = actions;
  drag.positioned = true;
  if (!drag.released && source->seat->drag_source != source) hover_wayland(runtime, 0);
  if (changed)
    for (auto* offer : std::vector<DataOfferState*>(source->seat->data_offers)) {
      if (offer->source != source) continue;
      if (offer->resource->version >= 3) protocol::wl_data_offer_send_source_actions(*offer->resource, actions);
      publish_drag_action(offer);
    }
  send_status(runtime);
}

void handle_drop(XwaylandRuntime* runtime, const xcb_client_message_event_t& event) {
  auto* seat = seat_of(runtime);
  auto* source = runtime->dnd.source;
  if (source == nullptr || event.data.data32[0] != runtime->drag_in.source) return;
  if (event.data.data32[2] != XCB_CURRENT_TIME) runtime->dnd.timestamp = event.data.data32[2];
  if (seat->drag_source == source) finish_drag(seat, true);
  else cancel_source(source);
  end_drag_in(runtime);
}

void send_position(XwaylandRuntime* runtime) {
  auto& drag = runtime->drag_out;
  if (drag.awaiting_status) { drag.position_pending = true; return; }
  drag.awaiting_status = true;
  drag.position_pending = false;
  const auto actions = drag.source->actions;
  const auto wanted = (actions & kCopy) != 0 ? kCopy : (actions & kMove) != 0 ? kMove : (actions & kAsk) != 0 ? kAsk : kCopy;
  send_message(runtime, drag.proxy, drag.target, runtime->xdnd_position,
               {runtime->dnd.window, 0,
                (static_cast<std::uint32_t>(static_cast<std::uint16_t>(drag.x)) << 16U) | static_cast<std::uint16_t>(drag.y),
                runtime->dnd.timestamp, action_atom(runtime, wanted)});
}

// Tells the Wayland source what the X11 window under the pointer accepts.
void publish_acceptance(XwaylandRuntime* runtime, bool accepted, std::uint32_t action) {
  auto& drag = runtime->drag_out;
  if (drag.accepted == accepted && drag.action == action) return;
  const bool acceptance_changed = drag.accepted != accepted;
  drag.accepted = accepted;
  drag.action = action;
  auto* source = drag.source;
  if (source == nullptr || source->resource == nullptr) return;
  if (acceptance_changed) {
    std::optional<std::string_view> mime;
    if (accepted && !source->mime_types.empty()) mime = source->mime_types.front();
    protocol::wl_data_source_send_target(*source->resource, mime);
  }
  if (source->seat->drag_source == source) source->seat->drag_action = action;
  if (source->resource->version >= 3) protocol::wl_data_source_send_action(*source->resource, action);
}

void leave_x11(XwaylandRuntime* runtime) {
  auto& drag = runtime->drag_out;
  if (drag.target != XCB_WINDOW_NONE)
    send_message(runtime, drag.proxy, drag.target, runtime->xdnd_leave, {runtime->dnd.window, 0, 0, 0, 0});
  publish_acceptance(runtime, false, protocol::WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE);
  drag.hovered = drag.target = drag.proxy = XCB_WINDOW_NONE;
  drag.awaiting_status = drag.position_pending = false;
}

void enter_x11(XwaylandRuntime* runtime, xcb_window_t window) {
  auto& drag = runtime->drag_out;
  drag.hovered = window;
  drag.proxy = window;
  if (const auto proxy = read_property(runtime, window, runtime->xdnd_proxy, XCB_ATOM_WINDOW); !proxy.empty()) {
    const auto confirmed = read_property(runtime, proxy.front(), runtime->xdnd_proxy, XCB_ATOM_WINDOW);
    if (!confirmed.empty() && confirmed.front() == proxy.front()) drag.proxy = proxy.front();
  }
  const auto aware = read_property(runtime, drag.proxy, runtime->xdnd_aware, XCB_ATOM_ATOM);
  if (aware.empty() || aware.front() < 3) return;
  drag.target = window;
  drag.version = std::min(kXdndVersion, aware.front());
  std::vector<xcb_atom_t> types;
  const auto add = [&types](xcb_atom_t atom) {
    if (atom != XCB_ATOM_NONE && !std::ranges::contains(types, atom)) types.push_back(atom);
  };
  for (const auto& mime : drag.source->mime_types) {
    add(XwaylandRuntime::intern(runtime->connection, mime.c_str()));
    if (mime == "text/plain;charset=utf-8") add(runtime->utf8_string);
  }
  if (types.size() > 3)
    xcb_change_property(runtime->connection, XCB_PROP_MODE_REPLACE, runtime->dnd.window, runtime->xdnd_type_list,
                        XCB_ATOM_ATOM, 32, static_cast<std::uint32_t>(types.size()), types.data());
  const std::uint32_t more_types = types.size() > 3 ? 1U : 0U;
  types.resize(std::max<std::size_t>(types.size(), 3), XCB_ATOM_NONE);
  send_message(runtime, drag.proxy, drag.target, runtime->xdnd_enter,
               {runtime->dnd.window, (drag.version << 24U) | more_types, types[0], types[1], types[2]});
}

void handle_status(XwaylandRuntime* runtime, const xcb_client_message_event_t& event) {
  auto& drag = runtime->drag_out;
  if (drag.target == XCB_WINDOW_NONE || drag.dropped || event.data.data32[0] != drag.target) return;
  drag.awaiting_status = false;
  const bool accepted = (event.data.data32[1] & 1U) != 0;
  publish_acceptance(runtime, accepted, accepted ? atom_action(runtime, event.data.data32[4]) : 0U);
  if (drag.position_pending) send_position(runtime);
}

void handle_finished(XwaylandRuntime* runtime, const xcb_client_message_event_t& event) {
  auto& drag = runtime->drag_out;
  if (!drag.dropped || event.data.data32[0] != drag.target) return;
  const bool success = drag.version < 5 || (event.data.data32[1] & 1U) != 0;
  if (success && drag.version >= 5 && event.data.data32[2] != XCB_ATOM_NONE)
    publish_acceptance(runtime, true, atom_action(runtime, event.data.data32[2]));
  auto* source = std::exchange(drag, XwaylandDragOut{}).source;
  if (source == nullptr) return;
  if (!success) { cancel_source(source); return; }
  source->role = DataSourceRole::unused;
  if (source->resource != nullptr && source->resource->version >= 3)
    protocol::wl_data_source_send_dnd_finished(*source->resource);
}

}  // namespace

bool xwayland_drag_icon(const XwaylandSurfaceState* role) {
  return role->window != nullptr && role->runtime != nullptr &&
         std::ranges::contains(role->window->window_types, role->runtime->net_wm_window_type_dnd);
}

void xwayland_drag_initialize(XwaylandRuntime* runtime) {
  auto* connection = runtime->connection;
  const auto atom = [connection](const char* name) { return XwaylandRuntime::intern(connection, name); };
  runtime->xdnd_aware = atom("XdndAware");
  runtime->xdnd_proxy = atom("XdndProxy");
  runtime->xdnd_type_list = atom("XdndTypeList");
  runtime->xdnd_enter = atom("XdndEnter");
  runtime->xdnd_position = atom("XdndPosition");
  runtime->xdnd_status = atom("XdndStatus");
  runtime->xdnd_leave = atom("XdndLeave");
  runtime->xdnd_drop = atom("XdndDrop");
  runtime->xdnd_finished = atom("XdndFinished");
  runtime->xdnd_action_copy = atom("XdndActionCopy");
  runtime->xdnd_action_move = atom("XdndActionMove");
  runtime->xdnd_action_ask = atom("XdndActionAsk");
  auto& drag = runtime->drag_in;
  drag.proxy = xcb_generate_id(connection);
  const std::uint32_t override_redirect = 1;
  // InputOnly keeps the proxy out of the scene: Xwayland gives it no surface.
  xcb_create_window(connection, 0, drag.proxy, runtime->screen->root, 0, 0, kProxySize, kProxySize, 0,
                    XCB_WINDOW_CLASS_INPUT_ONLY, XCB_COPY_FROM_PARENT, XCB_CW_OVERRIDE_REDIRECT, &override_redirect);
  xcb_change_property(connection, XCB_PROP_MODE_REPLACE, drag.proxy, runtime->xdnd_aware, XCB_ATOM_ATOM, 32, 1,
                      &kXdndVersion);
}

void xwayland_drag_reset(XwaylandRuntime* runtime) {
  if (runtime->drag_in.unmap_timer >= 0) runtime->loop->remove(runtime->drag_in.unmap_timer);
  delete_x11_source(runtime);
  auto* source = std::exchange(runtime->drag_out, XwaylandDragOut{}).source;
  if (source != nullptr && source->seat->drag_source != source && source->role == DataSourceRole::drag) cancel_source(source);
  runtime->drag_in = {};
  runtime->dnd = {};
  runtime->dnd.runtime = runtime;
}

void xwayland_drag_window_destroyed(XwaylandRuntime* runtime, xcb_window_t window) {
  auto& drag = runtime->drag_out;
  if (drag.hovered != window) return;
  drag.target = XCB_WINDOW_NONE;
  auto* source = drag.dropped ? drag.source : nullptr;
  leave_x11(runtime);
  if (source == nullptr) return;
  drag = {};
  cancel_source(source);
}

void xwayland_drag_source_destroyed(DataSourceState* source) {
  auto* runtime = active_xwayland;
  if (runtime == nullptr || runtime->drag_out.source != source) return;
  runtime->drag_out = {};
}

void xwayland_drag_motion(SeatState* seat, std::uint32_t time) {
  auto* runtime = runtime_for(seat);
  if (runtime == nullptr || !runtime->drag_in.active || runtime->drag_in.released) return;
  const bool over_x11 = seat->hit_target != nullptr && seat->hit_target->resource->client == runtime->client;
  set_proxy_mapped(runtime, !over_x11);
  hover_wayland(runtime, time);
}

void xwayland_drag_button(SeatState* seat, bool pressed) {
  auto* runtime = runtime_for(seat);
  if (runtime == nullptr || !runtime->drag_in.active) return;
  auto& drag = runtime->drag_in;
  if (pressed) {
    if (drag.released) end_drag_in(runtime);
    return;
  }
  if (drag.released || seat->pressed_buttons.size() > 1) return;
  // The source still looks up its drop window after the release, so the proxy outlives it briefly.
  drag.released = true;
  if (drag.proxy_mapped)
    drag.unmap_timer = runtime->loop->add_timer(kProxyUnmapDelayMs, [runtime] {
      runtime->drag_in.unmap_timer = -1;
      set_proxy_mapped(runtime, false);
    });
}

void xwayland_drag_status(DataSourceState* source) {
  auto* selection = source == nullptr ? nullptr : source->xwayland_selection;
  auto* runtime = selection == nullptr ? nullptr : selection->runtime;
  if (runtime == nullptr || runtime->connection == nullptr || selection != &runtime->dnd) return;
  send_status(runtime);
}

void xwayland_drag_finished(DataSourceState* source, std::uint32_t action) {
  auto* selection = source->xwayland_selection;
  auto* runtime = selection == nullptr ? nullptr : selection->runtime;
  if (runtime == nullptr || runtime->connection == nullptr || selection != &runtime->dnd) return;
  auto& drag = runtime->drag_in;
  const auto x11_source = std::exchange(drag.source, static_cast<xcb_window_t>(XCB_WINDOW_NONE));
  if (x11_source == XCB_WINDOW_NONE) return;
  send_message(runtime, x11_source, x11_source, runtime->xdnd_finished,
               {drag.proxy, action != 0 ? 1U : 0U, action_atom(runtime, action), 0, 0});
}

void xwayland_drag_hover(SeatState* seat, SurfaceState* hit) {
  auto* runtime = runtime_for(seat);
  auto* source = seat->drag_source;
  if (runtime == nullptr || source == nullptr || source->resource == nullptr) return;
  auto& drag = runtime->drag_out;
  auto* top = root(hit);
  const auto* role = top == nullptr ? nullptr : top->xwayland_surface;
  const auto* window = role == nullptr ? nullptr : role->window;
  if (drag.source != source) {
    if (window == nullptr) return;
    // A previous drop that never got its XdndFinished ends here.
    auto* stale = std::exchange(drag, XwaylandDragOut{}).source;
    if (stale != nullptr && stale->role == DataSourceRole::drag) cancel_source(stale);
    drag.source = source;
    // Unknown until XFIXES reports the claim; an older time would make requests look stale.
    runtime->dnd.timestamp = XCB_CURRENT_TIME;
    xcb_set_selection_owner(runtime->connection, runtime->dnd.window, runtime->xdnd_selection, XCB_CURRENT_TIME);
  }
  const auto id = window == nullptr ? static_cast<xcb_window_t>(XCB_WINDOW_NONE) : window->id;
  if (id != drag.hovered) {
    leave_x11(runtime);
    if (window != nullptr) enter_x11(runtime, id);
  }
  if (drag.target == XCB_WINDOW_NONE) return;
  std::int32_t local_x = 0, local_y = 0;
  surface_local_from_global(top, seat->pointer_x, seat->pointer_y, &local_x, &local_y);
  drag.x = window->client_bounds.x + static_cast<std::int32_t>(std::lround(local_x * runtime->scale()));
  drag.y = window->client_bounds.y + static_cast<std::int32_t>(std::lround(local_y * runtime->scale()));
  send_position(runtime);
}

bool xwayland_drag_drop(SeatState* seat, bool drop) {
  auto* runtime = runtime_for(seat);
  if (runtime == nullptr || runtime->drag_out.source == nullptr || runtime->drag_out.source != seat->drag_source) return false;
  auto& drag = runtime->drag_out;
  if (!drop || drag.target == XCB_WINDOW_NONE || !drag.accepted) {
    leave_x11(runtime);
    drag = {};
    return false;
  }
  drag.dropped = true;
  send_message(runtime, drag.proxy, drag.target, runtime->xdnd_drop,
               {runtime->dnd.window, 0, runtime->dnd.timestamp, 0, 0});
  return true;
}

bool handle_xwayland_drag_event(XwaylandRuntime* runtime, xcb_generic_event_t* generic) {
  auto* seat = seat_of(runtime);
  if (seat == nullptr || runtime->connection == nullptr) return false;
  const auto type = generic->response_type & 0x7fU;
  if (runtime->xfixes != nullptr && runtime->xfixes->present != 0 &&
      type == runtime->xfixes->first_event + XCB_XFIXES_SELECTION_NOTIFY) {
    const auto* event = reinterpret_cast<const xcb_xfixes_selection_notify_event_t*>(generic);
    if (event->selection != runtime->xdnd_selection || event->owner == runtime->dnd.window) return false;
    runtime->dnd.owner = event->owner;
    if (event->owner == XCB_WINDOW_NONE) {
      end_drag_in(runtime);
      return true;
    }
    runtime->dnd.timestamp = event->timestamp;
    const bool pressed_on_x11 = seat->pointer_grab != nullptr && !seat->pressed_buttons.empty() &&
                                seat->pointer_grab->resource->client == runtime->client;
    if (!pressed_on_x11 || seat->drag_origin != nullptr) return true;
    end_drag_in(runtime);
    runtime->drag_in.active = true;
    xwayland_drag_motion(seat, 0);
    return true;
  }
  if (type != XCB_CLIENT_MESSAGE) return false;
  const auto& event = *reinterpret_cast<const xcb_client_message_event_t*>(generic);
  if (event.window == runtime->drag_in.proxy && event.window != XCB_WINDOW_NONE) {
    if (event.type == runtime->xdnd_enter) handle_enter(runtime, event);
    else if (event.type == runtime->xdnd_position) handle_position(runtime, event);
    else if (event.type == runtime->xdnd_drop) handle_drop(runtime, event);
    else if (event.type == runtime->xdnd_leave && event.data.data32[0] == runtime->drag_in.source) {
      delete_x11_source(runtime);
      runtime->drag_in.source = XCB_WINDOW_NONE;
      if (runtime->drag_in.released) end_drag_in(runtime);
    }
    return true;
  }
  if (event.window == runtime->dnd.window && event.window != XCB_WINDOW_NONE) {
    if (event.type == runtime->xdnd_status) handle_status(runtime, event);
    else if (event.type == runtime->xdnd_finished) handle_finished(runtime, event);
    return true;
  }
  return false;
}

}  // namespace zwwm::detail

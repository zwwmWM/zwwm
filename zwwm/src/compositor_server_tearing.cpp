#include "compositor_server_internal.hpp"

#include <tearing-control-zwayland-server.hpp>
#include <zwwm-tearing-control-v1-zwayland-server.hpp>

#include <algorithm>
#include <array>
#include <memory>
#include <optional>

namespace zwwm::detail {

namespace protocol = zwayland::generated;

struct TearingControlState {
  SurfaceState* surface = nullptr;
  std::shared_ptr<bool> surface_alive;
};

struct ZwwmTearingState {
  zwayland::server::Resource* resource = nullptr;
  SurfaceState* surface = nullptr;
  std::shared_ptr<bool> surface_alive;
  std::optional<std::array<std::uint32_t, 2>> sent_capabilities, sent_presentation;
};

namespace {

template <typename State>
SurfaceState* live_surface(zwayland::server::Resource& resource) {
  auto* state = resource.data<State>();
  return state != nullptr && *state->surface_alive ? state->surface : nullptr;
}

struct TearingControlHandler {
  void set_presentation_hint(zwayland::server::Client&, zwayland::server::Resource& resource, std::uint32_t hint) {
    if (hint > protocol::WP_TEARING_CONTROL_V1_PRESENTATION_HINT_ASYNC) {
      resource.post_error(protocol::WL_DISPLAY_ERROR_INVALID_METHOD, "invalid presentation hint");
      return;
    }
    if (auto* surface = live_surface<TearingControlState>(resource))
      surface->pending_tearing = hint == protocol::WP_TEARING_CONTROL_V1_PRESENTATION_HINT_ASYNC ? TearingMode::async
                                                                                                  : TearingMode::vsync;
  }
  void destroy(zwayland::server::Client&, zwayland::server::Resource& resource) { resource.destroy(); }
};

struct TearingControlManagerHandler {
  void destroy(zwayland::server::Client&, zwayland::server::Resource& resource) { resource.destroy(); }
  void get_tearing_control(zwayland::server::Client& client, zwayland::server::Resource& manager, std::uint32_t id,
                           zwayland::server::Resource* surface_resource) {
    auto* surface = compositor_surface_from_resource(surface_resource);
    if (surface == nullptr) {
      manager.post_error(protocol::WL_DISPLAY_ERROR_INVALID_OBJECT, "not a zwwm wl_surface for this client");
      return;
    }
    if (surface->tearing_control != nullptr) {
      manager.post_error(protocol::WP_TEARING_CONTROL_MANAGER_V1_ERROR_TEARING_CONTROL_EXISTS,
                         "surface already has a wp_tearing_control_v1");
      return;
    }
    auto* resource = client.create_resource(&protocol::wp_tearing_control_v1_interface, id, manager.version);
    auto* state = new TearingControlState{surface, surface->alive};
    surface->tearing_control = state;
    resource->set_data(state);
    resource->set_handler(protocol::wp_tearing_control_v1_handler(TearingControlHandler{}));
    resource->set_destroy_handler([](zwayland::server::Resource& destroyed) {
      auto* data = destroyed.data<TearingControlState>();
      if (data == nullptr) return;
      if (*data->surface_alive && data->surface->tearing_control == data) {
        data->surface->tearing_control = nullptr;
        data->surface->pending_tearing = TearingMode::vsync;
      }
      delete data;
    });
  }
};

struct ZwwmTearingControlHandler {
  void set_mode(zwayland::server::Client&, zwayland::server::Resource& resource, std::uint32_t mode) {
    if (mode > protocol::ZWWM_TEARING_CONTROL_V1_MODE_ADAPTIVE) {
      resource.post_error(protocol::ZWWM_TEARING_CONTROL_V1_ERROR_INVALID_MODE, "invalid tearing mode");
      return;
    }
    auto* surface = live_surface<ZwwmTearingState>(resource);
    if (surface == nullptr) return;
    surface->pending_tearing = static_cast<TearingMode>(mode);
    // A later tearing request starts a fresh run of presentation events.
    resource.data<ZwwmTearingState>()->sent_presentation.reset();
  }
  void destroy(zwayland::server::Client&, zwayland::server::Resource& resource) { resource.destroy(); }
};

struct ZwwmTearingControlManagerHandler {
  void destroy(zwayland::server::Client&, zwayland::server::Resource& resource) { resource.destroy(); }
  void get_tearing_control(zwayland::server::Client& client, zwayland::server::Resource& manager, std::uint32_t id,
                           zwayland::server::Resource* surface_resource) {
    auto* surface = compositor_surface_from_resource(surface_resource);
    if (surface == nullptr) {
      manager.post_error(protocol::ZWWM_TEARING_CONTROL_MANAGER_V1_ERROR_INVALID_SURFACE,
                         "not a zwwm wl_surface for this client");
      return;
    }
    if (surface->zwwm_tearing != nullptr) {
      manager.post_error(protocol::ZWWM_TEARING_CONTROL_MANAGER_V1_ERROR_TEARING_CONTROL_EXISTS,
                         "surface already has a zwwm_tearing_control_v1");
      return;
    }
    auto* resource = client.create_resource(&protocol::zwwm_tearing_control_v1_interface, id, manager.version);
    auto* state = new ZwwmTearingState{resource, surface, surface->alive, std::nullopt, std::nullopt};
    surface->zwwm_tearing = state;
    resource->set_data(state);
    resource->set_handler(protocol::zwwm_tearing_control_v1_handler(ZwwmTearingControlHandler{}));
    resource->set_destroy_handler([](zwayland::server::Resource& destroyed) {
      auto* data = destroyed.data<ZwwmTearingState>();
      if (data == nullptr) return;
      if (*data->surface_alive && data->surface->zwwm_tearing == data) {
        data->surface->zwwm_tearing = nullptr;
        data->surface->pending_tearing = TearingMode::vsync;
      }
      delete data;
    });
    send_tearing_capabilities(surface);
  }
};

}  // namespace

void bind_tearing_control_manager(zwayland::server::Client* client, void*, std::uint32_t version, std::uint32_t id) {
  auto* resource = client->create_resource(&protocol::wp_tearing_control_manager_v1_interface, id, std::min(version, 1U));
  resource->set_handler(protocol::wp_tearing_control_manager_v1_handler(TearingControlManagerHandler{}));
}

void bind_zwwm_tearing_control_manager(zwayland::server::Client* client, void*, std::uint32_t version,
                                       std::uint32_t id) {
  auto* resource =
      client->create_resource(&protocol::zwwm_tearing_control_manager_v1_interface, id, std::min(version, 1U));
  resource->set_handler(protocol::zwwm_tearing_control_manager_v1_handler(ZwwmTearingControlManagerHandler{}));
}

void send_tearing_capabilities(SurfaceState* surface) {
  auto* state = surface == nullptr ? nullptr : surface->zwwm_tearing;
  if (state == nullptr) return;
  const auto* output = surface->observer == nullptr || !surface->entered_output ? nullptr
                     : output_state(surface->observer, surface->entered_output);
  std::array<std::uint32_t, 2> capabilities{0, static_cast<std::uint32_t>(TearingReason::disabled)};
  if (output != nullptr && output->info.tearing_allowed && !output->info.async_flips)
    capabilities[1] = static_cast<std::uint32_t>(TearingReason::unsupported);
  else if (output != nullptr && output->info.tearing_allowed)
    capabilities = {protocol::ZWWM_TEARING_CONTROL_V1_CAPABILITY_ASYNC |
                        protocol::ZWWM_TEARING_CONTROL_V1_CAPABILITY_ADAPTIVE,
                    static_cast<std::uint32_t>(TearingReason::none)};
  if (state->sent_capabilities == capabilities) return;
  state->sent_capabilities = capabilities;
  protocol::zwwm_tearing_control_v1_send_capabilities(*state->resource, capabilities[0], capabilities[1]);
}

void tearing_output_changed(Observer* observer) {
  if (observer == nullptr || observer->surfaces == nullptr) return;
  for (auto* surface : *observer->surfaces)
    if (*surface->alive) send_tearing_capabilities(surface);
}

void send_tearing_presentation(SurfaceState* surface, bool torn, TearingReason reason) {
  auto* state = surface->zwwm_tearing;
  if (state == nullptr || surface->current_tearing == TearingMode::vsync) return;
  const std::array<std::uint32_t, 2> presentation{
      torn ? protocol::ZWWM_TEARING_CONTROL_V1_MODE_ASYNC : protocol::ZWWM_TEARING_CONTROL_V1_MODE_VSYNC,
      static_cast<std::uint32_t>(torn ? TearingReason::none : reason)};
  if (state->sent_presentation == presentation) return;
  state->sent_presentation = presentation;
  protocol::zwwm_tearing_control_v1_send_presentation(*state->resource, presentation[0], presentation[1]);
}

}  // namespace zwwm::detail

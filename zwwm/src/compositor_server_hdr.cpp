#include "compositor_server_internal.hpp"

#include <zwayland/server/display.hpp>
#include <wayland-zwayland-server.hpp>
#include <zwwm-hdr-v1-zwayland-server.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>

namespace protocol = zwayland::generated;

namespace zwwm::detail {

struct HdrSurfaceState {
  zwayland::server::Resource* resource = nullptr;
  SurfaceState* surface = nullptr;
  std::shared_ptr<bool> surface_alive;
  std::optional<renderer::ImageDescription> pending;
  std::optional<std::array<std::uint32_t, 4>> sent;
  std::optional<renderer::Primaries> mastering_primaries;
  std::uint32_t mastering_minimum = 0, mastering_maximum = 0, max_cll = 0, max_fall = 0;
};

namespace {

using renderer::TransferFunction;

struct HdrOutputState {
  Observer* observer = nullptr;
  OutputState* output = nullptr;
};

constexpr renderer::Chromaticity kD65{0.3127, 0.3290};
constexpr renderer::Chromaticity kIlluminantC{0.310, 0.316};

std::optional<renderer::Primaries> primaries_for(std::uint32_t name) {
  switch (name) {
    case protocol::ZWWM_HDR_MANAGER_V1_PRIMARIES_BT709: return renderer::kBt709Primaries;
    case protocol::ZWWM_HDR_MANAGER_V1_PRIMARIES_BT2020: return renderer::kBt2020Primaries;
    case protocol::ZWWM_HDR_MANAGER_V1_PRIMARIES_DISPLAY_P3:
      return renderer::kDisplayP3Primaries;
    case protocol::ZWWM_HDR_MANAGER_V1_PRIMARIES_DCI_P3:
      return renderer::Primaries{{0.680, 0.320}, {0.265, 0.690}, {0.150, 0.060}, {0.314, 0.351}};
    case protocol::ZWWM_HDR_MANAGER_V1_PRIMARIES_ADOBE_RGB:
      return renderer::Primaries{{0.64, 0.33}, {0.21, 0.71}, {0.15, 0.06}, kD65};
    case protocol::ZWWM_HDR_MANAGER_V1_PRIMARIES_PAL:
      return renderer::Primaries{{0.64, 0.33}, {0.29, 0.60}, {0.15, 0.06}, kD65};
    case protocol::ZWWM_HDR_MANAGER_V1_PRIMARIES_PAL_M:
      return renderer::Primaries{{0.67, 0.33}, {0.21, 0.71}, {0.14, 0.08}, kIlluminantC};
    case protocol::ZWWM_HDR_MANAGER_V1_PRIMARIES_NTSC:
      return renderer::Primaries{{0.630, 0.340}, {0.310, 0.595}, {0.155, 0.070}, kD65};
    case protocol::ZWWM_HDR_MANAGER_V1_PRIMARIES_GENERIC_FILM:
      return renderer::Primaries{{0.681, 0.319}, {0.243, 0.692}, {0.145, 0.049}, kIlluminantC};
    case protocol::ZWWM_HDR_MANAGER_V1_PRIMARIES_ACES_AP0: return renderer::kAcesAp0Primaries;
    case protocol::ZWWM_HDR_MANAGER_V1_PRIMARIES_ACES_AP1: return renderer::kAcesAp1Primaries;
    default: return std::nullopt;
  }
}

std::optional<renderer::ImageDescription> encoding_for(std::uint32_t transfer, std::uint32_t exponent) {
  renderer::ImageDescription description;
  description.minimum_luminance = 0.0;
  const auto power = [&](double value) {
    description.transfer = TransferFunction::power;
    description.exponent = value;
  };
  switch (transfer) {
    case protocol::ZWWM_HDR_MANAGER_V1_TRANSFER_SRGB: break;
    case protocol::ZWWM_HDR_MANAGER_V1_TRANSFER_LINEAR: description.transfer = TransferFunction::linear; break;
    case protocol::ZWWM_HDR_MANAGER_V1_TRANSFER_GAMMA:
      if (exponent < 10000 || exponent > 100000) return std::nullopt;
      power(exponent / 10000.0);
      break;
    case protocol::ZWWM_HDR_MANAGER_V1_TRANSFER_PQ:
      description.transfer = TransferFunction::pq;
      description.maximum_luminance = renderer::kPqMaximumLuminance;
      description.reference_luminance = renderer::kReferenceWhite;
      break;
    case protocol::ZWWM_HDR_MANAGER_V1_TRANSFER_HLG:
      description.transfer = TransferFunction::hlg;
      description.maximum_luminance = 1000.0;
      description.reference_luminance = renderer::kReferenceWhite;
      break;
    case protocol::ZWWM_HDR_MANAGER_V1_TRANSFER_BT1886:
      power(2.4);
      description.maximum_luminance = 100.0;
      description.reference_luminance = 100.0;
      break;
    case protocol::ZWWM_HDR_MANAGER_V1_TRANSFER_GAMMA22: power(2.2); break;
    case protocol::ZWWM_HDR_MANAGER_V1_TRANSFER_GAMMA28: power(2.8); break;
    case protocol::ZWWM_HDR_MANAGER_V1_TRANSFER_SCRGB:
      description.transfer = TransferFunction::linear;
      description.reference_luminance = renderer::kReferenceWhite;
      break;
    case protocol::ZWWM_HDR_MANAGER_V1_TRANSFER_ACESCC: description.transfer = TransferFunction::acescc; break;
    case protocol::ZWWM_HDR_MANAGER_V1_TRANSFER_ACESCCT: description.transfer = TransferFunction::acescct; break;
    default: return std::nullopt;
  }
  return description;
}

renderer::Primaries chromaticities(std::int32_t r_x, std::int32_t r_y, std::int32_t g_x, std::int32_t g_y,
                                   std::int32_t b_x, std::int32_t b_y, std::int32_t w_x, std::int32_t w_y) {
  const auto value = [](std::int32_t scaled) { return scaled / 1000000.0; };
  return {{value(r_x), value(r_y)}, {value(g_x), value(g_y)}, {value(b_x), value(b_y)}, {value(w_x), value(w_y)}};
}

OutputState* find_output(Observer* observer, OutputId id) {
  if (observer == nullptr || observer->outputs == nullptr || !id) return nullptr;
  for (auto& output : *observer->outputs) if (output->info.id == id) return output.get();
  return nullptr;
}

OutputState* surface_hdr_output(SurfaceState* surface) {
  auto* observer = surface->observer;
  if (auto* output = find_output(observer, surface->entered_output)) return output;
  if (auto* output = find_output(observer, surface_output(root(surface)))) return output;
  if (observer != nullptr && observer->outputs != nullptr && !observer->outputs->empty())
    return observer->outputs->front().get();
  return nullptr;
}

bool output_hdr(const OutputState* output) { return output != nullptr && output->info.hdr; }

void send_output_state(zwayland::server::Resource& resource, const OutputState* output) {
  const bool hdr = output_hdr(output);
  protocol::zwwm_hdr_output_v1_send_hdr(resource, hdr ? 1U : 0U);
  if (hdr)
    protocol::zwwm_hdr_output_v1_send_luminance(resource, output->info.sdr_white, output->info.max_luminance,
                                                output->info.min_luminance);
  else
    protocol::zwwm_hdr_output_v1_send_luminance(resource, 80, 80, 2000);
  if (resource.version >= 2) {
    if (output != nullptr)
      protocol::zwwm_hdr_output_v1_send_support(resource, output->info.hdr_support, output->info.display_peak,
                                                output->info.hdr_blocker);
    else
      protocol::zwwm_hdr_output_v1_send_support(resource, 0, 0, "");
  }
  protocol::zwwm_hdr_output_v1_send_done(resource);
}

void send_preferred(HdrSurfaceState* state) {
  auto* output = surface_hdr_output(state->surface);
  const std::array<std::uint32_t, 4> preferred =
      output_hdr(output) ? std::array<std::uint32_t, 4>{protocol::ZWWM_HDR_MANAGER_V1_TRANSFER_PQ,
                                                        protocol::ZWWM_HDR_MANAGER_V1_PRIMARIES_BT2020,
                                                        output->info.sdr_white, output->info.max_luminance}
                         : std::array<std::uint32_t, 4>{protocol::ZWWM_HDR_MANAGER_V1_TRANSFER_SRGB,
                                                        protocol::ZWWM_HDR_MANAGER_V1_PRIMARIES_BT709, 80, 80};
  if (state->sent == preferred) return;
  state->sent = preferred;
  protocol::zwwm_hdr_surface_v1_send_preferred(*state->resource, preferred[0], preferred[1], preferred[2], preferred[3]);
}

struct HdrOutputHandler {
  void destroy(zwayland::server::Client&, zwayland::server::Resource& resource) { resource.destroy(); }
};

void get_hdr_output(zwayland::server::Client& client, zwayland::server::Resource& manager, std::uint32_t id,
                    zwayland::server::Resource* output_resource) {
  auto* resource = client.create_resource(&protocol::zwwm_hdr_output_v1_interface, id, manager.version);
  auto* output = output_resource == nullptr ? nullptr : output_resource->data<OutputState>();
  if (output != nullptr && output->retired) output = nullptr;
  auto* state = new HdrOutputState{manager.data<Observer>(), output};
  if (output != nullptr) output->hdr_resources.push_back(resource);
  resource->set_data(state);
  resource->set_handler(protocol::zwwm_hdr_output_v1_handler(HdrOutputHandler{}));
  resource->set_destroy_handler([](zwayland::server::Resource& destroyed) {
    auto* data = destroyed.data<HdrOutputState>();
    if (data == nullptr) return;
    if (data->output != nullptr) std::erase(data->output->hdr_resources, &destroyed);
    delete data;
  });
  send_output_state(*resource, output);
}

bool inert(zwayland::server::Resource& resource, HdrSurfaceState* state) {
  if (state != nullptr && *state->surface_alive) return false;
  resource.post_error(protocol::ZWWM_HDR_SURFACE_V1_ERROR_INERT, "wl_surface no longer exists");
  return true;
}

void stage(HdrSurfaceState* state) {
  auto& description = state->pending;
  const bool plain = description && description->view == renderer::View::none &&
                     description->transfer == TransferFunction::srgb &&
                     description->primaries == renderer::kBt709Primaries &&
                     description->reference_luminance == description->maximum_luminance;
  state->surface->pending_image_description = plain ? std::nullopt : description;
  state->surface->image_description_changed = true;
}

struct HdrSurfaceHandler {
  void destroy(zwayland::server::Client&, zwayland::server::Resource& resource) { resource.destroy(); }
  void set_encoding(zwayland::server::Client&, zwayland::server::Resource& resource, std::uint32_t transfer,
                    std::uint32_t primaries, std::uint32_t exponent) {
    auto* state = resource.data<HdrSurfaceState>();
    if (inert(resource, state)) return;
    auto description = encoding_for(transfer, exponent);
    if (!description) {
      resource.post_error(protocol::ZWWM_HDR_SURFACE_V1_ERROR_INVALID_TRANSFER, "invalid transfer");
      return;
    }
    const auto named = primaries_for(primaries);
    if (!named) {
      resource.post_error(protocol::ZWWM_HDR_SURFACE_V1_ERROR_INVALID_PRIMARIES, "invalid primaries");
      return;
    }
    description->primaries = *named;
    if (state->pending) description->view = state->pending->view;
    state->pending = description;
    stage(state);
  }
  void set_luminance(zwayland::server::Client&, zwayland::server::Resource& resource, std::uint32_t white,
                     std::uint32_t peak) {
    auto* state = resource.data<HdrSurfaceState>();
    if (inert(resource, state)) return;
    if (white == 0 || peak == 0) {
      resource.post_error(protocol::ZWWM_HDR_SURFACE_V1_ERROR_INVALID_LUMINANCE, "white and peak must be above zero");
      return;
    }
    if (!state->pending) state->pending = renderer::ImageDescription{};
    state->pending->reference_luminance = white;
    if (state->pending->transfer != TransferFunction::pq) state->pending->maximum_luminance = peak;
    stage(state);
  }
  void set_primaries(zwayland::server::Client&, zwayland::server::Resource& resource, std::int32_t r_x,
                     std::int32_t r_y, std::int32_t g_x, std::int32_t g_y, std::int32_t b_x, std::int32_t b_y,
                     std::int32_t w_x, std::int32_t w_y) {
    auto* state = resource.data<HdrSurfaceState>();
    if (inert(resource, state)) return;
    const auto primaries = chromaticities(r_x, r_y, g_x, g_y, b_x, b_y, w_x, w_y);
    if (!renderer::valid_primaries(primaries)) {
      resource.post_error(protocol::ZWWM_HDR_SURFACE_V1_ERROR_INVALID_PRIMARIES, "primaries do not form a valid gamut");
      return;
    }
    if (!state->pending) state->pending = renderer::ImageDescription{};
    state->pending->primaries = primaries;
    stage(state);
  }
  void set_mastering(zwayland::server::Client&, zwayland::server::Resource& resource, std::int32_t r_x,
                     std::int32_t r_y, std::int32_t g_x, std::int32_t g_y, std::int32_t b_x, std::int32_t b_y,
                     std::int32_t w_x, std::int32_t w_y, std::uint32_t minimum, std::uint32_t maximum) {
    auto* state = resource.data<HdrSurfaceState>();
    if (inert(resource, state)) return;
    const auto primaries = chromaticities(r_x, r_y, g_x, g_y, b_x, b_y, w_x, w_y);
    if (!renderer::valid_primaries(primaries)) {
      resource.post_error(protocol::ZWWM_HDR_SURFACE_V1_ERROR_INVALID_PRIMARIES, "primaries do not form a valid gamut");
      return;
    }
    if (maximum == 0 || maximum <= minimum / 10000.0) {
      resource.post_error(protocol::ZWWM_HDR_SURFACE_V1_ERROR_INVALID_LUMINANCE, "mastering maximum must be above the minimum");
      return;
    }
    state->mastering_primaries = primaries;
    state->mastering_minimum = minimum;
    state->mastering_maximum = maximum;
  }
  void set_content_light(zwayland::server::Client&, zwayland::server::Resource& resource, std::uint32_t max_cll,
                         std::uint32_t max_fall) {
    auto* state = resource.data<HdrSurfaceState>();
    if (inert(resource, state)) return;
    if (max_cll != 0 && max_fall > max_cll) {
      resource.post_error(protocol::ZWWM_HDR_SURFACE_V1_ERROR_INVALID_LUMINANCE, "max_fall exceeds max_cll");
      return;
    }
    state->max_cll = max_cll;
    state->max_fall = max_fall;
  }
  void set_view(zwayland::server::Client&, zwayland::server::Resource& resource, std::uint32_t view) {
    auto* state = resource.data<HdrSurfaceState>();
    if (inert(resource, state)) return;
    if (view > protocol::ZWWM_HDR_MANAGER_V1_VIEW_ACES_2_0) {
      resource.post_error(protocol::ZWWM_HDR_SURFACE_V1_ERROR_INVALID_VIEW, "invalid view");
      return;
    }
    if (!state->pending) state->pending = renderer::ImageDescription{};
    state->pending->view = static_cast<renderer::View>(view);
    stage(state);
  }
  void reset(zwayland::server::Client&, zwayland::server::Resource& resource) {
    auto* state = resource.data<HdrSurfaceState>();
    if (inert(resource, state)) return;
    state->pending.reset();
    stage(state);
  }
};

void get_hdr_surface(zwayland::server::Client& client, zwayland::server::Resource& manager, std::uint32_t id,
                     zwayland::server::Resource* surface_resource) {
  auto* surface = compositor_surface_from_resource(surface_resource);
  if (surface == nullptr) {
    manager.post_error(protocol::ZWWM_HDR_MANAGER_V1_ERROR_INVALID_SURFACE, "not a zwwm wl_surface for this client");
    return;
  }
  if (surface->hdr_surface != nullptr) {
    manager.post_error(protocol::ZWWM_HDR_MANAGER_V1_ERROR_SURFACE_EXISTS, "surface already has a zwwm_hdr_surface_v1");
    return;
  }
  auto* resource = client.create_resource(&protocol::zwwm_hdr_surface_v1_interface, id, manager.version);
  auto* state = new HdrSurfaceState;
  state->resource = resource;
  state->surface = surface;
  state->surface_alive = surface->alive;
  surface->hdr_surface = state;
  resource->set_data(state);
  resource->set_handler(protocol::zwwm_hdr_surface_v1_handler(HdrSurfaceHandler{}));
  resource->set_destroy_handler([](zwayland::server::Resource& destroyed) {
    auto* data = destroyed.data<HdrSurfaceState>();
    if (data == nullptr) return;
    if (*data->surface_alive && data->surface->hdr_surface == data) {
      data->surface->hdr_surface = nullptr;
      data->surface->pending_image_description.reset();
      data->surface->image_description_changed = true;
    }
    delete data;
  });
  send_preferred(state);
}

struct HdrManagerHandler {
  void destroy(zwayland::server::Client&, zwayland::server::Resource& resource) { resource.destroy(); }
  void get_output(zwayland::server::Client& client, zwayland::server::Resource& resource, std::uint32_t id,
                  zwayland::server::Resource* output) {
    get_hdr_output(client, resource, id, output);
  }
  void get_surface(zwayland::server::Client& client, zwayland::server::Resource& resource, std::uint32_t id,
                   zwayland::server::Resource* surface) {
    get_hdr_surface(client, resource, id, surface);
  }
};

}  // namespace

void bind_hdr_manager(zwayland::server::Client* client, void* data, std::uint32_t version, std::uint32_t id) {
  auto* resource = client->create_resource(&protocol::zwwm_hdr_manager_v1_interface, id, version);
  resource->set_data(static_cast<Observer*>(data));
  resource->set_handler(protocol::zwwm_hdr_manager_v1_handler(HdrManagerHandler{}));
}

void send_preferred_hdr(SurfaceState* surface) {
  if (surface != nullptr && surface->hdr_surface != nullptr) send_preferred(surface->hdr_surface);
}

void hdr_output_changed(Observer* observer, OutputState* output) {
  if (output == nullptr) return;
  for (auto* resource : output->hdr_resources) send_output_state(*resource, output);
  if (observer == nullptr || observer->surfaces == nullptr) return;
  for (auto* surface : *observer->surfaces) send_preferred_hdr(surface);
}

void detach_hdr_outputs(OutputState* output) {
  if (output == nullptr) return;
  for (auto* resource : output->hdr_resources)
    if (auto* state = resource->data<HdrOutputState>()) state->output = nullptr;
  output->hdr_resources.clear();
}

}  // namespace zwwm::detail

#include <zwwm-ui/controls.hpp>
#include <zwwm-ui/theme.hpp>

#include <vw/app.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

constexpr float kWidth = 480.0F;
constexpr float kPadding = 18.0F;
constexpr float kScreenGap = 24.0F;

// One packet is one message; the compositor closes the socket once the errors are fixed.
bool receive(std::string& message) {
  std::array<char, 4096> buffer;
  const ssize_t count = read(STDIN_FILENO, buffer.data(), buffer.size());
  if (count < 0 && (errno == EINTR || errno == EAGAIN)) return false;
  // vw's threads and surfaces are still up; skip static destructors.
  if (count <= 0) std::_Exit(EXIT_SUCCESS);
  message.assign(buffer.data(), static_cast<std::size_t>(count));
  return true;
}

void build(vw::Ui& ui, const vw::Output& output, const std::string& message) {
  const float width = std::clamp(static_cast<float>(output.width) - 2 * kScreenGap, 160.0F, kWidth);
  const float inner = width - 2 * kPadding;
  const zwui::Theme& theme = zwui::theme();

  vw::Widget card = ui.rectangle({.width = width, .height = 1.0F, .radius = theme.radius, .color = theme.window,
                                  .border_width = 1.0F, .border_color = theme.danger});
  const vw::Widget title = zwui::label(ui, {.text = "Configuration error", .size = 15.0F,
                                            .weight = vw::weight::semibold, .color = theme.danger,
                                            .max_width = inner});
  const vw::Widget body = zwui::label(ui, {.text = message, .max_width = inner, .max_lines = 12});
  const vw::Widget text = ui.column({title, body}, {.gap = 6.0F, .width = inner, .align = vw::Align::start});
  // The card is drawn first to sit below the text, before the text's height is known.
  card.height = text.height + 2 * kPadding;
  ui.scene().rectangles[card.begin].height = card.height;

  ui.stack({card, text}, {.clip = false});

  // An empty input region lets clicks through; an unplugged monitor must not end the program.
  ui.surface({.width = width, .height = card.height, .anchor = vw::anchor::top, .layer = vw::Layer::overlay,
              .margin = {static_cast<std::int32_t>(kScreenGap), 0, 0, 0}, .surface_namespace = "zwwm-notify",
              .input_regions = std::vector<std::array<std::int32_t, 4>>{}, .on_closed = [] {},
              .refresh_interval = 3600});
}

}  // namespace

int main() {
  if (isatty(STDIN_FILENO) != 0) {
    std::fputs("zwwm-notify: started by zwwm to show configuration errors\n", stderr);
    return EXIT_FAILURE;
  }
  try {
    std::string message;
    while (!receive(message)) {}
    vw::App app;
    app.per_output([&message](vw::Ui& ui, const vw::Output& output) { build(ui, output, message); }, 16);
    app.on_event(STDIN_FILENO, [&message] { return receive(message); });
    app.on_event(zwui::theme_event_fd(), zwui::drain_theme_events);
    return app.run();
  } catch (const std::exception& error) {
    std::fprintf(stderr, "zwwm-notify: %s\n", error.what());
    return EXIT_FAILURE;
  }
}

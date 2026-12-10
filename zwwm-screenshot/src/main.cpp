#include "clipboard.hpp"

#include <zwwm-ui/pixels.hpp>
#include <zwwm-ui/selection.hpp>

#include <vw/app.hpp>
#include <vw/capture.hpp>

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

namespace fs = std::filesystem;

constexpr const char* kUsage = R"(usage: zwwm-screenshot [MODE] [OPTIONS]

Modes:
  (none), region   drag a region; a click takes the window under it
  window           click a window
  screen           click a screen
  output           capture an output at once, without choosing
  pick             pick a colour; prints and copies #rrggbb

Options:
  -o, --file PATH  save to PATH ("-" writes a PNG to stdout);
                   default ~/Pictures/Screenshots/Screenshot_<time>.png
      --output NAME  the output for `output` mode (default: the first)
      --cursor     include the pointer
      --delay SEC  wait before capturing
      --no-save    only copy to the clipboard
      --no-copy    only save
  -h, --help
)";

struct Settings {
  std::string mode = "region";
  std::optional<fs::path> file;
  std::string output;
  bool cursor = false;
  bool save = true;
  bool copy = true;
  double delay = 0.0;
};

std::string executable_path(const char* argv0) {
  std::error_code error;
  const fs::path self = fs::read_symlink("/proc/self/exe", error);
  if (!error && !self.empty()) return self.string();
  const fs::path given = argv0;
  return given.has_parent_path() ? fs::absolute(given, error).string() : std::string(argv0);
}

[[noreturn]] void leave(int code) {
  std::fflush(stdout);
  std::fflush(stderr);
  // vw's threads and surfaces are still up; skip static destructors.
  std::_Exit(code);
}

int deliver(const Settings& settings, const std::string& self, const vw::Bitmap& image) {
  if (image.empty()) {
    std::fprintf(stderr, "zwwm-screenshot: the capture is empty\n");
    return EXIT_FAILURE;
  }
  int status = EXIT_SUCCESS;
  const std::string png = zwui::encode(image, "png");
  if (settings.file && settings.file->string() == "-") {
    if (std::fwrite(png.data(), 1, png.size(), stdout) != png.size()) status = EXIT_FAILURE;
  } else if (settings.save) {
    fs::path path = settings.file.value_or(zwui::pictures_directory() / "Screenshots" / zwui::timestamped_name("png"));
    std::string extension = path.extension().string();
    if (!extension.empty()) extension.erase(0, 1);
    if (!zwui::supported_extension(extension)) {
      extension = "png";
      path += ".png";
    }
    std::error_code error;
    if (path.has_parent_path()) fs::create_directories(path.parent_path(), error);
    if (zwui::write_private(path, extension == "png" ? png : zwui::encode(image, extension))) {
      std::printf("%s\n", path.c_str());
    } else {
      std::fprintf(stderr, "zwwm-screenshot: could not write %s\n", path.c_str());
      status = EXIT_FAILURE;
    }
  }
  if (settings.copy && !offer_clipboard(self, png, {"image/png"}))
    std::fprintf(stderr, "zwwm-screenshot: could not copy to the clipboard\n");
  return status;
}

int pick_color(const Settings& settings, const std::string& self, const std::array<double, 3>& color) {
  char hex[8];
  std::snprintf(hex, sizeof(hex), "#%02x%02x%02x", static_cast<int>(color[0] * 255.0 + 0.5),
                static_cast<int>(color[1] * 255.0 + 0.5), static_cast<int>(color[2] * 255.0 + 0.5));
  std::printf("%s\n", hex);
  if (settings.copy &&
      !offer_clipboard(self, hex, {"text/plain;charset=utf-8", "text/plain", "UTF8_STRING", "TEXT", "STRING"}))
    std::fprintf(stderr, "zwwm-screenshot: could not copy to the clipboard\n");
  return EXIT_SUCCESS;
}

// zwwm draws a window for capture only once it is asked for, so the first
// requests can fail; the frozen screen stands in if they all do.
vw::Bitmap capture_window(const zwui::SelectionResult& result, bool cursor) {
  for (int attempt = 0; attempt < 20; ++attempt) {
    try {
      vw::Bitmap image = vw::capture_window(result.window, cursor);
      if (!image.empty()) return image;
    } catch (const std::exception&) {
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  return result.pixels;
}

std::optional<Settings> parse(int argc, char** argv) {
  Settings settings;
  for (int index = 1; index < argc; ++index) {
    const std::string_view argument = argv[index];
    const auto value = [&]() -> std::optional<std::string> {
      if (index + 1 >= argc) return std::nullopt;
      return std::string(argv[++index]);
    };
    if (argument == "-h" || argument == "--help") {
      std::fputs(kUsage, stdout);
      std::exit(EXIT_SUCCESS);
    } else if (argument == "region" || argument == "window" || argument == "screen" || argument == "output" ||
               argument == "pick") {
      settings.mode = argument;
    } else if (argument == "-o" || argument == "--file") {
      const auto path = value();
      if (!path) return std::nullopt;
      settings.file = *path;
    } else if (argument == "--output") {
      const auto name = value();
      if (!name) return std::nullopt;
      settings.output = *name;
    } else if (argument == "--delay") {
      const auto seconds = value();
      if (!seconds) return std::nullopt;
      char* end = nullptr;
      settings.delay = std::strtod(seconds->c_str(), &end);
      if (end == seconds->c_str() || settings.delay < 0) return std::nullopt;
    } else if (argument == "--cursor") {
      settings.cursor = true;
    } else if (argument == "--no-save") {
      settings.save = false;
    } else if (argument == "--no-copy") {
      settings.copy = false;
    } else {
      return std::nullopt;
    }
  }
  return settings;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc >= 2 && std::string_view(argv[1]) == "--serve-clipboard")
    return serve_clipboard(std::vector<std::string>(argv + 2, argv + argc));

  const std::optional<Settings> parsed = parse(argc, argv);
  if (!parsed) {
    std::fputs(kUsage, stderr);
    return 2;
  }
  const Settings settings = *parsed;
  const std::string self = executable_path(argv[0]);
  if (settings.delay > 0) std::this_thread::sleep_for(std::chrono::duration<double>(settings.delay));

  try {
    if (settings.mode == "output")
      return deliver(settings, self, vw::capture_output({.output = settings.output, .cursor = settings.cursor}));

    std::vector<zwui::WindowBox> windows;
    if (settings.mode != "pick" && vw::window_capture_available())
      for (const vw::CaptureWindow& window : vw::capture_windows())
        if (!window.minimized)
          windows.push_back({window.id, window.title, window.app_id, window.output,
                             {window.x, window.y, window.width, window.height}});

    zwui::Selection::Options options;
    if (settings.mode == "pick") {
      options.modes = {zwui::SelectMode::color};
      options.initial = zwui::SelectMode::color;
    } else {
      options.modes = {zwui::SelectMode::region, zwui::SelectMode::window, zwui::SelectMode::output};
      if (windows.empty()) options.modes.erase(options.modes.begin() + 1);
      options.initial = settings.mode == "window" ? zwui::SelectMode::window
                        : settings.mode == "screen" ? zwui::SelectMode::output
                                                    : zwui::SelectMode::region;
    }
    options.capture = [cursor = settings.cursor](const vw::Output& output) -> std::optional<vw::Bitmap> {
      try {
        return vw::capture_output({.output = output.name, .cursor = cursor});
      } catch (const std::exception& error) {
        std::fprintf(stderr, "zwwm-screenshot: %s: %s\n", output.name.c_str(), error.what());
        return std::nullopt;
      }
    };

    zwui::Selection selection;
    selection.begin({}, std::move(windows), std::move(options),
                    [&settings, &self](std::optional<zwui::SelectionResult> result) {
      if (!result) leave(EXIT_FAILURE);
      try {
        switch (result->mode) {
          case zwui::SelectMode::color: leave(pick_color(settings, self, result->color));
          case zwui::SelectMode::window: leave(deliver(settings, self, capture_window(*result, settings.cursor)));
          case zwui::SelectMode::region:
          case zwui::SelectMode::output: leave(deliver(settings, self, result->pixels));
        }
      } catch (const std::exception& error) {
        std::fprintf(stderr, "zwwm-screenshot: %s\n", error.what());
      }
      leave(EXIT_FAILURE);
    });

    vw::App app;
    app.per_output([&selection](vw::Ui& ui, const vw::Output& output) { selection.build(ui, output); });
    return app.run();
  } catch (const std::exception& error) {
    std::fprintf(stderr, "zwwm-screenshot: %s\n", error.what());
    return EXIT_FAILURE;
  }
}

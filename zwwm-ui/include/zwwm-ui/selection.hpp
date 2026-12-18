#pragma once

#include "zwwm-ui/pixels.hpp"

#include <vw/outputs.hpp>
#include <vw/ui.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

// A full-screen overlay over frozen outputs: drag a region, click a window
// or an output, or pick a colour. Install with
//   app.per_output([&](vw::Ui& ui, const vw::Output& o) { selection.build(ui, o); });
namespace zwui {

struct ScreenFrame {
  std::string output;
  // Upright pixels of the whole output, SDR for display.
  vw::Bitmap image;
  // The same pixels as PQ BT.2020 from an HDR output; empty otherwise.
  vw::Bitmap hdr;
};

struct WindowBox {
  std::uint64_t id = 0;
  std::string title;
  std::string app_id;
  std::string output;
  // Decorated logical rectangle, output-local.
  Rect rect;
};

enum class SelectMode { region, window, output, color };

struct SelectionResult {
  SelectMode mode = SelectMode::region;
  std::string output;
  // Logical, output-local; the whole output for SelectMode::output.
  Rect area;
  std::uint64_t window = 0;
  // The frozen pixels inside `area`; for a window, decorations included, a
  // stand-in when capturing the window itself fails.
  vw::Bitmap pixels;
  // pixels at full depth as PQ BT.2020, from an HDR output; empty otherwise.
  vw::Bitmap hdr_pixels;
  std::array<double, 3> color{};
};

class Selection {
 public:
  using Done = std::function<void(std::optional<SelectionResult>)>;

  struct Options {
    std::string prompt;
    std::vector<SelectMode> modes{SelectMode::region, SelectMode::window, SelectMode::output};
    SelectMode initial = SelectMode::region;
    // Freezes an output not in `frames`, on its first build, before its overlay maps.
    std::function<std::optional<vw::Bitmap>(const vw::Output&)> capture;
  };

  // done runs once, with nullopt when cancelled.
  void begin(std::vector<ScreenFrame> frames, std::vector<WindowBox> windows, Options options, Done done);
  bool active() const { return active_; }
  void cancel() { finish(std::nullopt); }
  void set_windows(std::vector<WindowBox> windows) { windows_ = std::move(windows); }

  void build(vw::Ui& ui, const vw::Output& output);

 private:
  const ScreenFrame* frame(const std::string& output) const;
  // The frozen pixels of a logical, output-local area.
  vw::Bitmap frozen(const std::string& output, Rect area, bool hdr = false) const;
  void finish(std::optional<SelectionResult> result);
  void finish_region(const vw::Output& output);
  void finish_output(const vw::Output& output);
  void build_toolbar(vw::Ui& ui, float width);
  void build_loupe(vw::Ui& ui, const vw::Output& output, float width, float height);

  bool active_ = false;
  std::vector<ScreenFrame> frames_;
  std::vector<WindowBox> windows_;
  Options options_;
  SelectMode mode_ = SelectMode::region;
  Done done_;
  // Region drag, in the dragged output's logical coordinates.
  std::string drag_output_;
  double start_x_ = 0, start_y_ = 0, end_x_ = 0, end_y_ = 0;
  bool dragging_ = false;
  std::uint64_t hovered_ = 0;
  std::string hovered_output_;
  // Colour mode: where the pointer is, and the loupe's magnified pixels,
  // remade when the pixel under the pointer changes.
  std::string pointer_output_;
  double pointer_x_ = 0, pointer_y_ = 0;
  struct Loupe {
    std::string output;
    long x = -1, y = -1;
    std::uint32_t size = 0;
    vw::Bitmap image;
  } loupe_;
};

}  // namespace zwui

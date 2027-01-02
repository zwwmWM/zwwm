#pragma once

#include <cstdint>
#include <vector>

namespace zwwm::renderer {

struct Point {
  std::int32_t x = 0;
  std::int32_t y = 0;

  bool operator==(const Point&) const = default;
};

struct Size {
  std::uint32_t width = 0;
  std::uint32_t height = 0;

  bool operator==(const Size&) const = default;
};

struct Rect {
  Point origin;
  Size size;

  [[nodiscard]] bool empty() const;
  [[nodiscard]] bool intersects(const Rect& other) const;
  bool operator==(const Rect&) const = default;
};

[[nodiscard]] std::vector<Rect> uncovered_regions(Size target, const std::vector<Rect>& covered);

using NodeId = std::uint64_t;

}  // namespace zwwm::renderer

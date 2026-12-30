#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zwui {

// Space-separated terms that must all appear, in any order, as subsequences.
class FuzzyQuery {
 public:
  explicit FuzzyQuery(std::string_view text);

  bool empty() const { return terms_.empty(); }
  // Higher is better. Terms with a slash are matched against `path`, others against `name`.
  std::optional<int> score(std::string_view name, std::string_view path) const;

 private:
  struct Term {
    std::u32string text;
    bool path = false;
  };
  std::vector<Term> terms_;
};

}  // namespace zwui

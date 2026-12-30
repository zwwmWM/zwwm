#include "zwwm-ui/fuzzy.hpp"

#include <algorithm>
#include <limits>
#include <utility>

namespace zwui {
namespace {

constexpr int match_score = 16;
constexpr int boundary_bonus = 8;
constexpr int camel_bonus = 7;
constexpr int run_bonus = 8;
constexpr int gap_open = -5;
constexpr int gap_extend = -1;
constexpr int unreachable = std::numeric_limits<int>::min() / 2;

std::u32string decode(std::string_view text) {
  std::u32string result;
  result.reserve(text.size());
  for (std::size_t at = 0; at < text.size();) {
    const auto lead = static_cast<unsigned char>(text[at]);
    const std::size_t length = lead < 0x80 ? 1 : lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 0;
    char32_t code = length == 1 ? lead : lead & (0x7FU >> length);
    bool valid = length != 0 && at + length <= text.size();
    for (std::size_t next = 1; valid && next < length; ++next) {
      const auto byte = static_cast<unsigned char>(text[at + next]);
      valid = (byte & 0xC0U) == 0x80U;
      code = code << 6U | (byte & 0x3FU);
    }
    // File names need not be UTF-8: keep stray bytes distinct as lone surrogates.
    result.push_back(valid ? code : 0xDC00U + lead);
    at += valid ? length : 1;
  }
  return result;
}

// Latin, Greek and Cyrillic; towlower() would depend on the process locale.
char32_t lower(char32_t c) {
  if (c >= U'A' && c <= U'Z') return c + 32;
  if (c < 0xC0) return c;
  if ((c <= 0xDE && c != 0xD7) || (c >= 0x391 && c <= 0x3A9) || (c >= 0x410 && c <= 0x42F)) return c + 32;
  if (c >= 0x400 && c <= 0x40F) return c + 80;
  if (c == 0x4C0) return 0x4CF;
  // Extended Cyrillic alternates capital and small letters.
  if (c >= 0x4C1 && c <= 0x4CE) return c + (c & 1U);
  if ((c >= 0x460 && c <= 0x481) || (c >= 0x48A && c <= 0x4BF) || (c >= 0x4D0 && c <= 0x52F)) return c | 1U;
  return c;
}

// Also treats ё as е, which is how it is usually typed.
char32_t fold(char32_t c) {
  const char32_t small = lower(c);
  return small == U'ё' ? U'е' : small;
}

bool separator(char32_t c) { return std::u32string_view(U"/ _-.,()[]").contains(c); }
bool digit(char32_t c) { return c >= U'0' && c <= U'9'; }

int position_bonus(char32_t previous, char32_t current) {
  if (separator(previous)) return separator(current) ? 0 : boundary_bonus;
  const bool camel = lower(current) != current && lower(previous) == previous;
  return camel || (digit(current) && !digit(previous)) ? camel_bonus : 0;
}

bool subsequence(std::u32string_view term, std::u32string_view text) {
  std::size_t at = 0;
  for (const char32_t c : text)
    if (at < term.size() && fold(c) == term[at]) ++at;
  return at == term.size();
}

std::optional<int> score_term(std::u32string_view term, std::u32string_view text) {
  if (!subsequence(term, text)) return std::nullopt;
  // best[j]: the best score with the current term character matched at text[j].
  std::vector<int> best(text.size(), unreachable);
  std::vector<int> previous(text.size(), unreachable);
  for (std::size_t i = 0; i < term.size(); ++i) {
    std::swap(best, previous);
    int gap = unreachable;
    for (std::size_t j = 0; j < text.size(); ++j) {
      best[j] = unreachable;
      if (fold(text[j]) == term[i]) {
        const int bonus = position_bonus(j == 0 ? U'/' : text[j - 1], text[j]);
        if (i == 0) {
          best[j] = match_score + 2 * bonus;
        } else {
          const int run = j == 0 ? unreachable : previous[j - 1] + std::max(bonus, run_bonus);
          best[j] = std::max(unreachable, match_score + std::max(run, gap + bonus));
        }
      }
      gap = std::max({unreachable, gap + gap_extend, j == 0 ? unreachable : previous[j - 1] + gap_open});
    }
  }
  return std::ranges::max(best);
}

}  // namespace

FuzzyQuery::FuzzyQuery(std::string_view text) {
  while (!text.empty()) {
    const std::size_t space = text.find(' ');
    const std::string_view word = text.substr(0, space);
    text = space == std::string_view::npos ? std::string_view{} : text.substr(space + 1);
    if (word.empty()) continue;
    Term term{.text = decode(word), .path = word.contains('/')};
    std::ranges::transform(term.text, term.text.begin(), fold);
    terms_.push_back(std::move(term));
  }
}

std::optional<int> FuzzyQuery::score(std::string_view name, std::string_view path) const {
  const std::u32string name_text = decode(name);
  std::u32string path_text;
  int total = 0;
  for (const Term& term : terms_) {
    if (term.path && path_text.empty()) path_text = decode(path);
    const std::optional<int> score = score_term(term.text, term.path ? path_text : name_text);
    if (!score) return std::nullopt;
    total += *score;
  }
  return total;
}

}  // namespace zwui

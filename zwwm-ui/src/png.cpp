#include "zwwm-ui/pixels.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>

// RGB (or RGBA when anything is translucent) PNG at the bitmap's depth, eight
// or sixteen bits a channel: each row gets the
// filter that leaves the smallest residuals, then one deflate block of
// LZ77 matches (hash chains) in the fixed Huffman code.
namespace zwui {
namespace {

std::uint32_t crc32(const unsigned char* data, std::size_t size, std::uint32_t crc = 0) {
  static const std::array<std::uint32_t, 256> table = [] {
    std::array<std::uint32_t, 256> values{};
    for (std::uint32_t n = 0; n < 256; ++n) {
      std::uint32_t c = n;
      for (int k = 0; k < 8; ++k) c = (c & 1U) != 0 ? 0xedb88320U ^ (c >> 1U) : c >> 1U;
      values[n] = c;
    }
    return values;
  }();
  crc = ~crc;
  for (std::size_t i = 0; i < size; ++i) crc = table[(crc ^ data[i]) & 0xffU] ^ (crc >> 8U);
  return ~crc;
}

std::uint32_t adler32(const std::vector<unsigned char>& data) {
  std::uint32_t a = 1, b = 0;
  for (std::size_t i = 0; i < data.size();) {
    // 5552 bytes keep the sums below 2^32 between reductions.
    const std::size_t end = std::min(data.size(), i + 5552);
    for (; i < end; ++i) {
      a += data[i];
      b += a;
    }
    a %= 65521U;
    b %= 65521U;
  }
  return (b << 16U) | a;
}

class BitWriter {
 public:
  explicit BitWriter(std::vector<unsigned char>& out) : out_(out) {}
  // Least significant bit first, as deflate packs values.
  void bits(std::uint32_t value, int count) {
    buffer_ |= static_cast<std::uint64_t>(value) << filled_;
    filled_ += count;
    while (filled_ >= 8) {
      out_.push_back(static_cast<unsigned char>(buffer_ & 0xffU));
      buffer_ >>= 8U;
      filled_ -= 8;
    }
  }
  // Huffman codes go most significant bit first.
  void code(std::uint32_t value, int count) {
    std::uint32_t reversed = 0;
    for (int i = 0; i < count; ++i) reversed |= ((value >> i) & 1U) << (count - 1 - i);
    bits(reversed, count);
  }
  void flush() {
    if (filled_ > 0) out_.push_back(static_cast<unsigned char>(buffer_ & 0xffU));
    buffer_ = 0;
    filled_ = 0;
  }

 private:
  std::vector<unsigned char>& out_;
  std::uint64_t buffer_ = 0;
  int filled_ = 0;
};

constexpr std::array<int, 29> length_base{3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                          31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr std::array<int, 29> length_extra{0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                           2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr std::array<int, 30> distance_base{1,    2,    3,    4,    5,    7,     9,     13,    17,  25,
                                            33,   49,   65,   97,   129,  193,   257,   385,   513, 769,
                                            1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
constexpr std::array<int, 30> distance_extra{0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                             6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

void literal(BitWriter& out, int symbol) {
  if (symbol < 144) out.code(0x30U + static_cast<std::uint32_t>(symbol), 8);
  else if (symbol < 256) out.code(0x190U + static_cast<std::uint32_t>(symbol - 144), 9);
  else if (symbol < 280) out.code(static_cast<std::uint32_t>(symbol - 256), 7);
  else out.code(0xc0U + static_cast<std::uint32_t>(symbol - 280), 8);
}

void match(BitWriter& out, int length, int distance) {
  int index = static_cast<int>(length_base.size()) - 1;
  while (length_base[static_cast<std::size_t>(index)] > length) --index;
  literal(out, 257 + index);
  out.bits(static_cast<std::uint32_t>(length - length_base[static_cast<std::size_t>(index)]),
           length_extra[static_cast<std::size_t>(index)]);
  int code = static_cast<int>(distance_base.size()) - 1;
  while (distance_base[static_cast<std::size_t>(code)] > distance) --code;
  out.code(static_cast<std::uint32_t>(code), 5);
  out.bits(static_cast<std::uint32_t>(distance - distance_base[static_cast<std::size_t>(code)]),
           distance_extra[static_cast<std::size_t>(code)]);
}

std::vector<unsigned char> deflate(const std::vector<unsigned char>& data) {
  constexpr int window = 32768;
  constexpr int max_chain = 48;
  constexpr int hash_bits = 15;
  std::vector<unsigned char> out;
  out.reserve(data.size() / 3);
  BitWriter writer(out);
  writer.bits(1, 1);  // last block
  writer.bits(1, 2);  // fixed Huffman codes
  std::vector<int> head(1U << hash_bits, -1);
  std::vector<int> previous(window, -1);
  const auto size = static_cast<int>(data.size());
  const auto hash = [&data](int at) {
    const std::uint32_t value = data[static_cast<std::size_t>(at)] | (data[static_cast<std::size_t>(at) + 1] << 8U) |
                                (data[static_cast<std::size_t>(at) + 2] << 16U);
    return static_cast<int>((value * 2654435761U) >> (32 - hash_bits));
  };
  const auto insert = [&](int at) {
    if (at + 2 >= size) return;
    const int h = hash(at);
    previous[static_cast<std::size_t>(at % window)] = head[static_cast<std::size_t>(h)];
    head[static_cast<std::size_t>(h)] = at;
  };
  for (int at = 0; at < size;) {
    int best_length = 0;
    int best_distance = 0;
    if (at + 2 < size) {
      const int limit = std::min(258, size - at);
      int candidate = head[static_cast<std::size_t>(hash(at))];
      for (int chain = 0; candidate >= 0 && at - candidate <= window && chain < max_chain; ++chain) {
        if (data[static_cast<std::size_t>(candidate + best_length)] == data[static_cast<std::size_t>(at + best_length)]) {
          int length = 0;
          while (length < limit && data[static_cast<std::size_t>(candidate + length)] == data[static_cast<std::size_t>(at + length)])
            ++length;
          if (length > best_length) {
            best_length = length;
            best_distance = at - candidate;
            if (length == limit) break;
          }
        }
        const int next = previous[static_cast<std::size_t>(candidate % window)];
        if (next >= candidate) break;
        candidate = next;
      }
    }
    if (best_length >= 3) {
      match(writer, best_length, best_distance);
      for (int i = 0; i < best_length; ++i) insert(at + i);
      at += best_length;
    } else {
      literal(writer, data[static_cast<std::size_t>(at)]);
      insert(at);
      ++at;
    }
  }
  literal(writer, 256);
  writer.flush();
  return out;
}

int paeth(int a, int b, int c) {
  const int p = a + b - c;
  const int pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
  if (pa <= pb && pa <= pc) return a;
  return pb <= pc ? b : c;
}

void chunk(std::string& png, const char* type, const unsigned char* data, std::size_t size) {
  const auto be = [&png](std::uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8) png.push_back(static_cast<char>((value >> shift) & 0xffU));
  };
  be(static_cast<std::uint32_t>(size));
  std::string body(type, 4);
  if (size > 0) body.append(reinterpret_cast<const char*>(data), size);
  png += body;
  be(crc32(reinterpret_cast<const unsigned char*>(body.data()), body.size()));
}

}  // namespace

std::string encode_png(const vw::Bitmap& bitmap, bool pq) {
  if (bitmap.empty()) return {};
  const std::size_t width = bitmap.width, height = bitmap.height;
  const bool deep = static_cast<bool>(bitmap.rgba16);
  const bool alpha = deep ? std::ranges::any_of(*bitmap.rgba16, [](std::uint64_t value) { return (value >> 48U) != 0xffffU; })
                          : std::ranges::any_of(*bitmap.rgba, [](std::uint32_t value) { return (value >> 24U) != 0xffU; });
  const std::size_t channels = alpha ? 4 : 3;
  // Bytes a pixel: the filters' "left" neighbour is this far back.
  const std::size_t bpp = channels * (deep ? 2 : 1);
  const std::size_t stride = width * bpp;

  std::vector<unsigned char> raw(stride * height);
  for (std::size_t y = 0; y < height; ++y)
    for (std::size_t x = 0; x < width; ++x) {
      unsigned char* out = raw.data() + y * stride + x * bpp;
      if (deep) {
        // PNG samples are big-endian.
        const std::uint64_t value = (*bitmap.rgba16)[y * width + x];
        for (std::size_t c = 0; c < channels; ++c) {
          const auto sample = static_cast<std::uint32_t>((value >> (16U * c)) & 0xffffU);
          out[2 * c] = static_cast<unsigned char>(sample >> 8U);
          out[2 * c + 1] = static_cast<unsigned char>(sample & 0xffU);
        }
      } else {
        const std::uint32_t value = (*bitmap.rgba)[y * width + x];
        for (std::size_t c = 0; c < channels; ++c) out[c] = static_cast<unsigned char>((value >> (8U * c)) & 0xffU);
      }
    }

  std::vector<unsigned char> filtered;
  filtered.reserve((stride + 1) * height);
  std::array<std::vector<unsigned char>, 5> rows;
  for (auto& row : rows) row.resize(stride);
  for (std::size_t y = 0; y < height; ++y) {
    const unsigned char* line = raw.data() + y * stride;
    const unsigned char* above = y > 0 ? line - stride : nullptr;
    for (std::size_t i = 0; i < stride; ++i) {
      const int a = i >= bpp ? line[i - bpp] : 0;
      const int b = above != nullptr ? above[i] : 0;
      const int c = above != nullptr && i >= bpp ? above[i - bpp] : 0;
      rows[0][i] = line[i];
      rows[1][i] = static_cast<unsigned char>(line[i] - a);
      rows[2][i] = static_cast<unsigned char>(line[i] - b);
      rows[3][i] = static_cast<unsigned char>(line[i] - (a + b) / 2);
      rows[4][i] = static_cast<unsigned char>(line[i] - paeth(a, b, c));
    }
    // Smallest sum of residuals taken as signed bytes.
    std::size_t best = 0;
    long best_cost = -1;
    for (std::size_t filter = 0; filter < rows.size(); ++filter) {
      long cost = 0;
      for (const unsigned char value : rows[filter]) cost += std::abs(static_cast<int>(static_cast<signed char>(value)));
      if (best_cost < 0 || cost < best_cost) {
        best_cost = cost;
        best = filter;
      }
    }
    filtered.push_back(static_cast<unsigned char>(best));
    filtered.insert(filtered.end(), rows[best].begin(), rows[best].end());
  }

  std::vector<unsigned char> zlib{0x78, 0x01};
  const std::vector<unsigned char> deflated = deflate(filtered);
  zlib.insert(zlib.end(), deflated.begin(), deflated.end());
  const std::uint32_t check = adler32(filtered);
  for (int shift = 24; shift >= 0; shift -= 8) zlib.push_back(static_cast<unsigned char>((check >> shift) & 0xffU));

  std::string png("\x89PNG\r\n\x1a\n", 8);
  std::array<unsigned char, 13> header{};
  for (int i = 0; i < 4; ++i) {
    header[static_cast<std::size_t>(i)] = static_cast<unsigned char>((width >> (24 - 8 * i)) & 0xffU);
    header[static_cast<std::size_t>(4 + i)] = static_cast<unsigned char>((height >> (24 - 8 * i)) & 0xffU);
  }
  header[8] = deep ? 16 : 8;              // bits per channel
  header[9] = alpha ? 6 : 2;              // RGBA or RGB
  chunk(png, "IHDR", header.data(), header.size());
  if (pq) {
    // cICP: BT.2020 primaries, PQ transfer, RGB, full range.
    const std::array<unsigned char, 4> cicp{9, 16, 0, 1};
    chunk(png, "cICP", cicp.data(), cicp.size());
  }
  chunk(png, "IDAT", zlib.data(), zlib.size());
  chunk(png, "IEND", nullptr, 0);
  return png;
}

}  // namespace zwui

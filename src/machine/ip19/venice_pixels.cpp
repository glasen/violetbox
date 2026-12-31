// SPDX-License-Identifier: GPL-2.0-or-later
// OpenGL's images on RealityEngine2: reading, drawing and copying pixels, and
// textures. The program's images go to and from the board as they are; the
// board converts them.
#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>

#include "machine/ip19/venice_color.h"
#include "machine/ip19/venice_gl.h"

namespace vb::ip19 {

namespace {

enum Format : u32 { kAbgr = 0, kRgba = 2, kRgb = 3, kLuminance = 4, kLuminanceAlpha = 5, kAlpha = 6, kIndex = 7, kStencil = 8, kDepth = 9, kRed = 0xA, kGreen = 0xB, kBlue = 0xC };
enum Type : u32 { kBit = 0, kByte = 1, kUnsignedByte = 2, kShort = 5, kUnsignedShort = 6, kInt = 7, kUnsignedInt = 8, kFloat = 9 };
// The settings of command 114 that say how images look
constexpr u32 kShift = 0, kOffset = 6, kDrawFormat = 0xB, kDrawType = 0xC, kReadFormat = 0xD, kReadType = 0xE;
constexpr u32 kFloatBits = 32;

u32 type_bits(u32 type) {
    switch (type) {
        case kBit: return 1;
        case kByte: case kUnsignedByte: return 8;
        case kShort: case kUnsignedShort: return 16;
        default: return 32;
    }
}

float decode(u32 v, u32 type, u32 size) {
    const double most = static_cast<double>(size == 32 ? ~0u : (1u << size) - 1);
    if (type == kFloat && size == kFloatBits) return std::bit_cast<float>(v);
    if (type == kByte || type == kShort || type == kInt) {
        const s32 s = static_cast<s32>(v << (32 - size)) >> (32 - size);
        return static_cast<float>((2.0 * s + 1) / most);
    }
    return static_cast<float>(v / most);
}

// The same for indices: not scaled
float decode_index(u32 v, u32 type, u32 size) {
    if (type == kFloat && size == kFloatBits) return std::bit_cast<float>(v);
    if (type == kByte || type == kShort || type == kInt) return static_cast<float>(static_cast<s32>(v << (32 - size)) >> (32 - size));
    return static_cast<float>(v);
}

u32 encode(float v, u32 type) {
    if (type == kFloat) return std::bit_cast<u32>(std::clamp(v, 0.0f, 1.0f));
    const double c = std::clamp(v, 0.0f, 1.0f), most = type_bits(type) == 32 ? 4294967295.0 : static_cast<double>((1u << type_bits(type)) - 1);
    if (type == kByte || type == kShort || type == kInt) return static_cast<u32>(static_cast<s64>(std::floor((c * most - 1) / 2 + 0.5)));
    return static_cast<u32>(c * most + 0.5);
}

u32 encode_index(float v, u32 type) {
    if (type == kFloat) return std::bit_cast<u32>(v);
    return static_cast<u32>(static_cast<s64>(v));
}

u32 take(std::span<const u32> words, std::size_t bit, u32 size) {
    if (bit / 32 >= words.size()) return 0;
    const u64 two = static_cast<u64>(words[bit / 32]) << 32 | (bit / 32 + 1 < words.size() ? words[bit / 32 + 1] : 0);
    return static_cast<u32>(two << bit % 32 >> (64 - size));
}

void place(std::vector<u32>& words, std::size_t bit, u32 size, u32 v) {
    if (size < 32) v &= (1u << size) - 1;
    words[bit / 32] |= v << (32 - size - bit % 32);
}

// The colour components in the order they have in memory: 0 to 3 for R, G, B, A, 4 for luminance
std::span<const u8> components(u32 format) {
    static constexpr u8 kAll[] = {0, 1, 2, 3}, kReversed[] = {3, 2, 1, 0}, kLa[] = {4, 3};
    switch (format) {
        case kAbgr: return kReversed;
        case kRgb: return std::span(kAll).first(3);
        case kLuminance: return std::span(kLa).first(1);
        case kLuminanceAlpha: return kLa;
        case kAlpha: return std::span(kAll).subspan(3);
        case kRed: return std::span(kAll).first(1);
        case kGreen: return std::span(kAll).subspan(1, 1);
        case kBlue: return std::span(kAll).subspan(2, 1);
        default: return kAll;
    }
}

constexpr unsigned kEngines = 12;  // that work on geometry and images; the library knows how many there are

// The parts of a colour that a histogram in one of GL's formats has
std::vector<u8> counted(u32 format) {
    switch (format) {
        case 0x1904: return {1};
        case 0x1905: return {2};
        case 0x1906: return {3};
        case 0x1907: return {0, 1, 2};
        case 0x1908: case 0x8000: return {0, 1, 2, 3};
        case 0x190A: return {0, 3};
        default: return {0};
    }
}

float entry(const std::vector<float>& map, float at) {
    return map.empty() ? at : map[static_cast<std::size_t>(std::clamp(at, 0.0f, 1.0f) * static_cast<float>(map.size() - 1) + 0.5f)];
}

}  // namespace

// Where the parts of a pixel are: said by the command, or by the format.
VeniceGl::Image VeniceGl::described(u32 width, u32 height, u32 type, bool reversed, u32 sizes, u32 steps) {
    Image image;
    image.width = width, image.height = height, image.type = type;
    for (unsigned i = 0; i < 4; ++i) {
        const unsigned c = reversed ? 3 - i : i;
        image.size[c] = sizes >> 8 * c & 0xFF ? type_bits(type) : 0;
        image.at[c] = image.pixel;
        image.pixel += steps >> 8 * c & 0xFF;
    }
    return image;
}

VeniceGl::Image VeniceGl::named(u32 width, u32 height, u32 format, u32 type) {
    Image image;
    image.width = width, image.height = height, image.type = type, image.format = format;
    const u32 size = type_bits(type);
    if (format == kIndex || format == kStencil || format == kDepth) {
        image.size[0] = image.pixel = size;
        return image;
    }
    for (const u8 c : components(format)) {
        for (unsigned i = c == 4 ? 0 : c; i <= (c == 4 ? 2u : c); ++i) image.size[i] = size, image.at[i] = image.pixel;
        image.pixel += size;
    }
    return image;
}

VeniceGl::Vec VeniceGl::Image::operator()(std::span<const u32> words, std::size_t bit) const {
    Vec c{0, 0, 0, 1};
    for (unsigned i = 0; i < 4; ++i) if (size[i]) c[i] = decode(take(words, bit + at[i], size[i]), type, size[i]);
    return c;
}

VeniceGl::Vec VeniceGl::before_filter(Vec c) const {
    for (unsigned i = 0; i < 4; ++i) c[i] = c[i] * transfer_.scale[i] + transfer_.bias[i];
    if (transfer_.map_color) for (unsigned i = 0; i < 4; ++i) c[i] = entry(maps_[6 + i], c[i]);
    return c;
}

VeniceGl::Vec VeniceGl::after_filter(Vec c) const {
    if (const Matrix& m = matrices_[3].back(); m != gl::kIdentity || transfer_.matrix_scale != Vec{1, 1, 1, 1} || transfer_.matrix_bias != Vec{}) {
        const Vec v = c;
        for (unsigned i = 0; i < 4; ++i)
            c[i] = (v[0] * m[i] + v[1] * m[4 + i] + v[2] * m[8 + i] + v[3] * m[12 + i]) * transfer_.matrix_scale[i] + transfer_.matrix_bias[i];
    }
    return c;
}

// Command 5EE: a filter's target, 1 (first part), width, height, the number of weights, up to 25 of them, then the format as a
// float; the other parts have 0 for all but the target and the number.
void VeniceGl::filter_words(std::span<const u32> w) {
    if (w.size() < 7) return;
    Filter& filter = filters_[w[0] == 0x8012];
    if (w[1]) {
        filter = {};
        filter.format = static_cast<u32>(std::bit_cast<float>(w.back()));
        if (w[2] - 1 >= 16 || w[3] - 1 >= 16) return;
        filter.width = static_cast<int>(w[2]), filter.height = static_cast<int>(w[3]);
    }
    const std::size_t parts = filter.format == 0x1907 ? 3 : filter.format == 0x1908 ? 4 : filter.format == 0x190A ? 2 : 1;
    const std::size_t entries = static_cast<std::size_t>(w[0] == 0x8012 ? filter.width + filter.height : filter.width * filter.height);
    for (std::size_t i = 0; i < 25 && 5 + i + 1 < w.size() && filter.weights.size() < entries * parts; ++i) filter.weights.push_back(std::bit_cast<float>(w[5 + i]));
    if (filter.weights.size() < entries * parts || !filter.by_part.empty()) return;
    for (std::size_t i = 0; i < entries; ++i) {
        const float* v = &filter.weights[i * parts];
        filter.by_part.push_back(parts >= 3 ? Vec{v[0], v[1], v[2], parts == 4 ? v[3] : 0} : Vec{v[0], v[0], v[0], parts == 2 ? v[1] : v[0]});
    }
}

bool VeniceGl::through(std::vector<Vec>& image, int& width, int& height) {
    const auto at = [&](int x, int y) -> const Vec& { return image[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x)]; };
    // The result is smaller: only where the whole filter has pixels.
    const auto pass = [&](int across, int down, const Vec* weights, bool alpha) {
        const int w = width - across + 1, h = height - down + 1;
        std::vector<Vec> out;
        if (w > 0 && h > 0) out.reserve(static_cast<std::size_t>(w) * static_cast<std::size_t>(h));
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                Vec sum{};
                for (int j = 0; j < down; ++j)
                    for (int i = 0; i < across; ++i)
                        for (unsigned c = 0; c < 4; ++c) sum[c] += at(x + i, y + j)[c] * weights[j * across + i][c];
                if (!alpha) sum[3] = at(x, y)[3];
                out.push_back(sum);
            }
        image = std::move(out);
        width = std::max(w, 0), height = std::max(h, 0);
    };
    const bool parted = !s_.filter && s_.filter_parted;
    if (const Filter& f = filters_[parted]; (s_.filter || parted) && !f.by_part.empty()) {
        if (parted) pass(f.width, 1, f.by_part.data(), f.alpha()), pass(1, f.height, f.by_part.data() + f.width, f.alpha());
        else pass(f.width, f.height, f.by_part.data(), f.alpha());
        for (Vec& c : image) for (unsigned i = 0; i < 4; ++i) c[i] = c[i] * transfer_.filter_scale[i] + transfer_.filter_bias[i];
    }
    for (Vec& c : image) c = after_filter(c);
    if (s_.histogram && histogram_.width) {
        const float last = static_cast<float>(histogram_.width - 1);
        for (std::size_t p = 0; p < histogram_.parts.size(); ++p)
            for (const Vec& c : image) ++histogram_.counts[p * histogram_.width + static_cast<std::size_t>(std::clamp(c[histogram_.parts[p]], 0.0f, 1.0f) * last + 0.5f)];
        if (histogram_.sink) return false;
    }
    if (s_.extremes)
        for (const Vec& c : image) for (const u8 i : extremes_.parts) extremes_.low[i] = std::min(extremes_.low[i], c[i]), extremes_.high[i] = std::max(extremes_.high[i], c[i]);
    return !(s_.extremes && extremes_.sink);
}

float VeniceGl::shifted(float index) const { return std::ldexp(index, static_cast<s32>(settings_[kShift])) + static_cast<float>(static_cast<s32>(settings_[kOffset])); }

float VeniceGl::transferred_index(float index, bool stencil) const {
    index = shifted(index);
    if (stencil ? !transfer_.map_stencil : !transfer_.map_color) return index;
    const auto& map = maps_[stencil ? 1 : 0];
    return map.empty() ? index : map[static_cast<u32>(static_cast<s64>(index)) & (map.size() - 1)];
}

// Hands every pixel of an image, zoomed and from the raster position, to
// draw(x, y, source x, source y).
template <typename F>
void VeniceGl::spread(int width, int height, F&& draw) {
    const auto range = [](float origin, float zoom, int i) {
        const float a = origin + zoom * static_cast<float>(i), b = origin + zoom * static_cast<float>(i + 1);
        return std::pair{static_cast<int>(std::ceil(std::clamp(std::min(a, b), -8192.0f, 8192.0f) - 0.5f)), static_cast<int>(std::ceil(std::clamp(std::max(a, b), -8192.0f, 8192.0f) - 0.5f))};
    };
    for (int j = 0; j < height; ++j) {
        auto [y, bottom] = range(s_.raster[1], zoom_[1], j);
        for (y = std::max(y, y1_); y < std::min(bottom, y2_); ++y)
            for (int i = 0; i < width; ++i) {
                auto [x, right] = range(s_.raster[0], zoom_[0], i);
                for (x = std::max(x, x1_); x < std::min(right, x2_); ++x) draw(x, y, i, j);
            }
    }
}

std::optional<std::size_t> VeniceGl::place_of(int x, int y) const {
    const int px = window_x_ + x, py = VenicePlanes::kHeight - 1 - (window_y_ + y);
    if (x < 0 || y < 0 || x >= window_w_ || y >= window_h_ || px < 0 || py < 0 || px >= VenicePlanes::kWidth || py >= VenicePlanes::kHeight) return {};
    return static_cast<std::size_t>(py) * VenicePlanes::kWidth + static_cast<std::size_t>(px);
}

void VeniceGl::write_stencil(int x, int y, u32 value) {
    const auto at = place_of(x, y);
    if (!at || !owns(*at)) return;
    const auto write = [&](auto& stencil) { stencil = static_cast<u8>((stencil & ~s_.stencil_write) | (value & s_.stencil_write)); };
    write(planes_->stencil[*at]);
    if (samples_) for (VeniceSample& sample : samples_of(*at)) write(sample.stencil);
}

// One pixel's value, already changed by the transfer settings, goes on as a fragment.
void VeniceGl::draw_value(int x, int y, u32 format, const Vec& c) {
    const Vec color = indexed() ? Vec{s_.raster_index, 0, 0, 1} : s_.raster_color;
    switch (format) {
        case kDepth: fragment(x, y, c[0], color.data(), 0); break;
        case kStencil: write_stencil(x, y, static_cast<u32>(static_cast<s64>(c[0]))); break;
        default: fragment(x, y, s_.raster[2], c.data(), 0); break;
    }
}

VeniceGl::Vec VeniceGl::from_index(float index) const {
    if (indexed()) return {transferred_index(index, false), 0, 0, 1};
    index = shifted(index);
    Vec c{0, 0, 0, 1};
    for (unsigned i = 0; i < 4; ++i)
        if (const auto& map = maps_[2 + i]; !map.empty()) c[i] = map[static_cast<u32>(static_cast<s64>(index)) & (map.size() - 1)];
    return c;
}

void VeniceGl::draw_pixels() {
    if (mode_ != 0x1C00) return report_raster(0x705);
    if (iris_.on && indexed() && image_.format != kIndex) image_ = named(image_.width, image_.height, kIndex, image_.pixel == 8 ? kUnsignedByte : image_.pixel == 16 ? kUnsignedShort : kUnsignedInt);
    if (!s_.raster_valid) return;
    target_changed();
    const std::size_t row = image_.row(waiting_words_);
    const bool whole = whole_images() && !indexed() && image_.format != kStencil && image_.format != kDepth;
    const auto value = [&](int i, int j) -> Vec {
        const std::size_t bit = image_.skip + row * static_cast<u32>(j) + std::size_t{image_.pixel} * static_cast<u32>(i);
        if (image_.format == kIndex || image_.format == kStencil) {
            const float index = decode_index(take(pixels_, bit, image_.size[0]), image_.type, image_.size[0]);
            if (iris_.on && !indexed()) return unpack_color(static_cast<u32>(index) | 0xFF000000);
            return image_.format == kIndex ? from_index(index) : Vec{transferred_index(index, true), 0, 0, 0};
        }
        if (image_.format == kDepth) return {decode(take(pixels_, bit, image_.size[0]), image_.type, image_.size[0]) * transfer_.depth_scale + transfer_.depth_bias, 0, 0, 0};
        return whole ? before_filter(image_(pixels_, bit)) : transferred(image_(pixels_, bit));
    };
    int width = static_cast<int>(image_.width), height = static_cast<int>(image_.height);
    std::vector<Vec> box;
    if (whole) {
        box.reserve(std::size_t{image_.width} * image_.height);
        for (int j = 0; j < height; ++j) for (int i = 0; i < width; ++i) box.push_back(value(i, j));
        if (!through(box, width, height)) return;
    }
    // Small ones go to the card, for large ones the picture comes here.
    const float top = s_.raster[1] + zoom_[1] * static_cast<float>(image_.height);
    const bool spans = image_.format != kStencil && std::abs(zoom_[0] * zoom_[1]) * static_cast<float>(image_.width) * static_cast<float>(image_.height) < 8192 && spans_begin();
    const auto row_of = [](float v) { return static_cast<int>(std::floor(std::clamp(v, -8192.0f, 8192.0f))); };
    if (!spans) to_host(row_of(std::min(s_.raster[1], top)) - 1, row_of(std::max(s_.raster[1], top)) + 2, image_.format == kStencil);
    int last_i = -1, last_j = -1;
    Vec c{};
    spread(width, height, [&](int x, int y, int i, int j) {
        if (i != last_i || j != last_j) last_i = i, last_j = j, c = whole ? box[static_cast<std::size_t>(j) * static_cast<std::size_t>(width) + static_cast<std::size_t>(i)] : value(i, j);
        draw_value(x, y, image_.format, c);
    });
    spans_end();
    ++planes_->changes;
}

const std::vector<u32>& VeniceGl::read_plane() const {
    if (iris_.on) return planes_->color[iris_.read_buffer & 3];
    const unsigned front = planes_->shown[window_id_ & 0xFF] & 1;
    const bool back = read_buffer_ == 0x402 || read_buffer_ == 0x403 || read_buffer_ == 0x405;
    const bool right = stereo_ && (read_buffer_ == 0x401 || read_buffer_ == 0x403 || read_buffer_ == 0x407);
    return planes_->color[(back ? front ^ 1 : front) | (right ? 2 : 0)];
}

u32 VeniceGl::read_pixel(std::size_t at) const {
    const auto& plane = read_plane();
    const int row = static_cast<int>(at) / VenicePlanes::kWidth;
    planes_->host(number_of(plane), row, row + 1, false);
    return plane[at];
}

VeniceGl::Vec VeniceGl::fetch(int x, int y, u32 format, bool whole) const {
    const auto at = place_of(x, y);
    if (!at) return {};
    const int row = static_cast<int>(*at) / VenicePlanes::kWidth;
    switch (format) {
        case kDepth:
            planes_->host(VeniceGpu::kDepths, row, row + 1, false);
            return {planes_->depth[*at] * transfer_.depth_scale + transfer_.depth_bias, 0, 0, 0};
        case kStencil:
            planes_->host(VeniceGpu::kStencils, row, row + 1, false);
            return {transferred_index(planes_->stencil[*at], true), 0, 0, 0};
        default: break;
    }
    const u32 pixel = read_pixel(*at);
    if (indexed()) return format == kIndex ? Vec{transferred_index(static_cast<float>(pixel), false), 0, 0, 1} : from_index(static_cast<float>(pixel));
    return whole ? before_filter(unpack_color(pixel)) : transferred(unpack_color(pixel));
}

// The pixels of a box as the program wants them; every row begins with a new word.
std::vector<u32> VeniceGl::read_pixels(u32 width, u32 height, int x, int y) const {
    if (width > 8192 || height > 8192) return {};
    const bool plain = iris_.on && indexed();
    const u32 format = plain ? u32{kIndex} : settings_[kReadFormat], type = plain ? u32{kUnsignedInt} : settings_[kReadType], size = type_bits(type);
    const bool one = format == kIndex || format == kStencil || format == kDepth;
    const auto parts = one ? components(kRed) : components(format);
    const std::size_t row = (width * parts.size() * size + 31) / 32;
    std::vector<u32> out(row * height);
    for (u32 j = 0; j < height; ++j) {
        std::size_t bit = j * row * 32;
        for (u32 i = 0; i < width; ++i) {
            const Vec c = fetch(x + static_cast<int>(i), y + static_cast<int>(j), format);
            for (const u8 p : parts) {
                const float v = p == 4 ? c[0] + c[1] + c[2] : c[p];
                place(out, bit, size, format == kIndex || format == kStencil ? encode_index(v, type) : encode(v, type));
                bit += size;
            }
        }
    }
    return out;
}

std::vector<u32> VeniceGl::read_shorts(u32 count, u32 width, int x, int y) const {
    std::vector<u32> out((std::min(count, 1u << 22) + 1) / 2);
    for (u32 i = 0; i < std::min(count, 1u << 22); ++i)
        if (const auto at = place_of(x + static_cast<int>(i % width), y + static_cast<int>(i / width))) out[i / 2] |= (read_pixel(*at) & 0xFFFF) << (i & 1 ? 0 : 16);
    return out;
}

// IRIS GL's own ways to write, read and copy; the older ones go on from the character position.
bool VeniceGl::iris_pixels(u32 cmd, std::span<const u32> w) {
    const auto n = w.size();
    const auto place = [&](u32 x, u32 y) {
        iris_.raster = s_.raster;
        s_.raster[0] = static_cast<float>(static_cast<s32>(x)), s_.raster[1] = static_cast<float>(static_cast<s32>(y));
        s_.raster_valid = true;
        iris_.placed = true;
    };
    const auto begin = [&](const Image& image, u32 words) {
        image_ = image;
        waiting_words_ = words;
        pixels_.clear();
        if (words && image.width <= 8192 && image.height <= 8192) wants_ = Wants::Pixels;
    };
    const int x = static_cast<int>(std::floor(s_.raster[0])), y = static_cast<int>(std::floor(s_.raster[1]));
    switch (cmd) {
        case 0x028: case 0x12C:
            if (n < 4 || mode_ != 0x1C00) return false;
            place(w[2], w[3]);
            return false;  // for the rest they are as in OpenGL
        case 0x122: case 0x165:
            if (n < 6) return true;
            place(w[4], w[5]);
            copy_pixels(static_cast<int>(w[0]), static_cast<int>(w[1]), static_cast<int>(w[2]), static_cast<int>(w[3]));
            s_.raster = iris_.raster;
            iris_.placed = false;
            return true;
        case 0x125: {
            if (n < 8) return true;
            Image image = named(w[0], w[1], kIndex, kUnsignedShort);
            image.skip = w[4], image.packed = true;
            place(w[2], w[3]);
            begin(image, w[7]);
            return true;
        }
        case 0x0A1: {
            if (n < 7) return true;
            Image image = w[4] >> 16 == 5 ? named(w[0], 1, kAbgr, kUnsignedByte) : named(w[0], 1, kIndex, kUnsignedShort);
            image.skip = w[1], image.packed = true;
            place(static_cast<u32>(x), static_cast<u32>(y));
            iris_.raster[0] += static_cast<float>(w[0]);
            begin(image, w[6]);
            return true;
        }
        case 0x194: case 0x154: {  // the number of pixels goes first
            const u32 count = std::min(w[0], 0x780u);
            std::vector<u32> out{count};
            if (cmd == 0x154) for (const u32 v : read_shorts(count, count, x, y)) out.push_back(v);
            else for (u32 i = 0; i < count; ++i) {
                const auto at = place_of(x + static_cast<int>(i), y);
                out.push_back(at ? read_pixel(*at) : 0);
            }
            s_.raster[0] += static_cast<float>(count);
            answer_(out);
            return true;
        }
        default: return false;
    }
}

void VeniceGl::copy_pixels(int width, int height, int x, int y) {
    if (mode_ != 0x1C00) return report_raster(0x706);
    if (!s_.raster_valid || width <= 0 || height <= 0 || width > 4096 || height > 4096) return;
    target_changed();
    const u32 format = settings_[kDrawFormat] == kStencil || settings_[kDrawFormat] == kDepth ? settings_[kDrawFormat] : indexed() ? kIndex : kRgba;
    const bool whole = whole_images() && format == kRgba;
    std::vector<Vec> box;
    box.reserve(static_cast<std::size_t>(width) * static_cast<std::size_t>(height));
    for (int j = 0; j < height; ++j) for (int i = 0; i < width; ++i) box.push_back(fetch(x + i, y + j, format, whole));
    if (whole && !through(box, width, height)) return;
    const float top = s_.raster[1] + zoom_[1] * static_cast<float>(height);
    const bool spans = format != kStencil && std::abs(zoom_[0] * zoom_[1]) * static_cast<float>(width) * static_cast<float>(height) < 8192 && spans_begin();
    const auto row_of = [](float v) { return static_cast<int>(std::floor(std::clamp(v, -8192.0f, 8192.0f))); };
    if (!spans) to_host(row_of(std::min(s_.raster[1], top)) - 1, row_of(std::max(s_.raster[1], top)) + 2, format == kStencil);
    spread(width, height, [&](int px, int py, int i, int j) { draw_value(px, py, format, box[static_cast<std::size_t>(j * width + i)]); });
    spans_end();
    ++planes_->changes;
}

bool VeniceGl::pixel_command(u32 cmd, std::span<const u32> w) {
    const auto n = w.size();
    const auto begin = [&](const Image& image, u32 words) {
        image_ = image;
        waiting_words_ = words;
        pixels_.clear();
        if (words && image.width <= 8192 && image.height <= 8192) wants_ = Wants::Pixels;
    };
    switch (cmd) {
        case 0x114:
            if (n < 2) return false;
            settings_[w[0] & 15] = w[1];
            return true;
        case 0x094: case 0x037: {
            if (n < 2) return false;
            const float v = std::bit_cast<float>(w[1]);
            const u32 what = w[0];
            if (what == 0) transfer_.map_color = v != 0;
            else if (what <= 8) (what & 1 ? transfer_.scale : transfer_.bias)[(what - 1) / 2] = v;
            else if (what == 0xD11) transfer_.map_stencil = v != 0;
            else if (what >= 0xD10 && what < 0xD20 && old_library_) return true;  // each setting's value once more, but cut to a whole number
            else if (what == 0xD1E) transfer_.depth_scale = v;
            else if (what == 0xD1F) transfer_.depth_bias = v;
            else if (what >= 0x801C && what < 0x8020) transfer_.filter_scale[what - 0x801C] = v;
            else if (what >= 0x8020 && what < 0x8024) transfer_.filter_bias[what - 0x8020] = v;
            else if (what >= 0x80B4 && what < 0x80B8) transfer_.matrix_scale[what - 0x80B4] = v;
            else if (what >= 0x80B8 && what < 0x80BC) transfer_.matrix_bias[what - 0x80B8] = v;
            return true;
        }
        case 0x5EE: filter_words(w); return true;  // (of variable length)
        case 0x1FD:  // a histogram: width, format, whether the images end there; or only back to 0
            if (n < 4 || w[0] > 0x4400) return false;
            if (!w[3]) histogram_.width = w[0], histogram_.parts = counted(w[1]), histogram_.sink = w[2] != 0;
            histogram_.counts.assign(histogram_.parts.size() * histogram_.width, 0);
            return true;
        case 0x1FE:  // the lowest and highest values, likewise
            if (n < 3) return false;
            if (w[0] != 2) extremes_.parts = counted(w[1]), extremes_.sink = w[2] != 0;
            extremes_.low.fill(std::numeric_limits<float>::max()), extremes_.high.fill(std::numeric_limits<float>::lowest());
            return true;
        case 0x115: {  // every engine has counted a share of the pixels: the library adds them up. Here the first has them all.
            std::vector<u32> out = histogram_.counts;
            out.resize(histogram_.counts.size() * kEngines);
            if (n > 0 && w[0] == 0xDEADBEEF) answer_(out);
            else if (to_program) to_program(out);
            return true;
        }
        case 0x195: {
            // The same from every engine: IRIX 6.5 looks for them 8 words apart, 5.3 for 16.
            std::vector<u32> out(kEngines * 16);
            for (std::size_t at = 0; at < out.size(); at += 8)
                for (unsigned i = 0; i < 4; ++i) out[at + i * 2] = std::bit_cast<u32>(extremes_.low[i]), out[at + i * 2 + 1] = std::bit_cast<u32>(extremes_.high[i]);
            answer_(out);
            return true;
        }
        case 0x352: case 0x359: return true;  // room for a histogram in the board's memory
        case 0x1D4:
            if (n < 2) return false;
            zoom_ = {std::bit_cast<float>(w[0]), std::bit_cast<float>(w[1])};
            return true;
        case 0x1B4:  // a pixel map: its number, its place in the board's memory, its size; the entries follow
            if (n < 3) return false;
            if (w[2] == 0 || w[2] > 65536) return true;
            map_ = w[0] % 10;
            maps_[map_].assign(w[2], 0);
            map_at_ = 0;
            return true;
        case 0x06F:
            for (std::size_t i = 0; i < n && map_at_ < maps_[map_].size(); ++i) maps_[map_][map_at_++] = std::bit_cast<float>(w[i]);
            return true;
        case 0x0C3: return true;
        case 0x1C3: read_buffer_ = w[0]; return true;
        case 0x028:
            if (n < 13) return false;
            begin(named(w[0], w[1], settings_[kDrawFormat], settings_[kDrawType]), w[12]);
            return true;
        case 0x12C: {
            if (n < 16) return false;
            const u32 format = settings_[kDrawFormat];
            const bool color = format != kIndex && format != kStencil && format != kDepth;
            begin(color ? described(w[0], w[1], w[5], format == kAbgr, w[9], w[10]) : named(w[0], w[1], format, w[5]), w[15]);
            return true;
        }
        case 0x122: case 0x165:
            if (n < 4) return false;
            copy_pixels(static_cast<int>(w[0]), static_cast<int>(w[1]), static_cast<int>(w[2]), static_cast<int>(w[3]));
            return true;
        case 0x166:  // a texture in the board's own form follows
            if (n < 11) return false;
            load_.assign(w.begin(), w.end());
            loading_.clear();
            if (load_[4] - 1 < 4096 && load_[5] - 1 < 4096 && load_[9]) wants_ = Wants::Texels;
            return true;
        case 0x077: answer_(std::array<u32, 2>{0, 1}); return true;  // can the board do this zoomed copy by itself?
        default: return false;
    }
}

// The board's own form of a texture: blocks of two by two texels, and of these
// one 16-bit word after the other. Only the first three forms are ever looked
// at by the library; the others just have to come back as they went.
namespace {

struct Texel { unsigned words; std::array<u32, 4> (*split)(u32 texel); u32 (*join)(const std::array<u32, 4>& words); };

Texel texel_form(u32 format) {
    static constexpr auto split4 = [](u32 v) { return (v >> 4 & 0xF) | (v >> 8 & 0xF0) | (v >> 12 & 0xF00) | (v >> 16 & 0xF000); };
    switch (format & 15) {
        case 1: return {1, [](u32 v) { return std::array<u32, 4>{(v & 0xFF) * 0x101}; }, [](const std::array<u32, 4>& w) { return (w[0] >> 8) * 0x1010101; }};
        case 2: return {1, [](u32 v) { return std::array<u32, 4>{(v & 0xFF) * 0x1010 >> 8 | (v >> 28 << 12)}; },
                        [](const std::array<u32, 4>& w) { return (w[0] >> 4 & 0xFF) * 0x10101 | (w[0] >> 12) * 0x11000000; }};
        case 3: return {1, [](u32 v) { return std::array<u32, 4>{(v & 0xFF) | (v >> 24 << 8)}; }, [](const std::array<u32, 4>& w) { return (w[0] & 0xFF) * 0x10101 | w[0] >> 8 << 24; }};
        case 4: return {1, [](u32 v) { return std::array<u32, 4>{(v >> 3 & 0x1F) | (v >> 5 & 0x7E0) | (v >> 8 & 0xF800)}; },
                        [](const std::array<u32, 4>& w) {
                            const u32 r = w[0] & 0x1F, g = w[0] >> 5 & 0x3F, b = w[0] >> 11;
                            return (r << 3 | r >> 2) | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2) << 16 | 0xFF000000;
                        }};
        case 5: return {1, [](u32 v) { return std::array<u32, 4>{split4(v)}; },
                        [](const std::array<u32, 4>& w) { return ((w[0] & 0xF) | (w[0] & 0xF0) << 4 | (w[0] & 0xF00) << 8 | (w[0] & 0xF000) << 12) * 0x11; }};
        case 6: return {2, [](u32 v) { return std::array<u32, 4>{(v & 0xFF) * 0x101, (v >> 24) * 0x101}; },
                        [](const std::array<u32, 4>& w) { return (w[0] >> 8) * 0x10101 | w[1] >> 8 << 24; }};
        case 7: return {2, [](u32 v) { return std::array<u32, 4>{v >> 16, v & 0xFFFF}; }, [](const std::array<u32, 4>& w) { return w[0] << 16 | w[1]; }};
        default: return {4, [](u32 v) { return std::array<u32, 4>{(v & 0xFF) * 0x101, (v >> 8 & 0xFF) * 0x101, (v >> 16 & 0xFF) * 0x101, (v >> 24) * 0x101}; },
                         [](const std::array<u32, 4>& w) { return w[0] >> 8 | (w[1] >> 8) << 8 | (w[2] >> 8) << 16 | (w[3] >> 8) << 24; }};
    }
}

// Calls visit(texel's number, the number of its first word, words to the next one of the texel).
// The blocks stand in rows that are as wide as `strip`, one strip after the other.
template <typename F>
void each_texel(u32 width, u32 height, u32 strip_width, unsigned words, F&& visit) {
    const u32 rows = (height + 1) / 2;
    for (u32 y = 0; y < height; ++y)
        for (u32 x = 0; x < width; ++x) {
            const u32 strip = x - x % strip_width, across = (std::min(width - strip, strip_width) + 1) / 2;
            visit(std::size_t{y} * width + x, (std::size_t{strip / 2} * rows + std::size_t{y / 2} * across + (x - strip) / 2) * 4 * words + (y & 1) * 2 + (x & 1), 4u);
        }
}

}  // namespace

// What the board converted for the library: whole rows. The library cuts it into strips before it loads it.
std::vector<u32> VeniceGl::texels_out(const VeniceTexels& image, u32 format) {
    const Texel form = texel_form(format);
    const u32 width = static_cast<u32>(image.width), height = static_cast<u32>(image.height * image.depth);
    std::vector<u32> out((std::size_t{(width + 1) / 2} * ((height + 1) / 2) * 4 * form.words + 1) / 2);
    each_texel(width, height, std::max(width, 1u), form.words, [&](std::size_t texel, std::size_t at, unsigned step) {
        const auto words = form.split(image.texels[texel]);
        for (unsigned i = 0; i < form.words; ++i, at += step) out[at / 2] |= (words[i] & 0xFFFF) << (at & 1 ? 0 : 16);
    });
    return out;
}

void VeniceGl::texels_in() {
    const Texel form = texel_form(load_[6]);
    u32 width = load_[4], height = load_[5], address = (load_[0] & 0x100000) | load_[1];
    // A load can have every other mipmap level behind the first: those that belong into the same bank.
    for (std::size_t first = 0;;) {
        auto image = std::make_shared<VeniceTexels>();
        image->width = static_cast<int>(width), image->height = static_cast<int>(height);
        image->texels.resize(std::size_t{width} * height);
        each_texel(width, height, 64 / form.words, form.words, [&](std::size_t texel, std::size_t at, unsigned step) {
            std::array<u32, 4> words{};
            at += first * 2;
            for (unsigned i = 0; i < form.words; ++i, at += step) if (at / 2 < loading_.size()) words[i] = loading_[at / 2] >> (at & 1 ? 0 : 16) & 0xFFFF;
            image->texels[texel] = form.join(words);
        });
        planes_->textures[address] = std::move(image);
        const u32 blocks = ((width + 1) / 2) * ((height + 1) / 2);
        if (width <= 2 && height <= 2) break;
        first += std::size_t{blocks} * 2 * form.words;
        address += blocks;
        width = std::max(width / 4, 1u), height = std::max(height / 4, 1u);
        if (first + std::size_t{(width + 1) / 2} * ((height + 1) / 2) * 2 * form.words > loading_.size()) break;
    }
}

void VeniceGl::load_texture() {
    // Depth 0: a part goes into the texture that is there.
    const bool part = load_[8] == 0;
    const u32 wide = part ? load_[12] - load_[10] + 1 : load_[6], high = part ? load_[13] - load_[11] + 1 : load_[7] * load_[8];
    if (wide - 1 >= 4096 || high - 1 >= 1u << 20) return;
    const Image source = described(wide, high, load_[25], load_[27] & 1, load_[29], load_[30]);
    const u32 parts = load_[23];
    const u32 address = (load_[2] & 0x100000) | load_[3];
    auto image = std::make_shared<VeniceTexels>();
    if (part) {
        const auto there = planes_->textures.find(address);
        if (there == planes_->textures.end()) return;
        *image = *there->second;
    } else {
        image->width = static_cast<int>(load_[6]), image->height = static_cast<int>(load_[7]), image->depth = static_cast<int>(load_[8]);
        image->texels.resize(std::size_t{wide} * high);
    }
    const u32 x0 = part ? load_[10] : 0, y0 = part ? load_[11] : 0;
    if (x0 + wide > static_cast<u32>(image->width) || y0 + high > static_cast<u32>(image->height * image->depth)) return;
    const std::size_t row = source.row(static_cast<u32>(loading_.size()));
    for (u32 j = 0; j < high; ++j)
        for (u32 i = 0; i < wide; ++i) {
            Vec c = source(loading_, row * j + std::size_t{source.pixel} * i);
            if (parts == 1) c = {c[0], c[0], c[0], c[0]};
            if (parts == 2) c = {c[0], c[0], c[0], c[1]};
            for (unsigned p = 0; p < 4; ++p) c[p] = c[p] * std::bit_cast<float>(load_[14 + p]) + std::bit_cast<float>(load_[18 + p]);
            image->texels[std::size_t{y0 + j} * static_cast<u32>(image->width) + x0 + i] = pack_color(c.data());
        }
    // The driver can ask for the texture in the board's form, also without keeping it here.
    if (to_program) to_program(texels_out(*image, load_[9]));
    if (!(load_[9] & 0x100)) planes_->textures[address] = std::move(image);
}

// A texture, or a part of one, from the picture
void VeniceGl::copy_texture(std::span<const u32> w) {
    const u32 width = w[6], height = w[7], from_x = w[11], from_y = w[12], wide = w[25] + 1, high = w[24] + 1, parts = w[20];
    if (width - 1 >= 4096 || height - 1 >= 4096 || wide > width || high > height || from_x + wide > width || from_y + high > height) return;
    auto& texture = planes_->textures[(w[2] & 0x100000) | w[3]];
    auto image = std::make_shared<VeniceTexels>();
    if (texture && texture->width == static_cast<int>(width) && texture->height == static_cast<int>(height)) *image = *texture;
    image->width = static_cast<int>(width), image->height = static_cast<int>(height);
    image->texels.resize(std::size_t{width} * height * static_cast<u32>(image->depth));
    for (u32 y = 0; y < high; ++y)
        for (u32 x = 0; x < wide; ++x) {
            Vec c = fetch(static_cast<int>(w[8] + x), static_cast<int>(w[9] + y), kRgba);
            if (parts == 1) c = {c[0], c[0], c[0], c[0]};
            if (parts == 2) c = {c[0], c[0], c[0], c[3]};
            image->texels[std::size_t{from_y + y} * width + from_x + x] = pack_color(c.data());
        }
    texture = std::move(image);
}

}  // namespace vb::ip19

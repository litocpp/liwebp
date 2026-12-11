// Copyright 2010 Google Inc. All Rights Reserved.
// Scalar reconstruction uses the VP8 equations in RFC 6386 and libwebp.

module liwebp:vp8_pixels;
import rstd;
import licolor;

using namespace rstd::prelude;

namespace liwebp
{
using Byte             = rstd::uint8_t;
using Coefficient      = rstd::int16_t;
using CoefficientBlock = array<Coefficient, 16>;

struct Plane {
    mut_ref<Byte[]> pixels;
    int             stride;

    auto row(int y) const noexcept -> mut_ref<Byte[]> {
        const auto width = usize(stride);
        return pixels.subslice(usize(y) * width, width);
    }
};

enum Prediction : unsigned char
{
    Dc,
    TrueMotion,
    Vertical,
    Horizontal,
    DownRight,
    VerticalRight,
    DownLeft,
    VerticalLeft,
    HorizontalDown,
    HorizontalUp,
};

constexpr auto clamp(int value, int low, int high) noexcept -> int {
    return rstd::min(rstd::cmp::max(value, low), high);
}

constexpr auto sample(int value) noexcept -> Byte {
    return static_cast<Byte>(clamp(value, 0, 255));
}

constexpr auto average2(int a, int b) noexcept -> Byte {
    return static_cast<Byte>((a + b + 1) >> 1);
}

constexpr auto average3(int a, int b, int c) noexcept -> Byte {
    return static_cast<Byte>((a + 2 * b + c + 2) >> 2);
}

auto top_sample(Plane plane, int x, int y) noexcept -> int {
    return y == 0 ? 127 : plane.row(y - 1)[usize(x)];
}

auto left_sample(Plane plane, int x, int y) noexcept -> int {
    return x == 0 ? 129 : plane.row(y)[usize(x - 1)];
}

auto corner_sample(Plane plane, int x, int y) noexcept -> int {
    return y == 0 ? 127 : left_sample(plane, x, y - 1);
}

template<int Size>
void predict_large(Plane plane, int x, int y, Prediction mode) noexcept {
    if (mode == Dc) {
        int sum   = 0;
        int count = 0;
        if (x != 0) {
            for (int i = 0; i < Size; ++i) sum += left_sample(plane, x, y + i);
            count += Size;
        }
        if (y != 0) {
            for (int i = 0; i < Size; ++i) sum += top_sample(plane, x + i, y);
            count += Size;
        }
        const auto value = static_cast<Byte>(count ? (sum + count / 2) / count : 128);
        for (int j = 0; j < Size; ++j) {
            auto output = plane.row(y + j);
            for (int i = 0; i < Size; ++i) output[usize(x + i)] = value;
        }
        return;
    }

    const int corner = corner_sample(plane, x, y);
    for (int j = 0; j < Size; ++j) {
        const auto left   = left_sample(plane, x, y + j);
        auto       output = plane.row(y + j);
        for (int i = 0; i < Size; ++i) {
            const auto top       = top_sample(plane, x + i, y);
            const auto value     = mode == Vertical     ? top
                                   : mode == Horizontal ? left
                                                        : top + left - corner;
            output[usize(x + i)] = sample(value);
        }
    }
}

void predict_small(Plane plane, int x, int y, slice<Byte> top_right, Prediction mode) noexcept {
    array<Byte, 8> t;
    array<Byte, 4> l;
    for (int i = 0; i < 4; ++i) {
        t[usize(i)] = static_cast<Byte>(top_sample(plane, x + i, y));
        l[usize(i)] = static_cast<Byte>(left_sample(plane, x, y + i));
    }
    for (int i = 0; i < 4; ++i) {
        t[usize(4 + i)] = ! top_right.is_empty()
                              ? top_right[usize(i)]
                              : static_cast<Byte>(top_sample(plane, x + 4 + i, y));
    }
    const auto               corner = corner_sample(plane, x, y);
    array<array<Byte, 4>, 4> block {};
    const auto               a = t[usize(0)], b = t[usize(1)], c = t[usize(2)], d = t[usize(3)];
    const auto               e = t[usize(4)], f = t[usize(5)], g = t[usize(6)], h = t[usize(7)];
    const auto               i = l[usize(0)], j = l[usize(1)], k = l[usize(2)], m = l[usize(3)];
    switch (mode) {
    case Dc: {
        const auto dc = static_cast<Byte>((a + b + c + d + i + j + k + m + 4) >> 3);
        for (auto& row : block) {
            for (auto& value : row) value = dc;
        }
        break;
    }
    case TrueMotion:
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 4; ++col)
                block[usize(row)][usize(col)] = sample(t[usize(col)] + l[usize(row)] - corner);
        }
        break;
    case Vertical: {
        const array<Byte, 4> values {
            average3(corner, a, b), average3(a, b, c), average3(b, c, d), average3(c, d, e)
        };
        for (auto& row : block) {
            for (int col = 0; col < 4; ++col) row[usize(col)] = values[usize(col)];
        }
        break;
    }
    case Horizontal: {
        const array<Byte, 4> values {
            average3(corner, i, j), average3(i, j, k), average3(j, k, m), average3(k, m, m)
        };
        for (int row = 0; row < 4; ++row) {
            for (auto& value : block[usize(row)]) value = values[usize(row)];
        }
        break;
    }
    case DownRight: {
        const array<Byte, 7> diagonal { average3(j, k, m),      average3(i, j, k),
                                        average3(corner, i, j), average3(a, corner, i),
                                        average3(b, a, corner), average3(c, b, a),
                                        average3(d, c, b) };
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 4; ++col)
                block[usize(row)][usize(col)] = diagonal[usize(3 + col - row)];
        }
        break;
    }
    case DownLeft: {
        const array<Byte, 7> diagonal { average3(a, b, c), average3(b, c, d), average3(c, d, e),
                                        average3(d, e, f), average3(e, f, g), average3(f, g, h),
                                        average3(g, h, h) };
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 4; ++col)
                block[usize(row)][usize(col)] = diagonal[usize(col + row)];
        }
        break;
    }
    case VerticalRight:
        block[usize(0)][usize(0)] = block[usize(2)][usize(1)] = average2(corner, a);
        block[usize(0)][usize(1)] = block[usize(2)][usize(2)] = average2(a, b);
        block[usize(0)][usize(2)] = block[usize(2)][usize(3)] = average2(b, c);
        block[usize(0)][usize(3)]                             = average2(c, d);
        block[usize(1)][usize(0)] = block[usize(3)][usize(1)] = average3(i, corner, a);
        block[usize(1)][usize(1)] = block[usize(3)][usize(2)] = average3(corner, a, b);
        block[usize(1)][usize(2)] = block[usize(3)][usize(3)] = average3(a, b, c);
        block[usize(1)][usize(3)]                             = average3(b, c, d);
        block[usize(2)][usize(0)]                             = average3(j, i, corner);
        block[usize(3)][usize(0)]                             = average3(k, j, i);
        break;
    case VerticalLeft:
        block[usize(0)][usize(0)] = average2(a, b);
        block[usize(0)][usize(1)] = block[usize(2)][usize(0)] = average2(b, c);
        block[usize(0)][usize(2)] = block[usize(2)][usize(1)] = average2(c, d);
        block[usize(0)][usize(3)] = block[usize(2)][usize(2)] = average2(d, e);
        block[usize(1)][usize(0)]                             = average3(a, b, c);
        block[usize(1)][usize(1)] = block[usize(3)][usize(0)] = average3(b, c, d);
        block[usize(1)][usize(2)] = block[usize(3)][usize(1)] = average3(c, d, e);
        block[usize(1)][usize(3)] = block[usize(3)][usize(2)] = average3(d, e, f);
        block[usize(2)][usize(3)]                             = average3(e, f, g);
        block[usize(3)][usize(3)]                             = average3(f, g, h);
        break;
    case HorizontalDown:
        block[usize(0)][usize(0)] = block[usize(1)][usize(2)] = average2(i, corner);
        block[usize(1)][usize(0)] = block[usize(2)][usize(2)] = average2(j, i);
        block[usize(2)][usize(0)] = block[usize(3)][usize(2)] = average2(k, j);
        block[usize(3)][usize(0)]                             = average2(m, k);
        block[usize(0)][usize(1)] = block[usize(1)][usize(3)] = average3(i, corner, a);
        block[usize(1)][usize(1)] = block[usize(2)][usize(3)] = average3(j, i, corner);
        block[usize(2)][usize(1)] = block[usize(3)][usize(3)] = average3(k, j, i);
        block[usize(3)][usize(1)]                             = average3(m, k, j);
        block[usize(0)][usize(2)]                             = average3(corner, a, b);
        block[usize(0)][usize(3)]                             = average3(a, b, c);
        break;
    case HorizontalUp:
        block[usize(0)][usize(0)] = average2(i, j);
        block[usize(0)][usize(2)] = block[usize(1)][usize(0)] = average2(j, k);
        block[usize(1)][usize(2)] = block[usize(2)][usize(0)] = average2(k, m);
        block[usize(0)][usize(1)]                             = average3(i, j, k);
        block[usize(0)][usize(3)] = block[usize(1)][usize(1)] = average3(j, k, m);
        block[usize(1)][usize(3)] = block[usize(2)][usize(1)] = average3(k, m, m);
        block[usize(2)][usize(2)] = block[usize(2)][usize(3)] = m;
        for (auto& value : block[usize(3)]) value = m;
        break;
    }

    for (int row = 0; row < 4; ++row) {
        auto dest = plane.row(y + row);
        for (int col = 0; col < 4; ++col) dest[usize(x + col)] = block[usize(row)][usize(col)];
    }
}

auto idct_sin(int value) noexcept -> int {
    return static_cast<int>((rstd::int64_t(value) * 35468) >> 16);
}

auto idct_cos(int value) noexcept -> int {
    return value + static_cast<int>((rstd::int64_t(value) * 20091) >> 16);
}

void inverse_dct(const CoefficientBlock& coefficients,
                 Plane                   plane,
                 int                     origin_x,
                 int                     origin_y) noexcept {
    constexpr Coefficient zeros[15] {};
    bool                  dc_only;
    [[unsafe]] { dc_only = __builtin_memcmp(coefficients.data() + 1, zeros, sizeof(zeros)) == 0; }
    if (dc_only) {
        const int delta = (coefficients[usize()] + 4) >> 3;
        if (delta == 0) return;
        for (int y = 0; y < 4; ++y) {
            auto pixels = plane.row(origin_y + y).subslice(usize(origin_x), usize(4));
            for (usize x {}; x < usize(4); ++x) pixels[x] = sample(pixels[x] + delta);
        }
        return;
    }
    array<array<int, 4>, 4> interleaved;
    for (int x = 0; x < 4; ++x) {
        const int a = coefficients[usize(x)] + coefficients[usize(x + 8)];
        const int b = coefficients[usize(x)] - coefficients[usize(x + 8)];
        const int c = idct_sin(coefficients[usize(x + 4)]) - idct_cos(coefficients[usize(x + 12)]);
        const int d = idct_cos(coefficients[usize(x + 4)]) + idct_sin(coefficients[usize(x + 12)]);
        interleaved[usize(0)][usize(x)] = a + d;
        interleaved[usize(1)][usize(x)] = b + c;
        interleaved[usize(2)][usize(x)] = b - c;
        interleaved[usize(3)][usize(x)] = a - d;
    }
    for (int y = 0; y < 4; ++y) {
        const auto& row    = interleaved[usize(y)];
        auto        pixels = plane.row(origin_y + y).subslice(usize(origin_x), usize(4));
        const int   a      = row[usize(0)] + row[usize(2)] + 4;
        const int   b      = row[usize(0)] - row[usize(2)] + 4;
        const int   c      = idct_sin(row[usize(1)]) - idct_cos(row[usize(3)]);
        const int   d      = idct_cos(row[usize(1)]) + idct_sin(row[usize(3)]);
        pixels[usize(0)]   = sample(pixels[usize(0)] + ((a + d) >> 3));
        pixels[usize(1)]   = sample(pixels[usize(1)] + ((b + c) >> 3));
        pixels[usize(2)]   = sample(pixels[usize(2)] + ((b - c) >> 3));
        pixels[usize(3)]   = sample(pixels[usize(3)] + ((a - d) >> 3));
    }
}

void inverse_wht(const CoefficientBlock&     coefficients,
                 mut_ref<CoefficientBlock[]> blocks) noexcept {
    array<array<int, 4>, 4> transformed;
    for (int x = 0; x < 4; ++x) {
        const int a                     = coefficients[usize(x)] + coefficients[usize(x + 12)];
        const int b                     = coefficients[usize(x + 4)] + coefficients[usize(x + 8)];
        const int c                     = coefficients[usize(x + 4)] - coefficients[usize(x + 8)];
        const int d                     = coefficients[usize(x)] - coefficients[usize(x + 12)];
        transformed[usize(0)][usize(x)] = a + b;
        transformed[usize(1)][usize(x)] = c + d;
        transformed[usize(2)][usize(x)] = a - b;
        transformed[usize(3)][usize(x)] = d - c;
    }
    for (usize y {}; y < transformed.len(); ++y) {
        const auto& row                   = transformed[y];
        const auto  first                 = y * usize(4);
        const int   a                     = row[usize(0)] + row[usize(3)] + 3;
        const int   b                     = row[usize(1)] + row[usize(2)];
        const int   c                     = row[usize(1)] - row[usize(2)];
        const int   d                     = row[usize(0)] - row[usize(3)] + 3;
        blocks[first + usize(0)][usize()] = static_cast<Coefficient>((a + b) >> 3);
        blocks[first + usize(1)][usize()] = static_cast<Coefficient>((c + d) >> 3);
        blocks[first + usize(2)][usize()] = static_cast<Coefficient>((a - b) >> 3);
        blocks[first + usize(3)][usize()] = static_cast<Coefficient>((d - c) >> 3);
    }
}

struct Filter {
    int  inner_level {};
    int  limit {};
    int  variance {};
    bool inner {};
};

using FilterBytes   = rstd::simd::Simd<u8, 8>;
using FilterSamples = rstd::simd::Simd<i16, 8>;

template<bool Simple, bool External>
auto filter_lanes(auto load, auto store, Filter strength) noexcept -> bool {
    using Samples    = FilterSamples;
    const auto splat = [](int value) {
        return Samples::splat(i16(value));
    };
    const auto abs = [](Samples value) {
        return value.max(Samples() - value);
    };
    const auto bounded = [&](Samples value, int low, int high) {
        return value.max(splat(low)).min(splat(high));
    };
    const auto p1 = load(-2), p0 = load(-1), q0 = load(0), q1 = load(1);
    const auto gap        = q0 - p0;
    const auto outer_gap  = p1 - q1;
    const auto threshold  = splat(2 * (strength.limit + (External ? 4 : 0)) + 1);
    auto       active     = (splat(4) * abs(gap) + abs(outer_gap)).simd_le(threshold);
    auto       difference = splat(3) * gap + bounded(outer_gap, -128, 127);
    if constexpr (! Simple) {
        const auto p2 = load(-3), q2 = load(2);
        const auto left = abs(p1 - p0), right = abs(q0 - q1);
        const auto inner_limit = splat(strength.inner_level);
        const auto near        = left.max(right).max(abs(p2 - p1)).max(abs(q1 - q2));
        const auto far         = abs(load(-4) - p2).max(abs(q2 - load(3)));
        active                 = active & near.max(far).simd_le(inner_limit);
        if (! active.any()) return false;

        const auto wide = active & left.max(right).simd_le(splat(strength.variance));
        if constexpr (External) {
            const auto clipped = bounded(difference, -128, 127);
            const auto delta   = [&](int factor) {
                return (splat(factor) * clipped + splat(63)).wrapping_shr(u64(7));
            };
            store(-3, p2 + wide.select(delta(9), Samples()));
            store(-2, p1 + wide.select(delta(18), Samples()));
            store(
                -1,
                p0 + wide.select(delta(27),
                                 active.select(
                                     bounded((difference + splat(3)).wrapping_shr(u64(3)), -16, 15),
                                     Samples())));
            store(
                0,
                q0 - wide.select(delta(27),
                                 active.select(
                                     bounded((difference + splat(4)).wrapping_shr(u64(3)), -16, 15),
                                     Samples())));
            store(1, q1 - wide.select(delta(18), Samples()));
            store(2, q2 - wide.select(delta(9), Samples()));
            return true;
        } else {
            difference       = wide.select(splat(3) * gap, difference);
            const auto first = bounded((difference + splat(4)).wrapping_shr(u64(3)), -16, 15);
            const auto outer = wide.select((first + splat(1)).wrapping_shr(u64(1)), Samples());
            store(-2, p1 + outer);
            store(1, q1 - outer);
        }
    }
    const auto second = bounded((difference + splat(3)).wrapping_shr(u64(3)), -16, 15);
    const auto first  = bounded((difference + splat(4)).wrapping_shr(u64(3)), -16, 15);
    store(-1, p0 + active.select(second, Samples()));
    store(0, q0 - active.select(first, Samples()));
    return true;
}

auto transpose_filter_block(const array<FilterBytes, 8>& input) noexcept -> array<FilterBytes, 8> {
    array<FilterBytes, 8> pairs;
    for (usize row {}; row < usize(8); row += usize(2)) {
        const auto [low, high] = input[row].interleave(input[row + usize(1)]);
        pairs[row]             = low;
        pairs[row + usize(1)]  = high;
    }
    array<FilterBytes, 8> groups;
    for (usize row {}; row < usize(8); row += usize(4)) {
        for (usize half {}; half < usize(2); ++half) {
            const auto first              = pairs[row + half];
            const auto second             = pairs[row + half + usize(2)];
            groups[row + half * usize(2)] = first.swizzle<0, 1, 8, 9, 2, 3, 10, 11>(second);
            groups[row + half * usize(2) + usize(1)] =
                first.swizzle<4, 5, 12, 13, 6, 7, 14, 15>(second);
        }
    }
    array<FilterBytes, 8> result;
    for (usize pair {}; pair < usize(4); ++pair) {
        const auto top                     = groups[pair];
        const auto bottom                  = groups[pair + usize(4)];
        result[pair * usize(2)]            = top.swizzle<0, 1, 2, 3, 8, 9, 10, 11>(bottom);
        result[pair * usize(2) + usize(1)] = top.swizzle<4, 5, 6, 7, 12, 13, 14, 15>(bottom);
    }
    return result;
}

template<bool Simple, bool External, bool Vertical>
void filter_edge(Plane plane, int edge, Filter strength) noexcept {
    const auto row = [&](int offset) {
        [[unsafe]] {
            return reinterpret_cast<rstd::byte*>(plane.pixels.as_raw_ptr() + edge +
                                                 offset * plane.stride);
        }
    };
    if constexpr (Vertical) {
        array<FilterBytes, 8> rows;
        for (int i = 0; i < 8; ++i) {
            [[unsafe]] { rows[usize(i)] = FilterBytes::load_unaligned(row(i) - 4); }
        }
        auto       lanes = transpose_filter_block(rows);
        const auto load  = [&](int offset) {
            return lanes[usize(offset + 4)].saturating_cast<i16>();
        };
        const auto store = [&](int offset, FilterSamples values) {
            lanes[usize(offset + 4)] = values.saturating_cast<u8>();
        };
        if (! filter_lanes<Simple, External>(load, store, strength)) return;
        rows = transpose_filter_block(lanes);
        for (int i = 0; i < 8; ++i) {
            [[unsafe]] { rows[usize(i)].store_unaligned(row(i) - 4); }
        }
    } else {
        const auto load = [&](int offset) {
            return FilterBytes::load_unaligned(row(offset)).template saturating_cast<i16>();
        };
        const auto store = [&](int offset, FilterSamples values) {
            values.saturating_cast<u8>().store_unaligned(row(offset));
        };
        filter_lanes<Simple, External>(load, store, strength);
    }
}

template<int Block, bool Vertical>
void filter_block_edges(Plane plane, int x, int y, Filter filter, bool simple) noexcept {
    const auto first   = y * plane.stride + x;
    const auto step    = Vertical ? 1 : plane.stride;
    const auto advance = Vertical ? plane.stride : 1;
    const auto edge    = [&]<bool Simple, bool External>(int start) {
        for (int i = 0; i < Block; i += 8)
            filter_edge<Simple, External, Vertical>(plane, start + i * advance, filter);
    };
    const auto row = [&]<bool Simple>() {
        if ((Vertical ? x : y) > 0) edge.template operator()<Simple, true>(first);
        if (filter.inner) {
            for (int i = 4; i < Block; i += 4)
                edge.template operator()<Simple, false>(first + i * step);
        }
    };
    if (simple)
        row.template operator()<true>();
    else
        row.template operator()<false>();
}

template<int Block>
void filter_vertical(Plane plane, int x, int y, Filter filter, bool simple) noexcept {
    filter_block_edges<Block, true>(plane, x, y, filter, simple);
}

template<int Block>
void filter_horizontal(Plane plane, int x, int y, Filter filter, bool simple) noexcept {
    filter_block_edges<Block, false>(plane, x, y, filter, simple);
}

struct ChromaRow {
    slice<Byte> u, v;

    auto packed(usize x) const noexcept -> unsigned {
        // The interpolation sums fit in 12 bits per channel, with room between channels.
        return unsigned(u[x]) | (unsigned(v[x]) << 16);
    }
};

struct RgbRow {
    slice<Byte>   luma;
    mut_ref<u8[]> pixels;

    void write(usize x, unsigned chroma) const noexcept {
        const auto rgb = licolor::ycbcr601_limited_range_to_rgb8(
            u8(luma[x]), u8(static_cast<Byte>(chroma)), u8(static_cast<Byte>(chroma >> 16)));
        const auto offset         = x * usize(4);
        pixels[offset]            = rgb.red;
        pixels[offset + usize(1)] = rgb.green;
        pixels[offset + usize(2)] = rgb.blue;
    }
};

template<bool paired>
void upsample_rows(RgbRow top, RgbRow bottom, ChromaRow upper, ChromaRow lower) noexcept {
    constexpr unsigned round2      = 0x00020002u;
    constexpr unsigned round4      = 0x00080008u;
    const auto         width       = top.luma.len();
    auto               u           = upper.packed(usize());
    auto               l           = lower.packed(usize());
    auto               prev_top    = 3 * u + l;
    auto               prev_bottom = u + 3 * l;
    top.write(usize(), (prev_top + round2) >> 2);
    if constexpr (paired) bottom.write(usize(), (prev_bottom + round2) >> 2);

    const auto last = (width - usize(1)) / usize(2);
    for (usize x(1); x <= last; ++x) {
        u                   = upper.packed(x);
        l                   = lower.packed(x);
        const auto next_top = 3 * u + l;
        const auto left     = x * usize(2) - usize(1);
        top.write(left, (3 * prev_top + next_top + round4) >> 4);
        top.write(left + usize(1), (prev_top + 3 * next_top + round4) >> 4);
        prev_top = next_top;
        if constexpr (paired) {
            const auto next_bottom = u + 3 * l;
            bottom.write(left, (3 * prev_bottom + next_bottom + round4) >> 4);
            bottom.write(left + usize(1), (prev_bottom + 3 * next_bottom + round4) >> 4);
            prev_bottom = next_bottom;
        }
    }
    if (width % usize(2) == usize()) {
        top.write(width - usize(1), (prev_top + round2) >> 2);
        if constexpr (paired) bottom.write(width - usize(1), (prev_bottom + round2) >> 2);
    }
}

void output_rgb(Plane                 y_plane,
                Plane                 u_plane,
                Plane                 v_plane,
                licolor::PixelViewMut output) noexcept {
    const auto width     = usize(output.width.to_primitive());
    const int  height    = static_cast<int>(output.height.to_primitive());
    const auto stride    = output.stride;
    const auto row_bytes = width * usize(4);
    const auto rgb       = [&](int row) {
        return RgbRow { y_plane.row(row).as_ref().subslice(usize(), width),
                        output.bytes.subslice(usize(row) * stride, row_bytes) };
    };
    const auto chroma = [&](int row) {
        return ChromaRow { u_plane.row(row).as_ref(), v_plane.row(row).as_ref() };
    };
    const auto first = chroma(0);
    upsample_rows<false>(rgb(0), {}, first, first);
    for (int y = 1; y + 1 < height; y += 2) {
        upsample_rows<true>(rgb(y), rgb(y + 1), chroma(y / 2), chroma(y / 2 + 1));
    }
    if ((height & 1) == 0) {
        const auto last = chroma(height / 2 - 1);
        upsample_rows<false>(rgb(height - 1), {}, last, last);
    }
}
} // namespace liwebp

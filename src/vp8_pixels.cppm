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

constexpr auto magnitude(int value) noexcept -> int {
    return value < 0 ? -value : value;
}

void filter_two(mut_ref<Byte[]> pixels, int edge, int step) noexcept {
    const int p0 = pixels[usize(edge - step)], q0 = pixels[usize(edge)];
    const int diff = 3 * (q0 - p0) +
                     clamp(pixels[usize(edge - 2 * step)] - pixels[usize(edge + step)], -128, 127);
    pixels[usize(edge - step)] = sample(p0 + clamp((diff + 3) >> 3, -16, 15));
    pixels[usize(edge)]        = sample(q0 - clamp((diff + 4) >> 3, -16, 15));
}

void filter_four(mut_ref<Byte[]> pixels, int edge, int step) noexcept {
    const int p0 = pixels[usize(edge - step)], q0 = pixels[usize(edge)];
    const int diff                 = 3 * (q0 - p0);
    const int first                = clamp((diff + 4) >> 3, -16, 15);
    const int second               = clamp((diff + 3) >> 3, -16, 15);
    const int outer                = (first + 1) >> 1;
    pixels[usize(edge - 2 * step)] = sample(pixels[usize(edge - 2 * step)] + outer);
    pixels[usize(edge - step)]     = sample(p0 + second);
    pixels[usize(edge)]            = sample(q0 - first);
    pixels[usize(edge + step)]     = sample(pixels[usize(edge + step)] - outer);
}

void filter_six(mut_ref<Byte[]> pixels, int edge, int step) noexcept {
    const int diff = 3 * (pixels[usize(edge)] - pixels[usize(edge - step)]) +
                     clamp(pixels[usize(edge - 2 * step)] - pixels[usize(edge + step)], -128, 127);
    const int clipped = clamp(diff, -128, 127);
    for (int i = 0; i < 3; ++i) {
        const int adjust = (9 * (3 - i) * clipped + 63) >> 7;
        pixels[usize(edge - (i + 1) * step)] =
            sample(pixels[usize(edge - (i + 1) * step)] + adjust);
        pixels[usize(edge + i * step)] = sample(pixels[usize(edge + i * step)] - adjust);
    }
}

void filter_edge(mut_ref<Byte[]> pixels,
                 int             edge,
                 int             step,
                 int             advance,
                 int             length,
                 Filter          strength,
                 bool            simple,
                 bool            external) noexcept {
    const int threshold = 2 * (strength.limit + (external ? 4 : 0)) + 1;
    for (int i = 0; i < length; ++i) {
        const auto pos = edge + i * advance;
        if (4 * magnitude(pixels[usize(pos - step)] - pixels[usize(pos)]) +
                magnitude(pixels[usize(pos - 2 * step)] - pixels[usize(pos + step)]) >
            threshold)
            continue;
        if (simple) {
            filter_two(pixels, pos, step);
            continue;
        }

        const auto edge_left = magnitude(pixels[usize(pos - 2 * step)] - pixels[usize(pos - step)]);
        const auto edge_right = magnitude(pixels[usize(pos)] - pixels[usize(pos + step)]);
        const auto limit      = strength.inner_level;
        if (edge_left > limit || edge_right > limit ||
            magnitude(pixels[usize(pos - 4 * step)] - pixels[usize(pos - 3 * step)]) > limit ||
            magnitude(pixels[usize(pos - 3 * step)] - pixels[usize(pos - 2 * step)]) > limit ||
            magnitude(pixels[usize(pos + step)] - pixels[usize(pos + 2 * step)]) > limit ||
            magnitude(pixels[usize(pos + 2 * step)] - pixels[usize(pos + 3 * step)]) > limit)
            continue;

        if (edge_left > strength.variance || edge_right > strength.variance)
            filter_two(pixels, pos, step);
        else if (external)
            filter_six(pixels, pos, step);
        else
            filter_four(pixels, pos, step);
    }
}

template<int Block>
void filter_vertical(Plane plane, int x, int y, Filter filter, bool simple) noexcept {
    const auto first = y * plane.stride + x;
    if (x > 0) filter_edge(plane.pixels, first, 1, plane.stride, Block, filter, simple, true);
    if (filter.inner) {
        for (int i = 4; i < Block; i += 4)
            filter_edge(plane.pixels, first + i, 1, plane.stride, Block, filter, simple, false);
    }
}

template<int Block>
void filter_horizontal(Plane plane, int x, int y, Filter filter, bool simple) noexcept {
    const auto first = y * plane.stride + x;
    if (y > 0) filter_edge(plane.pixels, first, plane.stride, 1, Block, filter, simple, true);
    if (filter.inner) {
        for (int i = 4; i < Block; i += 4)
            filter_edge(plane.pixels,
                        first + i * plane.stride,
                        plane.stride,
                        1,
                        Block,
                        filter,
                        simple,
                        false);
    }
}

auto interpolate_chroma(Plane plane, int x, int x_neighbor, int y, int y_neighbor) noexcept -> u8 {
    const auto center = plane.row(y);
    const auto other  = plane.row(y_neighbor);
    return u8(static_cast<Byte>((9 * center[usize(x)] + 3 * center[usize(x_neighbor)] +
                                 3 * other[usize(x)] + other[usize(x_neighbor)] + 8) >>
                                4));
}

void output_rgb(Plane                 y_plane,
                Plane                 u_plane,
                Plane                 v_plane,
                licolor::PixelViewMut output) noexcept {
    const int  width     = static_cast<int>(output.width.to_primitive());
    const int  height    = static_cast<int>(output.height.to_primitive());
    const int  last_x    = (width - 1) / 2;
    const int  last_y    = (height - 1) / 2;
    const auto stride    = output.stride;
    const auto row_bytes = usize(width) * usize(4);
    for (int y = 0; y < height; ++y) {
        const auto luma   = y_plane.row(y);
        auto       row    = output.bytes.subslice(usize(y) * stride, row_bytes);
        const int  cy     = y / 2;
        const int  near_y = clamp(cy + (y % 2 ? 1 : -1), 0, last_y);
        for (int x = 0; x < width; ++x) {
            const int  cx     = x / 2;
            const int  near_x = clamp(cx + (x % 2 ? 1 : -1), 0, last_x);
            const auto u      = interpolate_chroma(u_plane, cx, near_x, cy, near_y);
            const auto v      = interpolate_chroma(v_plane, cx, near_x, cy, near_y);
            const auto rgb    = licolor::ycbcr601_limited_range_to_rgb8(u8(luma[usize(x)]), u, v);
            row[usize(4 * x)] = rgb.red;
            row[usize(4 * x + 1)] = rgb.green;
            row[usize(4 * x + 2)] = rgb.blue;
        }
    }
}
} // namespace liwebp

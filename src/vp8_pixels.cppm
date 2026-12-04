// Copyright 2010 Google Inc. All Rights Reserved.
// Scalar reconstruction uses the VP8 equations in RFC 6386 and libwebp.

module liwebp:vp8_pixels;
import rstd;
import licolor;

using namespace rstd::prelude;

namespace liwebp
{
using Byte        = rstd::uint8_t;
using Coefficient = rstd::int16_t;

struct Plane {
    Byte* pixels;
    int   stride;

    auto row(int y) const noexcept -> Byte* { return pixels + y * stride; }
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
    return y == 0 ? 127 : plane.row(y - 1)[x];
}

auto left_sample(Plane plane, int x, int y) noexcept -> int {
    return x == 0 ? 129 : plane.row(y)[x - 1];
}

auto corner_sample(Plane plane, int x, int y) noexcept -> int {
    return y == 0 ? 127 : left_sample(plane, x, y - 1);
}

template<int Size>
void predict_large(Plane plane, int x, int y, Prediction mode) noexcept {
    auto* output = plane.row(y) + x;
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
            for (int i = 0; i < Size; ++i) output[j * plane.stride + i] = value;
        }
        return;
    }

    const int corner = corner_sample(plane, x, y);
    for (int j = 0; j < Size; ++j) {
        const auto left = left_sample(plane, x, y + j);
        for (int i = 0; i < Size; ++i) {
            const auto top               = top_sample(plane, x + i, y);
            const auto value             = mode == Vertical     ? top
                                           : mode == Horizontal ? left
                                                                : top + left - corner;
            output[j * plane.stride + i] = sample(value);
        }
    }
}

void predict_small(Plane plane, int x, int y, const Byte* top_right, Prediction mode) noexcept {
    Byte t[8], l[4];
    for (int i = 0; i < 4; ++i) {
        t[i] = static_cast<Byte>(top_sample(plane, x + i, y));
        l[i] = static_cast<Byte>(left_sample(plane, x, y + i));
    }
    for (int i = 0; i < 4; ++i) {
        t[4 + i] = top_right ? top_right[i] : static_cast<Byte>(top_sample(plane, x + 4 + i, y));
    }
    const auto corner = corner_sample(plane, x, y);
    Byte       block[4][4] {};
    const auto a = t[0], b = t[1], c = t[2], d = t[3];
    const auto e = t[4], f = t[5], g = t[6], h = t[7];
    const auto i = l[0], j = l[1], k = l[2], m = l[3];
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
            for (int col = 0; col < 4; ++col) block[row][col] = sample(t[col] + l[row] - corner);
        }
        break;
    case Vertical: {
        const Byte values[] {
            average3(corner, a, b), average3(a, b, c), average3(b, c, d), average3(c, d, e)
        };
        for (auto& row : block) {
            for (int col = 0; col < 4; ++col) row[col] = values[col];
        }
        break;
    }
    case Horizontal: {
        const Byte values[] {
            average3(corner, i, j), average3(i, j, k), average3(j, k, m), average3(k, m, m)
        };
        for (int row = 0; row < 4; ++row) {
            for (auto& value : block[row]) value = values[row];
        }
        break;
    }
    case DownRight: {
        const Byte diagonal[] { average3(j, k, m),      average3(i, j, k),
                                average3(corner, i, j), average3(a, corner, i),
                                average3(b, a, corner), average3(c, b, a),
                                average3(d, c, b) };
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 4; ++col) block[row][col] = diagonal[3 + col - row];
        }
        break;
    }
    case DownLeft: {
        const Byte diagonal[] { average3(a, b, c), average3(b, c, d), average3(c, d, e),
                                average3(d, e, f), average3(e, f, g), average3(f, g, h),
                                average3(g, h, h) };
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 4; ++col) block[row][col] = diagonal[col + row];
        }
        break;
    }
    case VerticalRight:
        block[0][0] = block[2][1] = average2(corner, a);
        block[0][1] = block[2][2] = average2(a, b);
        block[0][2] = block[2][3] = average2(b, c);
        block[0][3]               = average2(c, d);
        block[1][0] = block[3][1] = average3(i, corner, a);
        block[1][1] = block[3][2] = average3(corner, a, b);
        block[1][2] = block[3][3] = average3(a, b, c);
        block[1][3]               = average3(b, c, d);
        block[2][0]               = average3(j, i, corner);
        block[3][0]               = average3(k, j, i);
        break;
    case VerticalLeft:
        block[0][0] = average2(a, b);
        block[0][1] = block[2][0] = average2(b, c);
        block[0][2] = block[2][1] = average2(c, d);
        block[0][3] = block[2][2] = average2(d, e);
        block[1][0]               = average3(a, b, c);
        block[1][1] = block[3][0] = average3(b, c, d);
        block[1][2] = block[3][1] = average3(c, d, e);
        block[1][3] = block[3][2] = average3(d, e, f);
        block[2][3]               = average3(e, f, g);
        block[3][3]               = average3(f, g, h);
        break;
    case HorizontalDown:
        block[0][0] = block[1][2] = average2(i, corner);
        block[1][0] = block[2][2] = average2(j, i);
        block[2][0] = block[3][2] = average2(k, j);
        block[3][0]               = average2(m, k);
        block[0][1] = block[1][3] = average3(i, corner, a);
        block[1][1] = block[2][3] = average3(j, i, corner);
        block[2][1] = block[3][3] = average3(k, j, i);
        block[3][1]               = average3(m, k, j);
        block[0][2]               = average3(corner, a, b);
        block[0][3]               = average3(a, b, c);
        break;
    case HorizontalUp:
        block[0][0] = average2(i, j);
        block[0][2] = block[1][0] = average2(j, k);
        block[1][2] = block[2][0] = average2(k, m);
        block[0][1]               = average3(i, j, k);
        block[0][3] = block[1][1] = average3(j, k, m);
        block[1][3] = block[2][1] = average3(k, m, m);
        block[2][2] = block[2][3] = m;
        for (auto& value : block[3]) value = m;
        break;
    }

    for (int row = 0; row < 4; ++row) {
        auto* dest = plane.row(y + row) + x;
        for (int col = 0; col < 4; ++col) dest[col] = block[row][col];
    }
}

auto idct_sin(int value) noexcept -> int {
    return static_cast<int>((rstd::int64_t(value) * 35468) >> 16);
}

auto idct_cos(int value) noexcept -> int {
    return value + static_cast<int>((rstd::int64_t(value) * 20091) >> 16);
}

void inverse_dct(const Coefficient* coefficients, Byte* dest, int stride) noexcept {
    int interleaved[4][4];
    for (int x = 0; x < 4; ++x) {
        const int a       = coefficients[x] + coefficients[x + 8];
        const int b       = coefficients[x] - coefficients[x + 8];
        const int c       = idct_sin(coefficients[x + 4]) - idct_cos(coefficients[x + 12]);
        const int d       = idct_cos(coefficients[x + 4]) + idct_sin(coefficients[x + 12]);
        interleaved[0][x] = a + d;
        interleaved[1][x] = b + c;
        interleaved[2][x] = b - c;
        interleaved[3][x] = a - d;
    }
    for (int y = 0; y < 4; ++y) {
        const auto& row    = interleaved[y];
        auto*       pixels = dest + y * stride;
        const int   a      = row[0] + row[2] + 4;
        const int   b      = row[0] - row[2] + 4;
        const int   c      = idct_sin(row[1]) - idct_cos(row[3]);
        const int   d      = idct_cos(row[1]) + idct_sin(row[3]);
        pixels[0]          = sample(pixels[0] + ((a + d) >> 3));
        pixels[1]          = sample(pixels[1] + ((b + c) >> 3));
        pixels[2]          = sample(pixels[2] + ((b - c) >> 3));
        pixels[3]          = sample(pixels[3] + ((a - d) >> 3));
    }
}

void inverse_wht(const Coefficient* coefficients, Coefficient (*blocks)[16]) noexcept {
    int transformed[4][4];
    for (int x = 0; x < 4; ++x) {
        const int a       = coefficients[x] + coefficients[x + 12];
        const int b       = coefficients[x + 4] + coefficients[x + 8];
        const int c       = coefficients[x + 4] - coefficients[x + 8];
        const int d       = coefficients[x] - coefficients[x + 12];
        transformed[0][x] = a + b;
        transformed[1][x] = c + d;
        transformed[2][x] = a - b;
        transformed[3][x] = d - c;
    }
    for (const auto& row : transformed) {
        const int a  = row[0] + row[3] + 3;
        const int b  = row[1] + row[2];
        const int c  = row[1] - row[2];
        const int d  = row[0] - row[3] + 3;
        blocks[0][0] = static_cast<Coefficient>((a + b) >> 3);
        blocks[1][0] = static_cast<Coefficient>((c + d) >> 3);
        blocks[2][0] = static_cast<Coefficient>((a - b) >> 3);
        blocks[3][0] = static_cast<Coefficient>((d - c) >> 3);
        blocks += 4;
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

void filter_two(Byte* edge, int step) noexcept {
    const int p0 = edge[-step], q0 = edge[0];
    const int diff = 3 * (q0 - p0) + clamp(edge[-2 * step] - edge[step], -128, 127);
    edge[-step]    = sample(p0 + clamp((diff + 3) >> 3, -16, 15));
    edge[0]        = sample(q0 - clamp((diff + 4) >> 3, -16, 15));
}

void filter_four(Byte* edge, int step) noexcept {
    const int p0 = edge[-step], q0 = edge[0];
    const int diff   = 3 * (q0 - p0);
    const int first  = clamp((diff + 4) >> 3, -16, 15);
    const int second = clamp((diff + 3) >> 3, -16, 15);
    const int outer  = (first + 1) >> 1;
    edge[-2 * step]  = sample(edge[-2 * step] + outer);
    edge[-step]      = sample(p0 + second);
    edge[0]          = sample(q0 - first);
    edge[step]       = sample(edge[step] - outer);
}

void filter_six(Byte* edge, int step) noexcept {
    const int diff = 3 * (edge[0] - edge[-step]) + clamp(edge[-2 * step] - edge[step], -128, 127);
    const int clipped = clamp(diff, -128, 127);
    for (int i = 0; i < 3; ++i) {
        const int adjust      = (9 * (3 - i) * clipped + 63) >> 7;
        edge[-(i + 1) * step] = sample(edge[-(i + 1) * step] + adjust);
        edge[i * step]        = sample(edge[i * step] - adjust);
    }
}

void filter_edge(Byte*  edge,
                 int    step,
                 int    advance,
                 int    length,
                 Filter strength,
                 bool   simple,
                 bool   external) noexcept {
    const int threshold = 2 * (strength.limit + (external ? 4 : 0)) + 1;
    for (int i = 0; i < length; ++i) {
        auto* pos = edge + i * advance;
        if (4 * magnitude(pos[-step] - pos[0]) + magnitude(pos[-2 * step] - pos[step]) > threshold)
            continue;
        if (simple) {
            filter_two(pos, step);
            continue;
        }

        const auto edge_left  = magnitude(pos[-2 * step] - pos[-step]);
        const auto edge_right = magnitude(pos[0] - pos[step]);
        const auto limit      = strength.inner_level;
        if (edge_left > limit || edge_right > limit ||
            magnitude(pos[-4 * step] - pos[-3 * step]) > limit ||
            magnitude(pos[-3 * step] - pos[-2 * step]) > limit ||
            magnitude(pos[step] - pos[2 * step]) > limit ||
            magnitude(pos[2 * step] - pos[3 * step]) > limit)
            continue;

        if (edge_left > strength.variance || edge_right > strength.variance)
            filter_two(pos, step);
        else if (external)
            filter_six(pos, step);
        else
            filter_four(pos, step);
    }
}

template<int Block>
void filter_vertical(Plane plane, int x, int y, Filter filter, bool simple) noexcept {
    auto* first = plane.row(y) + x;
    if (x > 0) filter_edge(first, 1, plane.stride, Block, filter, simple, true);
    if (filter.inner) {
        for (int i = 4; i < Block; i += 4)
            filter_edge(first + i, 1, plane.stride, Block, filter, simple, false);
    }
}

template<int Block>
void filter_horizontal(Plane plane, int x, int y, Filter filter, bool simple) noexcept {
    auto* first = plane.row(y) + x;
    if (y > 0) filter_edge(first, plane.stride, 1, Block, filter, simple, true);
    if (filter.inner) {
        for (int i = 4; i < Block; i += 4)
            filter_edge(first + i * plane.stride, plane.stride, 1, Block, filter, simple, false);
    }
}

auto interpolate_chroma(Plane plane, int x, int x_neighbor, int y, int y_neighbor) noexcept -> u8 {
    const auto* center = plane.row(y);
    const auto* other  = plane.row(y_neighbor);
    return u8(static_cast<Byte>(
        (9 * center[x] + 3 * center[x_neighbor] + 3 * other[x] + other[x_neighbor] + 8) >> 4));
}

void output_rgb(Plane                 y_plane,
                Plane                 u_plane,
                Plane                 v_plane,
                licolor::PixelViewMut output) noexcept {
    const int  width  = static_cast<int>(output.width.to_primitive());
    const int  height = static_cast<int>(output.height.to_primitive());
    const int  last_x = (width - 1) / 2;
    const int  last_y = (height - 1) / 2;
    auto*      dest   = reinterpret_cast<Byte*>(output.bytes.as_raw_ptr());
    const auto stride = output.stride.to_primitive();
    for (int y = 0; y < height; ++y) {
        const auto* luma   = y_plane.row(y);
        auto*       row    = dest + rstd::size_t(y) * stride;
        const int   cy     = y / 2;
        const int   near_y = clamp(cy + (y % 2 ? 1 : -1), 0, last_y);
        for (int x = 0; x < width; ++x) {
            const int  cx     = x / 2;
            const int  near_x = clamp(cx + (x % 2 ? 1 : -1), 0, last_x);
            const auto u      = interpolate_chroma(u_plane, cx, near_x, cy, near_y);
            const auto v      = interpolate_chroma(v_plane, cx, near_x, cy, near_y);
            const auto rgb    = licolor::ycbcr601_limited_range_to_rgb8(u8(luma[x]), u, v);
            row[4 * x]        = rgb.red.to_primitive();
            row[4 * x + 1]    = rgb.green.to_primitive();
            row[4 * x + 2]    = rgb.blue.to_primitive();
        }
    }
}
} // namespace liwebp

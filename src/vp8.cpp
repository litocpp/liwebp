module liwebp;
import :native;
import :vp8_pixels;
import :vp8_tables;

using namespace rstd::prelude;

namespace liwebp
{
namespace
{
class BoolDecoder {
    slice<u8> bytes_;
    usize     offset_ {};
    unsigned  value_ {};
    unsigned  range_ = 254;
    int       bits_  = -8;
    bool      exhausted_ {};

    void refill() noexcept {
        if (bits_ >= 0) return;
        if (offset_ == bytes_.len()) {
            exhausted_ = true;
            value_     = 0;
        } else {
            value_ = (value_ << 8) | bytes_[offset_++].to_primitive();
        }
        bits_ += 8;
    }

public:
    BoolDecoder() = default;
    explicit BoolDecoder(slice<u8> bytes): bytes_(bytes) { refill(); }

    auto bit(unsigned probability = 128) noexcept -> unsigned {
        refill();
        const auto split = (range_ * probability) >> 8;
        const auto one   = (value_ >> bits_) > split;
        auto       span  = split + 1;
        if (one) {
            value_ -= span << bits_;
            span = range_ - split;
        }
        while (span < 128) {
            span <<= 1;
            --bits_;
        }
        range_ = span - 1;
        return one;
    }

    auto read(unsigned count) noexcept -> unsigned {
        unsigned result = 0;
        for (unsigned i = 0; i < count; ++i) result = 2 * result + bit();
        return result;
    }

    auto optional_signed(unsigned width) noexcept -> int {
        if (! bit()) return 0;
        const int number = static_cast<int>(read(width));
        return bit() ? -number : number;
    }

    auto signed_coefficient(int number) noexcept -> int {
        refill();
        const auto split    = range_ >> 1;
        const auto negative = (value_ >> bits_) > split;
        if (negative) {
            value_ -= (split + 1) << bits_;
            --range_;
        }
        // VP8 uses a fixed single-bit renormalization after a coefficient sign.
        range_ |= 1;
        --bits_;
        return negative ? -number : number;
    }

    auto exhausted() const noexcept -> bool { return exhausted_; }
};

struct Quantization {
    array<int, 2> y;
    array<int, 2> y2;
    array<int, 2> uv;
};

struct FrameState {
    ProbabilityTable           probabilities;
    array<unsigned, 3>         segment_probability { 255u, 255u, 255u };
    array<array<Filter, 2>, 4> filters;
    array<Quantization, 4>     quantizers;
    unsigned                   skip_probability {};
    bool                       use_skip {};
    bool                       map_segments {};
    bool                       simple_filter {};
    bool                       has_filter {};
};

struct Segments {
    bool          active {};
    bool          absolute = true;
    array<int, 4> quantizer {};
    array<int, 4> strength {};
};

auto parse_segments(BoolDecoder& bits, FrameState& frame) noexcept -> Segments {
    Segments segments;
    segments.active = bits.bit();
    if (! segments.active) return segments;
    frame.map_segments = bits.bit();
    if (bits.bit()) {
        segments.absolute = bits.bit();
        for (auto& number : segments.quantizer) number = bits.optional_signed(7);
        for (auto& number : segments.strength) number = bits.optional_signed(6);
    }
    if (frame.map_segments) {
        for (auto& probability : frame.segment_probability)
            probability = bits.bit() ? bits.read(8) : 255;
    }
    return segments;
}

void parse_filter(BoolDecoder& bits, FrameState& frame, const Segments& segments) noexcept {
    frame.simple_filter        = bits.bit();
    const auto    global_level = static_cast<int>(bits.read(6));
    const auto    sharpness    = static_cast<int>(bits.read(3));
    array<int, 4> reference_delta {};
    array<int, 4> mode_delta {};
    if (bits.bit() && bits.bit()) {
        for (auto& delta : reference_delta) delta = bits.optional_signed(6);
        for (auto& delta : mode_delta) delta = bits.optional_signed(6);
    }
    frame.has_filter = global_level > 0;
    if (! frame.has_filter) return;
    for (int segment = 0; segment < 4; ++segment) {
        int base = global_level;
        if (segments.active)
            base = segments.strength[usize(segment)] + (segments.absolute ? 0 : global_level);
        for (int small = 0; small < 2; ++small) {
            const int level =
                clamp(base + reference_delta[usize(0)] + (small ? mode_delta[usize(0)] : 0), 0, 63);
            if (! level) continue;
            const int inner =
                sharpness ? clamp(level >> (sharpness > 4 ? 2 : 1), 1, 9 - sharpness) : level;
            frame.filters[usize(segment)][usize(small)] = { inner,
                                                            2 * level + inner,
                                                            level >= 40   ? 2
                                                            : level >= 15 ? 1
                                                                          : 0,
                                                            small != 0 };
        }
    }
}

void parse_quantizers(BoolDecoder& bits, FrameState& frame, const Segments& segments) noexcept {
    const auto base  = static_cast<int>(bits.read(7));
    const int  y_dc  = bits.optional_signed(4);
    const int  y2_dc = bits.optional_signed(4);
    const int  y2_ac = bits.optional_signed(4);
    const int  uv_dc = bits.optional_signed(4);
    const int  uv_ac = bits.optional_signed(4);
    for (int segment = 0; segment < 4; ++segment) {
        const auto q = segments.active
                           ? segments.quantizer[usize(segment)] + (segments.absolute ? 0 : base)
                           : base;
        frame.quantizers[usize(segment)] = {
            { dc_quantizers[usize(clamp(q + y_dc, 0, 127))],
              ac_quantizers[usize(clamp(q, 0, 127))] },
            { 2 * dc_quantizers[usize(clamp(q + y2_dc, 0, 127))],
              rstd::cmp::max(8, int(ac_quantizers[usize(clamp(q + y2_ac, 0, 127))]) * 155 / 100) },
            { dc_quantizers[usize(clamp(q + uv_dc, 0, 117))],
              ac_quantizers[usize(clamp(q + uv_ac, 0, 127))] }
        };
    }
}

void parse_probabilities(BoolDecoder& bits, FrameState& frame) noexcept {
    for (int type = 0; type < 4; ++type) {
        for (int band = 0; band < 8; ++band) {
            for (int context = 0; context < 3; ++context) {
                for (int node = 0; node < 11; ++node) {
                    const auto probability =
                        bits.bit(coefficient_update_probabilities[usize(type)][usize(band)]
                                                                 [usize(context)][usize(node)]
                                                                     .to_primitive())
                            ? bits.read(8)
                            : initial_coefficient_probabilities[usize(type)][usize(band)]
                                                               [usize(context)][usize(node)]
                                                                   .to_primitive();
                    frame.probabilities[usize(type)][usize(band)][usize(context)][usize(node)] =
                        u8(probability);
                }
            }
        }
    }
    frame.use_skip = bits.bit();
    if (frame.use_skip) frame.skip_probability = bits.read(8);
}

struct Neighbors {
    array<Prediction, 4> modes {};
    array<bool, 8>       nonzero {};
    bool                 nonzero_dc {};
};

struct Macroblock {
    array<Prediction, 16>       y_modes {};
    Prediction                  uv_mode {};
    unsigned                    segment {};
    bool                        small_luma {};
    bool                        skip {};
    array<CoefficientBlock, 24> coefficients {};
};

auto read_small_mode(BoolDecoder& bits, Prediction top, Prediction left) noexcept -> Prediction {
    constexpr array<int, 18> tree {
        -Dc,       1, -TrueMotion,   2, -Vertical,       3,
        4,         6, -Horizontal,   5, -DownRight,      -VerticalRight,
        -DownLeft, 7, -VerticalLeft, 8, -HorizontalDown, -HorizontalUp
    };
    const auto& probability = intra4_probabilities[usize(top)][usize(left)];
    int         node        = 0;
    do {
        node = tree[usize(2 * node + bits.bit(probability[usize(node)].to_primitive()))];
    } while (node > 0);
    return static_cast<Prediction>(-node);
}

void read_modes(BoolDecoder&      bits,
                const FrameState& frame,
                Neighbors&        top,
                Neighbors&        left,
                Macroblock&       block) noexcept {
    if (frame.map_segments) {
        const auto& probability = frame.segment_probability;
        block.segment = bits.bit(probability[usize(0)]) ? 2 + bits.bit(probability[usize(2)])
                                                        : bits.bit(probability[usize(1)]);
    }
    block.skip       = frame.use_skip && bits.bit(frame.skip_probability);
    block.small_luma = ! bits.bit(145);
    if (block.small_luma) {
        for (int y = 0; y < 4; ++y) {
            auto last = left.modes[usize(y)];
            for (int x = 0; x < 4; ++x) {
                last                            = read_small_mode(bits, top.modes[usize(x)], last);
                top.modes[usize(x)]             = last;
                block.y_modes[usize(4 * y + x)] = last;
            }
            left.modes[usize(y)] = last;
        }
    } else {
        const auto mode         = bits.bit(156) ? (bits.bit() ? TrueMotion : Horizontal)
                                                : (bits.bit(163) ? Vertical : Dc);
        block.y_modes[usize(0)] = mode;
        for (int i = 0; i < 4; ++i) top.modes[usize(i)] = left.modes[usize(i)] = mode;
    }
    if (bits.bit(142))
        block.uv_mode = bits.bit(114) ? (bits.bit(183) ? TrueMotion : Horizontal) : Vertical;
}

auto large_coefficient(BoolDecoder& bits, slice<u8> probability) noexcept -> int {
    if (! bits.bit(probability[usize(3)].to_primitive())) {
        if (! bits.bit(probability[usize(4)].to_primitive())) return 2;
        return 3 + static_cast<int>(bits.bit(probability[usize(5)].to_primitive()));
    }
    if (! bits.bit(probability[usize(6)].to_primitive())) {
        if (! bits.bit(probability[usize(7)].to_primitive()))
            return 5 + static_cast<int>(bits.bit(159));
        return 7 + 2 * static_cast<int>(bits.bit(165)) + static_cast<int>(bits.bit(145));
    }
    constexpr array<array<unsigned, 12>, 4> categories {
        array<unsigned, 12> { 173u, 148u, 140u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u },
        array<unsigned, 12> { 176u, 155u, 140u, 135u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u },
        array<unsigned, 12> { 180u, 157u, 141u, 134u, 130u, 0u, 0u, 0u, 0u, 0u, 0u, 0u },
        array<unsigned, 12> {
            254u, 254u, 243u, 230u, 196u, 177u, 153u, 140u, 133u, 130u, 129u, 0u },
    };
    const auto code     = bits.bit(probability[usize(8)].to_primitive());
    const auto category = 2 * code + bits.bit(probability[usize(9 + code)].to_primitive());
    int        result   = 0;
    for (const auto p : categories[usize(category)]) {
        if (! p) break;
        result = 2 * result + static_cast<int>(bits.bit(p));
    }
    return result + 3 + (8 << category);
}

auto read_coefficients(BoolDecoder&            bits,
                       const ProbabilityModel& probabilities,
                       unsigned                context,
                       const array<int, 2>&    quant,
                       int                     coefficient,
                       CoefficientBlock&       out) noexcept -> int {
    constexpr array<int, 16> bands { 0, 1, 2, 3, 6, 4, 5, 6, 6, 6, 6, 6, 6, 6, 6, 7 };
    constexpr array<int, 16> scan { 0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15 };
    while (coefficient < 16) {
        auto probability =
            probabilities[usize(bands[usize(coefficient)])][usize(context)].as_slice();
        if (! bits.bit(probability[usize(0)].to_primitive())) return coefficient;
        while (! bits.bit(probability[usize(1)].to_primitive())) {
            if (++coefficient == 16) return 16;
            probability = probabilities[usize(bands[usize(coefficient)])][usize()].as_slice();
        }
        const auto large                     = bits.bit(probability[usize(2)].to_primitive());
        const auto value                     = large ? large_coefficient(bits, probability) : 1;
        out[usize(scan[usize(coefficient)])] = static_cast<Coefficient>(
            bits.signed_coefficient(value) * quant[usize(coefficient != 0 ? 1 : 0)]);
        context = large ? 2 : 1;
        ++coefficient;
    }
    return coefficient;
}

template<int Width>
auto read_block_plane(BoolDecoder&                bits,
                      const ProbabilityModel&     probabilities,
                      Neighbors&                  top,
                      Neighbors&                  left,
                      unsigned                    plane,
                      const array<int, 2>&        quant,
                      int                         start,
                      mut_ref<CoefficientBlock[]> coefficients) noexcept -> bool {
    bool any = false;
    for (int y = 0; y < Width; ++y) {
        auto& left_nonzero = left.nonzero[usize(plane + y)];
        for (int x = 0; x < Width; ++x) {
            auto&      top_nonzero = top.nonzero[usize(plane + x)];
            auto&      block       = coefficients[usize(y * Width + x)];
            const auto end = read_coefficients(bits,
                                               probabilities,
                                               unsigned(left_nonzero) + unsigned(top_nonzero),
                                               quant,
                                               start,
                                               block);
            left_nonzero = top_nonzero = end > start;
            any |= end > 1 || block[usize()] != 0;
        }
    }
    return any;
}

auto read_residuals(BoolDecoder&      bits,
                    const FrameState& frame,
                    Neighbors&        top,
                    Neighbors&        left,
                    Macroblock&       block) noexcept -> bool {
    if (block.skip) {
        for (int i = 0; i < 8; ++i) top.nonzero[usize(i)] = left.nonzero[usize(i)] = false;
        if (! block.small_luma) top.nonzero_dc = left.nonzero_dc = false;
        return false;
    }
    const auto& quant = frame.quantizers[usize(block.segment)];
    if (! block.small_luma) {
        CoefficientBlock dc {};
        const auto       context = unsigned(top.nonzero_dc) + unsigned(left.nonzero_dc);
        const auto       end =
            read_coefficients(bits, frame.probabilities[usize(1)], context, quant.y2, 0, dc);
        top.nonzero_dc = left.nonzero_dc = end > 0;
        inverse_wht(dc, block.coefficients.as_mut_slice());
    }

    const int  luma_type  = block.small_luma ? 3 : 0;
    const int  luma_start = block.small_luma ? 0 : 1;
    const auto y          = read_block_plane<4>(bits,
                                                frame.probabilities[usize(luma_type)],
                                                top,
                                                left,
                                                0,
                                                quant.y,
                                                luma_start,
                                                block.coefficients.as_mut_slice());
    const auto u =
        read_block_plane<2>(bits,
                            frame.probabilities[usize(2)],
                            top,
                            left,
                            4,
                            quant.uv,
                            0,
                            block.coefficients.as_mut_slice().subslice(usize(16), usize(4)));
    const auto v =
        read_block_plane<2>(bits,
                            frame.probabilities[usize(2)],
                            top,
                            left,
                            6,
                            quant.uv,
                            0,
                            block.coefficients.as_mut_slice().subslice(usize(20), usize(4)));
    return y || u || v;
}

template<int Block>
void reconstruct_plane(Plane                   plane,
                       int                     x,
                       int                     y,
                       Prediction              mode,
                       slice<CoefficientBlock> coefficients) noexcept {
    predict_large<Block>(plane, x, y, mode);
    usize index {};
    for (int j = 0; j < Block; j += 4) {
        for (int i = 0; i < Block; i += 4)
            inverse_dct(coefficients[usize(index++)], plane, x + i, y + j);
    }
}

void reconstruct_luma(Plane plane, int x, int y, const Macroblock& block) noexcept {
    if (! block.small_luma) {
        reconstruct_plane<16>(plane, x, y, block.y_modes[usize()], block.coefficients.as_slice());
        return;
    }
    array<Byte, 4> top_right;
    for (int i = 0; i < 4; ++i) {
        const auto column   = rstd::min(x + 16 + i, plane.stride - 1);
        top_right[usize(i)] = static_cast<Byte>(top_sample(plane, column, y));
    }
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            const int px = x + 4 * col, py = y + 4 * row;
            const int index = 4 * row + col;
            predict_small(plane,
                          px,
                          py,
                          col == 3 ? top_right.as_slice() : slice<Byte>(),
                          block.y_modes[usize(index)]);
            inverse_dct(block.coefficients[usize(index)], plane, px, py);
        }
    }
}

void filter_planes(Plane         luma,
                   Plane         blue,
                   Plane         red,
                   int           cols,
                   int           rows,
                   slice<Filter> filters,
                   bool          simple) noexcept {
    for (int y = 0; y < rows; ++y) {
        for (int x = 0; x < cols; ++x) {
            const auto& strength = filters[usize(y * cols + x)];
            if (! strength.limit) continue;
            filter_vertical<16>(luma, x * 16, y * 16, strength, simple);
            if (! simple) {
                filter_vertical<8>(blue, x * 8, y * 8, strength, false);
                filter_vertical<8>(red, x * 8, y * 8, strength, false);
            }
            filter_horizontal<16>(luma, x * 16, y * 16, strength, simple);
            if (! simple) {
                filter_horizontal<8>(blue, x * 8, y * 8, strength, false);
                filter_horizontal<8>(red, x * 8, y * 8, strength, false);
            }
        }
    }
}

auto partition_readers(slice<u8> payload, unsigned count, mut_ref<BoolDecoder[]> tokens)
    -> WebpResult<empty> {
    auto offset = usize((count - 1) * 3);
    if (offset >= payload.len()) return Err(Error::UnexpectedEof());
    for (unsigned i = 0; i + 1 < count; ++i) {
        const auto index = usize(i * 3);
        const auto size  = usize(unsigned(payload[index].to_primitive()) |
                                 (unsigned(payload[index + usize(1)].to_primitive()) << 8) |
                                 (unsigned(payload[index + usize(2)].to_primitive()) << 16));
        if (size > payload.len() - offset) return Err(Error::UnexpectedEof());
        tokens[usize(i)] = BoolDecoder(payload.subslice(offset, size));
        offset += size;
    }
    if (offset == payload.len()) return Err(Error::UnexpectedEof());
    tokens[usize(count - 1)] = BoolDecoder(payload.subslice(offset, payload.len() - offset));
    return Ok(empty {});
}
} // namespace

auto decode_vp8(slice<u8>             payload,
                Vp8Frame              header,
                licolor::PixelViewMut output,
                WorkingBudget&        budget) -> WebpResult<empty> {
    if (header.first_partition_size > payload.len()) return Err(Error::UnexpectedEof());
    auto       bits = BoolDecoder(payload.subslice(usize(), header.first_partition_size));
    FrameState frame {};
    bits.read(2); // Color space and clamping flags.
    const auto segments = parse_segments(bits, frame);
    parse_filter(bits, frame, segments);
    const auto partition_count = 1u << bits.read(2);
    parse_quantizers(bits, frame, segments);
    bits.bit(); // Entropy state updates apply only to later frames.
    parse_probabilities(bits, frame);
    if (bits.exhausted()) return Err(Error::UnexpectedEof());

    array<BoolDecoder, 8> tokens;
    const auto            coefficient_data =
        payload.subslice(header.first_partition_size, payload.len() - header.first_partition_size);
    auto partitions = partition_readers(coefficient_data, partition_count, tokens.as_mut_slice());
    if (partitions.is_err()) return partitions;

    const auto width       = static_cast<int>(header.image.width.to_primitive());
    const auto height      = static_cast<int>(header.image.height.to_primitive());
    const int  cols        = (width + 15) / 16;
    const int  rows        = (height + 15) / 16;
    const auto block_count = usize(cols) * usize(rows);
    const auto luma_size   = block_count * usize(256);
    const auto chroma_size = block_count * usize(64);
    auto       storage     = make_working_buffer<Byte>(budget, luma_size + usize(2) * chroma_size);
    if (storage.is_err()) return Err(storage.unwrap_err());
    auto        yuv    = storage.unwrap();
    auto        planes = yuv.values.deref_mut();
    const Plane y { planes.subslice(usize(), luma_size), cols * 16 };
    const Plane u { planes.subslice(luma_size, chroma_size), cols * 8 };
    const Plane v { planes.subslice(luma_size + chroma_size, chroma_size), cols * 8 };

    auto row_context = make_working_buffer<Neighbors>(budget, usize(cols));
    if (row_context.is_err()) return Err(row_context.unwrap_err());
    auto context   = row_context.unwrap();
    auto strengths = make_working_buffer<Filter>(budget, frame.has_filter ? block_count : usize());
    if (strengths.is_err()) return Err(strengths.unwrap_err());
    auto filters = strengths.unwrap();
    for (int row = 0; row < rows; ++row) {
        Neighbors left;
        auto&     coefficients = tokens[usize(unsigned(row) % partition_count)];
        for (int col = 0; col < cols; ++col) {
            auto&      top = context.values[usize(col)];
            Macroblock block;
            read_modes(bits, frame, top, left, block);
            if (bits.exhausted()) return Err(Error::UnexpectedEof());
            const bool nonzero = read_residuals(coefficients, frame, top, left, block);
            if (coefficients.exhausted()) return Err(Error::UnexpectedEof());
            reconstruct_luma(y, col * 16, row * 16, block);
            reconstruct_plane<8>(u,
                                 col * 8,
                                 row * 8,
                                 block.uv_mode,
                                 block.coefficients.as_slice().subslice(usize(16), usize(4)));
            reconstruct_plane<8>(v,
                                 col * 8,
                                 row * 8,
                                 block.uv_mode,
                                 block.coefficients.as_slice().subslice(usize(20), usize(4)));
            if (frame.has_filter) {
                auto strength =
                    frame.filters[usize(block.segment)][usize(block.small_luma ? 1 : 0)];
                strength.inner |= nonzero;
                filters.values[usize(row * cols + col)] = strength;
            }
        }
    }
    if (frame.has_filter)
        filter_planes(y, u, v, cols, rows, filters.values.as_slice(), frame.simple_filter);
    output_rgb(y, u, v, output);
    return Ok(empty {});
}
} // namespace liwebp

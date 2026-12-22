module liwebp;

import :native;
import licompto;

using namespace rstd::prelude;

namespace liwebp
{
namespace
{
using Word        = rstd::uint32_t;
using ImageStream = WorkingBuffer<u32>;
using Huffman     = licompto::CanonicalHuffmanView<15>;

constexpr unsigned literals      = 256;
constexpr unsigned lengths       = 24;
constexpr unsigned cached_colors = literals + lengths;
constexpr unsigned unset_symbol  = cached_colors + 2048;
constexpr Word     opaque_black  = 0xff000000u;

class Bits {
    slice<u8>      bytes_;
    usize          next_ {};
    rstd::uint64_t cache_ {};
    unsigned       buffered_ {};
    bool           eof_ {};

public:
    explicit Bits(slice<u8> bytes): bytes_(bytes) {}

    void update(slice<u8> bytes) noexcept { bytes_ = bytes; }

    auto ensure(unsigned count) noexcept -> bool {
        if (buffered_ >= count) return true;
        if (bytes_.len() - next_ >= usize(4)) {
            Word word;
            [[unsafe]] {
                __builtin_memcpy(&word, bytes_.as_raw_ptr() + next_.to_primitive(), sizeof(word));
            }
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
            word = __builtin_bswap32(word);
#endif
            cache_ |= rstd::uint64_t(word) << buffered_;
            buffered_ += 32;
            next_ += usize(4);
        } else {
            while (buffered_ < count && next_ < bytes_.len()) {
                cache_ |= rstd::uint64_t(bytes_[next_++].to_primitive()) << buffered_;
                buffered_ += 8;
            }
        }
        return buffered_ >= count;
    }

    auto peek() const noexcept -> unsigned { return static_cast<Word>(cache_); }
    void consume(unsigned count) noexcept {
        cache_ >>= count;
        buffered_ -= count;
    }

    // VP8L numeric fields are least-significant bit first.
    auto read(unsigned count) noexcept -> unsigned {
        if (! ensure(count)) {
            eof_ = true;
            return 0;
        }
        const auto mask   = (Word(1) << count) - 1;
        const auto result = peek() & mask;
        consume(count);
        return result;
    }

    auto eof() const noexcept -> bool { return eof_; }
};

auto valid_tree(const Huffman& code) noexcept -> bool {
    return code.complete() || code.symbol_count() == 1;
}

auto read_symbol(Bits& bits, const Huffman& code) -> WebpResult<unsigned> {
    if (code.symbol_count() == 1)
        return Ok(code.lookup(code.max_length(), 0).unwrap().to_primitive());

    unsigned prefix = 0;
    for (unsigned length = 1; length <= code.max_length(); ++length) {
        prefix = (prefix << 1) | bits.read(1);
        if (bits.eof()) return Err(Error::UnexpectedEof());
        auto symbol = code.lookup(length, prefix);
        if (symbol.is_some()) return Ok(symbol.unwrap().to_primitive());
    }
    return Err(Error::InvalidData());
}

auto read_lengths(Bits& bits, mut_ref<unsigned[]> output) -> WebpResult<empty> {
    for (usize i {}; i < output.len(); ++i) output[i] = 0;
    if (bits.read(1)) {
        const auto count       = bits.read(1) + 1;
        const auto symbol_bits = bits.read(1) ? 8u : 1u;
        const auto first       = usize(bits.read(symbol_bits));
        const auto second      = count == 2 ? usize(bits.read(8)) : first;
        if (bits.eof()) return Err(Error::UnexpectedEof());
        if (first >= output.len() || second >= output.len()) return Err(Error::InvalidData());
        output[first]  = 1;
        output[second] = 1;
        return Ok(empty {});
    }

    constexpr array<unsigned, 19> order = { 17u, 18u, 0u, 1u,  2u,  3u,  4u,  5u,  16u, 6u,
                                            7u,  8u,  9u, 10u, 11u, 12u, 13u, 14u, 15u };
    array<unsigned, 19>           code_lengths {};
    array<u16, 19>                symbols {};
    const auto                    count = bits.read(4) + 4;
    for (unsigned i = 0; i < count; ++i) code_lengths[usize(order[usize(i)])] = bits.read(3);
    if (bits.eof()) return Err(Error::UnexpectedEof());
    auto made = Huffman::from_lengths(code_lengths.as_slice(), symbols.as_mut_slice(), 7);
    if (made.is_err() || ! valid_tree(made.as_ref().unwrap())) return Err(Error::InvalidData());
    const auto code = made.unwrap();

    auto tokens = output.len();
    if (bits.read(1)) {
        const auto limit_bits = 2 + 2 * bits.read(3);
        tokens                = usize(2 + bits.read(limit_bits));
    }
    if (bits.eof()) return Err(Error::UnexpectedEof());
    if (tokens > output.len()) return Err(Error::InvalidData());

    unsigned last_nonzero = 8;
    usize    index {};
    while (index < output.len() && tokens != usize()) {
        --tokens;
        auto decoded = read_symbol(bits, code);
        if (decoded.is_err()) return Err(decoded.unwrap_err());
        const auto symbol = decoded.unwrap();
        if (symbol < 16) {
            output[index++] = symbol;
            if (symbol != 0) last_nonzero = symbol;
            continue;
        }

        constexpr array<unsigned, 3> repeat_bits = { 2u, 3u, 7u };
        constexpr array<unsigned, 3> repeat_base = { 3u, 3u, 11u };
        const auto                   repeat_code = usize(symbol - 16);
        const auto repeat = usize(repeat_base[repeat_code] + bits.read(repeat_bits[repeat_code]));
        if (bits.eof()) return Err(Error::UnexpectedEof());
        if (repeat > output.len() - index) return Err(Error::InvalidData());
        const auto value = symbol == 16 ? last_nonzero : 0;
        const auto end   = index + repeat;
        while (index < end) output[index++] = value;
    }
    return Ok(empty {});
}

struct PrefixCode {
    static constexpr unsigned lookup_bits = 8;
    static constexpr unsigned symbol_bits = 12;
    static constexpr unsigned symbol_mask = (1u << symbol_bits) - 1;
    static_assert(unset_symbol <= symbol_mask);

    WorkingBuffer<u16> symbols;
    Huffman            code;
    unsigned           singleton = unset_symbol;

    auto table_size() const noexcept -> usize {
        if (singleton != unset_symbol) return usize();
        return usize(1u << rstd::cmp::min(lookup_bits, code.max_length()));
    }

    auto read(Bits& bits, slice<u16> table) const -> WebpResult<unsigned> {
        if (singleton != unset_symbol) return Ok(singleton);
        if (! table.is_empty() && bits.ensure(lookup_bits)) {
            const auto entry = table[usize(bits.peek()) & (table.len() - usize(1))].to_primitive();
            const auto used  = unsigned(entry >> symbol_bits);
            if (used != 0) {
                bits.consume(used);
                return Ok(unsigned(entry & symbol_mask));
            }
        }
        return read_symbol(bits, code);
    }
};

auto read_prefix_code(Bits& bits, mut_ref<unsigned[]> lengths, WorkingBudget& budget)
    -> WebpResult<PrefixCode> {
    auto read = read_lengths(bits, lengths);
    if (read.is_err()) return Err(read.unwrap_err());
    usize count {}, single {};
    for (usize i {}; i < lengths.len(); ++i) {
        if (lengths[i] == 0) continue;
        ++count;
        single = i;
    }
    if (count == usize()) return Err(Error::InvalidData());
    if (count == usize(1))
        return Ok(PrefixCode { .singleton = static_cast<unsigned>(single.to_primitive()) });

    auto storage = make_working_buffer<u16>(budget, count);
    if (storage.is_err()) return Err(storage.unwrap_err());
    auto symbols = storage.unwrap();
    auto made    = Huffman::from_lengths(lengths.as_ref(), symbols.values.deref_mut());
    if (made.is_err() || ! made.as_ref().unwrap().complete()) return Err(Error::InvalidData());
    return Ok(PrefixCode { rstd::move(symbols), made.unwrap() });
}

struct PrefixGroup {
    array<PrefixCode, 5> codes;
};

struct PrefixGroups {
    ImageStream                selectors;
    WorkingBuffer<PrefixGroup> groups;
    unsigned                   tile_width = 0;
    unsigned                   tile_bits  = 0;

    auto index_at(unsigned x, unsigned y) const noexcept -> usize {
        const auto index = (y >> tile_bits) * tile_width + (x >> tile_bits);
        return usize(selectors.values[usize(index)].to_primitive());
    }
};

using PrefixLookupGroup = array<slice<u16>, 5>;

struct PrefixLookups {
    WorkingBuffer<u16>               entries;
    WorkingBuffer<PrefixLookupGroup> groups;
};

void fill_prefix_lookup(const Huffman& code, mut_ref<u16[]> table) noexcept {
    const auto max_length = rstd::cmp::min(PrefixCode::lookup_bits, code.max_length());
    for (unsigned length = 1; length <= max_length; ++length) {
        const auto stride = 1u << length;
        for (unsigned prefix = 0; prefix < stride; ++prefix) {
            const auto reversed =
                usize(unsigned(__builtin_bitreverse16(static_cast<rstd::uint16_t>(prefix))) >>
                      (16 - length));
            if (table[reversed] != u16()) continue;
            const auto symbol = code.lookup(length, prefix);
            if (symbol.is_none()) continue;
            const auto entry = u16((length << PrefixCode::symbol_bits) | symbol->to_primitive());
            for (auto index = reversed; index < table.len(); index += usize(stride))
                table[index] = entry;
        }
    }
}

auto make_prefix_lookups(slice<PrefixGroup> model, WorkingBudget& budget) -> PrefixLookups {
    usize count {};
    for (const auto& group : model)
        for (const auto& code : group.codes) count += code.table_size();
    if (count == usize()) return {};
    auto entries = make_working_buffer<u16>(budget, count);
    if (entries.is_err()) return {};
    auto groups = make_working_buffer<PrefixLookupGroup>(budget, model.len());
    if (groups.is_err()) return {};
    PrefixLookups lookups { entries.unwrap(), groups.unwrap() };
    usize         offset {};
    for (usize group {}; group < model.len(); ++group) {
        for (usize channel {}; channel < usize(5); ++channel) {
            const auto& code = model[group].codes[channel];
            const auto  size = code.table_size();
            if (size == usize()) continue;
            auto table = lookups.entries.values.deref_mut().subslice(offset, size);
            fill_prefix_lookup(code.code, table);
            lookups.groups.values[group][channel] = table.as_ref();
            offset += size;
        }
    }
    return lookups;
}

auto subsample(unsigned size, unsigned bits) noexcept -> unsigned {
    return (size + (1u << bits) - 1) >> bits;
}

auto read_entropy_image(Bits& bits, unsigned width, unsigned height, WorkingBudget& budget)
    -> WebpResult<ImageStream>;

auto read_prefix_groups(Bits&          bits,
                        unsigned       width,
                        unsigned       height,
                        bool           main_image,
                        unsigned       cache_size,
                        WorkingBudget& budget) -> WebpResult<PrefixGroups> {
    PrefixGroups       result;
    WorkingBuffer<u32> remap;
    unsigned           encoded_groups = 1;
    unsigned           stored_groups  = 1;
    if (main_image && bits.read(1)) {
        result.tile_bits  = 2 + bits.read(3);
        result.tile_width = subsample(width, result.tile_bits);
        const auto rows   = subsample(height, result.tile_bits);
        if (bits.eof()) return Err(Error::UnexpectedEof());

        auto selectors = read_entropy_image(bits, result.tile_width, rows, budget);
        if (selectors.is_err()) return Err(selectors.unwrap_err());
        result.selectors = selectors.unwrap();
        for (auto value : result.selectors.values.as_slice()) {
            const auto group = ((value.to_primitive() >> 8) & 0xffffu) + 1;
            encoded_groups   = rstd::cmp::max(encoded_groups, group);
        }

        auto mapping = make_working_buffer<u32>(budget, usize(encoded_groups));
        if (mapping.is_err()) return Err(mapping.unwrap_err());
        remap         = mapping.unwrap();
        stored_groups = 0;
        for (usize i {}; i < result.selectors.values.len(); ++i) {
            const auto group = usize((result.selectors.values[i].to_primitive() >> 8) & 0xffffu);
            if (remap.values[group] == u32()) remap.values[group] = u32(++stored_groups);
            result.selectors.values[i] = remap.values[group] - u32(1);
        }
    }
    if (bits.eof()) return Err(Error::UnexpectedEof());

    auto groups = make_working_buffer<PrefixGroup>(budget, usize(stored_groups));
    if (groups.is_err()) return Err(groups.unwrap_err());
    result.groups = groups.unwrap();
    auto lengths  = make_working_buffer<unsigned>(budget, usize(cached_colors + cache_size));
    if (lengths.is_err()) return Err(lengths.unwrap_err());
    auto scratch = lengths.unwrap();

    const array<unsigned, 5> alphabets = {
        cached_colors + cache_size, literals, literals, literals, 40u
    };
    for (unsigned group = 0; group < encoded_groups; ++group) {
        const auto index = result.tile_bits == 0 ? 1u : remap.values[usize(group)].to_primitive();
        for (unsigned channel = 0; channel < 5; ++channel) {
            auto decoded = read_prefix_code(
                bits,
                scratch.values.deref_mut().subslice(usize(), usize(alphabets[usize(channel)])),
                budget);
            if (decoded.is_err()) return Err(decoded.unwrap_err());
            // Sparse group IDs still carry code descriptions in the bitstream.
            if (index != 0)
                result.groups.values[usize(index - 1)].codes[usize(channel)] = decoded.unwrap();
        }
    }
    return Ok(rstd::move(result));
}

auto prefix_value(Bits& bits, unsigned prefix) noexcept -> unsigned {
    if (prefix < 4) return prefix + 1;
    const auto extra_bits = (prefix - 2) >> 1;
    const auto base       = (2 + (prefix & 1)) << extra_bits;
    return base + bits.read(extra_bits) + 1;
}

auto pixel_distance(unsigned width, unsigned value) noexcept -> usize {
    // Packed row and column offsets from libwebp's VP8L distance mapping table.
    constexpr array<unsigned, 120> offsets = {
        0x18u, 0x07u, 0x17u, 0x19u, 0x28u, 0x06u, 0x27u, 0x29u, 0x16u, 0x1au, 0x26u, 0x2au,
        0x38u, 0x05u, 0x37u, 0x39u, 0x15u, 0x1bu, 0x36u, 0x3au, 0x25u, 0x2bu, 0x48u, 0x04u,
        0x47u, 0x49u, 0x14u, 0x1cu, 0x35u, 0x3bu, 0x46u, 0x4au, 0x24u, 0x2cu, 0x58u, 0x45u,
        0x4bu, 0x34u, 0x3cu, 0x03u, 0x57u, 0x59u, 0x13u, 0x1du, 0x56u, 0x5au, 0x23u, 0x2du,
        0x44u, 0x4cu, 0x55u, 0x5bu, 0x33u, 0x3du, 0x68u, 0x02u, 0x67u, 0x69u, 0x12u, 0x1eu,
        0x66u, 0x6au, 0x22u, 0x2eu, 0x54u, 0x5cu, 0x43u, 0x4du, 0x65u, 0x6bu, 0x32u, 0x3eu,
        0x78u, 0x01u, 0x77u, 0x79u, 0x53u, 0x5du, 0x11u, 0x1fu, 0x64u, 0x6cu, 0x42u, 0x4eu,
        0x76u, 0x7au, 0x21u, 0x2fu, 0x75u, 0x7bu, 0x31u, 0x3fu, 0x63u, 0x6du, 0x52u, 0x5eu,
        0x00u, 0x74u, 0x7cu, 0x41u, 0x4fu, 0x10u, 0x20u, 0x62u, 0x6eu, 0x30u, 0x73u, 0x7du,
        0x51u, 0x5fu, 0x40u, 0x72u, 0x7eu, 0x61u, 0x6fu, 0x50u, 0x71u, 0x7fu, 0x60u, 0x70u,
    };
    constexpr auto near_distances = offsets.len().to_primitive();
    if (value > near_distances) return usize(value - near_distances);
    const auto offset = offsets[usize(value - 1)];
    const auto distance =
        static_cast<int>((offset >> 4) * width) + 8 - static_cast<int>(offset & 15);
    return usize(rstd::cmp::max(1, distance));
}

auto argb(unsigned alpha, unsigned red, unsigned green, unsigned blue) noexcept -> Word {
    return (Word(alpha) << 24) | (Word(red) << 16) | (Word(green) << 8) | Word(blue);
}

auto channel(Word pixel, unsigned shift) noexcept -> unsigned {
    return (pixel >> shift) & 255u;
}

auto read_literal(auto read, unsigned green) -> WebpResult<u32> {
    auto red = read(usize(1));
    if (red.is_err()) return Err(red.unwrap_err());
    auto blue = read(usize(2));
    if (blue.is_err()) return Err(blue.unwrap_err());
    auto alpha = read(usize(3));
    if (alpha.is_err()) return Err(alpha.unwrap_err());
    return Ok(u32(argb(alpha.unwrap(), red.unwrap(), green, blue.unwrap())));
}

struct EntropyRows {
    unsigned      width;
    unsigned      height;
    unsigned      cache_bits;
    PrefixGroups  model;
    PrefixLookups lookups;
    ImageStream   history;
    ImageStream   cache;
    unsigned      y = 0;
    usize         copy_left {};
    usize         distance {}, partial {};

    auto read_row(Bits& bits) -> WebpResult<slice<u32>>;
};

auto open_entropy(Bits&          bits,
                  unsigned       width,
                  unsigned       height,
                  bool           main_image,
                  WorkingBudget& budget) -> WebpResult<EntropyRows> {
    unsigned cache_bits = 0;
    if (bits.read(1)) {
        cache_bits = bits.read(4);
        if (bits.eof()) return Err(Error::UnexpectedEof());
        if (cache_bits == 0 || cache_bits > 11) return Err(Error::InvalidData());
    }
    if (bits.eof()) return Err(Error::UnexpectedEof());
    const auto cache_size = cache_bits == 0 ? 0u : 1u << cache_bits;
    auto       groups     = read_prefix_groups(bits, width, height, main_image, cache_size, budget);
    if (groups.is_err()) return Err(groups.unwrap_err());

    // Distance codes reach at most 2^20 - 120 pixels, or 7 * width + 8 for nearby
    // offsets. Round up to whole rows so a row never straddles the ring boundary.
    constexpr unsigned window = 1u << 20;
    const auto         rows = main_image ? rstd::min(height, (window + width - 1) / width) : height;
    auto               history = make_working_buffer<u32>(budget, usize(width) * usize(rows));
    if (history.is_err()) return Err(history.unwrap_err());
    auto cache = make_working_buffer<u32>(budget, usize(cache_size));
    if (cache.is_err()) return Err(cache.unwrap_err());
    auto model = groups.unwrap();
    // Small images finish before the prefix tables can pay for construction.
    auto lookups = width * height < 512
                       ? PrefixLookups {}
                       : make_prefix_lookups(model.groups.values.as_slice(), budget);
    return Ok(EntropyRows { width,
                            height,
                            cache_bits,
                            rstd::move(model),
                            rstd::move(lookups),
                            history.unwrap(),
                            cache.unwrap() });
}

auto EntropyRows::read_row(Bits& input) -> WebpResult<slice<u32>> {
    if (y >= height) return Err(Error::InvalidState());
    const auto size     = usize(width) * usize(height);
    const auto start    = usize(y) * usize(width);
    const auto capacity = history.values.len();
    const auto first    = start % capacity;
    const auto end      = first + usize(width);
    auto       cursor   = first + partial;
    auto       emit     = [&](u32 pixel) {
        history.values[cursor++] = pixel;
        if (cache_bits != 0) {
            const Word hash = pixel.to_primitive() * Word(0x1e35a7bdu);
            cache.values[usize(hash >> (32 - cache_bits))] = pixel;
        }
    };
    const auto copy = [&] {
        const auto count = rstd::min(copy_left, end - cursor);
        copy_left -= count;
        const auto stop = cursor + count;
        while (cursor < stop) {
            const auto source =
                cursor < distance ? cursor + capacity - distance : cursor - distance;
            emit(history.values[source]);
        }
    };
    if (copy_left != usize()) copy();
    partial                = cursor - first;
    const auto tile_pixels = 1u << model.tile_bits;
    while (cursor < end) {
        usize group_index {};
        auto  tile_end = end;
        if (model.tile_bits != 0) {
            const auto x         = static_cast<unsigned>((cursor - first).to_primitive());
            group_index          = model.index_at(x, y);
            const auto remaining = tile_pixels - (x & (tile_pixels - 1));
            tile_end             = cursor + usize(rstd::cmp::min(width - x, remaining));
        }
        const auto& group = model.groups.values[group_index];
        Bits        bits  = input;
        auto        read  = [&](usize channel) {
            const auto table = lookups.groups.values.is_empty()
                                   ? slice<u16> {}
                                   : lookups.groups.values[group_index][channel];
            return group.codes[channel].read(bits, table);
        };
        while (cursor < tile_end) {
            auto decoded = read(usize(0));
            if (decoded.is_err()) return Err(decoded.unwrap_err());
            const auto symbol = decoded.unwrap();
            if (symbol < literals) {
                auto pixel = read_literal(read, symbol);
                if (pixel.is_err()) return Err(pixel.unwrap_err());
                emit(pixel.unwrap());
            } else if (symbol < cached_colors) {
                const auto length = usize(prefix_value(bits, symbol - literals));
                if (bits.eof()) return Err(Error::UnexpectedEof());
                auto decoded_distance = read(usize(4));
                if (decoded_distance.is_err()) return Err(decoded_distance.unwrap_err());
                const auto back =
                    pixel_distance(width, prefix_value(bits, decoded_distance.unwrap()));
                if (bits.eof()) return Err(Error::UnexpectedEof());
                const auto position = start + (cursor - first);
                if (back > position || back > capacity || length > size - position)
                    return Err(Error::InvalidData());
                copy_left = length;
                distance  = back;
                copy();
            } else {
                const auto index = usize(symbol - cached_colors);
                if (index >= cache.values.len()) return Err(Error::InvalidData());
                emit(cache.values[index]);
            }
            input   = bits;
            partial = cursor - first;
        }
    }
    partial = usize();
    ++y;
    return Ok(history.values.as_slice().subslice(first, usize(width)));
}

auto read_entropy_image(Bits& bits, unsigned width, unsigned height, WorkingBudget& budget)
    -> WebpResult<ImageStream> {
    auto rows = open_entropy(bits, width, height, false, budget);
    if (rows.is_err()) return Err(rows.unwrap_err());
    while (rows->y < height) {
        auto row = rows->read_row(bits);
        if (row.is_err()) return Err(row.unwrap_err());
    }
    return Ok(rstd::move(rows->history));
}

auto add_pixels(Word pixel, Word residual) noexcept -> Word {
    constexpr Word mask = 0x00ff00ffu;
    const auto     rb   = ((pixel & mask) + (residual & mask)) & mask;
    const auto     ag   = (((pixel >> 8) & mask) + ((residual >> 8) & mask)) & mask;
    return (ag << 8) | rb;
}

auto average(Word a, Word b) noexcept -> Word {
    return (a & b) + (((a ^ b) & 0xfefefefeu) >> 1);
}

auto select_pixel(Word left, Word top, Word diagonal) noexcept -> Word {
    unsigned left_distance = 0, top_distance = 0;
    for (unsigned shift = 0; shift < 32; shift += 8) {
        const auto l = channel(left, shift);
        const auto t = channel(top, shift);
        const auto d = channel(diagonal, shift);
        left_distance += rstd::cmp::max(t, d) - rstd::min(t, d);
        top_distance += rstd::cmp::max(l, d) - rstd::min(l, d);
    }
    return left_distance < top_distance ? left : top;
}

template<bool Half>
auto clamped_predictor(Word left, Word top, Word diagonal) noexcept -> Word {
    const auto mean   = average(left, top);
    Word       result = 0;
    for (unsigned shift = 0; shift < 32; shift += 8) {
        const auto d = static_cast<int>(channel(diagonal, shift));
        int        guess;
        if constexpr (Half) {
            const auto m = static_cast<int>(channel(mean, shift));
            guess        = m + (m - d) / 2;
        } else {
            guess = static_cast<int>(channel(left, shift) + channel(top, shift)) - d;
        }
        result |= Word(rstd::min(255, rstd::cmp::max(0, guess))) << shift;
    }
    return result;
}

template<unsigned Mode>
auto predictor(slice<u32> pixels, usize above, Word left) noexcept -> Word {
    const auto top = [&] {
        return pixels[above].to_primitive();
    };
    const auto top_left = [&] {
        return pixels[above - usize(1)].to_primitive();
    };
    // The sample after the upper row is the already restored first pixel of this row.
    const auto top_right = [&] {
        return pixels[above + usize(1)].to_primitive();
    };
    switch (Mode) {
    case 1: return left;
    case 2: return top();
    case 3: return top_right();
    case 4: return top_left();
    case 5: return average(average(left, top_right()), top());
    case 6: return average(left, top_left());
    case 7: return average(left, top());
    case 8: return average(top_left(), top());
    case 9: return average(top(), top_right());
    case 10: return average(average(left, top_left()), average(top(), top_right()));
    case 11: return select_pixel(left, top(), top_left());
    case 12: return clamped_predictor<false>(left, top(), top_left());
    case 13: return clamped_predictor<true>(left, top(), top_left());
    default: return opaque_black;
    }
}

template<unsigned Mode>
void restore_prediction(mut_ref<u32[]> pixels, usize output, usize above, usize count) noexcept {
    auto left = pixels[output - usize(1)].to_primitive();
    for (usize i {}; i < count; ++i) {
        const auto guess   = predictor<Mode>(pixels.as_ref(), above + i, left);
        left               = add_pixels(pixels[output + i].to_primitive(), guess);
        pixels[output + i] = u32(left);
    }
}

constexpr auto prediction_kernels = []<rstd::size_t... I>(rstd::mtp::index_sequence<I...>) {
    return array<decltype(&restore_prediction<0>), sizeof...(I)> { &restore_prediction<I>... };
}(rstd::mtp::make_index_sequence<14> {});

enum class TransformKind : unsigned
{
    Predictor,
    Color,
    SubtractGreen,
    Index
};

struct Transform {
    TransformKind kind  = TransformKind::Predictor;
    unsigned      width = 0;
    unsigned      bits  = 0;
    ImageStream   image;
};

void inverse_predictor(mut_ref<u32[]> pixels, const Transform& transform, unsigned y) {
    const auto width = transform.width;
    const auto row   = usize(width);
    const auto first = y == 0 ? opaque_black : pixels[usize()].to_primitive();
    pixels[row]      = u32(add_pixels(pixels[row].to_primitive(), first));
    if (y == 0) {
        for (unsigned x = 1; x < width; ++x) {
            const auto i = row + usize(x);
            pixels[i] =
                u32(add_pixels(pixels[i].to_primitive(), pixels[i - usize(1)].to_primitive()));
        }
    } else {
        const auto tile_width = 1u << transform.bits;
        auto       tile       = (y >> transform.bits) * subsample(width, transform.bits);
        for (unsigned x = 1; x < width; ++tile) {
            const auto end  = rstd::cmp::min(width, (x & ~(tile_width - 1)) + tile_width);
            const auto mode = channel(transform.image.values[usize(tile)].to_primitive(), 8);
            [[unsafe]] {
                prediction_kernels[usize(mode)](pixels, row + usize(x), usize(x), usize(end - x));
            }
            x = end;
        }
    }
    // Later transforms must not alter the predictor context for the next row.
    rstd::slice_::copy_from_slice(pixels.subslice(usize(), row),
                                  pixels.as_ref().subslice(row, row));
}

auto signed_byte(unsigned value) noexcept -> int {
    return static_cast<int>(value ^ 128u) - 128;
}

struct ColorMultipliers {
    int green_to_red;
    int green_to_blue;
    int red_to_blue;
};

void restore_color(mut_ref<u32[]> pixels, ColorMultipliers multipliers) noexcept {
    for (usize i {}; i < pixels.len(); ++i) {
        const auto p = pixels[i].to_primitive();
        const auto g = signed_byte(channel(p, 8));
        const auto r =
            (static_cast<int>(channel(p, 16)) + ((multipliers.green_to_red * g) >> 5)) & 255;
        const auto b = (static_cast<int>(channel(p, 0)) + ((multipliers.green_to_blue * g) >> 5) +
                        ((multipliers.red_to_blue * signed_byte(static_cast<unsigned>(r))) >> 5)) &
                       255;
        pixels[i]    = u32((p & 0xff00ff00u) | (Word(r) << 16) | Word(b));
    }
}

void inverse_color(mut_ref<u32[]> pixels, const Transform& transform, unsigned y) {
    const auto width      = transform.width;
    const auto tile_width = 1u << transform.bits;
    auto       tile       = (y >> transform.bits) * subsample(width, transform.bits);
    for (unsigned x = 0; x < width; x += tile_width, ++tile) {
        const auto count  = rstd::cmp::min(tile_width, width - x);
        const auto packed = transform.image.values[usize(tile)].to_primitive();
        restore_color(pixels.subslice(usize(x), usize(count)),
                      { signed_byte(channel(packed, 0)),
                        signed_byte(channel(packed, 8)),
                        signed_byte(channel(packed, 16)) });
    }
}

void inverse_index(mut_ref<u32[]> pixels, const Transform& transform) {
    const auto index_bits = 8u >> transform.bits;
    const auto mask       = (1u << index_bits) - 1;
    const auto group_mask = (1u << transform.bits) - 1;

    // Expand in reverse so the packed indices survive until their last use.
    for (unsigned x = transform.width; x != 0;) {
        --x;
        const auto pack  = channel(pixels[usize(x >> transform.bits)].to_primitive(), 8);
        const auto index = usize((pack >> ((x & group_mask) * index_bits)) & mask);
        pixels[usize(x)] =
            index < transform.image.values.len() ? transform.image.values[index] : u32();
    }
}
} // namespace

struct Vp8lRows::State {
    WorkingReservation  reservation;
    Bits                bits;
    array<Transform, 4> transforms;
    unsigned            count;
    EntropyRows         entropy;
    usize               above;
    ImageStream         scratch;
};

Vp8lRows::Vp8lRows(Storage state) noexcept: state_(rstd::move(state)) {
}
Vp8lRows::Vp8lRows(Vp8lRows&&) noexcept                    = default;
auto Vp8lRows::operator=(Vp8lRows&&) noexcept -> Vp8lRows& = default;
Vp8lRows::~Vp8lRows()                                      = default;

auto Vp8lRows::open(slice<u8> payload, Header header, WorkingBudget& budget)
    -> WebpResult<Vp8lRows> {
    auto       width  = header.width.to_primitive();
    const auto height = header.height.to_primitive();
    if (width == 0 || height == 0 || width > 16384 || height > 16384)
        return Err(Error::InvalidData());
    auto reserved = budget.reserve(usize(sizeof(State)));
    if (reserved.is_err()) return Err(reserved.unwrap_err());
    usize               above {};
    Bits                bits(payload);
    array<Transform, 4> transforms;
    unsigned            count = 0, seen = 0;
    while (bits.read(1)) {
        const auto kind = bits.read(2);
        if (bits.eof()) return Err(Error::UnexpectedEof());
        if ((seen & (1u << kind)) != 0) return Err(Error::InvalidData());
        seen |= 1u << kind;
        auto& transform = transforms[usize(count++)];
        transform.kind  = static_cast<TransformKind>(kind);
        transform.width = width;

        if (transform.kind == TransformKind::Index) {
            const auto colors = bits.read(8) + 1;
            if (bits.eof()) return Err(Error::UnexpectedEof());
            transform.bits = colors <= 2 ? 3 : colors <= 4 ? 2 : colors <= 16 ? 1 : 0;
            width          = subsample(width, transform.bits);
            auto palette   = read_entropy_image(bits, colors, 1, budget);
            if (palette.is_err()) return Err(palette.unwrap_err());
            transform.image = palette.unwrap();
            Word previous   = 0;
            for (usize i {}; i < transform.image.values.len(); ++i) {
                previous = add_pixels(previous, transform.image.values[i].to_primitive());
                transform.image.values[i] = u32(previous);
            }
        } else if (transform.kind != TransformKind::SubtractGreen) {
            transform.bits = bits.read(3) + 2;
            if (bits.eof()) return Err(Error::UnexpectedEof());
            auto data = read_entropy_image(
                bits, subsample(width, transform.bits), subsample(height, transform.bits), budget);
            if (data.is_err()) return Err(data.unwrap_err());
            transform.image = data.unwrap();
            if (transform.kind == TransformKind::Predictor) {
                above = usize(width);
                for (auto pixel : transform.image.values.as_slice())
                    if (channel(pixel.to_primitive(), 8) > 13) return Err(Error::InvalidData());
            }
        }
    }
    if (bits.eof()) return Err(Error::UnexpectedEof());

    ImageStream scratch;
    if (count != 0) {
        auto storage = make_working_buffer<u32>(budget, above + usize(header.width.to_primitive()));
        if (storage.is_err()) return Err(storage.unwrap_err());
        scratch = storage.unwrap();
    }
    auto entropy = open_entropy(bits, width, height, true, budget);
    if (entropy.is_err()) return Err(entropy.unwrap_err());
    auto state = Storage::try_make_in(budget.allocator(),
                                      State { reserved.unwrap(),
                                              bits,
                                              rstd::move(transforms),
                                              count,
                                              entropy.unwrap(),
                                              above,
                                              rstd::move(scratch) });
    if (state.is_err()) return Err(Error::Allocation());
    return Ok(Vp8lRows(state.unwrap()));
}

void Vp8lRows::update(slice<u8> payload) noexcept {
    state_->bits.update(payload);
}

auto Vp8lRows::read_row() -> WebpResult<slice<u32>> {
    auto&      state = *state_;
    const auto y     = state.entropy.y;
    auto       row   = state.entropy.read_row(state.bits);
    if (row.is_err()) {
        if (! row.as_ref().unwrap_err().is_UnexpectedEof()) state.entropy.y = state.entropy.height;
        return Err(row.unwrap_err());
    }
    if (state.count == 0) return row;
    auto       scratch = state.scratch.values.deref_mut();
    auto       pixels  = scratch.subslice(state.above, scratch.len() - state.above);
    const auto entropy = row.unwrap();
    rstd::slice_::copy_from_slice(pixels.subslice(usize(), entropy.len()), entropy);
    for (unsigned i = state.count; i != 0;) {
        const auto& transform = state.transforms[usize(--i)];
        switch (transform.kind) {
        case TransformKind::Predictor: inverse_predictor(scratch, transform, y); break;
        case TransformKind::Color: inverse_color(pixels, transform, y); break;
        case TransformKind::SubtractGreen:
            for (usize x {}; x < usize(transform.width); ++x) {
                const auto p = pixels[x].to_primitive();
                const auto g = channel(p, 8);
                pixels[x]    = u32(add_pixels(p, argb(0, g, 0, g)));
            }
            break;
        case TransformKind::Index: inverse_index(pixels, transform); break;
        }
    }
    return Ok(pixels.as_ref());
}
} // namespace liwebp

module liwebp;
import :native;

using namespace rstd::prelude;

namespace liwebp
{
namespace
{
namespace io = rstd::io;

constexpr usize riff_header_size(12);

enum class ChunkKind
{
    Vp8,
    Vp8l,
    Extended,
    Alpha,
    Animation,
    Other
};

struct Chunk {
    ChunkKind kind;
    usize     size;
    usize     padding;
};

struct EncodedImage {
    Header           header;
    usize            size;
    usize            padding;
    Option<Vp8Frame> vp8;
};

auto read_input(Box<dyn<io::Read>, rstd::alloc::SharedAllocator>& input, mut_ref<u8[]> output) -> WebpResult<empty> {
    auto result = io::read_exact(input, output);
    if (result.is_ok()) return Ok(empty {});
    auto error = result.unwrap_err();
    if (error.kind() == io::ErrorKind { io::ErrorKind::UnexpectedEof })
        return Err(Error::UnexpectedEof());
    return Err(Error::Io(rstd::move(error)));
}

constexpr auto fourcc(unsigned a, unsigned b, unsigned c, unsigned d) noexcept -> unsigned {
    return a | (b << 8) | (c << 16) | (d << 24);
}

auto le32(slice<u8> bytes, usize offset) noexcept -> unsigned {
    return u32::from_le_bytes({ bytes[offset],
                                bytes[offset + usize(1)],
                                bytes[offset + usize(2)],
                                bytes[offset + usize(3)] })
        .to_primitive();
}

auto le24(slice<u8> bytes, usize offset) noexcept -> unsigned {
    return fourcc(bytes[offset].to_primitive(),
                  bytes[offset + usize(1)].to_primitive(),
                  bytes[offset + usize(2)].to_primitive(),
                  0);
}

auto chunk_kind(unsigned tag) noexcept -> ChunkKind {
    switch (tag) {
    case fourcc('V', 'P', '8', ' '): return ChunkKind::Vp8;
    case fourcc('V', 'P', '8', 'L'): return ChunkKind::Vp8l;
    case fourcc('V', 'P', '8', 'X'): return ChunkKind::Extended;
    case fourcc('A', 'L', 'P', 'H'): return ChunkKind::Alpha;
    case fourcc('A', 'N', 'I', 'M'):
    case fourcc('A', 'N', 'M', 'F'): return ChunkKind::Animation;
    default: return ChunkKind::Other;
    }
}

struct RiffReader {
    Box<dyn<io::Read>, rstd::alloc::SharedAllocator> input;
    usize              remaining;

    auto read(mut_ref<u8[]> bytes) -> WebpResult<empty> {
        if (bytes.len() > remaining) return Err(Error::InvalidData());
        auto result = read_input(input, bytes);
        if (result.is_ok()) remaining -= bytes.len();
        return result;
    }

    auto next_chunk() -> WebpResult<Chunk> {
        array<u8, 8> header {};
        auto         read_header = read(header.as_mut_slice());
        if (read_header.is_err()) return Err(read_header.unwrap_err());
        const auto bytes   = header.as_slice();
        const auto size    = usize(le32(bytes, usize(4)));
        const auto padding = size % usize(2);
        if (size > remaining || padding > remaining - size) return Err(Error::InvalidData());
        return Ok(Chunk { chunk_kind(le32(bytes, usize())), size, padding });
    }

    auto skip(usize size) -> WebpResult<empty> {
        array<u8, 1024> discard {};
        while (size != usize()) {
            const auto count   = rstd::min(size, usize(1024));
            auto       skipped = read(discard.as_mut_slice().subslice(usize(), count));
            if (skipped.is_err()) return skipped;
            size -= count;
        }
        return Ok(empty {});
    }

    auto payload(usize size, usize padding, WorkingBudget& budget)
        -> WebpResult<WorkingBuffer<u8>> {
        auto made = make_working_buffer<u8>(budget, size);
        if (made.is_err()) return Err(made.unwrap_err());
        auto buffer = made.unwrap();
        auto got    = read(buffer.values.deref_mut());
        if (got.is_err()) return Err(got.unwrap_err());
        auto padded = skip(padding);
        if (padded.is_err()) return Err(padded.unwrap_err());
        return Ok(rstd::move(buffer));
    }
};

auto read_extended_header(RiffReader& reader, Chunk chunk) -> WebpResult<Header> {
    if (chunk.size != usize(10)) return Err(Error::InvalidData());
    array<u8, 10> header {};
    auto          read = reader.read(header.as_mut_slice());
    if (read.is_err()) return Err(read.unwrap_err());
    const auto bytes = header.as_slice();
    if ((bytes[usize()].to_primitive() & 2u) != 0) return Err(Error::UnsupportedAnimation());
    const auto width  = le24(bytes, usize(4)) + 1;
    const auto height = le24(bytes, usize(7)) + 1;
    if (u64(width) * u64(height) > u64(0xffffffffu)) return Err(Error::InvalidData());
    return Ok(Header { u32(width), u32(height) });
}

auto read_image_header(RiffReader& reader, Chunk chunk) -> WebpResult<EncodedImage> {
    if (chunk.kind == ChunkKind::Vp8l) {
        constexpr usize length(5);
        if (chunk.size <= length) return Err(Error::InvalidData());
        array<u8, 5> header {};
        auto         read = reader.read(header.as_mut_slice());
        if (read.is_err()) return Err(read.unwrap_err());
        const auto bytes  = header.as_slice();
        const auto fields = le32(bytes, usize(1));
        if (bytes[usize()] != u8(0x2f) || fields >> 29 != 0) return Err(Error::InvalidData());
        const Header image { u32((fields & 0x3fffu) + 1), u32(((fields >> 14) & 0x3fffu) + 1) };
        return Ok(EncodedImage { image, chunk.size - length, chunk.padding, None() });
    }
    if (chunk.kind != ChunkKind::Vp8) return Err(Error::InvalidData());

    constexpr usize length(10);
    if (chunk.size <= length) return Err(Error::InvalidData());
    array<u8, 10> header {};
    auto          read = reader.read(header.as_mut_slice());
    if (read.is_err()) return Err(read.unwrap_err());
    const auto   bytes           = header.as_slice();
    const auto   tag             = le24(bytes, usize());
    const auto   profile         = (tag >> 1) & 7u;
    const auto   size            = chunk.size - length;
    const auto   first_partition = usize(tag >> 5);
    const auto   dimensions      = le32(bytes, usize(6));
    const Header image { u32(dimensions & 0x3fffu), u32((dimensions >> 16) & 0x3fffu) };
    if ((tag & 0x11u) != 0x10u || profile > 3 || first_partition == usize() ||
        first_partition > size || le24(bytes, usize(3)) != 0x2a019du || image.width == u32() ||
        image.height == u32())
        return Err(Error::InvalidData());
    return Ok(
        EncodedImage { image, size, chunk.padding, Some(Vp8Frame { image, first_partition }) });
}

auto decode_alpha(RiffReader&           reader,
                  Chunk                 chunk,
                  Header                header,
                  licolor::PixelViewMut output,
                  WorkingBudget&        budget) -> WebpResult<empty> {
    if (chunk.size <= usize(1)) return Err(Error::InvalidData());
    auto encoded = reader.payload(chunk.size, chunk.padding, budget);
    if (encoded.is_err()) return Err(encoded.unwrap_err());
    auto       storage = encoded.unwrap();
    const auto bytes   = storage.values.as_slice();
    const auto flags   = bytes[usize()].to_primitive();
    const auto method  = flags & 3u;
    const auto filter  = (flags >> 2) & 3u;
    if (method > 1 || (flags >> 4) > 1) return Err(Error::InvalidData());
    const auto payload = bytes.subslice(usize(1), bytes.len() - usize(1));
    const auto width   = usize(header.width.to_primitive());
    const auto height  = usize(header.height.to_primitive());
    if (method == 0 && payload.len() < width * height) return Err(Error::InvalidData());
    WorkingBuffer<u32> argb;
    if (method == 1) {
        auto decoded = decode_vp8l(payload, header, budget);
        if (decoded.is_err()) return Err(decoded.unwrap_err());
        argb = decoded.unwrap();
    }

    const auto stride = output.stride;
    auto       pixels = output.bytes;
    for (usize y {}; y < height; ++y) {
        for (usize x {}; x < width; ++x) {
            const auto source = y * width + x;
            const auto i      = y * stride + x * usize(4) + usize(3);
            auto       value  = method == 0 ? unsigned(payload[source].to_primitive())
                                            : (argb.values[source].to_primitive() >> 8) & 255u;
            const auto left =
                x == usize() ? 0u : unsigned(pixels[i - usize(4)].get().to_primitive());
            const auto top = y == usize() ? 0u : unsigned(pixels[i - stride].get().to_primitive());
            switch (filter) {
            case 1: value += x == usize() ? top : left; break;
            case 2: value += y == usize() ? left : top; break;
            case 3:
                if (x == usize() || y == usize()) {
                    value += left + top;
                } else {
                    const auto corner   = int(pixels[i - stride - usize(4)].get().to_primitive());
                    const auto gradient = int(left + top) - corner;
                    value += unsigned(rstd::min(255, rstd::cmp::max(0, gradient)));
                }
                break;
            }
            pixels[i] = u8(static_cast<rstd::uint8_t>(value & 255u));
        }
    }
    return Ok(empty {});
}

auto decode_image(RiffReader&           reader,
                  EncodedImage          image,
                  licolor::PixelViewMut output,
                  bool                  has_alpha,
                  WorkingBudget&        budget) -> WebpResult<empty> {
    auto encoded = reader.payload(image.size, image.padding, budget);
    if (encoded.is_err()) return Err(encoded.unwrap_err());
    auto       storage = encoded.unwrap();
    const auto bytes   = storage.values.as_slice();
    auto       pixels  = output.bytes;
    if (image.vp8.is_some()) {
        if (! has_alpha) {
            const auto width  = usize(image.header.width.to_primitive());
            const auto height = usize(image.header.height.to_primitive());
            for (usize row {}; row < height; ++row) {
                const auto start = row * output.stride + usize(3);
                for (usize x {}; x < width; ++x) pixels[start + x * usize(4)] = u8(255);
            }
        }
        return decode_vp8(bytes, image.vp8.unwrap(), output, budget);
    }
    auto decoded = decode_vp8l(bytes, image.header, budget);
    if (decoded.is_err()) return Err(decoded.unwrap_err());
    auto       argb   = decoded.unwrap();
    const auto width  = usize(image.header.width.to_primitive());
    const auto height = usize(image.header.height.to_primitive());
    for (usize y {}; y < height; ++y) {
        for (usize x {}; x < width; ++x) {
            const auto value         = argb.values[y * width + x].to_primitive();
            const auto pixel         = y * output.stride + x * usize(4);
            pixels[pixel]            = u8(static_cast<rstd::uint8_t>(value >> 16));
            pixels[pixel + usize(1)] = u8(static_cast<rstd::uint8_t>(value >> 8));
            pixels[pixel + usize(2)] = u8(static_cast<rstd::uint8_t>(value));
            pixels[pixel + usize(3)] = u8(static_cast<rstd::uint8_t>(value >> 24));
        }
    }
    return Ok(empty {});
}
} // namespace

struct StreamDecoderState {
    RiffReader           reader;
    Header               header;
    Option<EncodedImage> image;
    usize                max_output_bytes;
    usize                max_working_bytes;
    rstd::alloc::SharedAllocator working;
};

namespace
{
auto locate_image(StreamDecoderState&   state,
                  licolor::PixelViewMut output,
                  WorkingBudget&        budget,
                  bool&                 has_alpha) -> WebpResult<EncodedImage> {
    if (state.image.is_some()) return Ok(state.image.unwrap());
    while (state.reader.remaining != usize()) {
        auto next = state.reader.next_chunk();
        if (next.is_err()) return Err(next.unwrap_err());
        const auto chunk = next.unwrap();
        switch (chunk.kind) {
        case ChunkKind::Vp8:
        case ChunkKind::Vp8l: {
            if (has_alpha && chunk.kind == ChunkKind::Vp8l) return Err(Error::InvalidData());
            auto image = read_image_header(state.reader, chunk);
            if (image.is_err()) return image;
            const auto& header = image->header;
            if (header.width != state.header.width || header.height != state.header.height)
                return Err(Error::InvalidData());
            return image;
        }
        case ChunkKind::Alpha: {
            if (has_alpha) return Err(Error::InvalidData());
            auto decoded = decode_alpha(state.reader, chunk, state.header, output, budget);
            if (decoded.is_err()) return Err(decoded.unwrap_err());
            has_alpha = true;
            break;
        }
        case ChunkKind::Animation: return Err(Error::UnsupportedAnimation());
        case ChunkKind::Extended: return Err(Error::InvalidData());
        case ChunkKind::Other: {
            auto skipped = state.reader.skip(chunk.size + chunk.padding);
            if (skipped.is_err()) return Err(skipped.unwrap_err());
            break;
        }
        }
    }
    return Err(Error::InvalidData());
}

auto finish_riff(RiffReader& reader) -> WebpResult<empty> {
    while (reader.remaining != usize()) {
        auto next = reader.next_chunk();
        if (next.is_err()) return Err(next.unwrap_err());
        const auto chunk = next.unwrap();
        if (chunk.kind == ChunkKind::Animation) return Err(Error::UnsupportedAnimation());
        if (chunk.kind != ChunkKind::Other) return Err(Error::InvalidData());
        auto skipped = reader.skip(chunk.size + chunk.padding);
        if (skipped.is_err()) return skipped;
    }
    return Ok(empty {});
}
} // namespace

auto matches_signature(slice<u8> bytes) noexcept -> bool {
    return bytes.len() >= riff_header_size && le32(bytes, usize()) == fourcc('R', 'I', 'F', 'F') &&
           le32(bytes, usize(8)) == fourcc('W', 'E', 'B', 'P');
}

StreamDecoder::StreamDecoder(Storage state) noexcept
    : state_(Some(rstd::move(state))) {
}

StreamDecoder::StreamDecoder(StreamDecoder&& other) noexcept: state_(other.state_.take()) {
}

auto StreamDecoder::operator=(StreamDecoder&& other) noexcept -> StreamDecoder& {
    if (this != &other) state_ = other.state_.take();
    return *this;
}

StreamDecoder::~StreamDecoder() = default;

auto StreamDecoder::open(Box<dyn<io::Read>, rstd::alloc::SharedAllocator> input, DecodeLimits limits, usize max_working_bytes,
                         rstd::alloc::SharedAllocator working)
    -> WebpResult<StreamDecoder> {
    return open_with_prefix(rstd::move(input), {}, limits, max_working_bytes, rstd::move(working));
}

auto StreamDecoder::open_with_prefix(Box<dyn<io::Read>, rstd::alloc::SharedAllocator> input,
                                     slice<u8>          prefix,
                                     DecodeLimits       limits,
                                     usize max_working_bytes,
                                     rstd::alloc::SharedAllocator working) -> WebpResult<StreamDecoder> {
    if (prefix.len() > riff_header_size) return Err(Error::InvalidData());
    if (limits.max_input_bytes < riff_header_size) return Err(Error::LimitExceeded());
    array<u8, 12> riff {};
    rstd::slice_::copy_from_slice(riff.as_mut_slice().subslice(usize(), prefix.len()), prefix);
    auto read = read_input(
        input, riff.as_mut_slice().subslice(prefix.len(), riff_header_size - prefix.len()));
    if (read.is_err()) return Err(read.unwrap_err());
    if (! matches_signature(riff.as_slice())) return Err(Error::InvalidData());
    const auto size = le32(riff.as_slice(), usize(4));
    if (size < 12 || size > 0xfffffff6u || size % 2 != 0) return Err(Error::InvalidData());
    if (u64(size) + u64(8) > u64(limits.max_input_bytes.to_primitive()))
        return Err(Error::LimitExceeded());

    RiffReader reader { rstd::move(input), usize(size - 4) };
    auto       first = reader.next_chunk();
    if (first.is_err()) return Err(first.unwrap_err());
    const auto           chunk = first.unwrap();
    Header               header {};
    Option<EncodedImage> image;
    if (chunk.kind == ChunkKind::Extended) {
        auto extended = read_extended_header(reader, chunk);
        if (extended.is_err()) return Err(extended.unwrap_err());
        header = extended.unwrap();
    } else {
        auto parsed = read_image_header(reader, chunk);
        if (parsed.is_err()) return Err(parsed.unwrap_err());
        header = parsed->header;
        image  = Some(parsed.unwrap());
    }

    const auto raster_size = u64(header.width.to_primitive()) * u64(header.height.to_primitive()) *
                             u64(licolor::pixel_bytes(header.pixel_format()).to_primitive());
    if (raster_size > u64(limits.max_output_bytes.to_primitive()))
        return Err(Error::LimitExceeded());
    auto control = working.clone();
    auto state = Storage::try_make_in(rstd::move(control), StreamDecoderState { rstd::move(reader),
                                                                        header,
                                                                        rstd::move(image),
                                                                        limits.max_output_bytes,
                                                                        max_working_bytes, rstd::move(working) });
    if (state.is_err()) return Err(Error::Allocation());
    return Ok(StreamDecoder(state.unwrap()));
}

auto StreamDecoder::info() const& noexcept -> const Header& {
    static constexpr Header empty_header {};
    return state_.is_some() ? (*state_)->header : empty_header;
}

auto StreamDecoder::decode(rstd::alloc::SharedAllocator output_memory) && -> WebpResult<Image> {
    if (state_.is_none()) return Err(Error::InvalidState());
    auto       state     = state_.take().unwrap();
    const auto header    = state->header;
    auto       allocated = licolor::PixelBuffer::make(
        header.width, header.height, header.pixel_format(), state->max_output_bytes, rstd::move(output_memory));
    if (allocated.is_err()) {
        switch (allocated.unwrap_err()) {
        case licolor::PixelError::Allocation: return Err(Error::Allocation());
        case licolor::PixelError::LimitExceeded: return Err(Error::LimitExceeded());
        default: return Err(Error::InvalidData());
        }
    }
    auto          pixels = allocated.unwrap();
    auto          output = pixels.view_mut();
    WorkingBudget budget(state->max_working_bytes, state->working.clone());
    bool          has_alpha = false;
    auto          image     = locate_image(*state, output, budget, has_alpha);
    if (image.is_err()) return Err(image.unwrap_err());
    auto decoded = decode_image(state->reader, image.unwrap(), output, has_alpha, budget);
    if (decoded.is_err()) return Err(decoded.unwrap_err());
    auto finished = finish_riff(state->reader);
    if (finished.is_err()) return Err(finished.unwrap_err());
    return Ok(Image { header, rstd::move(pixels) });
}

auto decode(slice<u8> bytes, DecodeLimits limits, usize max_working_bytes) -> WebpResult<Image> {
    auto input = Box<dyn<io::Read>, rstd::alloc::SharedAllocator>::try_make_in({}, io::Cursor(bytes));
    if (input.is_err()) return Err(Error::Allocation());
    auto opened = StreamDecoder::open(input.unwrap(), limits, max_working_bytes);
    if (opened.is_err()) return Err(opened.unwrap_err());
    return opened.unwrap().decode();
}
} // namespace liwebp

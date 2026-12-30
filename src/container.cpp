module;
#include <rstd/macro.hpp>
module liwebp;
import :native;

using namespace rstd::prelude;

namespace liwebp
{
namespace
{
namespace io    = rstd::io;
using ReadBox   = Box<dyn<io::Read>, rstd::alloc::SharedAllocator>;
using Allocator = rstd::alloc::SharedAllocator;

constexpr usize riff_header_size(12);

enum class ChunkKind
{
    Vp8,
    Vp8l,
    Extended,
    Alpha,
    AnimationInfo,
    AnimationFrame,
    Other
};

struct Chunk {
    ChunkKind kind;
    unsigned  tag;
    usize     size;
    usize     padding;
};

struct EncodedImage {
    Header           header;
    usize            size;
    usize            padding;
    Option<Vp8Frame> vp8;
    bool             alpha = false;
};

struct ExtendedHeader {
    Header canvas;
    bool   animated;
};

auto read_input(ReadBox& input, mut_ref<u8[]> output) -> WebpResult<empty> {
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
    case fourcc('A', 'N', 'I', 'M'): return ChunkKind::AnimationInfo;
    case fourcc('A', 'N', 'M', 'F'): return ChunkKind::AnimationFrame;
    default: return ChunkKind::Other;
    }
}

struct RiffReader {
    Option<ReadBox>       input;
    usize                 remaining;
    limediameta::Metadata metadata {};
    slice<u8>             prefix {};
    usize                 total {};

    auto read(mut_ref<u8[]> bytes) -> WebpResult<empty> {
        if (bytes.len() > remaining) return Err(Error::InvalidData());
        if (! input) {
            const auto pos = total - remaining;
            if (pos > prefix.len() || bytes.len() > prefix.len() - pos)
                return Err(Error::UnexpectedEof());
            rstd::slice_::copy_from_slice(bytes, prefix.subslice(pos, bytes.len()));
            remaining -= bytes.len();
            return Ok(empty {});
        }
        auto result = read_input(*input, bytes);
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
        const auto tag = le32(bytes, usize());
        return Ok(Chunk { chunk_kind(tag), tag, size, padding });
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

    auto read_extra(Chunk chunk) -> WebpResult<empty> {
        using namespace rstd::literals;
        using limediameta::PacketKind;
        const auto is_exif = chunk.tag == fourcc('E', 'X', 'I', 'F');
        const auto kind    = is_exif ? PacketKind::Exif : PacketKind::Xmp;
        if ((! is_exif && chunk.tag != fourcc('X', 'M', 'P', ' ')) || ! metadata.wants(kind))
            return skip(chunk.size + chunk.padding);

        // Writers use both plain TIFF and the JPEG Exif preamble.
        array<u8, 6> prefix {};
        usize        saved {};
        if (is_exif && chunk.size >= prefix.len()) {
            auto got = read(prefix.as_mut_slice());
            if (got.is_err()) return got;
            if (prefix.as_slice() == "Exif\0\0"_bytes)
                chunk.size -= prefix.len();
            else
                saved = prefix.len();
        }
        auto allocated = metadata.allocate(chunk.size);
        if (allocated.is_err())
            return Err(allocated.unwrap_err() == limediameta::Error::LimitExceeded
                           ? Error::LimitExceeded()
                           : Error::Allocation());
        auto packet = allocated.unwrap();
        if (saved != usize())
            rstd::slice_::copy_from_slice(packet.deref_mut().subslice(usize(), saved),
                                          prefix.as_slice());
        auto got = read(packet.deref_mut().subslice(saved, chunk.size - saved));
        if (got.is_err()) return got;
        auto padded = skip(chunk.padding);
        if (padded.is_err()) return padded;
        if (metadata.store(kind, rstd::move(packet)).is_err()) return Err(Error::LimitExceeded());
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

auto riff_size(slice<u8> riff, usize max_input_bytes) -> WebpResult<usize> {
    if (! matches_signature(riff)) return Err(Error::InvalidData());
    const auto size = le32(riff, usize(4));
    if (size < 12 || size > 0xfffffff6u || size % 2 != 0) return Err(Error::InvalidData());
    if (u64(size) + u64(8) > u64(max_input_bytes.to_primitive()))
        return Err(Error::LimitExceeded());
    return Ok(usize(size) + usize(8));
}

auto open_riff(ReadBox input, slice<u8> prefix, const DecodeLimits& limits)
    -> WebpResult<RiffReader> {
    const auto max_input_bytes = limits.max_input_bytes;
    if (prefix.len() > riff_header_size) return Err(Error::InvalidData());
    if (max_input_bytes < riff_header_size) return Err(Error::LimitExceeded());
    array<u8, 12> riff {};
    rstd::slice_::copy_from_slice(riff.as_mut_slice().subslice(usize(), prefix.len()), prefix);
    auto read = read_input(
        input, riff.as_mut_slice().subslice(prefix.len(), riff_header_size - prefix.len()));
    if (read.is_err()) return Err(read.unwrap_err());
    const auto total = rstd_try(riff_size(riff.as_slice(), max_input_bytes));
    return Ok(RiffReader { Some(rstd::move(input)), total - riff_header_size, limits.metadata });
}

auto animation_flag(u8 flags) noexcept -> bool {
    return (flags.to_primitive() & 2u) != 0;
}

auto read_extended_header(RiffReader& reader, Chunk chunk) -> WebpResult<ExtendedHeader> {
    if (chunk.size != usize(10)) return Err(Error::InvalidData());
    array<u8, 10> header {};
    auto          read = reader.read(header.as_mut_slice());
    if (read.is_err()) return Err(read.unwrap_err());
    const auto bytes  = header.as_slice();
    const auto width  = le24(bytes, usize(4)) + 1;
    const auto height = le24(bytes, usize(7)) + 1;
    if (u64(width) * u64(height) > u64(0xffffffffu)) return Err(Error::InvalidData());
    return Ok(ExtendedHeader { { u32(width), u32(height) }, animation_flag(bytes[usize()]) });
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
        return Ok(EncodedImage {
            image, chunk.size - length, chunk.padding, None(), (fields & (1u << 28)) != 0 });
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

auto still_header(RiffReader& reader, Option<EncodedImage>& image) -> WebpResult<Header> {
    Header header {};
    auto   first = reader.next_chunk();
    if (first.is_err()) return Err(first.unwrap_err());
    const auto chunk = first.unwrap();

    if (chunk.kind == ChunkKind::Extended) {
        auto extended = read_extended_header(reader, chunk);
        if (extended.is_err()) return Err(extended.unwrap_err());
        const auto features = extended.unwrap();
        if (features.animated) return Err(Error::UnsupportedAnimation());
        header = features.canvas;
    } else {
        auto parsed = read_image_header(reader, chunk);
        if (parsed.is_err()) return Err(parsed.unwrap_err());
        header = parsed->header;
        image  = Some(parsed.unwrap());
    }

    // The still image dimensions must match a VP8 or VP8L bitstream.
    if (header.width > u32(16384) || header.height > u32(16384)) return Err(Error::InvalidData());
    return Ok(header);
}

struct AlphaRows {
    WorkingBuffer<u8> payload;
    Option<Vp8lRows>  compressed;
    WorkingBuffer<u8> previous;
    unsigned          filter {};
    usize             offset { 1 };

    static auto open(RiffReader& reader, Chunk chunk, Header header, WorkingBudget& budget)
        -> WebpResult<AlphaRows> {
        if (chunk.size <= usize(1)) return Err(Error::InvalidData());
        AlphaRows alpha;
        alpha.payload     = rstd_try(reader.payload(chunk.size, chunk.padding, budget));
        const auto bytes  = alpha.payload.values.as_slice();
        const auto flags  = bytes[usize()].to_primitive();
        const auto method = flags & 3u;
        alpha.filter      = (flags >> 2) & 3u;
        if (method > 1 || (flags >> 4) > 1) return Err(Error::InvalidData());
        const auto width = usize(header.width.to_primitive());
        const auto size  = bytes.len() - usize(1);
        if (method == 0) {
            if (size < width * usize(header.height.to_primitive()))
                return Err(Error::InvalidData());
        } else {
            auto opened = Vp8lRows::open(bytes.subslice(usize(1), size), header, budget);
            // ALPH has a fixed boundary. More VP8 data cannot complete its entropy tables.
            if (! opened && opened.as_ref().unwrap_err().is_UnexpectedEof())
                return Err(Error::InvalidData());
            alpha.compressed = Some(rstd_try(rstd::move(opened)));
        }
        if (alpha.filter != 0) alpha.previous = rstd_try(make_working_buffer<u8>(budget, width));
        return Ok(rstd::move(alpha));
    }

    auto write_row(mut_ref<u8[]> rgba) -> WebpResult<empty> {
        const auto width = rgba.len() / usize(4);
        const auto bytes = payload.values.as_slice();
        slice<u32> argb {};
        if (compressed) argb = rstd_try(compressed->read_row());
        if (rgba.is_empty()) return Ok(empty {});
        unsigned   left = 0, corner = 0;
        const bool first = offset == usize(1);
        for (usize x {}; x < width; ++x) {
            auto value = compressed ? (argb[x].to_primitive() >> 8) & 255u
                                    : unsigned(bytes[offset + x].to_primitive());
            if (filter != 0) {
                const unsigned top = previous.values[x].get().to_primitive();
                if (x == usize())
                    value += top;
                else if (first || filter == 1)
                    value += left;
                else if (filter == 2)
                    value += top;
                else {
                    const int gradient = int(left + top) - int(corner);
                    value += unsigned(rstd::min(255, rstd::cmp::max(0, gradient)));
                }
                corner             = top;
                left               = value & 255u;
                previous.values[x] = u8(static_cast<rstd::uint8_t>(left));
            }
            rgba[x * usize(4) + usize(3)] = u8(static_cast<rstd::uint8_t>(value));
        }
        offset += width;
        return Ok(empty {});
    }
};

auto locate_image(RiffReader&        reader,
                  Header             expected,
                  WorkingBudget&     budget,
                  Option<AlphaRows>& alpha) -> WebpResult<EncodedImage> {
    while (reader.remaining != usize()) {
        const auto start = reader.remaining;
        auto       next  = reader.next_chunk();
        if (next.is_err()) return Err(next.unwrap_err());
        const auto chunk = next.unwrap();
        if (! reader.input && (chunk.kind == ChunkKind::Other || chunk.kind == ChunkKind::Alpha) &&
            chunk.size + chunk.padding > reader.prefix.len() - (reader.total - reader.remaining)) {
            reader.remaining = start;
            return Err(Error::UnexpectedEof());
        }
        switch (chunk.kind) {
        case ChunkKind::Vp8:
        case ChunkKind::Vp8l: {
            if (alpha && chunk.kind == ChunkKind::Vp8l) return Err(Error::InvalidData());
            auto image = read_image_header(reader, chunk);
            if (image.is_err()) {
                if (! reader.input) reader.remaining = start;
                return image;
            }
            const auto& header = image->header;
            if (header.width != expected.width || header.height != expected.height)
                return Err(Error::InvalidData());
            return image;
        }
        case ChunkKind::Alpha: {
            if (alpha) return Err(Error::InvalidData());
            alpha = Some(rstd_try(AlphaRows::open(reader, chunk, expected, budget)));
            break;
        }
        case ChunkKind::AnimationInfo:
        case ChunkKind::AnimationFrame: return Err(Error::UnsupportedAnimation());
        case ChunkKind::Extended: return Err(Error::InvalidData());
        case ChunkKind::Other: {
            auto skipped = reader.read_extra(chunk);
            if (skipped.is_err()) return Err(skipped.unwrap_err());
            break;
        }
        }
    }
    return Err(Error::InvalidData());
}

struct ImageRows {
    WorkingBuffer<u8> payload;
    Option<AlphaRows> alpha;
    Option<Vp8Rows>   lossy;
    Option<Vp8lRows>  lossless;
    bool              has_alpha {};

    static auto open(RiffReader&          reader,
                     Header               header,
                     Option<EncodedImage> initial,
                     WorkingBudget&       budget,
                     Option<AlphaRows>    alpha = None()) -> WebpResult<ImageRows> {
        ImageRows rows;
        rows.alpha = rstd::move(alpha);
        auto image =
            initial ? initial.unwrap() : rstd_try(locate_image(reader, header, budget, rows.alpha));
        rows.payload     = rstd_try(reader.payload(image.size, image.padding, budget));
        const auto bytes = rows.payload.values.as_slice();
        rstd_try(rows.start(bytes, image, budget));
        return Ok(rstd::move(rows));
    }

    auto start(slice<u8> bytes, const EncodedImage& image, WorkingBudget& budget)
        -> WebpResult<empty> {
        has_alpha = alpha.is_some() || image.alpha;
        if (image.vp8)
            lossy =
                Some(rstd_try(Vp8Rows::open(bytes, *image.vp8, budget, Some(usize(image.size)))));
        else
            lossless = Some(rstd_try(Vp8lRows::open(bytes, image.header, budget)));
        return Ok(empty {});
    }

    auto read_row(mut_ref<u8[]> rgba) -> WebpResult<empty> {
        if (lossy) {
            rstd_try(lossy->read_row(rgba));
            if (alpha) {
                auto a = alpha->write_row(rgba);
                // The entire ALPH chunk precedes VP8. No further input can repair it.
                if (a.is_err() && a.as_ref().unwrap_err().is_UnexpectedEof())
                    return Err(Error::InvalidData());
                return a;
            }
            for (usize i(3); i < rgba.len(); i += usize(4)) rgba[i] = u8(255);
        } else {
            const auto argb = rstd_try(lossless->read_row());
            if (rgba.is_empty()) return Ok(empty {});
            for (usize x {}; x < argb.len(); ++x) {
                const auto value   = argb[x].to_primitive();
                const auto i       = x * usize(4);
                rgba[i]            = u8(static_cast<rstd::uint8_t>(value >> 16));
                rgba[i + usize(1)] = u8(static_cast<rstd::uint8_t>(value >> 8));
                rgba[i + usize(2)] = u8(static_cast<rstd::uint8_t>(value));
                rgba[i + usize(3)] = u8(static_cast<rstd::uint8_t>(value >> 24));
            }
        }
        return Ok(empty {});
    }

    auto read_all(licolor::PixelViewMut output) -> WebpResult<empty> {
        for (u32 y {}; y < output.height; ++y) rstd_try(read_row(output.row(y).unwrap()));
        return Ok(empty {});
    }
};

auto finish_riff(RiffReader& reader) -> WebpResult<empty> {
    while (reader.remaining != usize()) {
        auto next = reader.next_chunk();
        if (next.is_err()) return Err(next.unwrap_err());
        const auto chunk = next.unwrap();
        if (chunk.kind == ChunkKind::AnimationInfo || chunk.kind == ChunkKind::AnimationFrame)
            return Err(Error::UnsupportedAnimation());
        if (chunk.kind != ChunkKind::Other) return Err(Error::InvalidData());
        auto skipped = reader.read_extra(chunk);
        if (skipped.is_err()) return skipped;
    }
    return Ok(empty {});
}

auto check_raster_size(Header header, usize max_bytes) -> WebpResult<empty> {
    const auto raster_size = u64(header.width.to_primitive()) * u64(header.height.to_primitive()) *
                             u64(licolor::pixel_bytes(header.pixel_format()).to_primitive());
    if (raster_size > u64(max_bytes.to_primitive())) return Err(Error::LimitExceeded());
    return Ok(empty {});
}

auto raster(Header header, usize max_bytes, Allocator memory) -> WebpResult<licolor::PixelBuffer> {
    auto allocated = licolor::PixelBuffer::make(
        header.width, header.height, header.pixel_format(), max_bytes, rstd::move(memory));
    if (allocated.is_err()) {
        switch (allocated.unwrap_err()) {
        case licolor::PixelError::Allocation: return Err(Error::Allocation());
        case licolor::PixelError::LimitExceeded: return Err(Error::LimitExceeded());
        default: return Err(Error::InvalidData());
        }
    }
    return Ok(allocated.unwrap());
}

struct AnimationInfo {
    licolor::Srgba8 background;
    u32             loop_count;
};

constexpr usize frame_header_size(16);

auto read_animation_info(RiffReader& reader) -> WebpResult<AnimationInfo> {
    while (reader.remaining != usize()) {
        auto next = reader.next_chunk();
        if (next.is_err()) return Err(next.unwrap_err());
        const auto chunk = next.unwrap();
        if (chunk.kind == ChunkKind::Other) {
            auto skipped = reader.read_extra(chunk);
            if (skipped.is_err()) return Err(skipped.unwrap_err());
            continue;
        }
        if (chunk.kind != ChunkKind::AnimationInfo || chunk.size != usize(6))
            return Err(Error::InvalidData());
        array<u8, 6> control {};
        auto         read = reader.read(control.as_mut_slice());
        if (read.is_err()) return Err(read.unwrap_err());
        const auto bytes = control.as_slice();
        const auto loops = u16::from_le_bytes({ bytes[usize(4)], bytes[usize(5)] });
        return Ok(
            AnimationInfo { { bytes[usize(2)], bytes[usize(1)], bytes[usize()], bytes[usize(3)] },
                            u32(loops.to_primitive()) });
    }
    return Err(Error::InvalidData());
}

auto read_frame_info(RiffReader& reader, Chunk chunk, Header canvas) -> WebpResult<FrameInfo> {
    if (chunk.size < frame_header_size) return Err(Error::InvalidData());
    array<u8, 16> wire {};
    auto          read = reader.read(wire.as_mut_slice());
    if (read.is_err()) return Err(read.unwrap_err());
    const auto bytes = wire.as_slice();
    const auto flags = bytes[usize(15)].to_primitive();
    FrameInfo  info { u32(le24(bytes, usize()) * 2),
                      u32(le24(bytes, usize(3)) * 2),
                      u32(le24(bytes, usize(6)) + 1),
                      u32(le24(bytes, usize(9)) + 1),
                      u32(le24(bytes, usize(12))),
                      (flags & 1u) ? Disposal::Background : Disposal::Keep,
                      (flags & 2u) ? Blend::Replace : Blend::Alpha };
    if (info.left + info.width > canvas.width || info.top + info.height > canvas.height)
        return Err(Error::InvalidData());
    return Ok(info);
}

auto decode_frame_pixels(RiffReader& reader, licolor::PixelViewMut output, WorkingBudget& budget)
    -> WebpResult<bool> {
    auto rows = ImageRows::open(reader, { output.width, output.height }, None(), budget);
    if (rows.is_err()) {
        auto error = rows.unwrap_err();
        if (error.is_UnsupportedAnimation()) return Err(Error::InvalidData());
        return Err(rstd::move(error));
    }
    rstd_try(rows->read_all(output));
    auto finished = finish_riff(reader);
    if (finished.is_err()) {
        auto error = finished.unwrap_err();
        if (error.is_UnsupportedAnimation()) return Err(Error::InvalidData());
        return Err(rstd::move(error));
    }
    return Ok(rows->has_alpha);
}

auto decode_frame_payload(RiffReader&           riff,
                          Chunk                 chunk,
                          licolor::PixelViewMut output,
                          WorkingBudget&        budget) -> WebpResult<bool> {
    const auto payload   = chunk.size - frame_header_size;
    const auto following = riff.remaining - payload;
    RiffReader frame { rstd::move(riff.input), payload };
    auto       decoded = decode_frame_pixels(frame, output, budget);
    riff.input         = rstd::move(frame.input);
    riff.remaining     = following;
    if (decoded.is_err()) return Err(decoded.unwrap_err());
    auto padded = riff.skip(chunk.padding);
    if (padded.is_err()) return Err(padded.unwrap_err());
    return decoded;
}

auto frame_view(licolor::PixelViewMut canvas, FrameInfo frame) -> licolor::PixelViewMut {
    return canvas.subview(frame.left, frame.top, frame.width, frame.height).unwrap();
}

void blend_pixel(mut_ref<u8[]> pixel, slice<u8> backdrop) {
    const auto alpha = unsigned(pixel[usize(3)].get().to_primitive());
    if (alpha == 255) return;
    if (alpha == 0) {
        rstd::slice_::copy_from_slice(pixel, backdrop);
        return;
    }
    // Match libwebp's fixed-point arithmetic for straight RGBA.
    const auto back_alpha = (unsigned(backdrop[usize(3)].to_primitive()) * (256u - alpha)) >> 8u;
    const auto out_alpha  = alpha + back_alpha;
    const auto scale      = (1u << 24) / out_alpha;
    for (usize channel {}; channel < usize(3); ++channel) {
        const auto sum = unsigned(pixel[channel].get().to_primitive()) * alpha +
                         unsigned(backdrop[channel].to_primitive()) * back_alpha;
        pixel[channel] = u8((sum * scale) >> 24u);
    }
    pixel[usize(3)] = u8(out_alpha);
}

auto contains(FrameInfo rect, u32 x, u32 y) noexcept -> bool {
    return x >= rect.left && x < rect.left + rect.width && y >= rect.top &&
           y < rect.top + rect.height;
}

void blend_frame(licolor::PixelViewMut frame,
                 licolor::PixelView    backdrop,
                 FrameInfo             info,
                 FrameInfo             previous) {
    for (u32 y {}; y < info.height; ++y) {
        auto       row   = frame.row(y).unwrap();
        const auto below = backdrop.row(y).unwrap();
        for (u32 x {}; x < info.width; ++x) {
            if (previous.disposal == Disposal::Background &&
                contains(previous, info.left + x, info.top + y))
                continue;
            const auto offset = usize(x.to_primitive()) * usize(4);
            blend_pixel(row.subslice(offset, usize(4)), below.subslice(offset, usize(4)));
        }
    }
}

void update_canvas(licolor::PixelViewMut canvas, licolor::PixelView output, Disposal disposal) {
    for (u32 y {}; y < canvas.height; ++y) {
        auto row = canvas.row(y).unwrap();
        if (disposal == Disposal::Background) {
            for (usize x {}; x < row.len(); ++x) row[x] = u8();
        } else {
            rstd::slice_::copy_from_slice(row, output.row(y).unwrap());
        }
    }
}
} // namespace

struct AnimationDecoderState {
    RiffReader           reader;
    Header               header;
    AnimationInfo        animation;
    licolor::PixelBuffer canvas;
    usize                max_output_bytes;
    usize                scratch_bytes;
    Allocator            working;
    Option<FrameInfo>    previous;
    bool                 previous_is_key = false;
    bool                 ended           = false;

    auto full_frame(FrameInfo frame) const noexcept -> bool {
        return frame.width == header.width && frame.height == header.height;
    }

    auto render(Chunk chunk, Allocator output) -> WebpResult<AnimationFrame> {
        auto info = read_frame_info(reader, chunk, header);
        if (info.is_err()) return Err(info.unwrap_err());
        const auto frame = info.unwrap();
        auto       made  = raster(header, max_output_bytes, rstd::move(output));
        if (made.is_err()) return Err(made.unwrap_err());
        auto pixels = made.unwrap();
        rstd::slice_::copy_from_slice(pixels.view_mut().bytes, canvas.bytes());

        auto          part = frame_view(pixels.view_mut(), frame);
        WorkingBudget budget(scratch_bytes, working.clone());
        auto          alpha = decode_frame_payload(reader, chunk, part, budget);
        if (alpha.is_err()) return Err(alpha.unwrap_err());
        const bool is_key =
            previous.is_none() ||
            (full_frame(frame) && (! alpha.unwrap() || frame.blend == Blend::Replace)) ||
            (previous->disposal == Disposal::Background &&
             (previous_is_key || full_frame(*previous)));
        if (! is_key && frame.blend == Blend::Alpha) {
            const auto backdrop =
                canvas.view().subview(frame.left, frame.top, frame.width, frame.height).unwrap();
            blend_frame(part, backdrop, frame, *previous);
        }

        const auto shown =
            pixels.view().subview(frame.left, frame.top, frame.width, frame.height).unwrap();
        update_canvas(frame_view(canvas.view_mut(), frame), shown, frame.disposal);
        previous        = Some(FrameInfo(frame));
        previous_is_key = is_key;
        return Ok(AnimationFrame { frame, rstd::move(pixels) });
    }

    auto next_frame(Allocator output) -> WebpResult<Option<AnimationFrame>> {
        if (ended) return Ok(Option<AnimationFrame> {});
        while (reader.remaining != usize()) {
            auto next = reader.next_chunk();
            if (next.is_err()) return Err(next.unwrap_err());
            const auto chunk = next.unwrap();
            if (chunk.kind == ChunkKind::AnimationFrame) {
                auto frame = render(chunk, rstd::move(output));
                if (frame.is_err()) return Err(frame.unwrap_err());
                return Ok(Option<AnimationFrame>(Some(frame.unwrap())));
            }
            if (chunk.kind != ChunkKind::Other) return Err(Error::InvalidData());
            auto skipped = reader.read_extra(chunk);
            if (skipped.is_err()) return Err(skipped.unwrap_err());
        }
        if (previous.is_none()) return Err(Error::InvalidData());
        ended = true;
        return Ok(Option<AnimationFrame> {});
    }
};

auto matches_signature_prefix(slice<u8> bytes) noexcept -> bool {
    using namespace rstd::literals;
    const auto matches = [&](usize offset, slice<u8> tag) {
        if (offset >= bytes.len()) return true;
        const auto count = rstd::min(bytes.len() - offset, tag.len());
        return bytes.subslice(offset, count) == tag.subslice(usize(), count);
    };
    return matches(usize(), "RIFF"_bytes) && matches(usize(8), "WEBP"_bytes);
}

auto matches_signature(slice<u8> bytes) noexcept -> bool {
    return bytes.len() >= riff_header_size && matches_signature_prefix(bytes);
}

auto matches_animation_signature(slice<u8> bytes) noexcept -> bool {
    return bytes.len() >= usize(21) && matches_signature(bytes) &&
           chunk_kind(le32(bytes, riff_header_size)) == ChunkKind::Extended &&
           animation_flag(bytes[usize(20)]);
}

AnimationDecoder::AnimationDecoder(Storage state) noexcept: state_(Some(rstd::move(state))) {
}

AnimationDecoder::AnimationDecoder(AnimationDecoder&& other) noexcept: state_(other.state_.take()) {
}

auto AnimationDecoder::operator=(AnimationDecoder&& other) noexcept -> AnimationDecoder& {
    if (this != &other) state_ = other.state_.take();
    return *this;
}

AnimationDecoder::~AnimationDecoder() = default;

auto AnimationDecoder::open(ReadBox      input,
                            DecodeLimits limits,
                            usize        max_working_bytes,
                            Allocator    working) -> WebpResult<AnimationDecoder> {
    return open_with_prefix(rstd::move(input), {}, limits, max_working_bytes, rstd::move(working));
}

auto AnimationDecoder::open_with_prefix(ReadBox      input,
                                        slice<u8>    prefix,
                                        DecodeLimits limits,
                                        usize        max_working_bytes,
                                        Allocator    working) -> WebpResult<AnimationDecoder> {
    auto opened = open_riff(rstd::move(input), prefix, limits);
    if (opened.is_err()) return Err(opened.unwrap_err());
    auto reader = opened.unwrap();
    auto first  = reader.next_chunk();
    if (first.is_err()) return Err(first.unwrap_err());
    const auto chunk = first.unwrap();
    if (chunk.kind == ChunkKind::Vp8 || chunk.kind == ChunkKind::Vp8l)
        return Err(Error::NotAnimated());
    if (chunk.kind != ChunkKind::Extended) return Err(Error::InvalidData());
    auto extended = read_extended_header(reader, chunk);
    if (extended.is_err()) return Err(extended.unwrap_err());
    const auto features = extended.unwrap();
    if (! features.animated) return Err(Error::NotAnimated());
    const auto header = features.canvas;
    auto       size   = check_raster_size(header, limits.max_output_bytes);
    if (size.is_err()) return Err(size.unwrap_err());
    auto animation = read_animation_info(reader);
    if (animation.is_err()) return Err(animation.unwrap_err());
    auto made = raster(header, max_working_bytes, working.clone());
    if (made.is_err()) return Err(made.unwrap_err());
    auto       canvas  = made.unwrap();
    const auto scratch = max_working_bytes - canvas.bytes().len();
    auto       storage = working.clone();
    auto       state   = Storage::try_make_in(rstd::move(storage),
                                              AnimationDecoderState { rstd::move(reader),
                                                                      header,
                                                                      animation.unwrap(),
                                                                      rstd::move(canvas),
                                                                      limits.max_output_bytes,
                                                                      scratch,
                                                                      rstd::move(working),
                                                                      None() });
    if (state.is_err()) return Err(Error::Allocation());
    return Ok(AnimationDecoder(state.unwrap()));
}

auto AnimationDecoder::info() const noexcept -> Header {
    return state_.is_some() ? (*state_)->header : Header {};
}

auto AnimationDecoder::loop_count() const noexcept -> u32 {
    return state_.is_some() ? (*state_)->animation.loop_count : u32(1);
}

auto AnimationDecoder::background() const noexcept -> licolor::Srgba8 {
    return state_.is_some() ? (*state_)->animation.background
                            : licolor::Srgba8 { u8(), u8(), u8(), u8() };
}

auto AnimationDecoder::next_frame(Allocator output) -> WebpResult<Option<AnimationFrame>> {
    if (state_.is_none()) return Err(Error::InvalidState());
    auto result = (*state_)->next_frame(rstd::move(output));
    if (result.is_err()) state_ = None();
    return result;
}

struct IncrementalDecoderState {
    DecodeLimits         limits;
    WorkingBudget        budget;
    RiffReader           reader;
    Header               header;
    Option<EncodedImage> image;
    ImageRows            rows;
    usize                received {}, retry {};
    u32                  y {};
    bool                 ending {};

    IncrementalDecoderState(DecodeLimits l, usize bytes, Allocator working)
        : limits(rstd::move(l)),
          budget(bytes, rstd::move(working)),
          reader { None(), usize(), limits.metadata } {}

    auto advance(slice<u8> prefix, bool final, mut_ref<u8[]> row) -> WebpResult<IncrementalStep> {
        using Status = IncrementalStep::Status;
        if (prefix.len() < received || (ending && (! final || prefix.len() != received)))
            return Err(Error::InvalidState());
        received = prefix.len();
        ending   = final;
        if (received > limits.max_input_bytes) return Err(Error::LimitExceeded());
        if (received < riff_header_size) return Err(Error::UnexpectedEof());
        reader.prefix = prefix;
        if (reader.total == usize())
            reader.total = rstd_try(
                riff_size(prefix.subslice(usize(), riff_header_size), limits.max_input_bytes));
        if (header.width == u32()) {
            reader.remaining = reader.total - riff_header_size;
            header           = rstd_try(still_header(reader, image));
            rstd_try(check_raster_size(header, limits.max_output_bytes));
            return Ok(IncrementalStep { Status::Metadata, header });
        }
        if (! image) image = Some(rstd_try(locate_image(reader, header, budget, rows.alpha)));
        const auto start = reader.total - reader.remaining;
        if (y == header.height) {
            if (! final || received < reader.total) return Err(Error::UnexpectedEof());
            reader.remaining -= image->size + image->padding;
            rstd_try(finish_riff(reader));
            return Ok(IncrementalStep { Status::Complete, header });
        }
        if (row.len() != usize(header.width.to_primitive()) * usize(4))
            return Err(Error::InvalidState());
        const auto bytes = prefix.subslice(start, rstd::min(received - start, image->size));
        if (! rows.lossy && ! rows.lossless) {
            if (bytes.len() < retry ||
                (image->vp8 && bytes.len() < image->vp8->first_partition_size))
                return Err(Error::UnexpectedEof());
            auto opened = rows.start(bytes, *image, budget);
            if (! opened) {
                // Table construction may require a large prefix. Bound retries on tiny transfers.
                if (! image->vp8)
                    retry =
                        rstd::min(image->size,
                                  bytes.len() + rstd::cmp::max(usize(1), bytes.len() / usize(4)));
                return Err(opened.unwrap_err());
            }
        } else if (rows.lossy)
            rows.lossy->update(bytes);
        else
            rows.lossless->update(bytes);
        rstd_try(rows.read_row(row));
        return Ok(IncrementalStep { Status::Row, header, y++ });
    }
};

IncrementalDecoder::IncrementalDecoder(Storage state) noexcept: state_(Some(rstd::move(state))) {
}
IncrementalDecoder::IncrementalDecoder(IncrementalDecoder&& other) noexcept
    : state_(other.state_.take()) {
}
auto IncrementalDecoder::operator=(IncrementalDecoder&& other) noexcept -> IncrementalDecoder& {
    if (this != &other) state_ = other.state_.take();
    return *this;
}
IncrementalDecoder::~IncrementalDecoder() = default;

auto IncrementalDecoder::make(DecodeLimits limits, usize max_working_bytes, Allocator working)
    -> WebpResult<IncrementalDecoder> {
    auto control = working.clone();
    auto state   = Storage::try_make_in(
        rstd::move(control), rstd::move(limits), max_working_bytes, rstd::move(working));
    if (! state) return Err(Error::Allocation());
    return Ok(IncrementalDecoder(state.unwrap()));
}

auto IncrementalDecoder::reserve_working_bytes(usize bytes) -> WebpResult<empty> {
    if (! state_ || (*state_)->y != u32()) return Err(Error::InvalidState());
    return (*state_)->budget.charge(bytes);
}

auto IncrementalDecoder::advance(slice<u8> prefix, bool final, mut_ref<u8[]> row)
    -> WebpResult<IncrementalStep> {
    if (! state_) return Err(Error::InvalidState());
    auto& state         = **state_;
    auto  result        = state.advance(prefix, final, row);
    state.reader.prefix = {};
    if (state.rows.lossy) state.rows.lossy->update({});
    if (state.rows.lossless) state.rows.lossless->update({});
    if (! result && ! final && result.as_ref().unwrap_err().is_UnexpectedEof())
        return Ok(IncrementalStep { IncrementalStep::Status::NeedInput, (*state_)->header });
    if (! result || result->status == IncrementalStep::Status::Complete) state_ = None();
    return result;
}

struct StreamDecoderState {
    RiffReader           reader;
    Header               header;
    Option<EncodedImage> image;
    Option<AlphaRows>    alpha;
    usize                max_output_bytes;
    WorkingBudget        budget;
    Option<ImageRows>    rows;
    u32                  next {};
    bool                 complete {};
    bool                 failed {};

    StreamDecoderState(RiffReader           reader,
                       Header               header,
                       Option<EncodedImage> image,
                       usize                output_bytes,
                       usize                working_bytes,
                       Allocator            working)
        : reader(rstd::move(reader)),
          header(header),
          image(rstd::move(image)),
          max_output_bytes(output_bytes),
          budget(working_bytes, rstd::move(working)) {}

    auto read_row(mut_ref<u8[]> output) -> WebpResult<empty> {
        if (! rows)
            rows =
                Some(rstd_try(ImageRows::open(reader, header, image.take(), budget, alpha.take())));
        rstd_try(rows->read_row(output));
        ++next;
        return Ok(empty {});
    }

    auto finish() -> WebpResult<empty> {
        while (next < header.height) rstd_try(read_row({}));
        rows = None();
        rstd_try(finish_riff(reader));
        complete = true;
        return Ok(empty {});
    }
};

StreamDecoder::StreamDecoder(Storage state) noexcept: state_(Some(rstd::move(state))) {
}

StreamDecoder::StreamDecoder(StreamDecoder&& other) noexcept: state_(other.state_.take()) {
}

auto StreamDecoder::operator=(StreamDecoder&& other) noexcept -> StreamDecoder& {
    if (this != &other) state_ = other.state_.take();
    return *this;
}

StreamDecoder::~StreamDecoder() = default;

auto StreamDecoder::open(Box<dyn<io::Read>, rstd::alloc::SharedAllocator> input,
                         DecodeLimits                                     limits,
                         usize                                            max_working_bytes,
                         rstd::alloc::SharedAllocator working) -> WebpResult<StreamDecoder> {
    return open_with_prefix(rstd::move(input), {}, limits, max_working_bytes, rstd::move(working));
}

auto StreamDecoder::open_with_prefix(Box<dyn<io::Read>, rstd::alloc::SharedAllocator> input,
                                     slice<u8>                                        prefix,
                                     DecodeLimits                                     limits,
                                     usize                        max_working_bytes,
                                     rstd::alloc::SharedAllocator working)
    -> WebpResult<StreamDecoder> {
    auto opened = open_riff(rstd::move(input), prefix, limits);
    if (opened.is_err()) return Err(opened.unwrap_err());
    auto                 reader = opened.unwrap();
    Option<EncodedImage> image;
    const auto           header  = rstd_try(still_header(reader, image));
    auto                 control = working.clone();
    auto                 state   = Storage::try_make_in(rstd::move(control),
                                                        rstd::move(reader),
                                                        header,
                                                        rstd::move(image),
                                                        limits.max_output_bytes,
                                                        max_working_bytes,
                                                        rstd::move(working));
    if (state.is_err()) return Err(Error::Allocation());
    return Ok(StreamDecoder(state.unwrap()));
}

auto StreamDecoder::info() const& noexcept -> const Header& {
    static constexpr Header empty_header {};
    return state_.is_some() ? (*state_)->header : empty_header;
}

auto StreamDecoder::read_lossy() -> WebpResult<bool> {
    if (! state_ || (*state_)->rows || (*state_)->complete || (*state_)->failed)
        return Err(Error::InvalidState());
    auto& state = **state_;
    if (! state.image) {
        auto image = locate_image(state.reader, state.header, state.budget, state.alpha);
        if (image.is_err()) {
            state.failed = true;
            return Err(image.unwrap_err());
        }
        state.image = Some(image.unwrap());
    }
    return Ok(state.image->vp8.is_some());
}

auto StreamDecoder::reserve_working_bytes(usize bytes) -> WebpResult<empty> {
    if (! state_ || (*state_)->rows || (*state_)->complete || (*state_)->failed)
        return Err(Error::InvalidState());
    return (*state_)->budget.charge(bytes);
}

auto StreamDecoder::read_row(mut_ref<u8[]> output) -> WebpResult<empty> {
    if (! state_) return Err(Error::InvalidState());
    auto& state = **state_;
    if (state.failed || state.next >= state.header.height) return Err(Error::InvalidState());
    if (output.len() != usize(state.header.width.to_primitive()) * usize(4))
        return Err(Error::InvalidData());
    auto read = state.read_row(output);
    if (read.is_err()) state.failed = true;
    return read;
}

auto StreamDecoder::finish() -> WebpResult<empty> {
    if (! state_ || (*state_)->failed) return Err(Error::InvalidState());
    auto& state = **state_;
    if (state.complete) return Ok(empty {});
    auto finished = state.finish();
    if (finished.is_err()) state.failed = true;
    return finished;
}

auto StreamDecoder::decode(rstd::alloc::SharedAllocator output_memory) && -> WebpResult<Image> {
    if (! state_ || (*state_)->rows || (*state_)->complete || (*state_)->failed)
        return Err(Error::InvalidState());
    auto state = state_.take().unwrap();
    auto pixels =
        rstd_try(raster(state->header, state->max_output_bytes, rstd::move(output_memory)));
    auto rows = rstd_try(ImageRows::open(
        state->reader, state->header, state->image.take(), state->budget, state->alpha.take()));
    rstd_try(rows.read_all(pixels.view_mut()));
    rstd_try(finish_riff(state->reader));
    return Ok(Image { state->header, rstd::move(pixels) });
}

auto decode(slice<u8> bytes, DecodeLimits limits, usize max_working_bytes) -> WebpResult<Image> {
    auto input =
        Box<dyn<io::Read>, rstd::alloc::SharedAllocator>::try_make_in({}, io::Cursor(bytes));
    if (input.is_err()) return Err(Error::Allocation());
    auto opened = StreamDecoder::open(input.unwrap(), limits, max_working_bytes);
    if (opened.is_err()) return Err(opened.unwrap_err());
    return opened.unwrap().decode();
}
} // namespace liwebp

#include <rstd/test/gtest.hpp>
import liwebp;

using namespace rstd::prelude;
using namespace rstd::literals;
namespace io = rstd::io;

namespace
{
struct FragmentedInput {
    slice<u8>      bytes;
    mut_ref<usize> position;
    usize          fragment;
    usize          fail_at        = usize::MAX;
    bool           interrupt_once = false;
};
} // namespace

namespace rstd
{
template<>
struct Impl<io::Read, FragmentedInput> : ImplBase<FragmentedInput> {
    auto read(mut_ref<u8[]> output) -> io::Result<usize> {
        auto& input    = this->self();
        auto& position = input.position.get_mut();
        if (input.interrupt_once && position >= usize(3)) {
            input.interrupt_once = false;
            return Err(io::Error::from_kind({ io::ErrorKind::Interrupted }));
        }
        if (position >= input.fail_at)
            return Err(io::Error::from_kind({ io::ErrorKind::BrokenPipe }));
        auto count = rstd::min(output.len(), input.bytes.len() - position);
        count      = rstd::min(count, input.fragment);
        count      = rstd::min(count, input.fail_at - position);
        for (usize i {}; i < count; ++i) output[i] = input.bytes[position + i];
        position += count;
        return Ok(count);
    }
};
} // namespace rstd

namespace
{
// Encoded with Pillow and checked against libwebp 1.6.0 WebPDecodeRGBA.
constexpr auto lossy            = "\x52\x49\x46\x46\x3c\x00\x00\x00\x57\x45\x42\x50\x56\x50\x38\x20"
                                  "\x30\x00\x00\x00\x30\x02\x00\x9d\x01\x2a\x02\x00\x02\x00\x01\x00"
                                  "\x1c\x25\xa0\x02\x74\xba\x01\xf8\x01\xf8\x00\x04\x68\x00\x00\xfe"
                                  "\xf0\x53\x1f\xff\x65\x5f\x09\x91\xff\xb5\x5f\xff\x53\x83\x07\x3e"
                                  "\x7e\x3f\xc0\x00"_bytes;
constexpr auto lossless         = "\x52\x49\x46\x46\x44\x00\x00\x00\x57\x45\x42\x50\x56\x50\x38\x4c"
                                  "\x38\x00\x00\x00\x2f\x02\x40\x00\x10\x2f\x20\x16\x4c\x43\x04\x5d"
                                  "\x89\x4c\x20\x9b\x38\x44\x72\x7f\xb8\x26\x16\x4c\x43\x12\x9d\x41"
                                  "\x8c\x40\xd2\x06\x96\x6c\xd5\x96\xec\xcd\x4e\x5c\xef\x81\x18\x42"
                                  "\x20\x10\xa0\x8c\x15\x4b\x7c\x12\xd1\xff\x58\x0f"_bytes;
constexpr auto alpha            = "\x52\x49\x46\x46\x8e\x00\x00\x00\x57\x45\x42\x50\x56\x50\x38\x58"
                                  "\x0a\x00\x00\x00\x18\x00\x00\x00\x02\x00\x00\x01\x00\x00\x41\x4c"
                                  "\x50\x48\x07\x00\x00\x00\x00\x00\x40\xff\x80\x01\xfe\x00\x56\x50"
                                  "\x38\x20\x3e\x00\x00\x00\xd0\x01\x00\x9d\x01\x2a\x03\x00\x02\x00"
                                  "\x01\x00\x1c\x25\x94\x02\x74\x01\x0e\xfe\x03\x8e\x00\x00\xfe\xea"
                                  "\x5f\xff\x06\x66\xff\xca\xbc\xbf\xff\x8f\xf3\xff\xe1\x81\x7e\x0b"
                                  "\xfd\x8e\xbe\x00\xb1\xbf\xd2\x0b\xad\x99\xae\x04\xc3\x59\x63\x8a"
                                  "\x1d\x60\x00\x00\x45\x58\x49\x46\x1a\x00\x00\x00\x4d\x4d\x00\x2a"
                                  "\x00\x00\x00\x08\x00\x01\x01\x12\x00\x03\x00\x00\x00\x01\x00\x06"
                                  "\x00\x00\x00\x00\x00\x00"_bytes;
constexpr auto compressed_alpha = "\x52\x49\x46\x46\x76\x00\x00\x00\x57\x45\x42\x50\x56\x50\x38\x58"
                                  "\x0a\x00\x00\x00\x10\x00\x00\x00\x07\x00\x00\x07\x00\x00\x41\x4c"
                                  "\x50\x48\x1f\x00\x00\x00\x01\x3f\x20\x16\x4c\x24\x76\xe7\x0f\x1a"
                                  "\x44\x44\xa4\x0e\xc2\x6c\x23\x85\xb1\x8c\x65\x2c\xe7\xff\x3d\x83"
                                  "\x88\xfe\x07\xb6\x0f\x00\x56\x50\x38\x20\x30\x00\x00\x00\x30\x02"
                                  "\x00\x9d\x01\x2a\x08\x00\x08\x00\x01\x00\x1c\x25\xa0\x02\x74\xba"
                                  "\x01\xf8\x01\xf8\x00\x04\x68\x00\x00\xfe\xf0\x53\x1f\xff\x65\x5f"
                                  "\x09\x91\xff\xb5\x5f\xff\x53\x83\x07\x3e\x7e\x3f\xc0\x00"_bytes;
constexpr auto animated         = "\x52\x49\x46\x46\xb6\x00\x00\x00\x57\x45\x42\x50\x56\x50\x38\x58"
                                  "\x0a\x00\x00\x00\x02\x00\x00\x00\x01\x00\x00\x01\x00\x00\x41\x4e"
                                  "\x49\x4d\x06\x00\x00\x00\x00\x00\x00\x00\x00\x00\x41\x4e\x4d\x46"
                                  "\x48\x00\x00\x00\x00\x00\x00\x00\x00\x00\x01\x00\x00\x01\x00\x00"
                                  "\x64\x00\x00\x02\x56\x50\x38\x20\x30\x00\x00\x00\x30\x01\x00\x9d"
                                  "\x01\x2a\x02\x00\x02\x00\x01\x40\x26\x25\xa0\x00\x03\x70\x00\xfe"
                                  "\xef\x51\x2f\xff\xfd\x09\x3f\xff\x82\x4f\xff\xe0\x93\xf8\x4c\xff"
                                  "\xff\xce\xc1\xff\xde\x8f\xfd\x31\xea\x20\x00\x00\x41\x4e\x4d\x46"
                                  "\x3a\x00\x00\x00\x00\x00\x00\x00\x00\x00\x01\x00\x00\x01\x00\x00"
                                  "\x64\x00\x00\x00\x56\x50\x38\x20\x22\x00\x00\x00\x34\x01\x00\x9d"
                                  "\x01\x2a\x02\x00\x02\x00\x00\x00\x26\x25\x94\x00\x03\x70\x00\xfe"
                                  "\xfc\x98\xc7\xf8\x32\xdb\x62\xa3\xe8\x68\xd3\xcc\x80\x00"_bytes;

constexpr auto lossy_row       = "\x20\x6e\xbc\xff\x20\x6e\xbc\xff"_bytes;
constexpr auto lossless_pixels = "\x10\x20\x30\x00\x40\x50\x60\x40\x70\x80\x90\xff"
                                 "\xa0\xb0\xc0\x80\xd0\xe0\xf0\x01\x12\x13\x14\xfe"_bytes;
constexpr auto alpha_pixels    = "\x12\x24\x37\x00\x45\x54\x66\x40\x6f\x78\x85\xff"
                                 "\xa5\xb6\xca\x80\xce\xdd\xef\x01\x0d\x16\x23\xfe"_bytes;
constexpr auto compressed_alpha_row =
    "\x20\x6e\xbc\x14\x20\x6e\xbc\x32\x20\x6e\xbc\x50\x20\x6e\xbc\x6e"
    "\x20\x6e\xbc\x8c\x20\x6e\xbc\xaa\x20\x6e\xbc\xc8\x20\x6e\xbc\xe6"_bytes;

auto stream(FragmentedInput input, usize max_working_bytes = usize(256 * 1024 * 1024))
    -> liwebp::WebpResult<liwebp::StreamDecoder> {
    auto reader = Box<dyn<io::Read>>::make(input);
    return liwebp::StreamDecoder::open(rstd::move(reader), {}, max_working_bytes);
}
} // namespace

TEST(Webp, DetectsRiffWebpSignature) {
    EXPECT_TRUE(liwebp::matches_signature(lossy.subslice(usize(), usize(12))));
    EXPECT_FALSE(liwebp::matches_signature(lossy.subslice(usize(), usize(11))));
    EXPECT_FALSE(liwebp::matches_signature("RIFF\x3c\0\0\0WAVE"_bytes));
}

static void check_incremental(slice<u8> data, bool needs_preview) {
    auto expected = liwebp::decode(data).unwrap();
    auto decoder =
        liwebp::IncrementalDecoder::make({ .max_output_bytes = expected.pixels.stride() }).unwrap();
    using Status = liwebp::IncrementalStep::Status;
    Vec<u8>  row, prefix;
    u32      y {};
    unsigned headers = 0;
    bool     preview = false;
    for (usize n(1); n <= data.len(); ++n) {
        Vec<u8> moved;
        moved.extend_from_slice(data.subslice(usize(), n));
        prefix = rstd::move(moved);
        for (;;) {
            auto result = decoder.advance(prefix.as_slice(), false, row.deref_mut());
            ASSERT_TRUE(result.is_ok());
            if (result->status == Status::NeedInput) break;
            if (result->status == Status::Metadata) {
                EXPECT_EQ(result->header.width, expected.header.width);
                EXPECT_EQ(result->header.height, expected.header.height);
                row.resize_with(usize(result->header.width.to_primitive()) * usize(4), [] {
                    return u8();
                });
                ++headers;
                continue;
            }
            ASSERT_TRUE(result->status == Status::Row);
            EXPECT_EQ(result->y, y);
            EXPECT_EQ(row.as_slice(), expected.pixels.view().row(y).unwrap());
            ++y;
            preview |= n < data.len();
        }
    }
    EXPECT_EQ(headers, 1u);
    EXPECT_EQ(y, expected.header.height);
    if (needs_preview) EXPECT_TRUE(preview);
    EXPECT_TRUE(decoder.advance(data, true).unwrap().status == Status::Complete);
    EXPECT_TRUE(decoder.advance(data, true).unwrap_err().is_InvalidState());
}

TEST(Webp, IncompleteAlphaCannotConsumeFollowingImage) {
    Vec<u8> data;
    data.extend_from_slice(compressed_alpha.subslice(usize(), usize(40)));
    data[usize(4)]  = u8(88);
    data[usize(34)] = u8(2);
    data[usize(39)] = u8();
    auto decoder    = liwebp::IncrementalDecoder::make().unwrap();
    using Status    = liwebp::IncrementalStep::Status;
    EXPECT_TRUE(decoder.advance(data.as_slice(), false).unwrap().status == Status::Metadata);
    array<u8, 32> row {};
    auto          result = decoder.advance(data.as_slice(), false, row.as_mut_slice());
    ASSERT_TRUE(result.is_err());
    EXPECT_TRUE(result.unwrap_err().is_InvalidData());
    data.extend_from_slice(
        compressed_alpha.subslice(usize(70), compressed_alpha.len() - usize(70)));
    EXPECT_TRUE(
        decoder.advance(data.as_slice(), true, row.as_mut_slice()).unwrap_err().is_InvalidState());
}

TEST(Webp, ResumesAcrossMovingPrefixes) {
    check_incremental(lossy, false);
    check_incremental(lossless, false);
    check_incremental(alpha, false);
    check_incremental(compressed_alpha, false);
    auto decoder = liwebp::IncrementalDecoder::make().unwrap();
    EXPECT_TRUE(decoder.advance(lossless.subslice(usize(), usize(11)), false).is_ok());
    EXPECT_TRUE(decoder.advance(lossless.subslice(usize(), usize(10)), false)
                    .unwrap_err()
                    .is_InvalidState());
}

TEST(Webp, StaticVariantsMatchReferenceRgba) {
    struct Case {
        slice<u8> encoded, pixels;
        u32       width, height;
    };
    const Case cases[] {
        { lossy, lossy_row, u32(2), u32(2) },
        { lossless, lossless_pixels, u32(3), u32(2) },
        { alpha, alpha_pixels, u32(3), u32(2) },
        { compressed_alpha, compressed_alpha_row, u32(8), u32(8) },
    };
    for (const auto& test : cases) {
        auto decoded = liwebp::decode(test.encoded);
        ASSERT_TRUE(decoded.is_ok());
        auto image = decoded.unwrap();
        EXPECT_EQ(image.header.width, test.width);
        EXPECT_EQ(image.header.height, test.height);
        EXPECT_TRUE(image.header.pixel_format() == licolor::PixelFormat::Rgba8);
        EXPECT_TRUE(image.pixels.format() == licolor::PixelFormat::Rgba8);
        const auto row_bytes = usize(test.width.to_primitive()) * usize(4);
        auto       decoder =
            liwebp::StreamDecoder::open(io::Cursor(test.encoded), { .max_output_bytes = row_bytes })
                .unwrap();
        array<u8, 32> row {};
        for (u32 y {}; y < test.height; ++y) {
            const auto offset   = usize(y.to_primitive()) * row_bytes;
            const auto expected = test.pixels.len() == row_bytes
                                      ? test.pixels
                                      : test.pixels.subslice(offset, row_bytes);
            EXPECT_EQ(image.pixels.bytes().subslice(offset, row_bytes), expected);
            ASSERT_TRUE(decoder.read_row(row.as_mut_slice().subslice(usize(), row_bytes)).is_ok());
            EXPECT_EQ(row.as_slice().subslice(usize(), row_bytes), expected);
        }
        EXPECT_TRUE(decoder.finish().is_ok());
    }
}

TEST(Webp, FinishesPartialReadOnceAndStopsAtRiffBoundary) {
    Vec<u8> bytes;
    bytes.extend_from_slice(alpha);
    bytes.extend_from_slice("next"_bytes);
    usize position {};
    auto  decoder =
        stream({ bytes.as_slice(), mut_ref<usize>::from_ref(position), usize(1) }).unwrap();
    array<u8, 12> row {};
    EXPECT_TRUE(decoder.read_row({}).unwrap_err().is_InvalidData());
    ASSERT_TRUE(decoder.read_row(row.as_mut_slice()).is_ok());
    EXPECT_TRUE(decoder.reserve_working_bytes(usize()).unwrap_err().is_InvalidState());
    EXPECT_TRUE(rstd::move(decoder).decode().unwrap_err().is_InvalidState());
    EXPECT_LT(position, alpha.len());
    ASSERT_TRUE(decoder.finish().is_ok());
    EXPECT_EQ(position, alpha.len());
    EXPECT_TRUE(decoder.finish().is_ok());
    EXPECT_TRUE(decoder.read_row(row.as_mut_slice()).unwrap_err().is_InvalidState());

    auto truncated =
        liwebp::StreamDecoder::open(io::Cursor(alpha.subslice(usize(), alpha.len() - usize(1))))
            .unwrap();
    ASSERT_TRUE(truncated.read_row(row.as_mut_slice()).is_ok());
    EXPECT_TRUE(truncated.finish().unwrap_err().is_UnexpectedEof());
    EXPECT_TRUE(truncated.finish().unwrap_err().is_InvalidState());
}

TEST(Webp, ReservesWorkingBytesBeforeReadingRows) {
    auto decoder = liwebp::StreamDecoder::open(io::Cursor(lossless), {}, usize(8192)).unwrap();
    EXPECT_TRUE(decoder.reserve_working_bytes(usize(8193)).unwrap_err().is_LimitExceeded());
    ASSERT_TRUE(decoder.reserve_working_bytes(usize(8191)).is_ok());
    array<u8, 12> row {};
    EXPECT_TRUE(decoder.read_row(row.as_mut_slice()).unwrap_err().is_LimitExceeded());
    EXPECT_TRUE(decoder.read_row(row.as_mut_slice()).unwrap_err().is_InvalidState());
}

TEST(Webp, ResumesAfterShortAndInterruptedProbeAndStopsAtRiffEnd) {
    Vec<u8> source;
    source.extend_from_slice(alpha);
    source.extend_from_slice("next image"_bytes);
    usize position {};
    auto  opened = stream(
        { source.as_slice(), mut_ref<usize>::from_ref(position), usize(1), usize::MAX, true });
    ASSERT_TRUE(opened.is_ok());
    EXPECT_LT(position, alpha.len());
    auto reader = opened.unwrap();
    EXPECT_EQ(reader.info().width, u32(3));
    EXPECT_EQ(reader.info().height, u32(2));
    auto decoded = rstd::move(reader).decode();
    ASSERT_TRUE(decoded.is_ok());
    auto image = decoded.unwrap();
    EXPECT_EQ(image.pixels.bytes(), alpha_pixels);
    EXPECT_EQ(position, alpha.len());
}

TEST(Webp, LosslessSelectsEntropyGroupsByLocation) {
    constexpr auto encoded = "\x52\x49\x46\x46\x22\x00\x00\x00\x57\x45\x42\x50\x56\x50\x38\x4c"
                             "\x16\x00\x00\x00\x2f\x07\xc0\x00\x10\x84\x09\x88\xe8\x7f\xd8\x8f"
                             "\x4e\xd7\xa8\xe1\x51\xc0\x7a\xf4\x25\x02"_bytes;
    constexpr auto row     = "\xd3\x1f\x46\xe1\xd3\x1f\x46\xe1\xd3\x1f\x46\xe1\xd3\x1f\x46\xe1"
                             "\x1e\x80\x2f\x00\x1e\x80\x2f\x00\x1e\x80\x2f\x00\x1e\x80\x2f\x00"_bytes;
    auto           decoded = liwebp::decode(encoded);
    ASSERT_TRUE(decoded.is_ok());
    auto output = decoded.unwrap();
    EXPECT_EQ(output.header.height, u32(4));
    for (usize y {}; y < usize(4); ++y)
        EXPECT_EQ(output.pixels.bytes().subslice(y * row.len(), row.len()), row);
}

TEST(Webp, LosslessCombinesOverlapCopyAndColorCache) {
    constexpr auto encoded  = "\x52\x49\x46\x46\x3e\x00\x00\x00\x57\x45\x42\x50\x56\x50\x38\x4c"
                              "\x32\x00\x00\x00\x2f\x04\x00\x00\x10\x06\x01\x44\x02\x00\x00\x00"
                              "\x00\x00\x00\x00\x00\x00\x00\x40\x00\x00\x00\x00\x00\x00\x00\x00"
                              "\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x80\x01\x00\xc0"
                              "\xca\xd8\x9d\xbe\xa4\x06"_bytes;
    constexpr auto expected = "\x8c\x5a\x3b\x2f\x8c\x5a\x3b\x2f\x8c\x5a\x3b\x2f"
                              "\x8c\x5a\x3b\x2f\x8c\x5a\x3b\x2f"_bytes;
    auto           decoded  = liwebp::decode(encoded);
    ASSERT_TRUE(decoded.is_ok());
    auto output = decoded.unwrap();
    EXPECT_EQ(output.pixels.bytes(), expected);
}

TEST(Webp, DetectsTruncatedTrailingMetadataAndReaderErrors) {
    // The last byte is in EXIF, beyond the complete VP8 payload.
    auto truncated = liwebp::decode(alpha.subslice(usize(), alpha.len() - usize(1)));
    ASSERT_TRUE(truncated.is_err());
    EXPECT_TRUE(truncated.unwrap_err().is_UnexpectedEof());

    usize position {};
    auto  opened = stream({ alpha, mut_ref<usize>::from_ref(position), usize(3), usize(41) });
    ASSERT_TRUE(opened.is_ok());
    auto failure = opened.unwrap().decode();
    ASSERT_TRUE(failure.is_err());
    EXPECT_TRUE(failure.unwrap_err().is_Io());
    EXPECT_EQ(position, usize(41));
}

TEST(Webp, EnforcesInputOutputAndWorkingBudgets) {
    auto input = liwebp::decode(lossless, { .max_input_bytes = lossless.len() - usize(1) });
    ASSERT_TRUE(input.is_err());
    EXPECT_TRUE(input.unwrap_err().is_LimitExceeded());

    auto output = liwebp::decode(lossless, { .max_output_bytes = usize(23) });
    ASSERT_TRUE(output.is_err());
    EXPECT_TRUE(output.unwrap_err().is_LimitExceeded());

    auto scratch = liwebp::decode(lossless, {}, usize(1));
    ASSERT_TRUE(scratch.is_err());
    EXPECT_TRUE(scratch.unwrap_err().is_LimitExceeded());

    // The encoded payload fits by itself, but cannot coexist with the decode tables and history.
    auto concurrent = liwebp::decode(lossless, {}, lossless.len() - usize(25));
    ASSERT_TRUE(concurrent.is_err());
    EXPECT_TRUE(concurrent.unwrap_err().is_LimitExceeded());
}

TEST(Webp, BoundsChunkSizesBeforeReadingPayload) {
    Vec<u8> source;
    source.extend_from_slice(lossless);
    source[usize(16)] = u8(0x3a);
    usize position {};
    auto  opened = stream({ source.as_slice(), mut_ref<usize>::from_ref(position), usize(1) });
    ASSERT_TRUE(opened.is_err());
    EXPECT_TRUE(opened.unwrap_err().is_InvalidData());
    EXPECT_EQ(position, usize(20));
}

TEST(Webp, CanvasHeaderIsRetainedUntilTheImageIsLocated) {
    Vec<u8> source;
    source.extend_from_slice(alpha);
    source[usize(24)] = u8(3);
    usize position {};
    auto  opened = stream({ source.as_slice(), mut_ref<usize>::from_ref(position), usize(8) });
    ASSERT_TRUE(opened.is_ok());
    auto decoder = opened.unwrap();
    EXPECT_EQ(position, usize(30));
    EXPECT_EQ(decoder.info().width, u32(4));
    auto decoded = rstd::move(decoder).decode();
    ASSERT_TRUE(decoded.is_err());
    EXPECT_TRUE(decoded.unwrap_err().is_InvalidData());
}

TEST(Webp, RejectsAnimation) {
    auto decoded = liwebp::decode(animated);
    ASSERT_TRUE(decoded.is_err());
    EXPECT_TRUE(decoded.unwrap_err().is_UnsupportedAnimation());
}

namespace
{
// RGBA animation checked against WebPAnimDecoder.
constexpr auto composited = "\x52\x49\x46\x46\xea\x00\x00\x00\x57\x45\x42\x50\x56\x50\x38\x58"
                            "\x0a\x00\x00\x00\x12\x00\x00\x00\x03\x00\x00\x03\x00\x00\x41\x4e"
                            "\x49\x4d\x06\x00\x00\x00\xf4\x72\x35\x67\x05\x00\x41\x4e\x4d\x46"
                            "\x2a\x00\x00\x00\x00\x00\x00\x00\x00\x00\x03\x00\x00\x03\x00\x00"
                            "\x07\x00\x00\x02\x56\x50\x38\x4c\x11\x00\x00\x00\x2f\x03\xc0\x00"
                            "\x00\x07\x50\x99\x92\x95\xa2\xff\x81\x88\xe8\x7f\x00\x00\x41\x4e"
                            "\x4d\x46\x2a\x00\x00\x00\x01\x00\x00\x00\x00\x00\x01\x00\x00\x01"
                            "\x00\x00\x0b\x00\x00\x01\x56\x50\x38\x4c\x11\x00\x00\x00\x2f\x01"
                            "\x40\x00\x10\x07\x50\xbc\x72\x17\xa5\x80\x81\x88\xe8\x7f\x00\x00"
                            "\x41\x4e\x4d\x46\x28\x00\x00\x00\x00\x00\x00\x01\x00\x00\x01\x00"
                            "\x00\x01\x00\x00\x1d\x00\x00\x02\x56\x50\x38\x4c\x10\x00\x00\x00"
                            "\x2f\x01\x40\x00\x10\x07\xd0\x96\x3e\x54\x2b\x02\x11\xd1\xff\x00"
                            "\x41\x4e\x4d\x46\x2a\x00\x00\x00\x01\x00\x00\x00\x00\x00\x01\x00"
                            "\x00\x01\x00\x00\x00\x00\x00\x00\x56\x50\x38\x4c\x11\x00\x00\x00"
                            "\x2f\x01\x40\x00\x10\x07\x50\xad\xe2\x15\xbe\x86\x81\x88\xe8\x7f"
                            "\x00\x00"_bytes;
} // namespace

TEST(WebpAnimation, CompositesOwnedFramesAndStopsAtRiffBoundary) {
    Vec<u8> source;
    source.extend_from_slice(composited);
    source.extend_from_slice("next image"_bytes);
    usize position {};
    auto  opened = liwebp::AnimationDecoder::open(
        FragmentedInput {
            source.as_slice(), mut_ref<usize>::from_ref(position), usize(1), usize::MAX, true },
        { .max_input_bytes = composited.len() });
    ASSERT_TRUE(opened.is_ok());
    auto decoder = opened.unwrap();
    EXPECT_EQ(position, usize(44));
    EXPECT_EQ(decoder.info().width, u32(4));
    EXPECT_EQ(decoder.info().height, u32(4));
    EXPECT_EQ(decoder.loop_count(), u32(5));
    const auto background = decoder.background();
    EXPECT_EQ(background.r, u8(0x35));
    EXPECT_EQ(background.g, u8(0x72));
    EXPECT_EQ(background.b, u8(0xf4));
    EXPECT_EQ(background.a, u8(0x67));

    auto first = decoder.next_frame().unwrap().unwrap();
    EXPECT_EQ(first.info.delay_ms, u32(7));
    EXPECT_TRUE(first.info.blend == liwebp::Blend::Replace);
    auto second = decoder.next_frame().unwrap().unwrap();
    EXPECT_EQ(second.info.left, u32(2));
    EXPECT_EQ(second.info.width, u32(2));
    EXPECT_EQ(second.info.delay_ms, u32(11));
    EXPECT_TRUE(second.info.blend == liwebp::Blend::Alpha);
    EXPECT_TRUE(second.info.disposal == liwebp::Disposal::Background);
    EXPECT_EQ(second.pixels.bytes().subslice(usize(), usize(16)),
              "\x64\x32\x14\xff\x64\x32\x14\xff\xa0\x55\x1e\xff\xa0\x55\x1e\xff"_bytes);
    auto third = decoder.next_frame().unwrap().unwrap();
    EXPECT_EQ(third.info.top, u32(2));
    EXPECT_EQ(third.info.delay_ms, u32(29));
    EXPECT_EQ(third.pixels.bytes().subslice(usize(), usize(16)),
              "\x64\x32\x14\xff\x64\x32\x14\xff\0\0\0\0\0\0\0\0"_bytes);
    EXPECT_EQ(third.pixels.bytes().subslice(usize(32), usize(4)), "\x0f\x2d\x5a\0"_bytes);
    auto last = decoder.next_frame().unwrap().unwrap();
    EXPECT_EQ(last.info.delay_ms, u32());
    EXPECT_EQ(last.pixels.bytes().subslice(usize(8), usize(4)), "\x77\x59\xef\x86"_bytes);
    EXPECT_EQ(first.pixels.bytes().subslice(usize(8), usize(4)), "\x64\x32\x14\xff"_bytes);
    EXPECT_TRUE(decoder.next_frame().unwrap().is_none());
    EXPECT_TRUE(decoder.next_frame().unwrap().is_none());
    EXPECT_EQ(position, composited.len());
}

TEST(WebpAnimation, EnforcesFrameChunkAndCanvasBounds) {
    Vec<u8> source;
    source.extend_from_slice(composited);
    source.deref_mut()[usize(48)] = u8(40);
    auto decoder = liwebp::AnimationDecoder::open(io::Cursor(source.as_slice())).unwrap();
    auto first   = decoder.next_frame();
    ASSERT_TRUE(first.is_err());
    EXPECT_TRUE(first.unwrap_err().is_InvalidData());
    auto later = decoder.next_frame();
    ASSERT_TRUE(later.is_err());
    EXPECT_TRUE(later.unwrap_err().is_InvalidState());

    source.deref_mut()[usize(48)] = u8(42);
    source.deref_mut()[usize(52)] = u8(1);
    auto outside = liwebp::AnimationDecoder::open(io::Cursor(source.as_slice())).unwrap();
    auto invalid = outside.next_frame();
    ASSERT_TRUE(invalid.is_err());
    EXPECT_TRUE(invalid.unwrap_err().is_InvalidData());
}

TEST(WebpAnimation, EnforcesWorkingAndOutputBudgets) {
    auto too_small =
        liwebp::AnimationDecoder::open(io::Cursor(composited), { .max_output_bytes = usize(63) });
    ASSERT_TRUE(too_small.is_err());
    EXPECT_TRUE(too_small.unwrap_err().is_LimitExceeded());
    auto no_scratch =
        liwebp::AnimationDecoder::open(io::Cursor(composited), {}, usize(64)).unwrap();
    auto frame = no_scratch.next_frame();
    ASSERT_TRUE(frame.is_err());
    EXPECT_TRUE(frame.unwrap_err().is_LimitExceeded());
}

TEST(WebpAnimation, DecodesVp8AndRejectsStillImages) {
    auto decoder = liwebp::AnimationDecoder::open(io::Cursor(animated)).unwrap();
    EXPECT_EQ(decoder.loop_count(), u32());
    for (usize i {}; i < usize(2); ++i) {
        auto frame = decoder.next_frame().unwrap().unwrap();
        EXPECT_EQ(frame.info.delay_ms, u32(100));
        EXPECT_EQ(frame.pixels.bytes().len(), usize(16));
    }
    EXPECT_TRUE(decoder.next_frame().unwrap().is_none());
    auto still = liwebp::AnimationDecoder::open(io::Cursor(lossless));
    ASSERT_TRUE(still.is_err());
    EXPECT_TRUE(still.unwrap_err().is_NotAnimated());
}

TEST(Webp, LosslessPredictorCrossesTilesAndUsesTopRightAtRowEnd) {
    constexpr auto data    = "\x52\x49\x46\x46\x20\x00\x00\x00\x57\x45\x42\x50\x56\x50\x38\x4c"
                             "\x13\x00\x00\x00\x2f\x08\x00\x01\x10\x81\x0f\x2c\x44\xf4\x3f\x54"
                             "\x14\xb9\x40\x35\x2f\x4a\x00\x00"_bytes;
    auto           decoded = liwebp::decode(data);
    ASSERT_TRUE(decoded.is_ok());
    const auto image = decoded.unwrap();
    ASSERT_EQ(image.header.width, u32(9));
    ASSERT_EQ(image.header.height, u32(5));
    const auto pixels = image.pixels.bytes();
    EXPECT_EQ(pixels.subslice(usize((1 * 9 + 3) * 4), usize(8)),
              "\x80\xb0\x64\xef\xc0\x78\x4a\x17"_bytes);
    EXPECT_EQ(pixels.subslice(usize((1 * 9 + 8) * 4), usize(4)), "\xc0\x58\xb2\x77"_bytes);
    EXPECT_EQ(pixels.subslice(usize((4 * 9 + 8) * 4), usize(4)), "\xc0\x78\x4a\x17"_bytes);
}

TEST(Webp, LosslessColorWrapsSignedMultipliersThroughTileTail) {
    constexpr auto data    = "\x52\x49\x46\x46\x24\x00\x00\x00\x57\x45\x42\x50\x56\x50\x38\x4c"
                             "\x18\x00\x00\x00\x2f\x08\x00\x01\x10\x83\xff\x05\xfe\x67\xf0\x7f"
                             "\x80\xfd\x0f\x1c\xc7\x51\xe4\x02\xd5\xbc\x28\x01"_bytes;
    auto           decoded = liwebp::decode(data);
    ASSERT_TRUE(decoded.is_ok());
    const auto image = decoded.unwrap();
    ASSERT_EQ(image.header.width, u32(9));
    ASSERT_EQ(image.header.height, u32(5));
    const auto pixels = image.pixels.bytes();
    EXPECT_EQ(pixels.subslice(usize((1 * 9 + 3) * 4), usize(8)),
              "\x61\xc8\xc5\x28\x20\xc8\x47\x28"_bytes);
    EXPECT_EQ(pixels.subslice(usize((1 * 9 + 8) * 4), usize(4)), "\x61\xc8\xc5\x28"_bytes);
    EXPECT_EQ(pixels.subslice(usize((4 * 9 + 8) * 4), usize(4)), "\x20\xc8\x47\x28"_bytes);
}

TEST(Webp, CollectsTrailingExifWithoutChangingRowOrder) {
    auto  metadata = limediameta::Metadata::collect(26_usize).unwrap();
    usize position {};
    auto  decoder = liwebp::StreamDecoder::open(
                        FragmentedInput { alpha, mut_ref<usize>::from_ref(position), 1_usize },
                        { .metadata = metadata })
                        .unwrap();
    EXPECT_TRUE(metadata.exif().unwrap().is_none());
    auto image = rstd::move(decoder).decode().unwrap();
    EXPECT_EQ(image.pixels.bytes(), alpha_pixels);
    EXPECT_EQ(position, alpha.len());
    auto exif = metadata.exif().unwrap().unwrap();
    EXPECT_EQ(*exif.orientation(), 6_u16);

    auto too_small = limediameta::Metadata::collect(25_usize).unwrap();
    EXPECT_TRUE(liwebp::decode(alpha, { .metadata = too_small }).unwrap_err().is_LimitExceeded());
    EXPECT_TRUE(too_small.exif().unwrap().is_none());
}

TEST(WebpAnimation, CollectsPaddedXmpAndPrefixedExifOnlyAtRiffLevel) {
    using limediameta::PacketKind;
    Vec<u8> bytes;
    bytes.extend_from_slice(animated.subslice(0_usize, 30_usize));
    bytes[20_usize] = 0x0e_u8;
    bytes.extend_from_slice("XMP \x03\0\0\0abc\0"_bytes);
    bytes.extend_from_slice(animated.subslice(30_usize, animated.len() - 30_usize));
    bytes.extend_from_slice("EXIF\x20\0\0\0"
                            "Exif\0\0"_bytes);
    bytes.extend_from_slice(alpha.subslice(alpha.len() - 26_usize, 26_usize));
    bytes.extend_from_slice("XMP \x01\0\0\0Z\0"_bytes);
    const auto length = (bytes.len() - 8_usize).as_cast<u32>().to_le_bytes();
    rstd::slice_::copy_from_slice(bytes.deref_mut().subslice(4_usize, 4_usize), length.as_slice());
    auto metadata = limediameta::Metadata::collect(26_usize).unwrap();
    auto decoder =
        liwebp::AnimationDecoder::open(io::Cursor(bytes.as_slice()), { .metadata = metadata })
            .unwrap();
    EXPECT_EQ(*metadata.bytes(PacketKind::Xmp), "abc"_bytes);
    EXPECT_TRUE(metadata.exif().unwrap().is_none());
    EXPECT_TRUE(decoder.next_frame().unwrap().is_some());
    EXPECT_TRUE(decoder.next_frame().unwrap().is_some());
    EXPECT_TRUE(decoder.next_frame().unwrap().is_none());
    EXPECT_EQ(*metadata.bytes(PacketKind::Xmp), "abc"_bytes);
    auto exif = metadata.exif().unwrap().unwrap();
    EXPECT_EQ(*exif.orientation(), 6_u16);
}

TEST(Webp, FiltersAndUpsamplesAcrossMacroblockRows) {
    // 247x131 VP8. Full YUV planes alone would exceed 48 KiB.
    constexpr auto encoded = "\x52\x49\x46\x46\xa6\x00\x00\x00\x57\x45\x42\x50\x56\x50\x38\x20"
                             "\x9a\x00\x00\x00\x32\x0e\x00\x9d\x01\x2a\xf7\x00\x83\x00\x3f\xfd"
                             "\xfe\xff\x7f\xbf\xbe\xbf\xbf\x90\x27\xf2\x3f\x89\x69\x6e\xde\xef"
                             "\xc0\x26\xd9\x13\xfe\x15\xc2\xdf\xf9\x4f\xb0\xaa\x01\x7b\x3c\xa2"
                             "\x1f\x10\x6e\xb0\x76\xe3\x42\x3b\xe0\x5f\xff\xe8\x92\xe6\x13\x38"
                             "\xfe\xbc\x6f\xa8\xf8\x99\x6e\x2d\x79\x75\x7e\xff\x48\x99\x13\x22"
                             "\x4b\x3d\x10\x98\x3a\x19\x99\x66\x7e\x2f\xf5\x6f\x97\x4d\x57\x06"
                             "\xd7\x43\x1c\xba\xdd\x52\x81\x45\xd1\xbe\x79\x99\x1c\xff\x23\xd4"
                             "\x66\x26\x4b\xd9\x40\xb8\x38\xf3\x58\xd8\x3d\xbb\xb0\x00\x00\xfe"
                             "\xcb\xd6\x26\xe7\xa6\x70\xf2\x5f\x72\x05\x3d\x18\xce\xf8\x2c\x9a"
                             "\xb9\x4e\x88\x67\xba\x59\xb6\xa3\x3e\x86\x0d\x42\x00\x00"_bytes;
    check_incremental(encoded, true);
    auto decoder = liwebp::StreamDecoder::open(io::Cursor(encoded), {}, usize(32 * 1024)).unwrap();
    array<u8, 247 * 4> row {};
    for (unsigned y = 0; y < 131; ++y) {
        ASSERT_TRUE(decoder.read_row(row.as_mut_slice()).is_ok());
        const auto pixel = row.as_slice().subslice(usize(125 * 4), usize(4));
        if (y == 15) EXPECT_EQ(pixel, "\x5a\x7a\x96\xff"_bytes);
        if (y == 16) EXPECT_EQ(pixel, "\x5d\x7d\x99\xff"_bytes);
        if (y == 17) EXPECT_EQ(pixel, "\x5e\x7e\x9a\xff"_bytes);
        if (y == 127) EXPECT_EQ(pixel, "\x72\x92\xb0\xff"_bytes);
        if (y == 130) EXPECT_EQ(pixel, "\x72\x91\xb2\xff"_bytes);
    }
    EXPECT_TRUE(decoder.read_row(row.as_mut_slice()).unwrap_err().is_InvalidState());
    EXPECT_TRUE(decoder.finish().is_ok());
}

TEST(Webp, LosslessCopiesAcrossRowsAtMaximumDistance) {
    // 1024x1284, with overlapping runs of 4096 pixels. At row 1024 a copy
    // reaches back 2^20 - 120 pixels, so its last 120 pixels change color.
    Vec<u8> bytes;
    bytes.extend_from_slice("RIFF\x02\x02\x00\x00WEBPVP8L"
                            "\xf5\x01\x00\x00\x2f\xff\xc3\x40\x01\x10\x08\x24\xef\xaf\x0e\x50"
                            "\x44\xff\x1f\x70\x32\xff\xc5"_bytes);
    for (int i = 0; i < 127; ++i) bytes.extend_from_slice("\x7f\xfe\xe7"_bytes);
    bytes.extend_from_slice("\x7f\xfe\xff\xff\xbf\xff"_bytes);
    for (int i = 0; i < 31; ++i) bytes.extend_from_slice("\xf9\x9f\xff"_bytes);
    bytes.extend_from_slice("\xf9\x1f\x00"_bytes);

    auto decoder =
        liwebp::StreamDecoder::open(io::Cursor(bytes.as_slice()), {}, usize(4608 * 1024)).unwrap();
    array<u8, 4096> row {};
    for (unsigned y = 0; y < 1284; ++y) {
        ASSERT_TRUE(decoder.read_row(row.as_mut_slice()).is_ok());
        const auto green = y < 4 || (y >= 1024 && y < 1028);
        EXPECT_EQ(row[1_usize], u8(green ? 1 : 0));
        if (y == 1027) {
            EXPECT_EQ(row[usize(903 * 4 + 1)], 1_u8);
            EXPECT_EQ(row[usize(904 * 4 + 1)], 0_u8);
        }
    }
    EXPECT_TRUE(decoder.finish().is_ok());
}

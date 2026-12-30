module;
#include <rstd/enum.hpp>
export module liwebp;
export import rstd;
export import licolor;
export import limediameta;

using namespace rstd::prelude;

namespace liwebp
{
struct StreamDecoderState;
struct IncrementalDecoderState;
struct AnimationDecoderState;
} // namespace liwebp

export namespace liwebp
{
class Error {
    RSTD_ENUM(Error,
              (InvalidData),
              (UnexpectedEof),
              (UnsupportedAnimation),
              (LimitExceeded),
              (Allocation),
              (InvalidState),
              (Io, (rstd::io::Error cause;)),
              (NotAnimated))
};

template<typename T>
using WebpResult = Result<T, Error>;

struct Header {
    u32 width {};
    u32 height {};

    auto pixel_format() const noexcept -> licolor::PixelFormat {
        return licolor::PixelFormat::Rgba8;
    }
};

struct Image {
    Header               header;
    licolor::PixelBuffer pixels;
};

struct DecodeLimits {
    usize max_input_bytes { 256 * 1024 * 1024 };
    // Limits complete output rasters. Row decoding writes to caller-provided storage.
    usize                 max_output_bytes { 256 * 1024 * 1024 };
    limediameta::Metadata metadata {};
};

enum class Disposal
{
    Keep,
    Background
};
enum class Blend
{
    Alpha,
    Replace
};

struct FrameInfo {
    u32      left {}, top {}, width {}, height {}, delay_ms {};
    Disposal disposal = Disposal::Keep;
    Blend    blend    = Blend::Alpha;
};

struct AnimationFrame {
    FrameInfo            info;
    licolor::PixelBuffer pixels;
};

auto matches_signature_prefix(slice<u8> bytes) noexcept -> bool;
auto matches_signature(slice<u8> bytes) noexcept -> bool;
// Selects the animation decoder from a prefix. Decoding still validates the container.
auto matches_animation_signature(slice<u8> bytes) noexcept -> bool;

struct IncrementalStep {
    enum class Status
    {
        NeedInput,
        Metadata,
        Row,
        Complete
    };
    Status status;
    Header header {};
    u32    y {};
};

class IncrementalDecoder {
    using Storage = Box<IncrementalDecoderState, rstd::alloc::SharedAllocator>;
    Option<Storage> state_;
    explicit IncrementalDecoder(Storage state) noexcept;

public:
    IncrementalDecoder(IncrementalDecoder&&) noexcept;
    auto operator=(IncrementalDecoder&&) noexcept -> IncrementalDecoder&;
    ~IncrementalDecoder();
    static auto make(DecodeLimits                 limits            = {},
                     usize                        max_working_bytes = usize(256 * 1024 * 1024),
                     rstd::alloc::SharedAllocator working = {}) -> WebpResult<IncrementalDecoder>;
    auto        reserve_working_bytes(usize bytes) -> WebpResult<empty>;
    // Prefixes may move but must retain all preceding bytes. Supply one RGBA row after Metadata.
    auto advance(slice<u8> prefix, bool final, mut_ref<u8[]> row = {})
        -> WebpResult<IncrementalStep>;
};

class StreamDecoder {
    using Storage = Box<StreamDecoderState, rstd::alloc::SharedAllocator>;
    Option<Storage> state_;
    explicit StreamDecoder(Storage state) noexcept;

public:
    template<typename Reader>
        requires rstd::Impled<Reader, rstd::io::Read>
    static auto open(Reader                       input,
                     DecodeLimits                 limits            = {},
                     usize                        max_working_bytes = usize(256 * 1024 * 1024),
                     rstd::alloc::SharedAllocator working = {}) -> WebpResult<StreamDecoder> {
        using ReadBox = Box<dyn<rstd::io::Read>, rstd::alloc::SharedAllocator>;
        auto owned    = ReadBox::try_make_in(working.clone(), rstd::move(input));
        if (owned.is_err()) return Err(Error::Allocation());
        return open(owned.unwrap(), limits, max_working_bytes, rstd::move(working));
    }

    StreamDecoder(const StreamDecoder&)                    = delete;
    auto operator=(const StreamDecoder&) -> StreamDecoder& = delete;
    StreamDecoder(StreamDecoder&& other) noexcept;
    auto operator=(StreamDecoder&& other) noexcept -> StreamDecoder&;
    ~StreamDecoder();

    // Opens one RIFF WebP and reads the features needed to describe its output.
    // The working limit covers temporary heap buffers, separately from the output raster.
    static auto open(Box<dyn<rstd::io::Read>, rstd::alloc::SharedAllocator> input,
                     DecodeLimits                                           limits = {},
                     usize                        max_working_bytes = usize(256 * 1024 * 1024),
                     rstd::alloc::SharedAllocator working = {}) -> WebpResult<StreamDecoder>;
    // Copies up to 12 already-read bytes. The reader starts immediately after the prefix.
    static auto open_with_prefix(Box<dyn<rstd::io::Read>, rstd::alloc::SharedAllocator> input,
                                 slice<u8>                                              prefix,
                                 DecodeLimits                                           limits = {},
                                 usize max_working_bytes              = usize(256 * 1024 * 1024),
                                 rstd::alloc::SharedAllocator working = {})
        -> WebpResult<StreamDecoder>;
    template<typename Reader>
        requires rstd::Impled<Reader, rstd::io::Read>
    static auto open_with_prefix(Reader       input,
                                 slice<u8>    prefix,
                                 DecodeLimits limits                  = {},
                                 usize        max_working_bytes       = usize(256 * 1024 * 1024),
                                 rstd::alloc::SharedAllocator working = {})
        -> WebpResult<StreamDecoder> {
        using ReadBox = Box<dyn<rstd::io::Read>, rstd::alloc::SharedAllocator>;
        auto owned    = ReadBox::try_make_in(working.clone(), rstd::move(input));
        if (owned.is_err()) return Err(Error::Allocation());
        return open_with_prefix(
            owned.unwrap(), prefix, limits, max_working_bytes, rstd::move(working));
    }
    auto info() const& noexcept [[clang::lifetimebound]] -> const Header&;
    auto info() const&& -> const Header& = delete;

    // Read through the VP8/VP8L header, retaining any preceding alpha for decode.
    auto read_lossy() -> WebpResult<bool>;
    // Reserve caller scratch space before the first row or full decode.
    auto reserve_working_bytes(usize bytes) -> WebpResult<empty>;
    // Each call writes one complete straight RGBA8 row.
    auto read_row(mut_ref<u8[]> output) -> WebpResult<empty>;
    // Drain unread rows and validate the remaining RIFF chunks, including metadata.
    auto finish() -> WebpResult<empty>;

    // On success, consumes the declared RIFF container and returns straight RGBA8.
    auto decode(rstd::alloc::SharedAllocator output = {}) && -> WebpResult<Image>;
};

class AnimationDecoder {
    using Storage = Box<AnimationDecoderState, rstd::alloc::SharedAllocator>;
    Option<Storage> state_;
    explicit AnimationDecoder(Storage state) noexcept;

public:
    AnimationDecoder(AnimationDecoder&& other) noexcept;
    auto operator=(AnimationDecoder&& other) noexcept -> AnimationDecoder&;
    ~AnimationDecoder();

    // The working limit includes the compositing canvas. The output limit applies to each frame.
    static auto open(Box<dyn<rstd::io::Read>, rstd::alloc::SharedAllocator> input,
                     DecodeLimits                                           limits = {},
                     usize                        max_working_bytes = usize(256 * 1024 * 1024),
                     rstd::alloc::SharedAllocator working = {}) -> WebpResult<AnimationDecoder>;
    static auto open_with_prefix(Box<dyn<rstd::io::Read>, rstd::alloc::SharedAllocator> input,
                                 slice<u8>                                              prefix,
                                 DecodeLimits                                           limits = {},
                                 usize max_working_bytes              = usize(256 * 1024 * 1024),
                                 rstd::alloc::SharedAllocator working = {})
        -> WebpResult<AnimationDecoder>;

    template<typename Reader>
        requires rstd::Impled<Reader, rstd::io::Read>
    static auto open(Reader                       input,
                     DecodeLimits                 limits            = {},
                     usize                        max_working_bytes = usize(256 * 1024 * 1024),
                     rstd::alloc::SharedAllocator working = {}) -> WebpResult<AnimationDecoder> {
        using ReadBox = Box<dyn<rstd::io::Read>, rstd::alloc::SharedAllocator>;
        auto owned    = ReadBox::try_make_in(working.clone(), rstd::move(input));
        if (owned.is_err()) return Err(Error::Allocation());
        return open(owned.unwrap(), limits, max_working_bytes, rstd::move(working));
    }

    auto info() const noexcept -> Header;
    // Total plays, including the first. Zero means infinite.
    auto loop_count() const noexcept -> u32;
    // The ANIM color is metadata. Compositing clears to transparent black as libwebp does.
    auto background() const noexcept -> licolor::Srgba8;
    // Returns an owned canvas, or None at the RIFF boundary. An error ends decoding.
    auto next_frame(rstd::alloc::SharedAllocator output = {}) -> WebpResult<Option<AnimationFrame>>;
};

auto decode(slice<u8>    bytes,
            DecodeLimits limits            = {},
            usize        max_working_bytes = usize(256 * 1024 * 1024)) -> WebpResult<Image>;
} // namespace liwebp

export namespace rstd
{
template<>
struct Impl<fmt::Display, liwebp::Error> : ImplBase<liwebp::Error> {
    auto fmt(fmt::Formatter& f) const -> bool {
        using namespace rstd::literals;
        auto write = [&](ref<str> label) {
            return f.write_fmt(fmt::Arguments::make("WebP error: {}", label));
        };
        RSTD_MATCH(this->self()) {
            RSTD_CASE(InvalidData) {
                return write("invalid data"_str);
            }
            RSTD_CASE(UnexpectedEof) {
                return write("unexpected end of input"_str);
            }
            RSTD_CASE(UnsupportedAnimation) {
                return write("animation is unsupported"_str);
            }
            RSTD_CASE(LimitExceeded) {
                return write("resource limit exceeded"_str);
            }
            RSTD_CASE(Allocation) {
                return write("allocation failed"_str);
            }
            RSTD_CASE(InvalidState) {
                return write("invalid decoder state"_str);
            }
            RSTD_CASE(Io, cause) {
                return write("I/O failed"_str) && f.write_fmt(fmt::Arguments::make(": {}", cause));
            }
            RSTD_CASE(NotAnimated) {
                return write("image has no animation"_str);
            }
        }
        return false;
    }
};
template<>
struct Impl<fmt::Debug, liwebp::Error> : Impl<fmt::Display, liwebp::Error> {};
template<>
struct Impl<error::Error, liwebp::Error> : ImplBase<liwebp::Error> {
    auto source() const noexcept -> Option<error::ErrorRef> {
        RSTD_MATCH(this->self()) {
            RSTD_CASE(Io, cause) {
                return Some(dyn<error::Error>::from_ref(cause));
            }
        default: return None();
        }
    }
};
} // namespace rstd

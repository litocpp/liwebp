#include "libwebp.hpp"
#include <rstd/macro.hpp>

import liwebp;
import rstd.bench;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace rstd::bench;

namespace
{
auto error_message(const liwebp::Error& error) -> String {
    return rstd::format("{}", error);
}

auto rgba_bytes(liwebp::Header header) -> usize {
    return usize(header.width.to_primitive()) * usize(header.height.to_primitive()) * usize(4);
}

auto webp_features(slice<u8> input) -> Result<WebPBitstreamFeatures, String> {
    WebPBitstreamFeatures features {};
    [[unsafe]] {
        const auto status = WebPGetFeatures(reinterpret_cast<const uint8_t*>(input.as_raw_ptr()),
                                            input.len().to_primitive(),
                                            &features);
        if (status != VP8_STATUS_OK) return Err("libwebp could not read image features"_Str);
    }
    return Ok(features);
}

class LibwebpImage {
    uint8_t* pixels_ {};
    int      width_ {}, height_ {};

public:
    explicit LibwebpImage(slice<u8> input) {
        [[unsafe]] {
            pixels_ = WebPDecodeRGBA(reinterpret_cast<const uint8_t*>(input.as_raw_ptr()),
                                     input.len().to_primitive(),
                                     &width_,
                                     &height_);
        }
    }
    LibwebpImage(const LibwebpImage&)                    = delete;
    auto operator=(const LibwebpImage&) -> LibwebpImage& = delete;
    ~LibwebpImage() {
        [[unsafe]] { WebPFree(pixels_); }
    }

    auto pixels(liwebp::Header header) const -> Result<slice<u8>, String> {
        if (! pixels_) return Err("libwebp image decoding failed"_Str);
        if (width_ <= 0 || height_ <= 0 || u32(width_) != header.width ||
            u32(height_) != header.height)
            return Err("decoders reported different image dimensions"_Str);
        [[unsafe]] {
            return Ok(slice<u8>::from_raw_parts(reinterpret_cast<const rstd::byte*>(pixels_),
                                                rgba_bytes(header)));
        }
    }
};

struct LibwebpFrame {
    slice<u8> pixels;
    u64       end_ms;
};

class LibwebpAnimation {
    WebPAnimDecoder* decoder_ {};

public:
    explicit LibwebpAnimation(slice<u8> input) {
        [[unsafe]] {
            const WebPData data { reinterpret_cast<const uint8_t*>(input.as_raw_ptr()),
                                  input.len().to_primitive() };
            decoder_ = WebPAnimDecoderNew(&data, nullptr);
        }
    }
    LibwebpAnimation(const LibwebpAnimation&)                    = delete;
    auto operator=(const LibwebpAnimation&) -> LibwebpAnimation& = delete;
    ~LibwebpAnimation() {
        [[unsafe]] { WebPAnimDecoderDelete(decoder_); }
    }

    auto info() const -> Result<WebPAnimInfo, String> {
        WebPAnimInfo info {};
        [[unsafe]] {
            if (! WebPAnimDecoderGetInfo(decoder_, &info))
                return Err("libwebp animation initialization failed"_Str);
        }
        return Ok(info);
    }

    auto next(usize size) -> Result<Option<LibwebpFrame>, String> {
        [[unsafe]] {
            if (! WebPAnimDecoderHasMoreFrames(decoder_)) return Ok(None());
            uint8_t* pixels {};
            int      end_ms {};
            if (! WebPAnimDecoderGetNext(decoder_, &pixels, &end_ms) || end_ms < 0)
                return Err("libwebp animation frame decoding failed"_Str);
            return Ok(Some(LibwebpFrame {
                slice<u8>::from_raw_parts(reinterpret_cast<const rstd::byte*>(pixels), size),
                u64(end_ms) }));
        }
    }
};

auto matches_rgba(const licolor::PixelBuffer& pixels, slice<u8> expected) -> bool {
    return pixels.format() == licolor::PixelFormat::Rgba8 && pixels.bytes() == expected;
}

auto add_case(Suite&         suite,
              ref<str>       operation,
              ref<str>       implementation,
              liwebp::Header header,
              u64            frames,
              auto           run) -> Result<empty, String> {
    const auto pixels =
        u64(header.width.to_primitive()) * u64(header.height.to_primitive()) * frames;
    const bool     animated = operation == "animation"_str;
    CaseDescriptor descriptor { .id             = rstd::format("{}/{}", operation, implementation),
                                .suite          = "webp"_Str,
                                .revision       = "1"_Str,
                                .implementation = String::make(implementation) };
    return suite.add_function(rstd::move(descriptor), [=](Bench& bench, ref<str> name) {
        RunConfig config { .unit                = animated ? "animation"_Str : "image"_Str,
                           .bytes_per_iteration = pixels * u64(4) };
        config.quantities.push({ "pixels"_Str, WorkUnit::Count, pixels });
        if (animated) config.quantities.push({ "frames"_Str, WorkUnit::Count, frames });
        return complete_measurement(bench.run_fallible(name, run, rstd::move(config)),
                                    Ok(empty {}));
    });
}

auto add_still(Suite& suite, ref<str> name, slice<u8> input, const WebPBitstreamFeatures& features)
    -> Result<empty, String> {
    auto               local  = rstd_try(liwebp::decode(input).map_err(error_message));
    const auto         header = local.header;
    const LibwebpImage reference(input);
    if (! matches_rgba(local.pixels, rstd_try(reference.pixels(header))))
        return Err("decoders produced different RGBA pixels"_Str);
    const auto format = features.format == 2 ? "VP8L"_str : "VP8"_str;
    rstd::io::println("{} ({}×{}, {}{}, {} input bytes)",
                      name,
                      header.width,
                      header.height,
                      format,
                      features.has_alpha ? " + alpha"_str : ""_str,
                      input.len());
    rstd_try(
        add_case(suite, "decode"_str, "liwebp"_str, header, u64(1), [=]() -> Result<empty, String> {
            auto image = rstd_try(liwebp::decode(input).map_err(error_message));
            rstd::hint::black_box(image.pixels.bytes());
            return Ok(empty {});
        }));
    return add_case(
        suite, "decode"_str, "libwebp"_str, header, u64(1), [=]() -> Result<empty, String> {
            const LibwebpImage image(input);
            rstd::hint::black_box(rstd_try(image.pixels(header)));
            return Ok(empty {});
        });
}

auto add_animation(Suite& suite, ref<str> name, slice<u8> input) -> Result<empty, String> {
    auto local =
        rstd_try(liwebp::AnimationDecoder::open(rstd::io::Cursor(input)).map_err(error_message));
    const auto       header = local.info();
    LibwebpAnimation reference(input);
    const auto       info = rstd_try(reference.info());
    if (header.width != u32(info.canvas_width) || header.height != u32(info.canvas_height) ||
        local.loop_count() != u32(info.loop_count))
        return Err("decoders reported different animation canvas or loop count"_Str);

    const auto size = rgba_bytes(header);
    u64        frames {}, end_ms {};
    while (auto frame = rstd_try(local.next_frame().map_err(error_message))) {
        auto expected = rstd_try(reference.next(size));
        end_ms += u64(frame->info.delay_ms.to_primitive());
        ++frames;
        if (expected.is_none() || expected->end_ms != end_ms)
            return Err(rstd::format("decoders reported different timing at frame {}", frames));
        if (! matches_rgba(frame->pixels, expected->pixels))
            return Err(rstd::format("decoders produced different RGBA pixels at frame {}", frames));
    }
    if (frames == u64() || frames != u64(info.frame_count) ||
        rstd_try(reference.next(size)).is_some())
        return Err("decoders reported different animation frame counts"_Str);

    rstd::io::println("{} ({}×{}, {} animation frames, {} input bytes)",
                      name,
                      header.width,
                      header.height,
                      frames,
                      input.len());
    rstd_try(add_case(
        suite, "animation"_str, "liwebp"_str, header, frames, [input]() -> Result<empty, String> {
            auto decoder = rstd_try(
                liwebp::AnimationDecoder::open(rstd::io::Cursor(input)).map_err(error_message));
            while (auto frame = rstd_try(decoder.next_frame().map_err(error_message)))
                rstd::hint::black_box(frame->pixels.bytes());
            return Ok(empty {});
        }));
    return add_case(suite,
                    "animation"_str,
                    "libwebp"_str,
                    header,
                    frames,
                    [input, size]() -> Result<empty, String> {
                        LibwebpAnimation decoder(input);
                        rstd_try(decoder.info());
                        while (auto frame = rstd_try(decoder.next(size))) {
                            const auto owned =
                                Vec<u8>::copy_from_bytes(rstd::as_bytes(frame->pixels));
                            rstd::hint::black_box(owned.as_slice());
                        }
                        return Ok(empty {});
                    });
}

auto bench_file(Runner& runner, ref<str> name) -> Result<bool, String> {
    const auto path     = rstd::path::PathBuf::from(name);
    const auto input    = rstd_try(rstd::fs::read(path.as_path()).map_err([](const auto& error) {
        return rstd::format("{}", error);
    }));
    const auto features = rstd_try(webp_features(input.as_slice()));
    Suite      suite;
    if (features.has_animation) {
        rstd_try(add_animation(suite, name, input.as_slice()));
    } else {
        rstd_try(add_still(suite, name, input.as_slice(), features));
    }
    ConsoleRenderer renderer;
    for (usize i {}; i < suite.len(); ++i) renderer.include(suite.descriptor(i).id.as_str());
    auto            output = rstd::io::stdout();
    ConsoleReporter reporter { output, rstd::move(renderer) };
    return Ok(rstd_try(runner.run(suite, reporter)).passed());
}
} // namespace

auto main(int argc, const char* const* argv) -> int {
    [[unsafe]] { rstd::env::args_init(argc, argv); }
    RunnerOptions options;
    options.sampling.warmup_iterations = u64(1);
    Vec<String> paths;
    auto        args = rstd::env::args();
    args.next();
    while (auto arg = args.next()) {
        if (*arg == "--help"_str) {
            rstd::io::println(
                "Usage: liwebp-bench [--case=OPERATION/CODEC] [--iterations=N] WEBP...\n"
                "Use decode or animation and liwebp or libwebp to select a case for perf.\n"
                "Animation timing includes an owned RGBA canvas for each frame.\n"
                "Local inputs can go in benches/data/.");
            return 0;
        }
        if (auto id = arg->as_str().strip_prefix("--case="_str)) {
            options.id = Some(String::make(*id));
        } else if (auto count = arg->as_str().strip_prefix("--iterations="_str)) {
            auto iterations = rstd::from_str<u64>(*count);
            if (iterations.is_err() || *iterations == u64()) {
                rstd::io::eprintln("--iterations requires a positive integer");
                return 2;
            }
            options.sampling.epochs                 = usize(1);
            options.sampling.exact_epoch_iterations = Some(iterations.unwrap());
        } else {
            paths.push(arg.unwrap());
        }
    }
    if (paths.is_empty()) {
        rstd::io::eprintln("Pass at least one WEBP file. See --help.");
        return 2;
    }
    Runner runner(rstd::move(options));
    bool   passed = true;
    for (const auto& path : paths) {
        auto result = bench_file(runner, path.as_str());
        if (result.is_err()) {
            rstd::io::eprintln("{}: {}", path, result.unwrap_err());
            passed = false;
        } else {
            passed &= *result;
        }
    }
    return passed ? 0 : 1;
}

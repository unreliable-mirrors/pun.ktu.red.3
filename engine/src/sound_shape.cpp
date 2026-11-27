#include <pun/engine/sound_shape.hpp>

#include <algorithm>
#include <cmath>
#include <span>
#include <vector>

namespace pun::engine {

namespace {

// resample()'s output length: every n with n x step < frames.
std::int64_t resampled_frames(std::int64_t frames, double step) noexcept
{
    const auto end = static_cast<double>(frames);
    auto count = static_cast<std::int64_t>(std::ceil(end / step));
    while (count > 0 && static_cast<double>(count - 1) * step >= end) {
        --count;
    }
    while (static_cast<double>(count) * step < end) {
        ++count;
    }
    return count;
}

bool positive(double v) noexcept
{
    return v > 0.0 && std::isfinite(v);
}

} // namespace

ShapeReadout read_shape(const Sample& source, const SoundShape& shape) noexcept
{
    const std::int64_t frames = source.frames();
    ShapeReadout r;
    r.start = std::clamp<std::int64_t>(shape.start, 0, frames - 1);
    r.end = shape.end < 0 ? frames : std::clamp<std::int64_t>(shape.end, r.start + 1, frames);

    const double tempo = positive(shape.tempo_bpm) ? shape.tempo_bpm : 120.0;
    const double beats = shape.beats_per_bar > 0 ? static_cast<double>(shape.beats_per_bar) : 4.0;
    const double bar_seconds = 60.0 * beats / tempo;
    const double length = static_cast<double>(r.end - r.start) / source.sample_rate();

    double speed = 1.0;
    switch (shape.mode) {
    case TimeMode::speed:
        speed = shape.speed;
        break;
    case TimeMode::bars:
        speed = positive(shape.bars) ? length / (shape.bars * bar_seconds) : 1.0;
        break;
    case TimeMode::seconds:
        speed = positive(shape.seconds) ? length / shape.seconds : 1.0;
        break;
    }
    if (!positive(speed) || std::abs(speed - 1.0) < 1e-9) {
        speed = 1.0;
    }
    r.speed = std::clamp(speed, SoundShape::min_speed, SoundShape::max_speed);
    r.frames = resampled_frames(r.end - r.start, r.speed);
    r.seconds = length / r.speed;
    r.bars = r.seconds / bar_seconds;
    r.semitones = 12.0 * std::log2(r.speed);
    r.as_is = r.start == 0 && r.end == frames && r.speed == 1.0;
    if (shape.mode == TimeMode::bars && shape.keep_pitch && r.speed != 1.0) {
        r.stretch = true; // issue #188: the pitch stays
        r.semitones = 0.0;
    }
    return r;
}

ShapeReadout ShapeReadout::tape() const noexcept
{
    ShapeReadout r = *this;
    if (r.stretch) {
        r.stretch = false;
        r.semitones = 12.0 * std::log2(r.speed);
    }
    return r;
}

SoundShape in_time_mode(const Sample& source, SoundShape shape, TimeMode mode) noexcept
{
    const ShapeReadout r = read_shape(source, shape);
    shape.mode = mode;
    switch (mode) {
    case TimeMode::speed: shape.speed = r.speed; break;
    case TimeMode::bars: shape.bars = r.bars; break;
    case TimeMode::seconds: shape.seconds = r.seconds; break;
    }
    return shape;
}

std::shared_ptr<const Sample> render_shape(const Sample& source, const ShapeReadout& shape, const SincTable& table)
{
    const auto length = static_cast<std::size_t>(shape.end - shape.start);
    std::vector<float> rendered[Sample::max_channels];
    std::span<const float> channels[Sample::max_channels];
    for (std::uint32_t c = 0; c < source.channel_count(); ++c) {
        rendered[c] = resample(std::span<const float>(source.channel(c) + shape.start, length), shape.speed, table);
        channels[c] = rendered[c];
    }
    return std::make_shared<const Sample>(source.sample_rate(),
                                          std::span<const std::span<const float>>(channels, source.channel_count()));
}

} // namespace pun::engine

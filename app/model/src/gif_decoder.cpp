// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/gif_decoder.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace pun::ui::gif {

std::string error_message(Error error)
{
    switch (error) {
    case Error::none: return {};
    case Error::too_big: return "GIF TOO BIG \xc2\xb7 16 MB MAX";
    case Error::not_gif: return "NOT A GIF";
    case Error::broken: return "GIF IS BROKEN";
    }
    return {};
}

Size fit_size(int w, int h, int side) noexcept
{
    if (w <= 0 || h <= 0) {
        return {1, 1};
    }
    if (w <= side && h <= side) {
        return {w, h};
    }
    const double scale = std::min(static_cast<double>(side) / w, static_cast<double>(side) / h);
    return {std::clamp(static_cast<int>(std::lround(w * scale)), 1, side),
            std::clamp(static_cast<int>(std::lround(h * scale)), 1, side)};
}

std::vector<std::size_t> sample_frames(std::size_t total, std::size_t keep)
{
    std::vector<std::size_t> out;
    if (total == 0 || keep == 0) {
        return out;
    }
    const std::size_t n = std::min(total, keep);
    out.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        out.push_back(i * total / n);
    }
    return out;
}

std::vector<std::uint8_t> downscale(const std::vector<std::uint8_t>& image, int w, int h, Size to)
{
    if (to.w == w && to.h == h) {
        return image;
    }
    std::vector<std::uint8_t> out(static_cast<std::size_t>(to.w) * static_cast<std::size_t>(to.h));
    std::vector<int> x0(static_cast<std::size_t>(to.w) + 1);
    for (int x = 0; x <= to.w; ++x) {
        x0[static_cast<std::size_t>(x)] = static_cast<int>(static_cast<long long>(x) * w / to.w);
    }
    for (int y = 0; y < to.h; ++y) {
        const int sy0 = static_cast<int>(static_cast<long long>(y) * h / to.h);
        const int sy1 = std::max(sy0 + 1, static_cast<int>(static_cast<long long>(y + 1) * h / to.h));
        for (int x = 0; x < to.w; ++x) {
            const int sx0 = x0[static_cast<std::size_t>(x)];
            const int sx1 = std::max(sx0 + 1, x0[static_cast<std::size_t>(x) + 1]);
            std::uint32_t sum = 0;
            for (int sy = sy0; sy < sy1 && sy < h; ++sy) {
                const auto* row = image.data() + static_cast<std::size_t>(sy) * static_cast<std::size_t>(w);
                for (int sx = sx0; sx < sx1 && sx < w; ++sx) {
                    sum += row[sx];
                }
            }
            const auto n = static_cast<std::uint32_t>((std::min(sy1, h) - sy0) * (std::min(sx1, w) - sx0));
            out[static_cast<std::size_t>(y) * static_cast<std::size_t>(to.w) + static_cast<std::size_t>(x)] =
                static_cast<std::uint8_t>(n > 0 ? (sum + n / 2) / n : 0);
        }
    }
    return out;
}

bool is_flash(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b) noexcept
{
    if (a.size() != b.size() || a.empty()) {
        return false;
    }
    std::size_t changed = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::abs(static_cast<int>(a[i]) - static_cast<int>(b[i])) > flash_delta) {
            ++changed;
        }
    }
    return static_cast<double>(changed) > flash_area * static_cast<double>(a.size());
}

namespace {

// A byte reader that reports running off the end instead of reading past it.
struct Reader {
    std::span<const std::uint8_t> data;
    std::size_t pos = 0;
    bool failed = false;

    std::uint8_t byte()
    {
        if (pos >= data.size()) {
            failed = true;
            return 0;
        }
        return data[pos++];
    }
    int word()
    {
        const int lo = byte();
        const int hi = byte();
        return lo | (hi << 8);
    }
    void skip(std::size_t n)
    {
        if (data.size() - std::min(pos, data.size()) < n) {
            failed = true;
            pos = data.size();
            return;
        }
        pos += n;
    }
    // Skips data sub-blocks up to and including the terminator.
    void skip_blocks()
    {
        while (!failed) {
            const std::uint8_t n = byte();
            if (n == 0) {
                return;
            }
            skip(n);
        }
    }
};

struct Palette {
    std::array<std::uint8_t, 256> luma{};
    int size = 0;
};

Palette read_palette(Reader& r, int size)
{
    Palette p;
    p.size = size;
    for (int i = 0; i < size; ++i) {
        const int red = r.byte();
        const int green = r.byte();
        const int blue = r.byte();
        // Rec. 601 luma, rounded.
        p.luma[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>((299 * red + 587 * green + 114 * blue + 500) / 1000);
    }
    return p;
}

// LZW-decodes one image's data sub-blocks into `out` (w * h indices; a
// short stream leaves the rest 0). False on malformed codes.
bool decode_lzw(Reader& r, int min_code_size, std::vector<std::uint8_t>& out)
{
    if (min_code_size < 1 || min_code_size > 11) {
        return false;
    }
    const int clear = 1 << min_code_size;
    const int eoi = clear + 1;
    std::array<std::uint16_t, 4096> prefix{};
    std::array<std::uint8_t, 4096> suffix{};
    std::array<std::uint8_t, 4097> stack{};
    for (int i = 0; i < clear && i < 4096; ++i) {
        suffix[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(i);
    }
    int size = min_code_size + 1;
    int next = clear + 2;
    int prev = -1;
    int first = 0;
    std::size_t written = 0;
    std::uint32_t bits = 0;
    int nbits = 0;
    bool done = false;
    bool ok = true;

    while (!r.failed) {
        const std::uint8_t block = r.byte();
        if (block == 0) {
            return ok;
        }
        for (int i = 0; i < block && !r.failed; ++i) {
            const std::uint8_t b = r.byte();
            if (done) {
                continue; // past the end code: only the blocks' bytes are left
            }
            bits |= static_cast<std::uint32_t>(b) << nbits;
            nbits += 8;
            while (!done && nbits >= size) {
                const int code = static_cast<int>(bits & ((1u << size) - 1u));
                bits >>= size;
                nbits -= size;
                if (code == clear) {
                    size = min_code_size + 1;
                    next = clear + 2;
                    prev = -1;
                    continue;
                }
                if (code == eoi) {
                    done = true;
                    break;
                }
                if (prev < 0) {
                    if (code >= clear) {
                        ok = false;
                        done = true;
                        break;
                    }
                    if (written < out.size()) {
                        out[written++] = static_cast<std::uint8_t>(code);
                    }
                    prev = code;
                    first = code;
                    continue;
                }
                int c = code;
                std::size_t sp = 0;
                if (c >= next) {
                    if (c > next) {
                        ok = false;
                        done = true;
                        break;
                    }
                    stack[sp++] = static_cast<std::uint8_t>(first);
                    c = prev;
                }
                while (c >= clear && sp < stack.size()) {
                    stack[sp++] = suffix[static_cast<std::size_t>(c)];
                    c = prefix[static_cast<std::size_t>(c)];
                }
                first = c;
                if (sp < stack.size()) {
                    stack[sp++] = static_cast<std::uint8_t>(c);
                }
                while (sp > 0) {
                    const std::uint8_t v = stack[--sp];
                    if (written < out.size()) {
                        out[written++] = v;
                    }
                }
                if (next < 4096) {
                    prefix[static_cast<std::size_t>(next)] = static_cast<std::uint16_t>(prev);
                    suffix[static_cast<std::size_t>(next)] = static_cast<std::uint8_t>(first);
                    ++next;
                    if (next == (1 << size) && size < 12) {
                        ++size;
                    }
                }
                prev = code;
            }
        }
    }
    return false; // ran off the end
}

// Walks the file's blocks. `on_image` gets each image (after its graphic
// control); returns false to stop. Counting only: images are skipped.
struct Control {
    int disposal = 0;
    int delay_cs = 0;
    int transparent = -1;
};

struct Header {
    int width = 0;
    int height = 0;
    Palette global;
    bool has_global = false;
};

Error read_header(Reader& r, Header& h)
{
    if (r.data.size() < 13) {
        return Error::not_gif;
    }
    const char* sig = reinterpret_cast<const char*>(r.data.data());
    if (std::memcmp(sig, "GIF87a", 6) != 0 && std::memcmp(sig, "GIF89a", 6) != 0) {
        return Error::not_gif;
    }
    r.skip(6);
    h.width = r.word();
    h.height = r.word();
    const std::uint8_t packed = r.byte();
    (void)r.byte(); // background colour index: the canvas starts dark (0076)
    (void)r.byte(); // aspect
    if (h.width <= 0 || h.height <= 0) {
        return Error::broken;
    }
    if (h.width > max_canvas_side || h.height > max_canvas_side) {
        return Error::too_big;
    }
    if ((packed & 0x80) != 0) {
        h.has_global = true;
        h.global = read_palette(r, 1 << ((packed & 7) + 1));
    }
    return r.failed ? Error::broken : Error::none;
}

std::size_t count_frames(std::span<const std::uint8_t> bytes)
{
    Reader r{bytes};
    Header h;
    if (read_header(r, h) != Error::none) {
        return 0;
    }
    std::size_t n = 0;
    while (!r.failed) {
        const std::uint8_t tag = r.byte();
        if (tag == 0x3B || r.failed) {
            break;
        }
        if (tag == 0x21) {
            (void)r.byte();
            r.skip_blocks();
        } else if (tag == 0x2C) {
            r.skip(8);
            const std::uint8_t packed = r.byte();
            if ((packed & 0x80) != 0) {
                r.skip(static_cast<std::size_t>(3) << ((packed & 7) + 1));
            }
            (void)r.byte(); // LZW minimum code size
            r.skip_blocks();
            if (!r.failed) {
                ++n;
            } else {
                ++n; // a truncated last image still decodes in part
            }
        } else {
            break;
        }
    }
    return n;
}

// The row an interlaced image's i-th decoded row goes to.
int interlaced_row(int i, int h)
{
    const int pass1 = (h + 7) / 8;
    if (i < pass1) {
        return i * 8;
    }
    i -= pass1;
    const int pass2 = (h + 3) / 8;
    if (i < pass2) {
        return 4 + i * 8;
    }
    i -= pass2;
    const int pass3 = (h + 1) / 4;
    if (i < pass3) {
        return 2 + i * 4;
    }
    i -= pass3;
    return 1 + i * 2;
}

} // namespace

Result decode(std::span<const std::uint8_t> bytes)
{
    Result result;
    if (bytes.size() > max_file_bytes) {
        result.error = Error::too_big;
        return result;
    }
    Reader r{bytes};
    Header h;
    if (const auto e = read_header(r, h); e != Error::none) {
        result.error = e;
        return result;
    }
    const std::size_t total = count_frames(bytes);
    if (total == 0) {
        result.error = Error::broken;
        return result;
    }
    const auto keep = sample_frames(total, max_frames);
    const Size fitted = fit_size(h.width, h.height);

    Frames f;
    f.width = fitted.w;
    f.height = fitted.h;
    f.source_width = h.width;
    f.source_height = h.height;
    f.source_frames = total;
    f.frames.reserve(keep.size());

    const std::size_t canvas_size = static_cast<std::size_t>(h.width) * static_cast<std::size_t>(h.height);
    std::vector<std::uint8_t> canvas(canvas_size, 0);
    std::vector<std::uint8_t> saved;
    std::vector<std::uint8_t> indices;
    Control control;
    int prev_disposal = 0;
    int prev_x = 0, prev_y = 0, prev_w = 0, prev_h = 0;
    std::size_t image = 0;
    std::size_t next_keep = 0;

    const auto clear_rect = [&](int x, int y, int w, int hh) {
        for (int yy = std::max(0, y); yy < std::min(h.height, y + hh); ++yy) {
            for (int xx = std::max(0, x); xx < std::min(h.width, x + w); ++xx) {
                canvas[static_cast<std::size_t>(yy) * static_cast<std::size_t>(h.width) + static_cast<std::size_t>(xx)] = 0;
            }
        }
    };

    while (!r.failed && next_keep < keep.size()) {
        const std::uint8_t tag = r.byte();
        if (tag == 0x3B || r.failed) {
            break;
        }
        if (tag == 0x21) {
            const std::uint8_t label = r.byte();
            if (label == 0xF9) {
                const std::uint8_t size = r.byte();
                if (size >= 4) {
                    const std::uint8_t packed = r.byte();
                    control.disposal = (packed >> 2) & 7;
                    control.delay_cs = r.word();
                    const int t = r.byte();
                    control.transparent = (packed & 1) != 0 ? t : -1;
                    r.skip(static_cast<std::size_t>(size) - 4);
                } else {
                    r.skip(size);
                }
            }
            r.skip_blocks();
            continue;
        }
        if (tag != 0x2C) {
            break; // unknown block: what came before stands
        }
        const int fx = r.word();
        const int fy = r.word();
        const int fw = r.word();
        const int fh = r.word();
        const std::uint8_t packed = r.byte();
        Palette local;
        const bool has_local = (packed & 0x80) != 0;
        if (has_local) {
            local = read_palette(r, 1 << ((packed & 7) + 1));
        }
        const bool interlaced = (packed & 0x40) != 0;
        const int min_code = r.byte();
        if (r.failed || fw > max_canvas_side || fh > max_canvas_side) {
            break;
        }
        const Palette& pal = has_local ? local : h.global;

        // The previous frame's disposal.
        if (prev_disposal == 2) {
            clear_rect(prev_x, prev_y, prev_w, prev_h);
        } else if (prev_disposal == 3 && saved.size() == canvas.size()) {
            canvas = saved;
        }
        if (control.disposal == 3) {
            saved = canvas;
        }

        indices.assign(static_cast<std::size_t>(fw) * static_cast<std::size_t>(fh), 0);
        const bool decoded = decode_lzw(r, min_code, indices);
        for (int i = 0; i < fh; ++i) {
            const int row = interlaced ? interlaced_row(i, fh) : i;
            const int cy = fy + row;
            if (cy < 0 || cy >= h.height || row >= fh) {
                continue;
            }
            for (int x = 0; x < fw; ++x) {
                const int cx = fx + x;
                if (cx < 0 || cx >= h.width) {
                    continue;
                }
                const int idx = indices[static_cast<std::size_t>(i) * static_cast<std::size_t>(fw) + static_cast<std::size_t>(x)];
                if (idx == control.transparent) {
                    continue;
                }
                canvas[static_cast<std::size_t>(cy) * static_cast<std::size_t>(h.width) + static_cast<std::size_t>(cx)] =
                    idx < pal.size ? pal.luma[static_cast<std::size_t>(idx)] : 0;
            }
        }
        if (image == keep[next_keep]) {
            f.frames.push_back(downscale(canvas, h.width, h.height, fitted));
            f.delays_ms.push_back(control.delay_cs * 10);
            ++next_keep;
        }
        ++image;
        prev_disposal = control.disposal;
        prev_x = fx;
        prev_y = fy;
        prev_w = fw;
        prev_h = fh;
        control = Control{};
        if (!decoded) {
            break; // a broken stream: the frames so far stand
        }
    }

    if (f.frames.empty()) {
        result.error = Error::broken;
        return result;
    }
    f.flash.resize(f.frames.size(), false);
    if (f.frames.size() > 1) {
        for (std::size_t i = 0; i < f.frames.size(); ++i) {
            const auto& before = f.frames[(i + f.frames.size() - 1) % f.frames.size()];
            f.flash[i] = is_flash(before, f.frames[i]);
        }
    }
    result.frames = std::move(f);
    return result;
}

// ---------------------------------------------------------------------------
// The tests' encoder

std::vector<std::uint8_t> encode_for_tests(int w, int h, const std::vector<std::uint32_t>& palette_rgb,
                                           const std::vector<EncodeFrame>& frames)
{
    std::vector<std::uint8_t> out;
    const auto put = [&](int b) { out.push_back(static_cast<std::uint8_t>(b)); };
    const auto put_word = [&](int v) {
        put(v & 0xFF);
        put((v >> 8) & 0xFF);
    };
    int bits = 1;
    while ((1 << bits) < static_cast<int>(palette_rgb.size()) && bits < 8) {
        ++bits;
    }
    for (const char c : std::string("GIF89a")) {
        put(c);
    }
    put_word(w);
    put_word(h);
    put(0x80 | ((bits - 1) << 4) | (bits - 1));
    put(0);
    put(0);
    for (int i = 0; i < (1 << bits); ++i) {
        const std::uint32_t c = i < static_cast<int>(palette_rgb.size()) ? palette_rgb[static_cast<std::size_t>(i)] : 0u;
        put(static_cast<int>((c >> 16) & 0xFF));
        put(static_cast<int>((c >> 8) & 0xFF));
        put(static_cast<int>(c & 0xFF));
    }
    const int m = std::max(2, bits);
    const int clear = 1 << m;
    const int chunk = (1 << (m + 1)) - clear - 2;
    for (const auto& fr : frames) {
        const int fw = fr.w > 0 ? fr.w : w;
        const int fh = fr.h > 0 ? fr.h : h;
        put(0x21);
        put(0xF9);
        put(4);
        put(((fr.disposal & 7) << 2) | (fr.transparent >= 0 ? 1 : 0));
        put_word(fr.delay_cs);
        put(fr.transparent >= 0 ? fr.transparent : 0);
        put(0);
        put(0x2C);
        put_word(fr.left);
        put_word(fr.top);
        put_word(fw);
        put_word(fh);
        put(fr.interlaced ? 0x40 : 0);
        put(m);
        // The rows in the order written.
        std::vector<int> rows;
        if (fr.interlaced) {
            for (int y = 0; y < fh; y += 8) rows.push_back(y);
            for (int y = 4; y < fh; y += 8) rows.push_back(y);
            for (int y = 2; y < fh; y += 4) rows.push_back(y);
            for (int y = 1; y < fh; y += 2) rows.push_back(y);
        } else {
            for (int y = 0; y < fh; ++y) rows.push_back(y);
        }
        std::vector<std::uint8_t> data;
        std::uint32_t acc = 0;
        int nacc = 0;
        const int size = m + 1;
        const auto code = [&](int c) {
            acc |= static_cast<std::uint32_t>(c) << nacc;
            nacc += size;
            while (nacc >= 8) {
                data.push_back(static_cast<std::uint8_t>(acc & 0xFF));
                acc >>= 8;
                nacc -= 8;
            }
        };
        int run = 0;
        code(clear);
        for (const int y : rows) {
            for (int x = 0; x < fw; ++x) {
                if (run == chunk) {
                    code(clear);
                    run = 0;
                }
                code(fr.indices[static_cast<std::size_t>(y) * static_cast<std::size_t>(fw) + static_cast<std::size_t>(x)]);
                ++run;
            }
        }
        code(clear + 1);
        if (nacc > 0) {
            data.push_back(static_cast<std::uint8_t>(acc & 0xFF));
        }
        for (std::size_t i = 0; i < data.size(); i += 255) {
            const std::size_t n = std::min<std::size_t>(255, data.size() - i);
            put(static_cast<int>(n));
            out.insert(out.end(), data.begin() + static_cast<std::ptrdiff_t>(i),
                       data.begin() + static_cast<std::ptrdiff_t>(i + n));
        }
        put(0);
    }
    put(0x3B);
    return out;
}

} // namespace pun::ui::gif

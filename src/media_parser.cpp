#include "media_parser.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gio/gio.h>
#include <optional>
#include <utility>

namespace temper {
namespace {
using View = std::string_view;
using Bytes = std::vector<unsigned char>;
constexpr std::size_t max_bytes = 4 * 1024 * 1024;
constexpr std::size_t max_encoded = ((max_bytes + 2) / 3) * 4;
constexpr std::size_t max_header = 8192;
constexpr unsigned max_pixels = 4 * 1024 * 1024;
constexpr View osc_prefix = "\x1b]1337;File=";
constexpr View kitty_prefix = "\x1b_G";

bool dimensions(unsigned w, unsigned h) {
    return w && h && w <= 8192 && h <= 8192 && w * h <= max_pixels;
}

std::optional<unsigned> number(View s) {
    unsigned result{};
    if (s.empty())
        return {};
    auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), result);
    if (error != std::errc{} || end != s.data() + s.size())
        return {};
    return result;
}

template <class F> bool fields(View s, char separator, F fn) {
    while (!s.empty()) {
        auto next = s.find(separator);
        auto item = s.substr(0, next);
        auto equals = item.find('=');
        if (equals == View::npos || !equals || !fn(item.substr(0, equals), item.substr(equals + 1)))
            return false;
        if (next == View::npos)
            break;
        s.remove_prefix(next + 1);
    }
    return true;
}

bool inline_file(View controls) {
    bool show = false;
    return fields(controls, ';',
                  [&](View key, View value) {
                      if (key == "inline")
                          show = value == "1";
                      return true;
                  }) &&
           show;
}

// g_base64_decode accepts arbitrary nonalphabet bytes. Reject malformed input
// explicitly and allow an unpadded final quantum without growing past the cap.
Bytes decode(View encoded) {
    if (encoded.empty() || encoded.size() > max_encoded)
        return {};
    static constexpr auto table = [] {
        std::array<int, 256> lookup{};
        lookup.fill(-1);
        constexpr View symbols = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (unsigned i = 0; i < symbols.size(); ++i)
            lookup[unsigned(symbols[i])] = int(i);
        return lookup;
    }();
    unsigned pad = 0;
    while (encoded.ends_with('=')) {
        if (++pad > 2)
            return {};
        encoded.remove_suffix(1);
    }
    if ((pad && (encoded.size() + pad) % 4) || encoded.size() % 4 == 1 || encoded.size() * 3 / 4 > max_bytes)
        return {};
    Bytes data;
    data.reserve(encoded.size() * 3 / 4);
    unsigned bits = 0, buffer = 0;
    for (unsigned char c : encoded) {
        int digit = table[c];
        if (digit < 0)
            return {};
        buffer = (buffer << 6) | unsigned(digit);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            data.push_back(static_cast<unsigned char>(buffer >> bits));
        }
    }
    if (buffer & ((1u << bits) - 1))
        return {};
    return data;
}

// Kitty zlib transport is a single stream across all APC chunks. Enforce
// the byte cap on both sides of the converter and reject trailing streams.
Bytes inflate(const Bytes &compressed) {
    if (compressed.empty())
        return {};
    g_autoptr(GZlibDecompressor) decoder = g_zlib_decompressor_new(G_ZLIB_COMPRESSOR_FORMAT_ZLIB);
    std::array<unsigned char, 16384> buffer;
    Bytes result;
    std::size_t offset = 0;
    for (;;) {
        gsize in = 0, out = 0;
        auto status =
            g_converter_convert(G_CONVERTER(decoder), compressed.data() + offset, compressed.size() - offset,
                                buffer.data(), buffer.size(), G_CONVERTER_INPUT_AT_END, &in, &out, nullptr);
        if (status == G_CONVERTER_ERROR || out > max_bytes - result.size())
            return {};
        offset += in;
        result.insert(result.end(), buffer.begin(), buffer.begin() + out);
        if (status == G_CONVERTER_FINISHED) {
            if (offset != compressed.size())
                return {};
            return result;
        }
        if (!in && !out)
            return {};
    }
}

unsigned be16(View bytes, std::size_t pos) {
    return (std::uint8_t(bytes[pos]) << 8) | std::uint8_t(bytes[pos + 1]);
}
unsigned le16(View bytes, std::size_t pos) {
    return (std::uint8_t(bytes[pos + 1]) << 8) | std::uint8_t(bytes[pos]);
}
unsigned be32(View bytes, std::size_t pos) {
    return (be16(bytes, pos) << 16) | be16(bytes, pos + 2);
}

// Check the canvas before handing compressed images to the GUI decoder.
bool png(View b, MediaEvent &e) {
    if (b.size() < 33 || !b.starts_with("\x89PNG\r\n\x1a\n") || be32(b, 8) != 13 || b.substr(12, 4) != "IHDR")
        return false;
    e.format = "png";
    e.width = be32(b, 16);
    e.height = be32(b, 20);
    if (!dimensions(e.width, e.height))
        return false;
    bool pixels = false;
    for (std::size_t pos = 33; b.size() - pos >= 12;) {
        unsigned size = be32(b, pos);
        if (size > b.size() - pos - 12)
            return false;
        auto tag = b.substr(pos + 4, 4);
        if (tag == "IHDR")
            return false;
        if (tag == "acTL" &&
            (size != 8 || be32(b, pos + 8) > std::min(256u, 4 * max_pixels / (e.width * e.height))))
            return false;
        if (tag == "IDAT" && size)
            pixels = true;
        if (tag == "IEND")
            return pixels && size == 0;
        pos += 12 + size;
    }
    return false;
}

bool jpeg(View b, MediaEvent &e) {
    if (!b.starts_with("\xff\xd8"))
        return false;
    std::size_t pos = 2;
    while (pos < b.size()) {
        if (std::uint8_t(b[pos]) != 0xff)
            return false;
        while (pos < b.size() && std::uint8_t(b[pos]) == 0xff)
            ++pos;
        if (pos == b.size())
            return false;
        auto marker = std::uint8_t(b[pos++]);
        if (marker == 0xda)
            return dimensions(e.width, e.height);
        if (b.size() - pos < 2)
            return false;
        auto size = be16(b, pos);
        if (size < 2 || size > b.size() - pos)
            return false;
        if (marker >= 0xc0 && marker <= 0xc3) {
            if (size < 8 || e.width)
                return false;
            e.format = "jpeg";
            e.width = be16(b, pos + 5);
            e.height = be16(b, pos + 3);
            if (!dimensions(e.width, e.height))
                return false;
        }
        pos += size;
    }
    return false;
}

bool gif(View b, MediaEvent &e) {
    if (b.size() < 13 || (!b.starts_with("GIF89a") && !b.starts_with("GIF87a")))
        return false;
    e.format = "gif";
    e.width = le16(b, 6);
    e.height = le16(b, 8);
    if (!dimensions(e.width, e.height))
        return false;
    auto palette_size = [](unsigned char packed) { return packed & 128 ? 6u << (packed & 7) : 0u; };
    std::size_t pos = 13 + palette_size(b[10]);
    unsigned frames = 0;
    // Bound the total composited frame budget, even for tiny subrectangles.
    unsigned limit = std::min(256u, 4 * max_pixels / (e.width * e.height));
    while (pos < b.size()) {
        auto type = b[pos++];
        if (type == ';')
            return frames > 0;
        if (type == '!')
            ++pos; // extension label
        else if (type == ',') {
            if (++frames > limit || b.size() - pos < 9)
                return false;
            unsigned w = le16(b, pos + 4), h = le16(b, pos + 6);
            if (!w || !h || le16(b, pos) + w > e.width || le16(b, pos + 2) + h > e.height)
                return false;
            pos += 10 + palette_size(b[pos + 8]); // descriptor, local palette, LZW code size
        } else
            return false;
        while (pos < b.size() && b[pos])
            pos += 1 + std::uint8_t(b[pos]);
        if (pos >= b.size())
            return false;
        ++pos;
    }
    return false;
}

bool identify(MediaEvent &e, bool png_only) {
    if (e.bytes.empty())
        return false;
    View b(reinterpret_cast<const char *>(e.bytes.data()), e.bytes.size());
    if (b.starts_with("\x89PNG"))
        return png(b, e);
    if (png_only)
        return false;
    if (b.starts_with("GIF"))
        return gif(b, e);
    if (b.starts_with("\xff\xd8"))
        return jpeg(b, e);
    // Do not infer video from a filename, MIME type, or an arbitrary ftyp box.
    if (b.size() >= 16 && b.substr(4, 4) == "ftyp" && be32(b, 0) >= 16 && be32(b, 0) <= b.size()) {
        auto brand = b.substr(8, 4);
        if (brand == "isom" || brand == "mp41" || brand == "mp42" || brand == "avc1" || brand == "M4V " ||
            brand == "dash" || brand == "iso2" || brand == "iso5" || brand == "iso6") {
            e.format = "mp4";
            return true;
        }
    }
    if (b.starts_with("\x1a\x45\xdf\xa3") && b.substr(0, 256).find("\x42\x82\x84webm") != View::npos) {
        e.format = "webm";
        return true;
    }
    return false;
}

bool raw_png(MediaEvent &e, unsigned format) {
    unsigned channels = format / 8;
    if (!dimensions(e.width, e.height) || e.bytes.size() != e.width * e.height * channels)
        return false;
    g_autoptr(GdkPixbuf) pixbuf =
        gdk_pixbuf_new_from_data(e.bytes.data(), GDK_COLORSPACE_RGB, channels == 4, 8, e.width, e.height,
                                 e.width * channels, nullptr, nullptr);
    g_autofree gchar *data = nullptr;
    gsize size = 0;
    if (!pixbuf || !gdk_pixbuf_save_to_buffer(pixbuf, &data, &size, "png", nullptr, nullptr) ||
        size > max_bytes)
        return false;
    g_clear_object(&pixbuf);
    e.bytes.assign(data, data + size);
    e.format = "png";
    return true;
}

struct Kitty {
    char action = 't', deletion = 'a';
    MediaEvent event;
    unsigned format = 32;
    bool more = false, continuation = true, compressed = false;

    bool parse(View header) {
        std::array<bool, 256> seen{};
        if (header.ends_with(',') || !fields(header, ',', [&](View key, View value) {
                if (key.size() != 1 || value.empty() || std::exchange(seen[std::uint8_t(key[0])], true))
                    return false;
                if (key != "m" && key != "q")
                    continuation = false;
                if (key == "t")
                    return value == "d"; // direct data only, never files or shared memory
                if (key == "o") {
                    compressed = true;
                    return value == "z";
                }
                if (key == "a") {
                    action = value.front();
                    return value.size() == 1 && View("Ttdpq").find(action) != View::npos;
                }
                if (key == "d") {
                    deletion = g_ascii_tolower(value.front());
                    event.free_data = g_ascii_isupper(value.front());
                    return value.size() == 1 && (deletion == 'a' || deletion == 'i');
                }
                auto n = number(value);
                if (!n)
                    return false;
                if (key == "i")
                    event.id = *n;
                else if (key == "p")
                    event.placement = *n;
                else if (key == "m") {
                    more = *n != 0;
                    return *n <= 1;
                } else if (key == "q") {
                    event.quiet = *n;
                    return *n <= 2;
                } else if (key == "f") {
                    format = *n;
                    return format == 24 || format == 32 || format == 100;
                } else if (key == "s")
                    event.width = *n;
                else if (key == "v")
                    event.height = *n;
                else if (key == "C") {
                    event.move_cursor = *n == 0;
                    return *n <= 1;
                } else if (key == "z")
                    return *n == 0; // the overlay cannot render behind terminal text
                else {
                    if (*n > 8192)
                        return false;
                    if (key == "c")
                        event.columns = *n;
                    else if (key == "r")
                        event.rows = *n;
                    else if (key == "x")
                        event.x = *n;
                    else if (key == "y")
                        event.y = *n;
                    else if (key == "w")
                        event.crop_width = *n;
                    else if (key == "h")
                        event.crop_height = *n;
                    else if (key == "X")
                        event.offset_x = *n;
                    else if (key == "Y")
                        event.offset_y = *n;
                    else
                        return false;
                }
                return true;
            }))
            return false;
        if (event.placement && !event.id)
            return false;
        if (action == 'd') {
            // In particular, a mistyped targeted delete must never turn into
            // an implicit "delete all".
            for (unsigned i = 0; i < seen.size(); ++i)
                if (seen[i] && View("adiqp").find(char(i)) == View::npos)
                    return false;
            return deletion == 'i' ? event.id != 0 : !event.id && !event.placement;
        }
        if (seen['d'])
            return false;
        if (action == 'p')
            return event.id && !more && !compressed && !seen['s'] && !seen['v'] && !seen['f'];
        if (action == 'q')
            return event.id && !more && !event.placement;
        return true;
    }
};
} // namespace

MediaParser::MediaParser(Callback fn, bool capture) : callback(std::move(fn)), decode_sixel(capture) {
}

void MediaParser::cancel_upload() {
    pending_control.clear();
    pending_chunks = 0;
    std::string{}.swap(pending_payload);
}

void MediaParser::complete(std::size_t offset) {
    MediaEvent event;
    event.offset = offset;
    if (osc) {
        if (!inline_file(control))
            return;
        event.bytes = decode(payload);
        if (event.bytes.empty() || !fields(control, ';', [&](View key, View value) {
                if (key == "size")
                    return number(value) == event.bytes.size();
                // Bare iTerm dimensions are cells. Auto, pixel and percentage
                // dimensions use the canvas's measured fit instead.
                if (key == "width" || key == "height") {
                    auto size = number(value);
                    if (size && *size <= 8192)
                        (key == "width" ? event.columns : event.rows) = *size;
                }
                return true;
            }))
            return;
        if (!identify(event, false))
            return;
    } else {
        Kitty k;
        if (!k.parse(control)) {
            cancel_upload();
            return;
        }
        if (!pending_control.empty()) {
            Kitty start;
            if (!start.parse(pending_control)) {
                cancel_upload();
                return;
            }
            if (k.continuation) {
                if (++pending_chunks > 4096 || payload.size() > max_encoded - pending_payload.size()) {
                    cancel_upload();
                    return;
                }
                pending_payload += payload;
                if (k.more)
                    return;
                k = std::move(start);
                k.more = false;
                payload.swap(pending_payload);
                cancel_upload();
            } else if (k.more || (k.action != 'T' && k.action != 't') || k.event.id == start.event.id) {
                // A complete upload for another ID may be interleaved. An
                // interrupted transfer cannot be continued after a control.
                cancel_upload();
            }
        }
        if (k.more) {
            pending_control = std::move(control);
            pending_payload = std::move(payload);
            pending_chunks = 1;
            return;
        }

        event = std::move(k.event);
        event.kitty = true;
        event.offset = offset;
        if (k.action == 'd' || k.action == 'p') {
            if (!payload.empty())
                return;
            event.kind = k.action == 'd' ? MediaEvent::Kind::Delete : MediaEvent::Kind::Show;
        } else {
            event.display = k.action == 'T';
            event.bytes = decode(payload);
            if (k.compressed)
                event.bytes = inflate(event.bytes);
            bool valid = k.format == 100 ? identify(event, true) : raw_png(event, k.format);
            if (k.action == 'q') {
                // A query validates a sample but must never become an upload.
                if (event.quiet == 2)
                    return;
                event.kind = MediaEvent::Kind::Query;
                if (!valid) {
                    event.format.clear();
                    event.bytes.clear();
                }
            } else if (!valid) {
                cancel_upload();
                return;
            }
        }
    }
    if (callback)
        callback(std::move(event));
}

std::string MediaParser::feed(View bytes) {
    if (state == State::Text && bytes.find('\x1b') == View::npos)
        return std::string(bytes);
    std::string out;
    auto prefix = [this] { return osc ? osc_prefix : kitty_prefix; };
    auto regular = [&](char c) {
        if (c == '\x1b')
            state = State::Escape;
        else {
            out += c;
            state = State::Text;
        }
    };
    auto escape = [&](char c) {
        if (c == ']' || c == '_') {
            osc = c == ']';
            control.assign(prefix().substr(0, 2));
            state = State::Prefix;
        } else if (c == 'P' && decode_sixel) {
            osc = false;
            control = "\033P";
            state = State::DcsPrefix;
        } else {
            out += '\x1b';
            regular(c);
            if (c == 'P' || c == '^' || c == 'X') {
                osc = false;
                state = State::Pass;
            }
        }
    };
    auto clear = [&] {
        control.clear();
        payload.clear();
        // Do not retain large allocations in idle panes.
        if (payload.capacity() > 65536)
            std::string{}.swap(payload);
    };
    auto discard = [&] {
        if (!osc && (state == State::Control || state == State::Payload))
            cancel_upload();
        state = State::Discard;
        clear();
    };
    auto stop = [&] {
        if (state == State::Control || state == State::Payload)
            complete(out.size());
        else if (state == State::Sixel && callback) {
            MediaEvent image;
            image.format = "sixel";
            image.offset = out.size();
            payload += "\033\\";
            image.bytes.assign(payload.begin(), payload.end());
            callback(std::move(image));
        }
        state = State::Text;
        clear();
    };

    for (char c : bytes) {
        if (state == State::Text) {
            regular(c);
            continue;
        }
        if (state == State::Escape) {
            escape(c);
            continue;
        }
        if (state == State::DcsPrefix) {
            // Only a bare 'q' final after optional decimal parameters is
            // SIXEL. In particular, DCS $q and +q queries must reach VTE.
            if (c == 'q') {
                payload = std::move(control);
                payload += c;
                state = State::Sixel;
                continue;
            }
            if (control.size() < max_header && (c == ';' || (c >= '0' && c <= '9'))) {
                control += c;
                continue;
            }
            out += control;
            control.clear();
            state = State::Pass;
        }
        if (state == State::Prefix) {
            if (c == prefix()[control.size()]) {
                control += c;
                if (control.size() == prefix().size()) {
                    state = State::Control;
                    control.clear();
                }
                continue;
            }
            out += control;
            control.clear();
            state = State::Pass;
        }
        if (escaped) {
            escaped = false;
            if (c == '\\') {
                if (state == State::Pass)
                    out += "\x1b\\";
                stop();
            } else {
                // ESC starts a new control sequence and cancels this string.
                // Do not swallow subsequent text on an interrupted transfer.
                discard();
                escape(c);
            }
            continue;
        }
        if (c == '\x1b') {
            escaped = true;
            continue;
        }
        if (c == '\x18' || c == '\x1a') {
            if (state == State::Pass)
                out += c;
            discard();
            state = State::Text;
            continue;
        }
        if (osc && c == '\a') {
            if (state == State::Pass)
                out += c;
            stop();
            continue;
        }
        if (state == State::Pass) {
            out += c;
            continue;
        }
        if (state == State::Discard)
            continue;
        if (state == State::Sixel) {
            // Reserve space for the trailing two-byte string terminator.
            if (payload.size() >= max_bytes - 2)
                discard();
            else
                payload += c;
            continue;
        }
        if (state == State::Control) {
            if (c == (osc ? ':' : ';')) {
                if (osc && !inline_file(control)) {
                    // Non-inline file offers and unrelated OSCs are VTE's.
                    out += prefix();
                    out += control;
                    out += c;
                    control.clear();
                    state = State::Pass;
                } else
                    state = State::Payload;
            } else if (control.size() == max_header)
                discard();
            else
                control += c;
            continue;
        }
        if ((osc && (c == '\r' || c == '\n')) || (!osc && g_ascii_isspace(c)))
            continue;
        if (payload.size() == max_encoded)
            discard();
        else
            payload += c;
    }
    return out;
}

std::string MediaParser::finish() {
    std::string out;
    if (state == State::Escape || (state == State::Pass && escaped))
        out += '\x1b';
    if (state == State::Prefix || state == State::DcsPrefix)
        out = control;
    // Never reinterpret an incomplete image as text after an EOF.
    state = State::Text;
    control.clear();
    std::string{}.swap(payload);
    escaped = false;
    cancel_upload();
    return out;
}
} // namespace temper

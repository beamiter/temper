#include "media_parser.hpp"

#include <cassert>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gio/gio.h>
#include <string>
#include <utility>

using namespace temper;
using namespace std::string_literals;

namespace {
std::string base64(std::string_view raw) {
    g_autofree gchar *encoded = g_base64_encode(reinterpret_cast<const guchar *>(raw.data()), raw.size());
    return encoded;
}
std::string zlib_data(const std::string &raw) {
    g_autoptr(GZlibCompressor) encoder = g_zlib_compressor_new(G_ZLIB_COMPRESSOR_FORMAT_ZLIB, -1);
    std::string buffer(raw.size() + 128, '\0');
    gsize consumed = 0, written = 0;
    auto status = g_converter_convert(G_CONVERTER(encoder), raw.data(), raw.size(), buffer.data(),
                                      buffer.size(), G_CONVERTER_INPUT_AT_END, &consumed, &written, nullptr);
    assert(status == G_CONVERTER_FINISHED && consumed == raw.size());
    buffer.resize(written);
    return buffer;
}

std::string picture(const char *format) {
    g_autoptr(GdkPixbuf) test = gdk_pixbuf_new(GDK_COLORSPACE_RGB, false, 8, 9, 7);
    gdk_pixbuf_fill(test, 0xddeeffff);
    g_autofree gchar *buffer = nullptr;
    gsize size = 0;
    bool ok = gdk_pixbuf_save_to_buffer(test, &buffer, &size, format, nullptr, nullptr);
    assert(ok);
    return {buffer, size};
}
std::string kitty(const std::string &keys, const std::string &encoded) {
    return "\033_G" + keys + ";" + encoded + "\033\\";
}
std::string file(const std::string &encoded) {
    return "\033]1337;File=name=YQ==;inline=1:" + encoded + "\a";
}
using Events = std::vector<MediaEvent>;

void display_replies() {
    Events events;
    MediaParser parser([&](auto event) { events.emplace_back(std::move(event)); });
    const auto start = "a=T,i=7,p=17,f=24,s=1,v=1,c=1,r=1,m=1"s;
    auto error = [&](KittyStatus status, unsigned id, unsigned quiet = 0) {
        assert(events.size() == 1);
        auto &e = events.front();
        assert(e.kind == MediaEvent::Kind::Error && e.kitty && e.status == status && e.id == id &&
               e.quiet == quiet && !e.display && e.bytes.empty() && e.format.empty());
        events.clear();
    };
    parser.feed(kitty(start, "/w"));
    assert(events.empty());
    assert(parser.feed("prefix" + kitty("m=0", "%%%") + "tail") == "prefixtail");
    assert(events.size() == 1 && events[0].placement == 17 && events[0].offset == 6);
    error(KittyStatus::Invalid, 7);
    parser.feed(kitty("m=0", "AA"));
    assert(events.empty());
    parser.feed(kitty(start + ",q=1", "/w") + kitty("m=0", "%%%"));
    error(KittyStatus::Invalid, 7, 1);
    parser.feed(kitty(start + ",q=2", "/w") + kitty("m=0", "%%%"));
    parser.feed(kitty(start, "/w") + kitty("m=0,q=2", "%%%"));
    assert(events.empty());
    parser.feed(kitty(start + ",q=2", "/w") + kitty("m=0,q=0", "%%%"));
    error(KittyStatus::Invalid, 7);
    parser.feed(kitty(start, "/w") + kitty("m=1,q=1", "A") + kitty("m=0", "A"));
    assert(events.size() == 1 && events[0].kind == MediaEvent::Kind::Image && events[0].id == 7 &&
           events[0].placement == 17 && events[0].quiet == 1);
    events.clear();
    // A bad interleaved display cannot claim the first transfer's identity.
    parser.feed(kitty(start, "/w") + kitty("a=T,i=8,f=100", "%%%") + kitty("m=0", "AA"));
    error(KittyStatus::Invalid, 8);

    for (auto key : {"t=f", "t=t", "t=s", "f=8", "o=x", "c=0", "r=0", "c=4294967296", "r=bad", "C=2",
                     "s=8193,v=1", "s=4096,v=4096", "z=-1", "U=1"}) {
        parser.feed(kitty("a=T,"s + key + ",i=42", "/wAA"));
        error(KittyStatus::Unsupported, 42);
    }
    for (auto key : {"i=0", "i=7,i=8", "i=4294967296", "i=-42", "i=2x", "I=8", "i=2,I=3", "i=1,p=1a",
                     "i=8,q=3", "i=1,q=2,q=0", "i=2,q=2"})
        parser.feed(kitty("a=T,t=f,"s + key, "i=91"));
    parser.feed(kitty("a=T,t=f", "i=91"));
    assert(events.empty());

    parser.feed(kitty(start, "/w"), 101);
    parser.feed(kitty("m=0", "%%%"), 102);
    assert(events.empty());
    parser.feed(kitty(start, "/w"), 101);
    parser.feed("unrelated", -1);
    parser.feed(kitty("m=0", "AA"), 101);
    assert(events.size() == 1 && events[0].quiet == 2 && events[0].display);
    events.clear();
    parser.feed("\033_Ga=T,i=56,f=100;", 101);
    parser.feed("%%%\033\\", 102);
    assert(events.empty());

    parser.feed(kitty(start, "/w"));
    parser.feed("\033_Gm=0;" + std::string(6 * 1024 * 1024, 'A'));
    assert(events.empty()); // no reply for an unterminated string
    assert(parser.feed("\033\\after") == "after");
    error(KittyStatus::Unsupported, 7);
    parser.feed(kitty("a=T,i=3,f=100,o=z", base64(zlib_data(std::string(4 * 1024 * 1024 + 1, 'x')))));
    error(KittyStatus::Unsupported, 3);
    parser.feed(kitty(start, "/w"));
    for (unsigned i = 1; i < 4096; ++i)
        parser.feed(kitty("m=1", "A"));
    assert(events.empty());
    parser.feed(kitty("m=0", "A"));
    error(KittyStatus::Unsupported, 7);
}

void segmented(const std::string &wire, const std::string &raw, const std::string &format) {
    std::string expected = "中文\033[0m\r\n";
    std::string stream = expected + wire + "after";
    for (std::size_t split = 0; split <= stream.size(); ++split) {
        Events received;
        MediaParser parser([&](auto e) { received.push_back(std::move(e)); });
        std::string plain;
        for (auto part :
             {std::string_view(stream).substr(0, split), std::string_view(stream).substr(split)}) {
            auto count = received.size();
            auto text = parser.feed(part);
            if (received.size() > count) {
                assert(received.back().offset <= text.size());
                assert(plain.size() + received.back().offset == expected.size());
            }
            plain += text;
        }
        plain += parser.finish();
        assert(plain == expected + "after");
        assert(received.size() == 1);
        auto &img = received.front();
        assert(img.kind == MediaEvent::Kind::Image && img.display && img.format == format);
        assert(img.width == 9 && img.height == 7);
        assert(std::string(img.bytes.begin(), img.bytes.end()) == raw);
    }
}
} // namespace

int main() {
    display_replies();
    const auto png = picture("png"), jpeg = picture("jpeg"), encoded = base64(png);
    segmented(file(encoded), png, "png");
    segmented(file(base64(jpeg)), jpeg, "jpeg");
    segmented("\033]1337;File=inline=1;size=" + std::to_string(png.size()) + ":" + encoded + "\033\\", png,
              "png");
    segmented(kitty("a=T,i=12,f=100,t=d", encoded), png, "png");
    segmented(kitty("a=T,i=12,f=100,o=z", base64(zlib_data(png))), png, "png");
    auto compressed = base64(zlib_data(png));
    segmented(kitty("a=T,i=12,p=2,f=100,o=z,m=1", compressed.substr(0, 3)) +
                  kitty("q=2,m=1", " \t" + compressed.substr(3, 16) + "\r\n") +
                  kitty("m=0", compressed.substr(19)),
              png, "png");
    const auto first = kitty("a=T,i=12,f=100,c=3,r=2,C=1,m=1", encoded.substr(0, 5));
    const auto middle = kitty("m=1,q=2", encoded.substr(5, 7));
    const auto last = kitty("m=0", encoded.substr(12));
    segmented(first + middle + last, png, "png");

    Events received;
    MediaParser parser([&](auto e) { received.push_back(std::move(e)); });
    for (char c : first + middle + last)
        assert(parser.feed({&c, 1}).empty());
    assert(received.size() == 1);
    assert(received[0].columns == 3 && received[0].rows == 2 && !received[0].move_cursor &&
           received[0].id == 12);

    received.clear();
    parser.feed(first + kitty("a=T,i=55,f=24,s=1,v=1,o=z", base64(zlib_data("\xff\x01\x02"))) + middle +
                last);
    assert(received.size() == 2 && received[0].id == 55 && received[0].width == 1 && received[1].id == 12 &&
           received[1].columns == 3 && !received[1].move_cursor);
    received.clear();
    parser.feed(kitty("a=p,i=55,p=8,c=4,r=3,x=1,y=2,w=5,h=6,X=2,Y=3", "") + kitty("a=d,d=i,i=55,p=8", "") +
                kitty("a=d,d=I,i=55", ""));
    assert(received.size() == 3);
    auto &placement = received.front();
    assert(placement.kitty && placement.kind == MediaEvent::Kind::Show && placement.placement == 8 &&
           placement.x == 1 && placement.y == 2 && placement.crop_width == 5 && placement.crop_height == 6 &&
           placement.offset_x == 2 && placement.offset_y == 3 && placement.columns == 4 &&
           placement.rows == 3);
    assert(received[1].placement == 8 && !received[1].free_data && received[2].free_data);
    received.clear();
    for (auto keys : {"a=d,d=i", "a=d,d=a,i=9", "a=d,i=8,p=1", "a=d,d=A,x=1", "a=d,d=i,i=1,p=3,p=4",
                      "a=p,p=1", "a=p,i=1,x=99999999", "a=p,i=1,p=4294967296", "a=p,i=1,X=-2", "a=p,i=1,U=1",
                      "a=p,i=1,C=2", "a=p,i=1,z=-1", "a=p,i=1,m=1"})
        parser.feed(kitty(keys, ""));
    assert(received.empty());
    for (auto keys : {"a=q,f=24,s=1,v=1", "a=q,i=0", "a=q,i=7,t=f", "a=q,i=7,t=t", "a=q,i=7,t=s",
                      "a=q,i=7,m=1", "a=q,i=7,q=2", "a=q,i=7,i=9"})
        parser.feed(kitty(keys, "/wAA"));
    assert(received.empty());
    parser.feed(kitty("a=q,i=7,f=24,s=1,v=1", "/wAA") + kitty("a=q,i=9,f=100,q=1", "%%%"));
    assert(received.size() == 2 && received[0].kind == MediaEvent::Kind::Query && received[0].id == 7 &&
           !received[0].display && received[0].format == "png");
    assert(received[1].kind == MediaEvent::Kind::Query && received[1].id == 9 && received[1].quiet == 1 &&
           received[1].bytes.empty() && received[1].format.empty());

    received.clear();
    // Non-media OSCs, UTF-8 data, SIXEL, clipboard, shell markers, alternate
    // screen and incomplete escape prefixes must survive bytewise transport.
    std::string other = "a\0b\033]0;title\a\033]133;C\a\033]52;c;YQ==\033\\\033[?1049h\033[?1049l"s;
    other += "\033Pq#1;2;50;50;50!3~\033\\\033_foo\033\\\033]1337;File=inline=0:aaa\a你好";
    for (auto suffix : {""s, "\033"s, "\033]1337;"s, "\033_"s, "\033]1;foo\033"s}) {
        std::string filtered;
        for (char c : other + suffix)
            filtered += parser.feed({&c, 1});
        filtered += parser.finish();
        assert(filtered == other + suffix);
    }
    assert(received.empty());

    const std::string sixel = "\033P0;1;0q\"1;1;6;6#1;2;100;0;0!6~\033\\";
    assert(parser.feed(sixel) == sixel && received.empty());
    MediaParser fallback([&](auto e) { received.emplace_back(std::move(e)); }, true);
    const std::string other_dcs = "\033P$qm\033\\\033P+q544e\033\\\033P1;2+rdataq\033\\";
    std::string dcs_text;
    for (char c : other_dcs + sixel + "ok")
        dcs_text += fallback.feed({&c, 1});
    assert(dcs_text == other_dcs + "ok");
    assert(received.size() == 1 && received[0].format == "sixel" && received[0].offset == 0);
    assert(std::string(received[0].bytes.begin(), received[0].bytes.end()) == sixel);
    assert(fallback.feed("prefix\033Pq!5~\033\\tail") == "prefixtail");
    assert(received.size() == 2 && received.back().offset == 6);
    assert(fallback.feed("abc\033Pq~\030def") == "abcdef");
    assert(fallback.feed("\033Pq" + std::string(4 * 1024 * 1024, '~') + "\033\\after") == "after");
    assert(fallback.feed("\033P123;").empty());
    assert(fallback.finish() == "\033P123;");
    assert(fallback.feed("\033Pq!4~").empty() && fallback.finish().empty());
    assert(received.size() == 2);
    received.clear();

    assert(parser.feed("a" + kitty("a=t,f=100,i=27", encoded) +
                       "ab\033_Ga=p,i=27\033\\\033_Ga=d,d=i,i=27\033\\d\033_Ga=d,d=A\033\\") == "aabd");
    assert(received.size() == 4);
    assert(received[0].kind == MediaEvent::Kind::Image && !received[0].display && received[0].offset == 1);
    assert(received[1].kind == MediaEvent::Kind::Show && received[1].id == 27 && received[1].offset == 3);
    assert(received[2].kind == MediaEvent::Kind::Delete && received[2].id == 27 && received[2].offset == 3);
    assert(received[3].kind == MediaEvent::Kind::Delete && !received[3].id && received[3].offset == 4);

    received.clear();
    parser.feed(kitty("a=T,f=24,s=1,v=1", "/wAA"));
    parser.feed(kitty("a=T,s=1,v=1", "/wAA/w=="));
    for (auto &e : received)
        assert(e.width == 1 && e.height == 1 && e.format == "png");
    assert(received.size() == 2);
    const std::string gif = "R0lGODlhAQABAIAAAAAAAP///ywAAAAAAQABAAACAUwAOw==";
    parser.feed(file(gif));
    assert(received.size() == 3 && received.back().format == "gif" && received.back().width == 1);
    parser.feed(file(base64("\0\0\0\020ftypisom\0\0\0\0"s)));
    assert(received.size() == 4 && received.back().format == "mp4" && !received.back().width);
    parser.feed(file(base64("\x1a\x45\xdf\xa3\x87\x42\x82\x84webm"s)));
    assert(received.size() == 5 && received.back().format == "webm" && !received.back().height);

    received.clear();
    auto giant = png;
    giant[17] = '\x10';
    parser.feed(file(base64(giant)));
    parser.feed(file("%%%"));
    parser.feed(file(encoded + "===="));
    parser.feed("\033]1337;File=size=1;inline=1:" + encoded + "\a");
    parser.feed(kitty("a=T,f=100,t=f", encoded));
    parser.feed(kitty("a=T,f=100,o=z", base64(zlib_data(png) + "extra")));
    parser.feed(kitty("a=T,f=100,o=z", base64(zlib_data(png).substr(0, 5))));
    parser.feed(kitty("a=T,f=100,o=z", base64(zlib_data(png + std::string(4 * 1024 * 1024, 'x')))));
    parser.feed(kitty("a=T,f=100,t=s", encoded));
    parser.feed(kitty("a=T,f=100", gif));
    parser.feed(kitty("a=T,f=24,s=1,v=2", "/wAA"));
    parser.feed(kitty("a=T,f=32,s=65537,v=65537", "/wAA/w=="));
    parser.feed(first + kitty("a=T,f=100,t=f", encoded) + middle + last);
    parser.feed(first);
    assert(parser.finish().empty());
    parser.feed(middle + last);
    assert(parser.feed(file(std::string(6 * 1024 * 1024, 'A')) + "ok") == "ok");
    assert(parser.feed("\033_Ga=T,f=100;abc\033[0ma") == "\033[0ma");
    assert(received.empty());

    // The final base64 quantum has the same encoded length on either
    // side of the byte budget. Verify decoded size, independently of padding.
    std::string video = "\0\0\0\020ftypmp42\0\0\0\0"s;
    video.resize(4 * 1024 * 1024, 'v');
    parser.feed(file(base64(video + "!")));
    assert(received.empty());
    parser.feed(file(base64(video)));
    assert(received.size() == 1 && received.front().bytes.size() == video.size());
    received.clear();

    // A malformed or over-budget transfer cannot poison a future image.
    parser.feed("\033]1337;File=inline=1;width=12;height=5:" + encoded + "\a");
    assert(received.size() == 1 && received.front().columns == 12 && received.front().rows == 5);
    assert(received.size() == 1 && received.front().format == "png");
}

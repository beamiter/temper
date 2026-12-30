#pragma once
#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace temper {

struct MediaEvent {
    enum class Kind { Image, Delete, Show, Query };
    Kind kind = Kind::Image;
    std::string format; // png, jpeg, gif, mp4, webm or sixel
    std::vector<unsigned char> bytes;
    unsigned width{}, height{}, id{}; // pixel dimensions; zero for video and undecoded SIXEL
    bool display = true;
    std::size_t offset{}; // byte index in the text returned by this feed()
    unsigned columns{}, rows{};
    bool move_cursor = true;
    bool kitty = false, free_data = false;
    unsigned placement{}, quiet{};
    unsigned x{}, y{}, crop_width{}, crop_height{}; // source rectangle, in pixels
    unsigned offset_x{}, offset_y{};                // within the first terminal cell
};

// Incrementally filter OSC 1337 File and direct Kitty graphics. SIXEL passes
// to VTE unless a fallback decoder is requested. Other strings pass verbatim.
// One instance per PTY; finish at EOF to flush incomplete escape prefixes.
class MediaParser {
  public:
    using Callback = std::function<void(MediaEvent)>;
    explicit MediaParser(Callback callback, bool decode_sixel = false);
    std::string feed(std::string_view bytes);
    std::string finish();

  private:
    enum class State { Text, Escape, Prefix, DcsPrefix, Pass, Control, Payload, Sixel, Discard };
    State state = State::Text;
    Callback callback;
    bool decode_sixel;
    std::string control, payload;
    bool osc = false, escaped = false;
    // Kitty chunks may span many APCs, independently of read boundaries.
    std::string pending_control, pending_payload;
    unsigned pending_chunks{};
    void complete(std::size_t offset);
    void cancel_upload();
};
} // namespace temper

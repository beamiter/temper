#pragma once
#include "media_parser.hpp"
#include <memory>
#include <vte/vte.h>

namespace temper {
class InlineCanvas {
  public:
    InlineCanvas(VteTerminal *terminal, GtkOverlay *overlay);
    ~InlineCanvas();
    // Report the outcome of a Kitty display after validation, before admission.
    using Reply = std::function<void(const MediaEvent &, KittyStatus)>;
    std::string render(MediaEvent event, const Reply &reply = {});
    static bool probe(const MediaEvent &event);
    size_t count() const;

  private:
    struct State;
    std::unique_ptr<State> state;
};
} // namespace temper

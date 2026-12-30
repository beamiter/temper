#pragma once
#include "media_parser.hpp"
#include <memory>
#include <vte/vte.h>

namespace temper {
class InlineCanvas {
  public:
    InlineCanvas(VteTerminal *terminal, GtkOverlay *overlay);
    ~InlineCanvas();
    std::string render(MediaEvent event);
    static bool probe(const MediaEvent &event);
    size_t count() const;

  private:
    struct State;
    std::unique_ptr<State> state;
};
} // namespace temper

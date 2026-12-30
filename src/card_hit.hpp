#pragma once
#include "search_preview.hpp"
#include <gtk/gtk.h>

namespace temper {
// Pass the card and record at the same live pane index after resolving the hit.
bool mark_card_hit(GtkWidget *card, const Block &record, const SearchPreview::Document &doc,
                   const SearchPreview::Hit &hit);
} // namespace temper

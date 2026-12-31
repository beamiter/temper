#pragma once
#include <gtk/gtk.h>

namespace temper::local {
// Capture immediately before replacing the source. Restore once after the
// new buffer is installed. Explicit navigation supersedes pending restoration.
class PreviewPosition {
  public:
    void capture(GtkTextView *view);
    void restore(GtkTextView *view);
    void cancel(GtkTextView *view);

  private:
    int line = -1;
    double horizontal = 0, offset = 0;
};
} // namespace temper::local

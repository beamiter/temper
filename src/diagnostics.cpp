#include "diagnostics.hpp"
#include "media.hpp"
#include <fstream>
#include <sstream>
#include <sys/resource.h>

namespace temper {
using namespace ui;
using std::string;
using std::to_string;

namespace {
string version(unsigned major, unsigned minor, unsigned patch) {
    return to_string(major) + "." + to_string(minor) + "." + to_string(patch);
}

string resident() {
    std::ifstream file("/proc/self/status");
    for (string line; std::getline(file, line);) {
        if (!line.starts_with("VmRSS:"))
            continue;
        std::istringstream value(line.substr(6));
        unsigned long kib;
        if (value >> kib)
            return to_string(kib) + " KiB";
    }
    return "Unavailable";
}
} // namespace

void diagnostics(GtkWindow *win, const std::vector<std::unique_ptr<Tab>> &groups, Pane *active) {
    size_t panes = 0, live = 0, blocks = 0, retained = 0, clipped = 0;
    for (const auto &tab : groups)
        for (const auto &p : tab->panes) {
            ++panes;
            if (p->term && p->term->alive())
                ++live;
            blocks += p->blocks.size();
            for (const auto &b : p->blocks) {
                retained += b.output.size() + b.command.size() + b.cwd.size();
                if (b.output_truncated)
                    ++clipped;
            }
        }

    auto *content = pad(column(14), 18);
    auto *d = dialog(win, "Temper · Debug dashboard", 490, 570, content);
    add(content, label("Runtime snapshot", "title"));
    auto *cards = column(10);
    add(content, scroll(cards));
    std::ostringstream report;
    report << "Temper runtime snapshot\n";
    auto section = [&](const char *title) {
        auto *card = add(cards, styled(column(5), "card"));
        add(card, label(title, "accent"));
        report << '\n' << title << '\n';
        return card;
    };
    auto metric = [&](GtkWidget *card, const char *name, const string &value) {
        auto *r = add(card, row(8));
        add(r, expand(label(name)));
        auto *text = add(r, label(value, "monospace"));
        gtk_label_set_ellipsize(GTK_LABEL(text), PANGO_ELLIPSIZE_NONE);
        report << name << "  " << value << '\n';
    };
    auto *window = section("Workspace");
    metric(window, "Tabs", to_string(groups.size()));
    metric(window, "Panes", to_string(panes));
    metric(window, "Live terminal children", to_string(live));
    metric(window, "Retained blocks", to_string(blocks));
    metric(window, "Retained text bytes", to_string(retained));
    metric(window, "Truncated snapshots", to_string(clipped));
    if (active && active->term) {
        auto *focus = section("Active pane");
        auto *vte = active->term->vte;
        metric(focus, "Grid",
               to_string(vte_terminal_get_column_count(vte)) + " × " +
                   to_string(vte_terminal_get_row_count(vte)));
        metric(focus, "Cell size",
               to_string(vte_terminal_get_char_width(vte)) + " × " +
                   to_string(vte_terminal_get_char_height(vte)) + " px");
        metric(focus, "Unread blocks", to_string(active->unread));
        metric(focus, "Inline media", media_pty(vte) ? to_string(media_images(vte)) + " retained" : "Off");
        metric(focus, "SIXEL",
               vte_terminal_get_enable_sixel(vte) ? "Native VTE"
               : media_pty(vte)                   ? "Temper"
                                                  : "Unavailable");
    }
    auto *process = section("Process");
    metric(process, "GTK",
           version(gtk_get_major_version(), gtk_get_minor_version(), gtk_get_micro_version()));
    metric(process, "VTE",
           version(vte_get_major_version(), vte_get_minor_version(), vte_get_micro_version()));
    metric(process, "Resident memory", resident());
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        metric(process, "Peak resident memory", to_string(usage.ru_maxrss) + " KiB");
        auto millis = [](const timeval &t) { return t.tv_sec * 1000 + t.tv_usec / 1000; };
        metric(process, "CPU time", to_string(millis(usage.ru_utime) + millis(usage.ru_stime)) + " ms");
    }
    auto *actions = add(content, row(10));
    auto *note = add(actions, expand(label("No paths, commands or output", "muted")));
    add(actions, button("Copy report", [note, snapshot = report.str()] {
            copy(note, snapshot);
            gtk_label_set_text(GTK_LABEL(note), "Report copied");
        }));
    add(actions, button("Close", [d] { gtk_window_destroy(d); }));
    gtk_window_present(d);
}
} // namespace temper

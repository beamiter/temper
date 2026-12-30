#include "report.hpp"
#include "ui.hpp"
#include <algorithm>
#include <memory>
#include <stdexcept>

namespace temper {
namespace {
using namespace std;
using namespace ui;
enum class Request { Preview, Copy, Save };

struct Report {
    function<Selection()> current;
    ReportStyle style = ReportStyle::Redacted;
    bool json = false;
    ReviewIds ids;
    string data;
    vector<size_t> offsets;
    size_t page = 0, revision = 0;
    GtkWidget *body, *viewport, *pages, *prev, *next, *clipboard, *save, *status, *warning;

    void show(size_t index) {
        if (!current || offsets.empty() || index >= offsets.size() - 1)
            return;
        page = index;
        auto start = offsets[page];
        gtk_label_set_text(GTK_LABEL(body), data.substr(start, offsets[page + 1] - start).c_str());
        gtk_adjustment_set_value(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(viewport)), 0);
        auto summary = "Page " + to_string(page + 1) + " of " + to_string(offsets.size() - 1) + "  ·  " +
                       to_string(data.size()) + " bytes";
        gtk_label_set_text(GTK_LABEL(pages), summary.c_str());
        gtk_widget_set_sensitive(prev, page > 0);
        gtk_widget_set_sensitive(next, page + 2 < offsets.size());
    }

    void clear_preview() {
        data.clear();
        offsets.clear();
        for (auto *w : {body, pages, status})
            gtk_label_set_text(GTK_LABEL(w), "");
        gtk_widget_set_tooltip_text(status, nullptr);
        for (auto *w : {prev, next, clipboard, save})
            gtk_widget_set_sensitive(w, false);
    }

    void perform(Request action) {
        bool original = style == ReportStyle::Original;
        if (!current || (action != Request::Preview && data.empty()) || (action == Request::Copy && original))
            return;
        auto token = ++revision;
        if (action == Request::Preview) {
            clear_preview();
            auto note = original ? "Unredacted content. Copying disabled. Check all pages before saving."
                        : style == ReportStyle::Commands
                            ? "Commands and exit codes only. Redaction may miss secrets."
                            : "Redaction may miss secrets. Review every page before copying or saving.";
            gtk_label_set_text(GTK_LABEL(warning), note);
        }
        try {
            auto resolve = current;
            auto items = resolve();
            if (!current || revision != token)
                return;
            ReviewIds found;
            if (items.empty() || find(items.begin(), items.end(), nullptr) != items.end())
                throw runtime_error("Selection unavailable. Reopen the preview.");
            for (auto *item : items)
                found.push_back(item->id);
            if (!ids.empty() && ids != found)
                throw runtime_error("Selection changed. Reopen the preview.");
            ids = std::move(found);
            auto rendered = export_report(items, json, style);
            if (rendered.size() > 8 * 1024 * 1024 || rendered.empty() ||
                !g_utf8_validate(rendered.data(), rendered.size(), nullptr))
                throw runtime_error("Preview requires valid UTF-8 up to 8 MiB.");
            if (action != Request::Preview) {
                if (data != rendered)
                    throw runtime_error("Report changed. Reopen the preview.");
                string message = "Copied the complete redacted report.";
                if (action == Request::Save)
                    message = "Saved " + write_report(data, json);
                else
                    ui::copy(body, data);
                if (current && revision == token) {
                    gtk_label_set_text(GTK_LABEL(status), message.c_str());
                    gtk_widget_set_tooltip_text(status, message.c_str());
                }
                return;
            }
            data = std::move(rendered);
            offsets.push_back(0);
            while (offsets.back() < data.size()) {
                auto end = min(offsets.back() + 65536, data.size());
                while (end < data.size() && (data[end] & 0xc0) == 0x80)
                    --end;
                offsets.push_back(end);
            }
            show(0);
            gtk_widget_set_sensitive(save, true);
            gtk_widget_set_sensitive(clipboard, !original);
        } catch (const exception &e) {
            if (current && revision == token) {
                clear_preview();
                gtk_label_set_text(GTK_LABEL(status), e.what());
            }
        }
    }
};
} // namespace

void preview_report(GtkWindow *parent, function<Selection()> current) {
    auto r = make_shared<Report>();
    r->current = std::move(current);
    auto *root = pad(column(10), 16);
    auto *window = dialog(parent, "Export preview", 800, 560, root);
    auto *controls = add(root, row());
    auto choice = [&](const char *name, GtkToggleButton *group, Action select) {
        auto *w = GTK_TOGGLE_BUTTON(add(controls, gtk_toggle_button_new_with_label(name)));
        gtk_toggle_button_set_group(w, group);
        gtk_toggle_button_set_active(w, !group);
        connect(GTK_WIDGET(w), "toggled", [r, w, select] {
            if (gtk_toggle_button_get_active(w) && r->current) {
                select();
                r->perform(Request::Preview);
            }
        });
        return w;
    };
    auto *styles = choice("Redacted", nullptr, [r] { r->style = ReportStyle::Redacted; });
    choice("Commands", styles, [r] { r->style = ReportStyle::Commands; });
    choice("Original", styles, [r] { r->style = ReportStyle::Original; });
    add(controls, expand(label("")));
    auto *formats = choice("Markdown", nullptr, [r] { r->json = false; });
    choice("JSON", formats, [r] { r->json = true; });
    r->warning = add(root, label("", "warning"));
    gtk_label_set_wrap(GTK_LABEL(r->warning), true);
    gtk_label_set_ellipsize(GTK_LABEL(r->warning), PANGO_ELLIPSIZE_NONE);
    // Keep the text nonselectable so every clipboard path revalidates the report.
    r->body = styled(gtk_label_new(""), "monospace");
    gtk_widget_set_name(r->body, "temper-report-page");
    gtk_label_set_wrap(GTK_LABEL(r->body), true);
    gtk_label_set_wrap_mode(GTK_LABEL(r->body), PANGO_WRAP_CHAR);
    gtk_label_set_xalign(GTK_LABEL(r->body), 0);
    gtk_label_set_yalign(GTK_LABEL(r->body), 0);
    r->viewport = add(root, scroll(r->body));
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(r->viewport), GTK_POLICY_EXTERNAL,
                                   GTK_POLICY_AUTOMATIC);
    auto *nav = add(root, row());
    r->prev = add(nav, button("Previous page", [r] { r->show(r->page ? r->page - 1 : 0); }));
    r->next = add(nav, button("Next page", [r] { r->show(r->page + 1); }));
    r->pages = add(nav, expand(label("", "caption")));
    r->clipboard = add(nav, button("Copy report", [r] { r->perform(Request::Copy); }));
    r->save = add(nav, button("Save report", [r] { r->perform(Request::Save); }));
    add(nav, button("Close", [window] { gtk_window_destroy(window); }));
    r->status = add(root, label(""));
    connect(GTK_WIDGET(window), "unmap", [r] {
        r->current = {};
        r->clear_preview();
    });
    r->perform(Request::Preview);
    gtk_window_present(window);
}
} // namespace temper

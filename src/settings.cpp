#include "themes.hpp"
#include "wallpaper.hpp"
#include "window.hpp"
#include <algorithm>
#include <cmath>

namespace temper {
namespace {
using namespace ui;
using std::string;

// Collect edits on Apply. Only touch changed fields, so a file monitor
// reload while the dialog is open is preserved for all other settings.
struct Form {
    const Config &initial;
    GtkWidget *pages;
    GtkWidget *content{};
    GtkWidget *section{};
    std::vector<std::function<void(Config &)>> edits;

    Form(const Config &cfg, GtkWidget *stack) : initial(cfg), pages(stack) {}
    void page(const char *name) {
        content = pad(column(12), 8);
        gtk_stack_add_titled(GTK_STACK(pages), scroll(content), name, name);
    }
    void group(const char *name) {
        section = add(content, styled(column(8), "card"));
        add(section, label(name, "accent"));
    }
    void field(const char *name, GtkWidget *input) {
        auto *line = add(section, row(14));
        add(line, expand(label(name)));
        gtk_widget_set_valign(input, GTK_ALIGN_CENTER);
        gtk_accessible_update_property(GTK_ACCESSIBLE(input), GTK_ACCESSIBLE_PROPERTY_LABEL, name, -1);
        add(line, input);
    }
    void toggle(const char *name, bool Config::*member) {
        auto *w = gtk_switch_new();
        const bool before = initial.*member;
        gtk_switch_set_active(GTK_SWITCH(w), before);
        field(name, w);
        edits.emplace_back([=](Config &c) {
            bool value = gtk_switch_get_active(GTK_SWITCH(w));
            if (before != value)
                c.*member = value;
        });
    }
    template <typename T>
    void number(const char *name, T Config::*member, double lo, double hi, double step) {
        auto *w = gtk_spin_button_new_with_range(lo, hi, step);
        const auto before = initial.*member;
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(w), before);
        gtk_widget_set_size_request(w, 150, -1);
        field(name, w);
        edits.emplace_back([=](Config &c) {
            gtk_spin_button_update(GTK_SPIN_BUTTON(w));
            auto value = static_cast<T>(gtk_spin_button_get_value(GTK_SPIN_BUTTON(w)));
            if (std::abs(value - before) > 1e-8)
                c.*member = value;
        });
    }
    GtkWidget *text(const char *name, string Config::*member, const char *hint = "") {
        auto *w = gtk_entry_new();
        const auto before = initial.*member;
        gtk_editable_set_text(GTK_EDITABLE(w), before.c_str());
        gtk_entry_set_placeholder_text(GTK_ENTRY(w), hint);
        gtk_widget_set_size_request(w, 260, -1);
        field(name, w);
        edits.emplace_back([=](Config &c) {
            string value = gtk_editable_get_text(GTK_EDITABLE(w));
            if (before != value)
                c.*member = std::move(value);
        });
        return w;
    }
    GtkWidget *color(const char *name, string Config::*member) {
        auto *entry = text(name, member, "Use theme");
        auto *line = gtk_widget_get_parent(entry);
        add(line, icon("color-select-symbolic", "Choose color", [entry] {
                g_autoptr(GtkColorDialog) picker = gtk_color_dialog_new();
                gtk_color_dialog_set_with_alpha(picker, false);
                GdkRGBA current;
                bool valid = gdk_rgba_parse(&current, gtk_editable_get_text(GTK_EDITABLE(entry)));
                gtk_color_dialog_choose_rgba(
                    picker, GTK_WINDOW(gtk_widget_get_root(entry)), valid ? &current : nullptr, nullptr,
                    [](GObject *source, GAsyncResult *result, gpointer data) {
                        g_autoptr(GdkRGBA) color =
                            gtk_color_dialog_choose_rgba_finish(GTK_COLOR_DIALOG(source), result, nullptr);
                        if (color && gtk_widget_get_root(GTK_WIDGET(data)))
                            gtk_editable_set_text(GTK_EDITABLE(data),
                                                  take(gdk_rgba_to_string(color)).c_str());
                        g_object_unref(data);
                    },
                    g_object_ref(entry));
            }));
        return entry;
    }
    void select(const char *name, string Config::*member, Strings options) {
        const auto before = initial.*member;
        if (std::ranges::find(options, before) == options.end())
            options.push_back(before);
        auto *choices = gtk_string_list_new(nullptr);
        for (auto &s : options) {
            auto display = member == &Config::welcome_theme ? wallpaper_title(s) : s;
            gtk_string_list_append(choices, display.c_str());
        }
        auto *w = gtk_drop_down_new(G_LIST_MODEL(choices), nullptr);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(w), std::ranges::find(options, before) - options.begin());
        gtk_widget_set_size_request(w, 164, -1);
        field(name, w);
        edits.emplace_back([=](Config &c) {
            auto i = gtk_drop_down_get_selected(GTK_DROP_DOWN(w));
            if (i < options.size() && options[i] != before)
                c.*member = options[i];
        });
    }
};
} // namespace

void Window::settings() {
    if (launch.safe) {
        notify("Settings are unavailable in safe mode");
        return;
    }
    auto *box = pad(column(12), 16);
    auto *d = dialog(win, "Settings", 610, 640, box);
    auto *switcher = add(box, gtk_stack_switcher_new());
    gtk_widget_set_halign(switcher, GTK_ALIGN_CENTER);
    auto *pages = add(box, expand(gtk_stack_new(), true));
    gtk_stack_switcher_set_stack(GTK_STACK_SWITCHER(switcher), GTK_STACK(pages));
    Form f(cfg, pages);
    f.page("Terminal");
    f.group("New tabs");
    f.select("Default view", &Config::terminal_mode, {"unified", "shell", "block", "chat"});
    f.text("Shell", &Config::shell);
    f.toggle("Inline media in new local shells", &Config::terminal_media);
    f.toggle("Show welcome on startup", &Config::show_welcome_on_startup);
    f.group("Text and color");
    f.select("Theme", &Config::theme, themes());
    f.text("Font", &Config::font, "Monospace 12");
    f.number("Font scale", &Config::font_scale, .1, 10, .05);
    f.number("Opacity", &Config::opacity, .01, 1, .01);
    f.group("Scrollback");
    f.number("Lines per pane", &Config::scrollback, 0, 1000000, 100);
    f.number("Visible blocks", &Config::max_visible_blocks, 1, 100000, 1);
    f.toggle("Compact block layout", &Config::block_compact);
    f.group("Terminal color overrides");
    add(f.section, label("Enter a CSS color such as #ffcc88 or leave blank for the theme.", "muted"));
    const std::array colors{f.color("Foreground", &Config::foreground),
                            f.color("Background", &Config::background), f.color("Cursor", &Config::cursor),
                            f.color("Text under cursor", &Config::cursor_foreground)};
    add(f.section, button("Use theme colors", [colors] {
            for (auto *entry : colors)
                gtk_editable_set_text(GTK_EDITABLE(entry), "");
        }));

    f.page("Workspace");
    f.group("Tabs and sidebar");
    f.select("Tab position", &Config::tab_placement, {"sidebar", "top"});
    f.toggle("Show sidebar", &Config::sidebar_visible);
    f.select("Startup panel", &Config::sidebar_view, {"tabs", "files"});
    f.text("Sidebar and top bar font size", &Config::chrome_font_size, "14px");
    f.number("Sidebar and top bar scale", &Config::chrome_font_scale, .1, 10, .05);
    f.number("Sidebar width", &Config::sidebar_width, 120, 800, 1);
    f.toggle("Bottom status bar", &Config::bottom_bar);
    f.group("Wallpaper");
    f.select("Scene", &Config::welcome_theme, wallpaper_names());
    f.toggle("Keep background", &Config::workspace_wallpaper);
    f.toggle("Animate wallpaper", &Config::wallpaper_animation);
    f.group("Companion");
    f.toggle("Enable Eva", &Config::eva_companion_enabled);

    f.page("Privacy & AI");
    f.group("History and notifications");
    f.toggle("Save command history", &Config::command_history_enabled);
    add(f.section, label("Turning this off keeps existing records on disk.", "muted"));
    f.toggle("Notify when long commands finish", &Config::notify_long_blocks);
    f.number("Threshold in milliseconds", &Config::notify_long_block_threshold_ms, 0, 86400000, 1000);
    f.group("AI assistant");
    f.toggle("Enable AI", &Config::ai_enabled);
    f.toggle("Allow sharing command context", &Config::ai_share_command_context);
    f.select("Provider", &Config::ai_provider, {"openai", "anthropic"});
    f.text("API base URL", &Config::ai_base_url, "Provider default");
    f.text("Model", &Config::ai_model, "Provider default");
    f.number("Response token limit", &Config::ai_max_tokens, 64, 32768, 64);

    f.page("Shortcuts");
    f.group("Keyboard shortcuts");
    add(f.section, label("Edit [keybindings] in the configuration file to customize shortcuts.", "muted"));
    for (const auto &cmd : commands) {
        if (!cmd.keys.empty())
            f.field(cmd.title.c_str(), label(cmd.keys, "monospace"));
    }
    auto *footer = add(box, row(8));
    add(footer, button("Copy config path", [this, box] { copy(box, launch.config); }, launch.config.c_str()));
    auto *error = add(footer, expand(label("", "bad")));
    for (auto *entry : colors)
        g_signal_connect_object(entry, "changed", G_CALLBACK(+[](GtkEditable *, GtkLabel *message) {
                                    gtk_label_set_text(message, "");
                                }),
                                error, G_CONNECT_DEFAULT);
    add(footer, button("Cancel", [d] { gtk_window_destroy(d); }));
    auto apply_changes = [this, d, error, edits = std::move(f.edits)] {
        Config next = cfg;
        for (auto &edit : edits)
            edit(next);
        try {
            next.chrome_pixels();
            next.validate_colors();
        } catch (const std::exception &e) {
            gtk_label_set_text(GTK_LABEL(error), e.what());
            return;
        }
        auto *shell = g_find_program_in_path(next.shell.c_str());
        if (!shell || next.font.find_first_not_of(" \t") == string::npos) {
            gtk_label_set_text(GTK_LABEL(error), shell ? "Enter a font" : "Shell not found");
            g_free(shell);
            return;
        }
        g_free(shell);
        cfg = std::move(next);
        save();
        gtk_window_destroy(d);
    };
    add(footer, styled(button("Apply", std::move(apply_changes)), "suggested-action"));
    gtk_window_present(d);
}
} // namespace temper

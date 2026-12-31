#include "window.hpp"
#include "blocks.hpp"
#include "gitbar.hpp"
#include "phone.hpp"
#include "wallpaper.hpp"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <sstream>

namespace temper {
using namespace std;
using namespace ui;

namespace {
constexpr auto style = R"CSS(
window { background:#111720; color:#e3e8ef; }
headerbar { background:#18212e; color:#eef3fb; box-shadow:0 1px #2b3541; }
button { border-radius:7px; padding:5px 10px; font-weight:500; }
button.flat { padding:4px 7px; }
button:hover { background-color:alpha(#9eb7cf,.15); }
button.suggested-action { background:#e69456; color:#161c26; font-weight:bold; }
button.suggested-action:disabled { background:#39465a; color:#b4bfce; }
label.error { color:#ff978c; }
entry { border-radius:7px; }
.sidebar { background:#171f2b; border-right:1px solid #2e3846; }
.file-tree .directory { color:#b5d9ff; }
.file-tree button.flat, .file-tree menubutton > button { padding:3px 5px; min-width:18px; }
.file-tree entry { padding:4px 7px; }
.sidehead { color:#96a8bd; font-weight:bold; font-size:11px; letter-spacing:1.2px; }
.drop-left {box-shadow: inset 5px 0 #ffac70;} .drop-right {box-shadow: inset -5px 0 #ffac70;}
.drop-top {box-shadow: inset 0 5px #ffac70;} .drop-bottom {box-shadow: inset 0 -5px #ffac70;}
.tab-active { background:#2c3949; border-radius:8px; color:#fff; box-shadow:inset 3px 0 #ffac70; }
.tab-inactive { color:#b6c5d6; }
.navigation,.pane-header { padding:4px 8px; background:alpha(#192332,.91); }
.pane-header { background:#202a39; color:#afbdd0; }
.focused .pane-header { color:#ffc994; }
paned.split>separator { min-height:3px; min-width:3px; background:#3a485c; }
.footer { color:#a8bacf; padding:7px 12px; background:#192332; font-size:12px; }
.card { padding:9px 13px; background:alpha(#18212e,.96); border:1px solid #3a4757; border-radius:10px; }
.block-compact > .card { padding:4px 8px; }
.card.selected { border-color:#f2ae73; }
.bubble { background:#32425a; border-radius:16px; }
.muted,.caption { color:#a8b6c9; font-size:12px; }
.good { color:#90d9ad; } .bad { color:#ff978c; }
.toast { background:#304259; padding:10px 18px; border-radius:16px; box-shadow:0 4px 12px alpha(black,.32); }
.welcome { background:alpha(#101a28,.85); border-radius:16px; border:1px solid alpha(white,.16); padding:24px; }
.accent { color:#ffb77a; font-weight:bold; }
.title { font-weight:700; font-size:24px; }
vte-terminal { padding:9px 12px; background:transparent; }
)CSS";
}

Window::Window(GtkApplication *application, Launch request) : launch(std::move(request)), app(application) {
    string warning;
    if (launch.safe) {
        cfg.shell = "/bin/sh";
        cfg.command_history_enabled = cfg.eva_companion_enabled = cfg.ai_enabled = false;
        cfg.sidebar_visible = cfg.workspace_wallpaper = cfg.show_welcome_on_startup = false;
    } else {
        try {
            cfg = load_config(launch.config);
        } catch (const exception &e) {
            warning = string("Using defaults · ") + e.what();
        }
    }
    auto *provider = gtk_css_provider_new();
    gtk_css_provider_load_from_string(provider, style);
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(provider),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(provider);
    g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", true, nullptr);
    zoom_style = gtk_css_provider_new();
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(zoom_style),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
    win = GTK_WINDOW(gtk_application_window_new(app));
    gtk_window_set_icon_name(win, "io.github.beamiter.Temper");
    gtk_window_set_default_size(win, 1160, 740);
    build();
    auto restored = launch.restore && !launch.safe && restore();
    if (!restored)
        new_tab(launch.mode, launch.cwd, launch.command);
    if (cfg.sidebar_view == "files")
        sidebar_files(true);
    apply();
    gtk_window_present(win);
    gtk_widget_grab_focus(active()->term->widget());
    install_eva();
    if (!warning.empty())
        notify(warning);
    if (!restored && cfg.show_welcome_on_startup && launch.session && !launch.safe)
        show_welcome();
    timer = g_timeout_add(
        400,
        [](void *data) -> gboolean {
            auto *self = static_cast<Window *>(data);
            if (!self->closing)
                self->tick();
            return G_SOURCE_CONTINUE;
        },
        this);
    motion = g_timeout_add(
        50,
        [](void *data) -> gboolean {
            auto *self = static_cast<Window *>(data);
            if (!self->closing)
                self->animate();
            return G_SOURCE_CONTINUE;
        },
        this);
}
Window::~Window() {
    closing = true;
    if (zoom_save) {
        g_source_remove(zoom_save);
        try {
            save_config(launch.config, cfg);
        } catch (const exception &e) {
            g_warning("Could not persist zoom: %s", e.what());
        }
    }
    gtk_style_context_remove_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(zoom_style));
    g_object_unref(zoom_style);
    if (timer)
        g_source_remove(timer);
    if (motion)
        g_source_remove(motion);
}
void Window::build() {
    bar = gtk_header_bar_new();
    gtk_window_set_titlebar(win, bar);
    auto left = [this](GtkWidget *w) { gtk_header_bar_pack_start(GTK_HEADER_BAR(bar), w); };
    auto right = [this](GtkWidget *w) { gtk_header_bar_pack_end(GTK_HEADER_BAR(bar), w); };
    left(icon("sidebar-show-symbolic", "Toggle sidebar   Ctrl+\\", [this] {
        cfg.sidebar_visible = !cfg.sidebar_visible;
        save();
    }));
    left(icon("tab-new-symbolic", "New tab   Ctrl+Shift+T", [this] { new_tab(); }));
    left(icon("view-dual-symbolic", "Split left/right   Ctrl+Shift+E",
              [this] { split(GTK_ORIENTATION_HORIZONTAL); }));
    left(icon("view-more-symbolic", "Split top/bottom   Ctrl+Shift+D",
              [this] { split(GTK_ORIENTATION_VERTICAL); }));
    brand = styled(row(0), "linked");
    for (string name : {"Shell", "Unified", "Block", "Chat"}) {
        auto mode = name;
        mode[0] = g_ascii_tolower(mode[0]);
        add(brand, button(name, [this, mode] { new_tab(mode); }, ("New " + name + " tab").c_str()));
    }
    gtk_header_bar_set_title_widget(GTK_HEADER_BAR(bar), brand);
    right(icon("emblem-system-symbolic", "Settings   Ctrl+Shift+O", [this] { settings(); }));
    if (!launch.safe && phone_enabled())
        right(phone_control(
            win,
            [this]() -> shared_ptr<Terminal> {
                auto *p = active();
                return !closing && p && !p->external && !current->privacy && !welcome ? p->term : nullptr;
            },
            [this](string message) {
                if (!closing)
                    notify(message);
            },
            [this]() -> PhoneCards {
                auto *p = active();
                if (p && (p->mode == "block" || p->mode == "chat"))
                    return {&p->blocks, p->list};
                return {};
            }));
    right(eva_button = button("Eva", [this] { show_eva(); }));
    right(icon("edit-find-symbolic", "Find   Ctrl+Shift+F", [this] { search(); }));
    right(icon("system-run-symbolic", "Command palette   Ctrl+Shift+P", [this] { palette(); }));

    auto *main = column(0);
    gtk_window_set_child(win, main);
    auto *body = add(main, expand(row(0), true));
    sidebar = add(body, styled(column(6), "sidebar"));
    gtk_widget_set_hexpand(sidebar, false);
    auto *switcher = add(sidebar, pad(row(4), 8));
    add(switcher, expand(button("Tabs", [this] { sidebar_files(false); })));
    add(switcher, expand(button("Files", [this] { sidebar_files(true, true); })));
    add(switcher, icon("list-add-symbolic", "New tab", [this] { new_tab(); }));
    side_tabs = add(sidebar, column(8));
    filter = add(side_tabs, pad(gtk_entry_new(), 8));
    gtk_entry_set_placeholder_text(GTK_ENTRY(filter), "Filter tabs");
    gtk_entry_set_icon_from_icon_name(GTK_ENTRY(filter), GTK_ENTRY_ICON_PRIMARY, "edit-find-symbolic");
    connect(filter, "changed", [this] {
        tab_query = gtk_editable_get_text(GTK_EDITABLE(filter));
        refresh_tabs();
    });
    connect(filter, "activate", [this] {
        if (tab_query.find_first_not_of(" \t") == string::npos)
            return;
        Tab *one = nullptr;
        for (auto &t : groups)
            if (matches(t.get())) {
                if (one)
                    return;
                one = t.get();
            }
        if (one)
            focus(one->current);
    });
    auto *section = add(side_tabs, pad(row(), 9));
    add(section, expand(label("WORKSPACE", "sidehead")));
    add(section, icon("document-edit-symbolic", "Rename tab", [this] { rename(); }));
    tabs = column(4);
    add(side_tabs, scroll(pad(tabs, 7)));
    filebox = add(sidebar, column());
    visible(filebox, false);
    auto *tools = add(sidebar, pad(column(3), 8));
    for (auto [name, action] :
         vector<pair<string, Action>>{{"Command history", [this] { palette("@"); }},
                                      {"Workflows", [this] { palette(":"); }},
                                      {"CLI sessions",
                                       [this] {
                                           if (!launch.safe)
                                               for (const auto &cmd : commands)
                                                   if (cmd.id == "open_managed_sessions")
                                                       return cmd.run();
                                       }},
                                      {"Connect over SSH", [this] { ssh(); }},
                                      {"Ask AI", [this] { ai(); }}}) {
        auto *b = add(tools, styled(button(name, action), "flat"));
        gtk_label_set_xalign(GTK_LABEL(gtk_button_get_child(GTK_BUTTON(b))), 0);
    }
    auto *frame = add(body, expand(column(0), true));
    top = row(4);
    drop_tabs(tabs);
    drop_tabs(top);
    auto *topscroll = add(frame, gtk_scrolled_window_new());
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(topscroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(topscroll), top);
    workspace = add(frame, expand(gtk_overlay_new(), true));
    wall = gtk_drawing_area_new();
    gtk_overlay_set_child(GTK_OVERLAY(workspace), wall);
    background();
    stack = expand(gtk_stack_new(), true);
    gtk_overlay_add_overlay(GTK_OVERLAY(workspace), stack);
    toast = styled(label(""), "toast");
    gtk_widget_set_can_target(toast, false);
    gtk_widget_set_halign(toast, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(toast, GTK_ALIGN_END);
    gtk_widget_set_margin_bottom(toast, 16);
    gtk_overlay_add_overlay(GTK_OVERLAY(workspace), toast);
    visible(toast, false);
    footer = add(main, styled(row(10), "footer"));
    add(footer, label("TEMPER", "accent"));
    status = add(footer, expand(label("")));
    add(footer, label("", "good"));
    for (auto *zone : {bar, sidebar, topscroll, workspace}) {
        if (zone != workspace)
            styled(zone, "temper-controls");
        auto *wheel = gtk_event_controller_scroll_new(GtkEventControllerScrollFlags(
            GTK_EVENT_CONTROLLER_SCROLL_VERTICAL | GTK_EVENT_CONTROLLER_SCROLL_DISCRETE));
        gtk_event_controller_set_propagation_phase(wheel, GTK_PHASE_CAPTURE);
        g_signal_connect(
            wheel, "scroll",
            G_CALLBACK(+[](GtkEventControllerScroll *event, double, double dy, Window *self) -> gboolean {
                auto *controller = GTK_EVENT_CONTROLLER(event);
                auto mods = gtk_event_controller_get_current_event_state(controller) &
                            gtk_accelerator_get_default_mod_mask();
                if (self->closing || mods != GDK_CONTROL_MASK)
                    return false;
                self->scroll_zoom(gtk_event_controller_get_widget(controller) != self->workspace, dy);
                return true;
            }),
            this);
        gtk_widget_add_controller(zone, wheel);
    }
    auto *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed",
                     G_CALLBACK(+[](GtkEventControllerKey *keys, guint k, guint code, GdkModifierType state,
                                    Window *self) -> gboolean {
                         auto time = gtk_event_controller_get_current_event_time(GTK_EVENT_CONTROLLER(keys));
                         return self->card_enter.repeat(k, code, time) || self->key(k, code, state);
                     }),
                     this);
    g_signal_connect(
        keys, "key-released",
        G_CALLBACK(+[](GtkEventControllerKey *keys, guint k, guint code, GdkModifierType, Window *self) {
            // Controller resets on focus changes can synthesize a release.
            auto *event = gtk_event_controller_get_current_event(GTK_EVENT_CONTROLLER(keys));
            if (event && gdk_event_get_event_type(event) == GDK_KEY_RELEASE &&
                gdk_key_event_get_keycode(event) == code)
                self->card_enter.release(k, code, gdk_event_get_time(event));
        }),
        this);
    gtk_widget_add_controller(GTK_WIDGET(win), keys);
    // Per-widget gestures do not see presses on siblings. Count every button
    // press before its target handles it, including gaps and close buttons.
    auto *pointer = gtk_event_controller_legacy_new();
    gtk_event_controller_set_propagation_phase(pointer, GTK_PHASE_CAPTURE);
    g_signal_connect(pointer, "event",
                     G_CALLBACK(+[](GtkEventControllerLegacy *, GdkEvent *event, Window *self) -> gboolean {
                         if (gdk_event_get_event_type(event) == GDK_BUTTON_PRESS)
                             ++self->pointer_press;
                         return false;
                     }),
                     this);
    gtk_widget_add_controller(GTK_WIDGET(win), pointer);
    g_signal_connect(win, "close-request", G_CALLBACK(+[](GtkWindow *, Window *self) -> gboolean {
                         if (self->closing)
                             return true;
                         auto finish = [self] { self->finish_close(); };
                         for (auto &tab : self->groups)
                             for (auto &p : tab->panes)
                                 if (p->term->busy()) {
                                     self->confirm("Close the window and stop its active processes?", finish);
                                     return true;
                                 }
                         finish();
                         return true;
                     }),
                     this);
}
void Window::apply_zoom() {
    const auto controls = cfg.chrome_pixels();
    auto px = [](double n) {
        char buf[G_ASCII_DTOSTR_BUF_SIZE];
        return string(g_ascii_formatd(buf, sizeof buf, "%.2f", n)) + "px";
    };
    string css = ".temper-controls { font-size:" + px(controls) + "; }" +
                 ".temper-controls .sidehead { font-size:" + px(controls * .8) + "; }" +
                 ".temper-controls .caption, .temper-controls .muted { font-size:" + px(controls * .86) +
                 "; }" + ".pane .card, .pane .navigation { font-size:" + px(14 * cfg.font_scale) + "; }" +
                 ".pane .card .caption, .pane .navigation .caption { font-size:" + px(12 * cfg.font_scale) +
                 "; }";
    gtk_css_provider_load_from_string(zoom_style, css.c_str());
    for (auto &tab : groups)
        for (auto &pane : tab->panes)
            vte_terminal_set_font_scale(pane->term->vte, cfg.font_scale);
}

void Window::scroll_zoom(bool controls, double dy) {
    auto &scale = controls ? cfg.chrome_font_scale : cfg.font_scale;
    auto next = clamp(round((scale - dy * .1) * 100) / 100, .1, 10.);
    if (next == scale)
        return;
    scale = next;
    apply_zoom();
    notify(string(controls ? "Toolbar and sidebar   " : "Terminal   ") + to_string(lround(scale * 100)) +
           "%");
    if (launch.safe)
        return;
    // Coalesce wheel ticks so one gesture takes a single backup.
    if (zoom_save)
        g_source_remove(zoom_save);
    zoom_save = g_timeout_add(
        400,
        [](void *data) -> gboolean {
            auto *self = static_cast<Window *>(data);
            self->zoom_save = 0;
            if (!self->closing)
                self->save();
            return G_SOURCE_REMOVE;
        },
        this);
}

void Window::apply() {
    apply_zoom();
    setup_commands();
    visible(sidebar, cfg.sidebar_visible);
    visible(footer, cfg.bottom_bar);
    visible(brand, !launch.safe);
    visible(eva_button, cfg.eva_companion_enabled);
    gtk_widget_set_size_request(sidebar, cfg.sidebar_width, -1);
    auto *scroller = gtk_widget_get_ancestor(top, GTK_TYPE_SCROLLED_WINDOW);
    visible(scroller, cfg.tab_placement == "top");
    for (auto &t : groups)
        for (auto &p : t->panes) {
            p->term->apply(cfg);
            apply_block_density(p->list, cfg.block_compact);
            // GTK caches the background canvas separately from the VTE overlay.
            auto *surface = GTK_OVERLAY(gtk_paned_get_end_child(GTK_PANED(p->divider)));
            gtk_widget_queue_draw(gtk_overlay_get_child(surface));
        }
    gtk_widget_queue_draw(wall);
    refresh_tabs();
    error_code ec;
    mtime = filesystem::last_write_time(launch.config, ec);
}
void Window::reload() {
    if (launch.safe)
        return;
    try {
        auto replacement = load_config(launch.config);
        if (zoom_save) {
            g_source_remove(zoom_save);
            zoom_save = 0;
        }
        cfg = std::move(replacement);
        apply();
        notify("Settings reloaded");
    } catch (const exception &e) {
        notify(e.what());
    }
}
void Window::save() {
    if (zoom_save) {
        g_source_remove(zoom_save);
        zoom_save = 0;
    }
    if (!launch.safe) {
        try {
            save_config(launch.config, cfg);
        } catch (const exception &e) {
            notify(e.what());
        }
    }
    apply();
}
void Window::notify(string text) {
    gtk_label_set_text(GTK_LABEL(toast), text.c_str());
    visible(toast, true);
    notice_until = g_get_monotonic_time() + 3000000;
}
void Window::confirm(string text, Action callback) {
    auto *body = pad(column(18), 22);
    auto *d = dialog(win, "Temper", 380, -1, body);
    auto *prompt = add(body, label(text));
    gtk_label_set_ellipsize(GTK_LABEL(prompt), PANGO_ELLIPSIZE_NONE);
    gtk_label_set_wrap(GTK_LABEL(prompt), true);
    auto *buttons = add(body, row());
    gtk_widget_set_halign(buttons, GTK_ALIGN_END);
    add(buttons, button("Cancel", [d] { gtk_window_destroy(d); }));
    add(buttons, styled(button("Continue",
                               [d, callback] {
                                   gtk_window_destroy(d);
                                   callback();
                               }),
                        "destructive-action"));
    gtk_window_present(d);
}
void Window::rename() {
    auto *body = pad(column(14), 16);
    auto *d = dialog(win, "Rename tab", 370, -1, body);
    auto *e = add(body, gtk_entry_new());
    if (!current->privacy)
        gtk_editable_set_text(GTK_EDITABLE(e), current->custom.c_str());
    gtk_entry_set_max_length(GTK_ENTRY(e), 128);
    auto accept = [this, d, e, tab = current, source = weak_ptr(active()->term)] {
        auto text = string(gtk_editable_get_text(GTK_EDITABLE(e)));
        gtk_window_destroy(d);
        auto owner = source.lock();
        if (closing || !owner || tab != current || active()->term != owner || (text.empty() && tab->privacy))
            return;
        tab->custom = text;
        refresh_tabs();
        dirty = true;
    };
    add(body, styled(button("Save", accept), "suggested-action"));
    connect(e, "activate", accept);
    gtk_window_present(d);
}
void Window::status_line() {
    auto *p = active();
    if (!p || closing)
        return;
    auto *v = p->term->vte;
    auto path = current->privacy ? "Private" : cwd();
    git_status(gtk_widget_get_last_child(footer),
               current->privacy || p->external || launch.safe || !cfg.bottom_bar ? string{} : path);
    auto *home = g_get_home_dir();
    if (path == home || path.starts_with(string(home) + "/"))
        path = "~" + path.substr(strlen(home));
    string result;
    if (p->running)
        result = "Running";
    else if (!p->blocks.empty()) {
        auto &b = p->blocks.back();
        result = "Exit " + to_string(b.status) + "   " + to_string(b.duration_ms) + " ms";
    }
    auto index = ranges::find_if(groups, [this](auto &t) { return t.get() == current; }) - groups.begin() + 1;
    ostringstream line;
    line << p->mode << "    /    " << take(g_utf8_make_valid(path.c_str(), -1)) << "       " << result
         << "       " << vte_terminal_get_column_count(v) << " × " << vte_terminal_get_row_count(v)
         << "     Tab " << index << "/" << groups.size();
    if (current->zoom)
        line << "     Zoomed";
    if (launch.safe)
        line << "     Safe mode";
    gtk_label_set_text(GTK_LABEL(status), line.str().c_str());
    for (auto &pane : current->panes) {
        auto title = pane->mode + "    " + (current->privacy ? "Private" : pane->term->cwd());
        gtk_label_set_text(GTK_LABEL(pane->title), take(g_utf8_make_valid(title.c_str(), -1)).c_str());
    }
}
void Window::tick() {
    if (!active())
        return;
    if (notice_until && g_get_monotonic_time() >= notice_until) {
        visible(toast, false);
        notice_until = 0;
    }
    status_line();
    if (!launch.safe) {
        error_code ec;
        auto latest = filesystem::last_write_time(launch.config, ec);
        if (!ec && latest != mtime) {
            mtime = latest;
            reload();
        }
    }
    auto title = current->title() + " — Temper";
    if (g_strcmp0(gtk_window_get_title(win), title.c_str())) {
        refresh_tabs();
        dirty = true;
    }
    if (dirty && launch.session) {
        dirty = false;
        save_session();
    }
    visible(brand, !launch.safe && gtk_widget_get_width(GTK_WIDGET(win)) > 780);
}
void Window::background() {
    gtk_drawing_area_set_draw_func(
        GTK_DRAWING_AREA(wall),
        [](GtkDrawingArea *, cairo_t *cr, int w, int h, gpointer user) {
            auto &self = *static_cast<Window *>(user);
            if (self.cfg.workspace_wallpaper || self.welcome)
                draw_wallpaper(cr, self.preview_theme.empty() ? self.cfg.welcome_theme : self.preview_theme,
                               w, h, self.seconds, self.mouse_x, self.mouse_y);
        },
        this, nullptr);
    auto *move = gtk_event_controller_motion_new();
    gtk_event_controller_set_propagation_phase(move, GTK_PHASE_CAPTURE);
    g_signal_connect(move, "motion",
                     G_CALLBACK(+[](GtkEventControllerMotion *, double x, double y, Window *self) {
                         self->mouse_x = x;
                         self->mouse_y = y;
                     }),
                     this);
    g_signal_connect(move, "leave", G_CALLBACK(+[](GtkEventControllerMotion *, Window *self) {
                         self->mouse_x = self->mouse_y = -1;
                     }),
                     this);
    gtk_widget_add_controller(workspace, move);
}
void Window::animate() {
    auto now = g_get_monotonic_time(), delta = now - last_tick;
    last_tick = now;
    if (!gtk_window_is_active(win) || !(cfg.workspace_wallpaper || welcome))
        return;
    gboolean motion_enabled = false;
    g_object_get(gtk_settings_get_default(), "gtk-enable-animations", &motion_enabled, nullptr);
    if (!motion_enabled || !cfg.wallpaper_animation) {
        if (cfg.welcome_theme == "daylight" && now / 60000000 != (now - delta) / 60000000)
            gtk_widget_queue_draw(wall);
        return;
    }
    seconds += min(0.12, delta / 1e6);
    gtk_widget_queue_draw(wall);
}
} // namespace temper

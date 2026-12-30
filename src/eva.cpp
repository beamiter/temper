// Local expressions and compact artwork adapted from the companion-host
// expression catalogue vendored by Forge (MIT OR Apache-2.0).
#include "window.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>

namespace temper {
namespace {
using namespace ui;
using std::array;
using std::string;
using std::string_view;

struct Scene {
    const char *name;
    int duration, interval;
    unsigned ink, ground;
    const char *face;
};
constexpr Scene scenes[] = {{"Happy dance", 4800, 80, 0xffe28d, 0x101325, "^ w ^"},
                            {"Angry stomp", 4000, 80, 0xffaa95, 0x230e19, "> ~ <"},
                            {"Quiet", 4500, 400, 0xaeead4, 0x0c1b1d, "- . -"},
                            {"Sleep", 5600, 600, 0xcccdff, 0x101128, "- o -"},
                            {"Firefly chase", 4800, 100, 0xddff87, 0x0a1a22, "o . o"},
                            {"Send love", 4000, 100, 0xff93bf, 0x261025, "^ 3 ^"},
                            {"Star shower", 4800, 100, 0xffdb82, 0x101532, "O o O"},
                            {"Peekaboo", 4000, 200, 0xdfb3ff, 0x20142b, "o _ o"},
                            {"Paper plane", 6000, 120, 0xfff1c6, 0x0d1f39, "o . o"},
                            {"Rain shelter", 5600, 160, 0xffc16d, 0x0c1c2a, "o w o"}};
constexpr const char *skins[] = {"Cat",    "Fox",   "Robot",    "Ghost", "Cursor",
                                 "Beetle", "Night", "Stardust", nullptr};
constexpr array<string_view, 5> faces[] = {
    {R"(  /\   /\)", R"( /  '-'  \)", "(  @@@@@  )", R"( \_     _/ ))", "  (__)_(__)'"},
    {R"( /\     /\)", R"(/..'---'..\)", R"(\  @@@@@  /)", " '._ v _.' /", R"(   /_V_\_.')"},
    {"     o", "  .==|==.", "[| @@@@@ |]", "  '==+=='", "   [_] [_]"},
    {"   .----.", " .'      '.", "(  @@@@@  )", R"(/|       |\)", R"( '._/\_.')"},
    {R"(   |\)", "   | '---.", "  [@@@@@  >", "   |  .--'", R"(   |_/ \)"},
    {" o.     .o", R"(  \.___./)", R"(/| @@@@@ |\)", R"(\|==|:|==|/)", " o-'   '-o"},
    {R"(  /\   /\  .)", R"( /::'-'::\)", "|  @@@@@  |", R"( \_     _/ ))", "  (_)~(_)_'"},
    {"     *", "   .-^-.", "*( @@@@@ )*", R"(  \ . . /)", "   '-*-'"},
};

bool moving() {
    gboolean enabled = true;
    g_object_get(gtk_settings_get_default(), "gtk-enable-animations", &enabled, nullptr);
    return enabled;
}

string portrait(unsigned skin, string_view eyes, bool small = false) {
    if (small) {
        constexpr const char *ears[] = {R"( /\_/\ )", R"(/\   /\)", " .-+-. ",    " .---. ",
                                        R"(  |\__ )", " o._.o ",    R"( /\~/\.)", " .-*-."};
        return string(ears[skin]) + "\n( " + eyes[0] + eyes[2] + eyes[4] + " )\n (u u)'";
    }
    string art;
    for (auto line : faces[skin]) {
        if (!art.empty())
            art += '\n';
        art += line;
    }
    return art.replace(art.find("@@@@@"), 5, eyes);
}

struct Stage {
    int id;
    unsigned skin;
    gint64 start;
    int frame = 0;
};

void paint(GtkDrawingArea *, cairo_t *cr, int w, int h, void *data) {
    auto &stage = *static_cast<Stage *>(data);
    const auto &scene = scenes[stage.id];
    int f = stage.frame;
    int cols = w >= 490 && h >= 355 ? 72 : 44;
    int rows = cols == 72 ? 27 : 20;
    auto color = [&](unsigned rgb, double alpha = 1) {
        cairo_set_source_rgba(cr, (rgb >> 16) / 255., ((rgb >> 8) & 255) / 255., (rgb & 255) / 255., alpha);
    };
    color(scene.ground);
    cairo_paint(cr);
    cairo_select_font_face(cr, "monospace", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    double unit = std::min(w / (cols * .63), h / (rows * 1.2));
    cairo_set_font_size(cr, unit);
    cairo_text_extents_t bounds;
    cairo_text_extents(cr, "M", &bounds);
    double cw = bounds.x_advance, ch = unit * 1.2;
    cairo_translate(cr, (w - cols * cw) / 2, (h - rows * ch) / 2);
    auto text = [&](int x, int y, const string &value, double alpha = 1) {
        color(scene.ink, alpha);
        size_t i = 0;
        while (i < value.size()) {
            auto end = value.find('\n', i);
            cairo_move_to(cr, cw * x, ch * (y + .85));
            cairo_show_text(cr, value.substr(i, end - i).c_str());
            if (end == string::npos)
                break;
            i = end + 1;
            ++y;
        }
    };
    int x = cols / 2 - 6, y = rows - 9;
    string eyes = scene.face;
    text(2, 1, scene.name);
    text(cols - 7, 1, "Esc", .75);
    text(2, y + 5, string(cols - 4, '_'), .5);
    for (int k = 0; k < 25; ++k)
        text((k * 19 + 7) % cols, 3 + k * 17 % (rows - 8), k % 3 == 0 ? "+" : ".", .25);
    switch (stage.id) {
    case 0:
        x += int(8 * std::sin(f * .25));
        y -= int(3 * std::abs(std::sin(f * .38)));
        text(x - 4, y - 1, "*   ~       ~    *");
        text(x + 14, y + 2, f % 6 < 3 ? "o/" : "*");
        break;
    case 1:
        x += f % 6 == 0 ? 1 : 0;
        if (f % 6 > 2)
            y -= 2;
        else
            text(x - 5, y + 4, "((                 ))");
        text(x + 5, y - 2, "!!");
        break;
    case 2:
        text(x - 4, y - 3 + f % 2, ".       ~          .", .6);
        eyes = f % 5 == 0 ? "o . o" : "- . -";
        break;
    case 3:
        text(x + 12, y - 1 - f % 3, "z Z");
        y += f % 2;
        break;
    case 4:
    case 8: {
        int target =
            stage.id == 4 ? int(cols * .45 + cols * .32 * std::sin(f * .18)) : 2 + f * (cols - 9) / 50;
        text(target, 5 + int(2 * std::cos(f * .22)), stage.id == 4 ? (f % 3 ? "*" : "(*)") : "--|_>");
        eyes = target < x + 5 ? "< . <" : "> . >";
        if (stage.id == 4)
            x += (target - x - 5) / 2;
        break;
    }
    case 5:
        for (int i = 0; i < 5; ++i)
            text(x - 5 + i * 5, 4 + (f + i * 2) % (rows - 13), "<3");
        break;
    case 6:
        for (int i = 0; i < 14; ++i)
            text(cols - 2 - (i * 13 + f) % cols, 3 + (i * 5 + f) % (rows - 6), i % 3 ? "*" : "+/");
        break;
    case 7:
        if (f % 6 < 3)
            y += 3;
        else
            text(x + 14, y, "!");
        break;
    case 9:
        for (int i = 0; i < 45; ++i) {
            int a = (17 * i + f) % cols, b = 3 + (i * 7 + f) % (rows - 6);
            if (a < x - 5 || a > x + 16 || b < y - 3)
                text(a, b, "/", .48);
        }
        text(x - 1, y - 3, " .----^----.");
        text(x - 4, y - 2, ".-'___________'-.");
        text(x - 4, y - 1, "             |");
        break;
    }
    if (stage.id == 7) {
        cairo_rectangle(cr, 0, 0, w, ch * (rows - 5));
        cairo_clip(cr);
    }
    text(x, y, portrait(stage.skin, eyes));
}

void perform(GtkWindow *parent, int id, unsigned skin) {
    auto *area = gtk_drawing_area_new();
    auto *window = dialog(parent, scenes[id].name, 680, 460, area);
    auto *stage = new Stage{id, skin, g_get_monotonic_time()};
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(area), paint, stage,
                                   [](void *p) { delete static_cast<Stage *>(p); });
    gtk_widget_add_tick_callback(
        area,
        [](GtkWidget *w, GdkFrameClock *, void *data) -> gboolean {
            auto &s = *static_cast<Stage *>(data);
            const auto &scene = scenes[s.id];
            int ms = (g_get_monotonic_time() - s.start) / 1000;
            if (ms >= scene.duration) {
                gtk_window_destroy(GTK_WINDOW(gtk_widget_get_root(w)));
                return G_SOURCE_REMOVE;
            }
            if (int next = ms / scene.interval; next != s.frame && moving()) {
                s.frame = next;
                gtk_widget_queue_draw(w);
            }
            return G_SOURCE_CONTINUE;
        },
        stage, nullptr);
    gtk_window_fullscreen(window);
    gtk_window_present(window);
}

struct Resident {
    GtkWidget *badge{};
    bool follow = false, show = true;
    unsigned skin = 0;
    gint64 next = 0;
    Action update;
};
} // namespace

void Window::show_eva() {
    if (launch.safe || !cfg.eva_companion_enabled)
        return notify("Eva is disabled");
    auto *pet = static_cast<Resident *>(g_object_get_data(G_OBJECT(workspace), "temper-eva"));
    if (!pet) {
        pet = new Resident;
        g_object_set_data_full(G_OBJECT(workspace), "temper-eva", pet,
                               [](void *p) { delete static_cast<Resident *>(p); });
        auto *badge = pet->badge = styled(pad(gtk_label_new(""), 5), "monospace");
        gtk_widget_set_halign(badge, GTK_ALIGN_START);
        gtk_widget_set_valign(badge, GTK_ALIGN_START);
        gtk_widget_set_can_target(badge, false);
        gtk_widget_set_opacity(badge, .86);
        gtk_overlay_add_overlay(GTK_OVERLAY(workspace), badge);
        pet->update = [this, pet, badge] {
            graphene_rect_t rect{};
            auto *p = active();
            if (closing || !p || !pet->show || !cfg.eva_companion_enabled || p->external ||
                !gtk_widget_compute_bounds(p->term->widget(), workspace, &rect) || rect.size.width < 126 ||
                rect.size.height < 155)
                return visible(badge, false);
            bool small = rect.size.width < 390 || rect.size.height < 300;
            auto now = g_get_real_time() / 1000;
            bool run = p->running;
            bool failed = !run && !p->blocks.empty() && is_failure(p->blocks.back().status);
            bool good = !run && !p->blocks.empty() && p->blocks.back().status == 0 &&
                        now - p->blocks.back().end_ms < 3500;
            auto eyes = failed                         ? "x _ x"
                        : good                         ? "^ w ^"
                        : run                          ? "> . >"
                        : moving() && now % 3600 < 200 ? "- . -"
                                                       : "o w o";
            string status = failed ? "FAIL" : good ? "OK" : run ? "RUN" : "Eva";
            string ink = failed ? "#ff9d94" : good ? "#8fe2b1" : "#ffca93";
            string markup = "<span foreground='" + ink + "' background='#15202e'>" + status + "\n" +
                            take(g_markup_escape_text(portrait(pet->skin, eyes, small).c_str(), -1)) +
                            "</span>";
            if (markup != gtk_label_get_label(GTK_LABEL(badge)))
                gtk_label_set_markup(GTK_LABEL(badge), markup.c_str());
            int bw, bh;
            pango_layout_get_pixel_size(gtk_label_get_layout(GTK_LABEL(badge)), &bw, &bh);
            int x = rect.origin.x, y = rect.origin.y;
            int right = x + rect.size.width - bw - 16, bottom = y + rect.size.height - bh - 26;
            if (right < x || bottom < y)
                return visible(badge, false);
            int px = right, py = bottom;
            if (pet->follow && mouse_x >= x && mouse_y >= y && mouse_x < x + rect.size.width &&
                mouse_y < y + rect.size.height) {
                px = std::clamp(int(mouse_x + 15 > right ? mouse_x - bw - 16 : mouse_x + 15), x, right);
                py = std::clamp(int(mouse_y - bh / 2), y, bottom);
            }
            gtk_widget_set_margin_start(badge, px);
            gtk_widget_set_margin_top(badge, py);
            visible(badge, true);
        };
        gtk_widget_add_tick_callback(
            workspace,
            [](GtkWidget *, GdkFrameClock *clock, void *data) -> gboolean {
                auto *state = static_cast<Resident *>(data);
                auto now = gdk_frame_clock_get_frame_time(clock);
                if (now >= state->next) {
                    state->update();
                    state->next = now + (state->follow ? 50000 : 180000);
                }
                return G_SOURCE_CONTINUE;
            },
            pet, nullptr);
    }
    auto *content = pad(column(12), 20);
    auto *d = dialog(win, "Eva · Local companion", 420, -1, content);
    auto *head = add(content, row(12));
    add(head, expand(label("Eva", "title")));
    auto *choice = add(head, gtk_drop_down_new_from_strings(skins));
    gtk_drop_down_set_selected(GTK_DROP_DOWN(choice), pet->skin);
    g_signal_connect(choice, "notify::selected",
                     G_CALLBACK(+[](GtkDropDown *menu, GParamSpec *, Resident *s) {
                         s->skin = gtk_drop_down_get_selected(menu);
                     }),
                     pet);
    auto *opts = add(content, row(16));
    auto *show = add(opts, gtk_check_button_new_with_label("Show on terminal"));
    auto *follow = add(opts, gtk_check_button_new_with_label("Follow mouse"));
    gtk_check_button_set_active(GTK_CHECK_BUTTON(show), pet->show);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(follow), pet->follow);
    connect(show, "toggled",
            [show, pet] { pet->show = gtk_check_button_get_active(GTK_CHECK_BUTTON(show)); });
    connect(follow, "toggled",
            [follow, pet] { pet->follow = gtk_check_button_get_active(GTK_CHECK_BUTTON(follow)); });
    add(content, label("Full-screen performances   ·   Esc to return", "muted"));
    for (int i = 0; i < 10; i += 2) {
        auto *pair = add(content, row(8));
        gtk_box_set_homogeneous(GTK_BOX(pair), true);
        for (int j = i; j < i + 2; ++j)
            add(pair, button(scenes[j].name, [d, j, pet] { perform(d, j, pet->skin); }));
    }
    add(content, styled(button("Return to terminal", [d] { gtk_window_destroy(d); }), "suggested-action"));
    gtk_window_present(d);
}
} // namespace temper

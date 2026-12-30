// Local expressions and compact artwork adapted from the companion-host
// expression catalogue vendored by Forge (MIT OR Apache-2.0).
#include "eva_conversation.hpp"
#include "eva_dialogue.hpp"
#include "eva_frames.hpp"
#include "eva_handoff.hpp"
#include "eva_inbox.hpp"
#include "eva_link.hpp"
#include "eva_memory.hpp"
#include "eva_plans.hpp"
#include "eva_provider.hpp"
#include "eva_ui.hpp"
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

constexpr const char *shared_id = "temper-shared-eva";
constexpr const char *skin_ids[] = {"cat", "fox", "robot", "ghost", "cursor", "beetle", "night", "stardust"};
constexpr const char *motion_ids[] = {"full", "calm", "static"};

unsigned option(const auto &values, const string &value) {
    auto it = std::ranges::find(values, value);
    return it == std::end(values) ? 0 : unsigned(it - std::begin(values));
}

bool shared_requested() {
    auto *setting = g_getenv("TEMPER_EVA");
    if (setting && string_view(setting) == "local")
        return false;
    if ((setting && string_view(setting) == "shared") || g_getenv("EVA_COMPANION_SOCKET"))
        return true;
    auto *runtime = g_getenv("XDG_RUNTIME_DIR");
    return runtime && g_file_test((string(runtime) + "/jcompanion/eva.sock").c_str(), G_FILE_TEST_EXISTS);
}

// The opaque pane ID and explicit project assignment last for one VTE lifetime.
struct WorkspacePane {
    string id, project;
    string task, host;
    uint64_t command{}, connection{};
    bool bound(const EvaLink &link) const {
        return !task.empty() && connection && connection == link.connection_serial() &&
               host == link.host_id();
    }
    void detach() {
        task.clear();
        command = connection = 0;
    }
};
WorkspacePane &workspace_pane(VteTerminal *vte) {
    constexpr auto key = "temper-eva-pane";
    auto *p = static_cast<WorkspacePane *>(g_object_get_data(G_OBJECT(vte), key));
    if (!p) {
        p = new WorkspacePane;
        p->id = "pane-" + take(g_uuid_string_random());
        g_object_set_data_full(G_OBJECT(vte), key, p,
                               [](gpointer data) { delete static_cast<WorkspacePane *>(data); });
    }
    return *p;
}

// A single native overlay belongs to the window. Passive updates convey no
// paths, keystrokes, terminal contents or selected text.
struct SharedResident {
    GtkWindow *win;
    GtkWidget *area = gtk_drawing_area_new();
    EvaLink link;
    EvaFrames frames{area};
    std::function<VteTerminal *()> terminal, work_target;
    std::shared_ptr<EvaChannel> channel;
    std::function<std::string()> task_dir;
    std::function<unsigned()> running_sequence;
    std::function<void(string)> notice;
    uint64_t context_revision{};
    PangoLayout *layout = gtk_widget_create_pango_layout(area, nullptr);
    guint timer{};
    std::function<std::pair<double, double>()> pointer;
    bool follow_pointer{};
    gint64 active_until{};
    bool dragging{}, closing{};
    string shown, clearing, art;
    EvaRect position{};
    explicit SharedResident(GtkWindow *parent) : win(parent) {
        if (g_strcmp0(g_getenv("TEMPER_EVA_PROTOCOL"), "legacy") != 0)
            link.enable_workspace([this](JsonObject *message) {
                if (auto current = channel; current && matches_pane()) {
                    eva_inbox_observe(current, message);
                    if (g_str_equal(json_object_get_string_member(message, "type"), "agent_handoff"))
                        eva_handoff(win, current, message, task_dir());
                    eva_memory_observe(current, message);
                    eva_conversation_observe(current, message);
                    current->receive(message);
                }
            });
        auto *font = pango_font_description_from_string("Monospace Bold 10");
        pango_layout_set_font_description(layout, font);
        pango_font_description_free(font);
        gtk_widget_set_can_target(area, false);
        gtk_widget_set_focusable(area, false);
        gtk_accessible_update_property(GTK_ACCESSIBLE(area), GTK_ACCESSIBLE_PROPERTY_LABEL, "Shared Eva", -1);
        gtk_drawing_area_set_draw_func(
            GTK_DRAWING_AREA(area),
            +[](GtkDrawingArea *, cairo_t *cr, int w, int h, gpointer data) {
                static_cast<SharedResident *>(data)->draw(cr, w, h);
            },
            this, nullptr);
        auto *input = gtk_event_controller_legacy_new();
        gtk_event_controller_set_propagation_phase(input, GTK_PHASE_CAPTURE);
        g_signal_connect(
            input, "event",
            G_CALLBACK(+[](GtkEventControllerLegacy *, GdkEvent *event, SharedResident *s) -> gboolean {
                switch (gdk_event_get_event_type(event)) {
                case GDK_BUTTON_PRESS:
                case GDK_TOUCH_BEGIN:
                    s->dragging = true;
                    break;
                case GDK_BUTTON_RELEASE:
                case GDK_TOUCH_END:
                case GDK_TOUCH_CANCEL:
                case GDK_GRAB_BROKEN:
                    s->dragging = false;
                    break;
                case GDK_KEY_PRESS:
                case GDK_SCROLL:
                    s->active_until = g_get_monotonic_time() + 650000;
                    break;
                default:
                    break;
                }
                return false;
            }),
            this);
        gtk_widget_add_controller(GTK_WIDGET(win), input);
    }
    ~SharedResident() {
        if (channel)
            channel->invalidate();
        if (timer)
            g_source_remove(timer);
        g_object_unref(layout);
    }
    void draw(cairo_t *cr, int width, int height) {
        if (!shown.empty()) {
            if (shown != link.key() || closing || !terminal() || position.x + position.width > width ||
                position.y + position.height > height)
                return;
            cairo_rectangle(cr, position.x, position.y, position.width, position.height);
            cairo_clip(cr);
            cairo_set_source_rgba(cr, .07, .11, .17, .93);
            cairo_paint(cr);
            cairo_set_source_rgb(cr, 1, .81, .59);
            cairo_move_to(cr, position.x + 5, position.y + 4);
            pango_cairo_show_layout(cr, layout);
        }
        if (!shown.empty() || !clearing.empty())
            frames.painted();
    }
    string expression(bool compact) const {
        auto pose = link.pose();
        const char *eyes = "o w o";
        if (pose == "working" || pose == "thinking")
            eyes = "> . >";
        else if (pose == "sleeping" || pose == "sleepy")
            eyes = "- o -";
        else if (pose == "happy" || pose == "celebrating")
            eyes = "^ w ^";
        else if (pose == "worried" || pose == "failed")
            eyes = "x _ x";
        else if (moving() && link.motion() != "static" &&
                 (g_get_monotonic_time() / 1000) % (link.motion() == "calm" ? 6900 : 3600) < 160)
            eyes = "- . -";
        return portrait(option(skin_ids, link.skin()), eyes, compact);
    }
    EvaRect geometry() {
        const int w = gtk_widget_get_width(area), h = gtk_widget_get_height(area);
        EvaRect viewport{0, 0, double(std::max(w, 1)), double(std::max(h, 1))};
        auto *v = closing ? nullptr : terminal();
        const bool focused = v && gtk_window_is_active(win) && gtk_widget_has_focus(GTK_WIDGET(v));
        const bool active = g_get_monotonic_time() < active_until;
        const bool selecting = dragging || (v && vte_terminal_get_has_selection(v));
        link.focus(focused);
        link.input(active, selecting);
        auto hide = [&] {
            link.geometry(viewport, {}, {viewport});
            return EvaRect{};
        };
        graphene_rect_t rect{};
        if (!focused || active || selecting || !gtk_widget_get_mapped(area) ||
            !gtk_widget_compute_bounds(GTK_WIDGET(v), area, &rect))
            return hide();
        auto *adj = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(v));
        if (!adj || gtk_adjustment_get_value(adj) + gtk_adjustment_get_page_size(adj) + .5 <
                        gtk_adjustment_get_upper(adj))
            return hide();
        double left = std::max(0., std::ceil(double(rect.origin.x))) + 12;
        double top = std::max(0., std::ceil(double(rect.origin.y))) + 12;
        double right = std::min(double(w), std::floor(double(rect.origin.x + rect.size.width))) - 24;
        double bottom = std::min(double(h), std::floor(double(rect.origin.y + rect.size.height))) - 14;
        if (right <= left || bottom <= top)
            return hide();
        // The four outer bands protect headers, other panes and scrollbars.
        std::vector<EvaRect> exclude{{0, 0, viewport.width, top},
                                     {0, bottom, viewport.width, h - bottom},
                                     {0, top, left, bottom - top},
                                     {right, top, w - right, bottom - top}};
        long row = 0;
        vte_terminal_get_cursor_position(v, nullptr, &row);
        auto ch = vte_terminal_get_char_height(v);
        if (ch <= 0)
            return hide();
        auto cy = rect.origin.y + (row - gtk_adjustment_get_value(adj)) * ch;
        auto prompt_top = std::clamp(cy - 1.5 * ch, top, bottom),
             prompt_bottom = std::clamp(cy + 2.5 * ch, top, bottom);
        if (prompt_top < prompt_bottom)
            exclude.push_back({left, prompt_top, right - left, prompt_bottom - prompt_top});
        for (bool compact : {false, true}) {
            string next = expression(compact);
            if (next != pango_layout_get_text(layout))
                pango_layout_set_text(layout, next.c_str(), -1);
            int tw, th;
            pango_layout_get_pixel_size(layout, &tw, &th);
            double bw = tw + 12, bh = th + 10;
            if (bw > right - left || bh > bottom - top)
                continue;
            if (follow_pointer && pointer) {
                const auto [px, py] = pointer();
                if (px >= left && px < right && py >= top && py < bottom) {
                    double x = px + 16 + bw <= right ? px + 16 : px - bw - 16;
                    double y = std::clamp(py - bh / 2, top, bottom - bh);
                    if (y < prompt_bottom && y + bh > prompt_top)
                        y = py < cy ? prompt_top - bh : prompt_bottom;
                    if (x >= left && x + bw <= right && y >= top && y + bh <= bottom) {
                        EvaRect candidate{x, y, bw, bh};
                        link.geometry(viewport, {candidate}, std::move(exclude));
                        return candidate;
                    }
                }
            }
            for (double y : {top, bottom - bh}) {
                if (y < top || y + bh > bottom || (y < prompt_bottom && y + bh > prompt_top))
                    continue;
                EvaRect candidate{right - bw, y, bw, bh};
                link.geometry(viewport, {candidate}, std::move(exclude));
                return candidate;
            }
        }
        return hide();
    }
    bool matches_pane() const {
        auto *vte = work_target();
        if (!channel || !channel->active() || !vte)
            return false;
        auto &pane = workspace_pane(vte);
        auto &context = channel->context();
        return context.pane_id == pane.id && context.project_id == pane.project &&
               context.task_id == (pane.bound(link) ? pane.task : "");
    }
    void sync_work() {
        auto *vte = !closing && link.workspace_ready() ? work_target() : nullptr;
        if (channel) {
            if (vte && matches_pane())
                return;
            auto stale = std::exchange(channel, {});
            stale->invalidate();
        } else if (!vte)
            return;

        if (!link.workspace_ready() || closing)
            return;
        // Rotate to an empty, unrelated identity when leaving a local pane.
        // This revokes project and review state even if the next pane is private.
        EvaContext context{link.host_id(), "inactive", "", ++context_revision};
        if (vte) {
            auto &pane = workspace_pane(vte);
            context.pane_id = pane.id;
            context.project_id = pane.project;
            if (pane.bound(link))
                context.task_id = pane.task;
            else
                pane.detach();
        }
        g_autoptr(JsonObject) message = json_object_new();
        json_object_set_string_member(message, "type", "context_observed");
        json_object_set_object_member(message, "context", context.encode());
        if (link.send_workspace(message) && vte) {
            channel = std::make_shared<EvaChannel>(
                std::move(context),
                [this](JsonObject *o) { return !closing && matches_pane() && link.send_workspace(o); },
                link.extended_workspace(), link.reports_supported(), link.plan_actions_supported());
        }
    }
    bool observe(const WorkspacePane &pane, const char *status, uint64_t revision) {
        if (!pane.bound(link))
            return false;
        g_autoptr(JsonObject) o = json_object_new();
        json_object_set_string_member(o, "type", "task_observation");
        json_object_set_string_member(o, "task_id", pane.task.c_str());
        json_object_set_int_member(o, "context_revision", revision);
        json_object_set_string_member(o, "status", status);
        return link.send_workspace(o);
    }
    void watch_dialog(unsigned sequence) {
        auto *box = pad(column(12), 18);
        auto *d = dialog(win, "Watch current command", 440, -1, box);
        add(box, label("Watch this command with Eva?", "title"));
        auto *info =
            add(box, label("Share a random task ID with the coordinator, its running state and its final "
                           "outcome, even if you switch tabs. The command, its output and your directory "
                           "stay here. This applies only to the current command.",
                           "muted"));
        gtk_label_set_ellipsize(GTK_LABEL(info), PANGO_ELLIPSIZE_NONE);
        gtk_label_set_wrap(GTK_LABEL(info), true);
        auto *actions = add(box, row());
        auto *cancel = add(actions, button("Cancel", [d] { gtk_window_destroy(d); }));
        add(actions, expand(button("Share status and watch", [this, d, sequence, current = channel] {
                gtk_window_destroy(d);
                if (current != channel || !matches_pane() || !sequence || running_sequence() != sequence)
                    return notice("The command ended or changed. No status was shared.");
                auto &pane = workspace_pane(work_target());
                pane.task = "shell-" + take(g_uuid_string_random());
                pane.command = sequence;
                pane.connection = link.connection_serial();
                pane.host = link.host_id();
                sync_work();
                if (!channel || !observe(pane, "running", 1))
                    return notice("Shared Eva is unavailable");
                auto *o = json_object_new();
                json_object_set_string_member(o, "type", "watch_task");
                json_object_set_object_member(o, "context", channel->context().encode());
                if (!channel->send(o))
                    return notice("The watch request could not be sent");
                notice("Status shared · Check Needs you for active watches");
            })));
        channel->listen(d, {});
        gtk_window_present(d);
        gtk_widget_grab_focus(cancel);
    }
    void project_dialog() {
        auto *box = pad(column(12), 18);
        auto *d = dialog(win, "Eva project", 450, -1, box);
        add(box, label("Project for this pane", "title"));
        auto *info =
            add(box, label("Choose the same project ID in each window that should share memory and plans. "
                           "Eva receives this ID. Temper never derives it from a folder or repository.",
                           "muted"));
        gtk_label_set_ellipsize(GTK_LABEL(info), PANGO_ELLIPSIZE_NONE);
        gtk_label_set_wrap(GTK_LABEL(info), true);
        auto *entry = add(box, gtk_entry_new());
        gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "Project ID");
        gtk_editable_set_text(GTK_EDITABLE(entry), channel->context().project_id.c_str());
        auto *hint = add(
            box, label("Use 1–128 letters A–Z, digits, dots, underscores, hyphens or colons.", "caption"));
        gtk_label_set_wrap(GTK_LABEL(hint), true);
        gtk_label_set_ellipsize(GTK_LABEL(hint), PANGO_ELLIPSIZE_NONE);
        auto assign = [this, d, entry, hint, current = channel](bool clear) {
            if (current != channel || !matches_pane())
                return;
            string value = clear ? "" : gtk_editable_get_text(GTK_EDITABLE(entry));
            if (!clear &&
                (value.empty() || value.size() > 128 || !std::ranges::all_of(value, [](unsigned char c) {
                     return g_ascii_isalnum(c) || c == '-' || c == '_' || c == '.' || c == ':';
                 }))) {
                gtk_label_set_text(GTK_LABEL(hint),
                                   "Invalid project ID. Use 1–128 ASCII letters, digits or . _ - :");
                return;
            }
            auto &pane = workspace_pane(work_target());
            if (pane.project != value)
                pane.detach();
            pane.project = std::move(value);
            gtk_window_destroy(d);
            sync_work();
        };
        auto *actions = add(box, row());
        add(actions, button("Cancel", [d] { gtk_window_destroy(d); }));
        auto *clear = add(actions, button("Clear project", [assign] { assign(true); }));
        gtk_widget_set_sensitive(clear, !channel->context().project_id.empty());
        add(actions, styled(expand(button("Use project", [assign] { assign(false); })), "suggested-action"));
        connect(entry, "activate", [assign] { assign(false); });
        channel->listen(d, {});
        gtk_window_present(d);
        gtk_widget_grab_focus(entry);
    }
    string open(EvaPanel panel, string draft = {}) {
        sync_work();
        if (!link.workspace_ready())
            return "This action requires a connected Shared Eva coordinator with workspace support";
        if (!channel)
            return "Choose a non-private local shell with Eva and AI enabled";
        switch (panel) {
        case EvaPanel::Ask:
            eva_dialogue(win, channel, std::move(draft));
            break;
        case EvaPanel::Memory:
            eva_memory(win, channel);
            break;
        case EvaPanel::Project:
            project_dialog();
            break;
        case EvaPanel::Inbox:
            eva_inbox(win, channel);
            break;
        case EvaPanel::Watch: {
            auto sequence = running_sequence();
            if (!sequence)
                return "Run a command in an integrated shell first";
            if (workspace_pane(work_target()).command == sequence)
                return "Status sharing is already enabled for this command";
            watch_dialog(sequence);
            break;
        }
        case EvaPanel::Provider:
            eva_provider(win, channel);
            break;
        case EvaPanel::PauseCloud:
            eva_pause_cloud(win, channel);
            break;
        case EvaPanel::Plans:
            if (channel->context().project_id.empty())
                return "Use Eva project to assign this pane to a project first";
            eva_plans(win, channel);
            break;
        }
        return {};
    }
    bool update() {
        auto candidate = geometry();
        sync_work();
        link.tick();
        sync_work();
        if (closing && link.cleared_to_close()) {
            timer = 0;
            gtk_window_destroy(win);
            return false;
        }
        auto body = candidate.width > 0 ? link.key() : string{};
        auto clear = link.pending_key();
        if (clear.empty() && link.retiring())
            clear = clearing;
        auto text = body.empty() ? string{} : string(pango_layout_get_text(layout));
        if (body != shown || clear != clearing || text != art || (!body.empty() && candidate != position)) {
            shown = std::move(body);
            clearing = std::move(clear);
            art = std::move(text);
            position = candidate;
            frames.expect(shown, clearing);
            gtk_widget_queue_draw(area);
        }
        frames.poll([this](const string &key, bool cleared, uint64_t serial) {
            if (cleared)
                link.retired(key, serial);
            else
                link.presented(key);
        });
        return true;
    }
    void menu() {
        sync_work();
        auto *box = pad(column(12), 20);
        auto *d = dialog(win, "Shared Eva", 445, -1, box);
        add(box, label("Shared Eva", "title"));
        auto *status = add(box, label(link.status(), "muted"));
        gtk_label_set_ellipsize(GTK_LABEL(status), PANGO_ELLIPSIZE_NONE);
        gtk_label_set_wrap(GTK_LABEL(status), true);
        auto *buttons = add(box, row());
        for (auto [name, mode] :
             {std::pair{"Follow me", "follow_me"}, {"Stay here", "stay_here"}, {"Hide", "hidden"}})
            add(buttons, button(name, [this, d, mode] {
                    link.presence(mode);
                    gtk_window_destroy(d);
                }));
        add(buttons, button("Recall", [this, d] {
                gtk_window_destroy(d);
                link.recall();
            }));
        const char *motions[] = {"Full", "Calm", "Static", nullptr};
        auto *opts = add(box, row());
        auto *skin = add(opts, expand(gtk_drop_down_new_from_strings(skins)));
        auto *motion = add(opts, expand(gtk_drop_down_new_from_strings(motions)));
        gtk_drop_down_set_selected(GTK_DROP_DOWN(skin), option(skin_ids, link.skin()));
        gtk_drop_down_set_selected(GTK_DROP_DOWN(motion), option(motion_ids, link.motion()));
        add(opts, button("Apply", [this, d, skin, motion] {
                auto s = gtk_drop_down_get_selected(GTK_DROP_DOWN(skin));
                auto m = gtk_drop_down_get_selected(GTK_DROP_DOWN(motion));
                if (s < std::size(skin_ids) && m < std::size(motion_ids))
                    link.appearance(skin_ids[s], motion_ids[m]);
                gtk_window_destroy(d);
            }));
        auto *follow = add(box, gtk_check_button_new_with_label("Follow mouse in this window"));
        gtk_check_button_set_active(GTK_CHECK_BUTTON(follow), follow_pointer);
        connect(follow, "toggled",
                [this, follow] { follow_pointer = gtk_check_button_get_active(GTK_CHECK_BUTTON(follow)); });
        gtk_widget_set_sensitive(buttons, link.ready());
        gtk_widget_set_sensitive(opts, link.ready());
        if (channel) {
            auto project = channel->context().project_id;
            add(box, gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
            add(box, label(project.empty() ? "This pane · No project" : "Project · " + project, "muted"));
            auto *work = add(box, row());
            for (auto [title, panel] : {std::pair{"Ask Eva", EvaPanel::Ask},
                                        {"Memory", EvaPanel::Memory},
                                        {"Project", EvaPanel::Project},
                                        {"Plans", EvaPanel::Plans}}) {
                auto *go = add(work, expand(button(title, [this, d, panel] {
                                   gtk_window_destroy(d);
                                   open(panel);
                               })));
                if (panel == EvaPanel::Plans && project.empty()) {
                    gtk_widget_set_sensitive(go, false);
                    gtk_widget_set_tooltip_text(go, "Assign a project to this pane first");
                }
            }
            auto &pane = workspace_pane(work_target());
            if (pane.bound(link))
                add(box, button(
                             pane.command ? "Stop sharing this command’s status" : "Return to pane history",
                             [this, d] {
                                 if (matches_pane())
                                     workspace_pane(work_target()).detach();
                                 gtk_window_destroy(d);
                                 sync_work();
                             },
                             "Use Needs you to stop the coordinator’s watch separately"));
            if (running_sequence() && pane.command != running_sequence())
                add(box, button("Watch current command", [this, d] {
                        gtk_window_destroy(d);
                        auto error = open(EvaPanel::Watch);
                        if (!error.empty())
                            notice(error);
                    }));
            auto *controls = add(box, row());
            auto count = eva_inbox_count(channel);
            string title = "Needs you";
            if (count)
                title += " (" + std::to_string(count) + ")";
            add(controls, expand(button(title, [this, d] {
                    gtk_window_destroy(d);
                    open(EvaPanel::Inbox);
                })));
            add(controls, expand(button("Provider settings", [this, d] {
                    gtk_window_destroy(d);
                    open(EvaPanel::Provider);
                })));
            channel->listen(d, {});
        } else if (link.ready())
            add(box,
                label(link.workspace_ready() ? "Workspace requires a local, non-private pane and AI enabled"
                                             : "Legacy coordinator · Appearance only",
                      "muted"));
        add(box, button("Return to terminal", [d] { gtk_window_destroy(d); }));
        gtk_window_present(d);
    }
};

SharedResident *shared(GtkWidget *workspace) {
    return static_cast<SharedResident *>(g_object_get_data(G_OBJECT(workspace), shared_id));
}

struct Resident {
    GtkWidget *badge{};
    bool follow = false, show = true;
    unsigned skin = 0;
    gint64 next = 0;
    Action update;
};
} // namespace

std::shared_ptr<EvaChannel> eva_materials_channel(GtkWidget *workspace) {
    auto *resident = shared(workspace);
    if (!resident || resident->closing || !resident->link.workspace_ready() || !resident->matches_pane())
        return {};
    auto channel = resident->channel;
    if (!channel->extended() || channel->context().project_id.empty())
        return {};
    return channel;
}

std::string open_eva_panel(GtkWidget *workspace, EvaPanel panel, std::string draft) {
    if (auto *resident = shared(workspace))
        return resident->open(panel, std::move(draft));
    return "This action requires Shared Eva. Start Temper with a local coordinator.";
}

void eva_command_finished(GtkWidget *workspace, GtkWidget *widget, uint64_t sequence, int status,
                          bool allow) {
    auto *pet = shared(workspace);
    if (!pet || !sequence)
        return;
    auto *pane = static_cast<WorkspacePane *>(g_object_get_data(G_OBJECT(widget), "temper-eva-pane"));
    if (!pane || pane->command != sequence)
        return;
    pane->command = 0;
    if (!allow || !pane->bound(pet->link))
        return pane->detach();
    pet->observe(*pane, status < 0 ? "unknown" : status == 0 ? "succeeded" : "failed", 2);
}

void Window::install_eva() {
    if (launch.safe || !cfg.eva_companion_enabled || !shared_requested())
        return;
    auto *pet = new SharedResident(win);
    pet->pointer = [this] { return std::pair{mouse_x, mouse_y}; };
    pet->task_dir = [this] { return cwd(); };
    pet->running_sequence = [this] { return active() ? active()->term->running_sequence() : 0; };
    pet->notice = [this](string message) {
        if (!closing)
            notify(std::move(message));
    };
    pet->work_target = [this]() -> VteTerminal * {
        auto *p = active();
        if (closing || !p || current->privacy || p->external || !p->term->alive() ||
            !cfg.eva_companion_enabled || !cfg.ai_enabled)
            return nullptr;
        return p->term->vte;
    };
    pet->terminal = [this]() -> VteTerminal * {
        auto *p = active();
        if (closing || welcome || !p || current->privacy || p->external || p->index >= 0 ||
            !cfg.eva_companion_enabled || gtk_widget_get_visible(toast) || p->term->busy())
            return nullptr;
        return p->term->vte;
    };
    g_object_set_data_full(G_OBJECT(workspace), shared_id, pet,
                           [](void *ptr) { delete static_cast<SharedResident *>(ptr); });
    gtk_overlay_add_overlay(GTK_OVERLAY(workspace), pet->area);
    gtk_overlay_set_measure_overlay(GTK_OVERLAY(workspace), pet->area, false);
    pet->timer = g_timeout_add(
        50, [](gpointer data) -> gboolean { return static_cast<SharedResident *>(data)->update(); }, pet);
}

void Window::finish_close() {
    if (closing)
        return;
    closing = true;
    if (launch.session)
        save_session();
    if (auto *pet = shared(workspace)) {
        pet->closing = true;
        pet->sync_work();
        pet->link.withdraw();
        if (!pet->link.cleared_to_close()) {
            // Keep drawing the native clearance frame, but never let a new
            // shell command start behind an already committed window close.
            gtk_widget_set_sensitive(gtk_window_get_child(win), false);
            notify("Closing · Waiting for Shared Eva to confirm this window is clear");
            notice_until = G_MAXINT64;
            return;
        }
    }
    gtk_window_destroy(win);
}

void Window::show_eva() {
    if (launch.safe || !cfg.eva_companion_enabled)
        return notify("Eva is disabled");
    if (auto *coordinator = shared(workspace))
        return coordinator->menu();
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

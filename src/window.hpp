#pragma once
#include "card_enter.hpp"
#include "terminal.hpp"
#include "ui.hpp"
#include <filesystem>
#include <map>
#include <set>

namespace temper {
using Strings = std::vector<std::string>;
struct Tab;
struct Pane {
    Tab *tab = nullptr;
    std::shared_ptr<Terminal> term;
    GtkWidget *root{}, *nav{}, *list{}, *feed{}, *divider{}, *info{}, *live{}, *title{}, *header{};
    std::vector<Block> blocks;
    std::vector<long> rows;
    std::string mode;
    int index = -1, unread = 0;
    bool running = false, external = false, vim_ide = false;
};
struct Tab {
    std::string custom;
    GtkWidget *page{};
    bool pinned = false, marked = false, privacy = false, bell = false, zoom = false;
    std::vector<std::unique_ptr<Pane>> panes;
    Pane *current{};
    std::string title() const;
};
struct Command {
    std::string id, title, keys;
    ui::Action run;
};

class Window {
  public:
    Window(GtkApplication *, Launch launch);
    ~Window();

  private:
    Launch launch;
    Config cfg;
    GtkWindow *win{};
    GtkWidget *bar{}, *sidebar{}, *stack{}, *workspace{}, *tabs{}, *top{}, *filter{}, *footer{}, *filebox{},
        *side_tabs{}, *status{}, *wall{}, *brand{}, *eva_button{}, *toast{}, *welcome{};
    GtkApplication *app{};
    std::vector<std::unique_ptr<Tab>> groups;
    std::vector<Command> commands;
    CardEnter card_enter;
    std::map<std::pair<guint, guint>, ui::Action> shortcuts;
    Tab *current{}, *previous{};
    guint64 pointer_press = 0;
    std::string tab_query, preview_theme;
    GtkWidget *preview_title{};
    bool closing = false, dirty = false;
    guint timer{}, motion{}, zoom_save{};
    GtkCssProvider *zoom_style{};
    void apply_zoom();
    void scroll_zoom(bool controls, double dy);
    gint64 notice_until{}, last_tick{};
    double seconds = 0, mouse_x = -1, mouse_y = -1;
    std::filesystem::file_time_type mtime{};
    Pane *active() const { return current ? current->current : nullptr; }
    std::string cwd() const;
    void build();
    void new_tab(std::string mode = {}, std::string dir = {}, Strings command = {}, int directory_fd = -1);
    void duplicate_tab(Tab *source);
    Pane *make_pane(Tab *, std::string mode, std::string dir, Strings args, int directory_fd = -1);
    Tab *make_tab(const Tab *source = nullptr);
    void split(GtkOrientation);
    void insert(GtkWidget *original, GtkWidget *extra, GtkOrientation orientation);
    void detach(Pane *);
    void drag_source(GtkWidget *widget, Pane *pane);
    void drop_pane(Pane *target);
    void drop_tabs(GtkWidget *box);
    void move_pane();
    void zoom();
    void direction(bool vertical, int delta, bool resize);
    void close(Pane *p, bool force = false);
    void close_tab(Tab *tab);
    void confirm_close_tab(Tab *tab);
    void rearrange(const std::string &action);
    void edit_blocks(const std::string &action);
    void saved_windows();
    bool has(Pane *p) const;
    void focus(Pane *p, bool grab = true);
    void cycle(int delta, int number = 0);
    bool matches(Tab *, bool cycling = false) const;
    void refresh_tabs();
    void status_line();
    void sidebar_files(bool show, bool focus_path = false);
    void rename();
    void notify(std::string text);
    void confirm(std::string text, ui::Action callback);
    void complete(Pane *, Block, long);
    void navigate(Pane *, int index, bool keep_review = false);
    void extend_selection(Pane *, int direction);
    void copy_selected(bool output_only);
    void reinput_selected();
    void insert_record(Pane *, int index);
    bool toggle_pin(Pane *, int index);
    void jump_block(std::string filter, int delta);
    void browse(Pane *, int selected);
    void review_records(Pane *, std::vector<std::uint64_t> ids, int action);
    void setup_block_menu(Pane *, GtkWidget *card = nullptr);
    void place_card(Pane *);
    void layout(Pane *);
    bool overrides_ide(guint key, guint mods) const;
    void setup_commands();
    bool key(guint keyval, guint code, GdkModifierType state);
    void palette(std::string query = {});
    void settings();
    void search();
    void ssh(unsigned profile = 0);
    void ai(std::string query = {}, bool shell_agent = false);
    void show_welcome();
    void dismiss_welcome();
    void preview_wallpaper(std::string);
    bool welcome_key(guint keyval);
    void show_eva();
    void install_eva();
    void finish_close();
    void import_session();
    void append_layout(const RestoreRequest &request, bool imported);
    void save_session();
    bool restore();
    void apply();
    void reload();
    void save();
    void tick();
    void animate();
    void background();
};
} // namespace temper

#include "quick.hpp"
#include "files.hpp"
#include "ui.hpp"
#include <algorithm>
#include <charconv>
#include <filesystem>
#include <json-glib/json-glib.h>
#include <map>
#include <set>

namespace temper {
namespace {
using namespace std;
using namespace ui;

string fold(const string &text) {
    return take(g_utf8_casefold(text.c_str(), -1));
}
int number(string_view s) {
    int n;
    auto r = from_chars(s.data(), s.data() + s.size(), n);
    return r.ec == errc{} && r.ptr == s.data() + s.size() && n > 0 ? n : 0;
}
class Pattern {
    GRegex *regex;

  public:
    explicit Pattern(const char *pattern)
        : regex(g_regex_new(pattern, G_REGEX_OPTIMIZE, G_REGEX_MATCH_DEFAULT, nullptr)) {}
    ~Pattern() { g_regex_unref(regex); }
    bool match(const string &value) const {
        return g_regex_match(regex, value.c_str(), G_REGEX_MATCH_DEFAULT, nullptr);
    }
    template <class Fn> void scan(const string &value, Fn fn) const {
        GMatchInfo *m = nullptr;
        g_regex_match(regex, value.c_str(), G_REGEX_MATCH_DEFAULT, &m);
        while (g_match_info_matches(m)) {
            auto group = [m](int i) { return take(g_match_info_fetch(m, i)); };
            if (!fn(group) || !g_match_info_next(m, nullptr))
                break;
        }
        g_match_info_free(m);
    }
};

QuickItem classify(string raw) {
    static const Pattern hash(R"((?i)^[0-9a-f]{7,64}$)");
    static const Pattern uuid(R"((?i)^[0-9a-f]{8}-(?:[0-9a-f]{4}-){3}[0-9a-f]{12}$)");
    static const Pattern url(R"((?i)^(?:https?|wss?|git|git\+ssh|ssh|s?ftp|file)://)");
    static const Pattern endpoint(R"(^(\[[0-9a-fA-F:]+\]|[A-Za-z0-9.-]+):([0-9]{1,5})$)");
    static const Pattern coords(
        R"((?i)(?::([0-9]+)(?:-([0-9]+)|:([0-9]+))?|#L([0-9]+)(?:-L?([0-9]+))?|\(([0-9]+),([0-9]+)\))$)");
    static const Pattern remote(R"(^(?:sandbox:|[a-zA-Z0-9_.@-]{2,}:/))");
    static const Pattern filename(R"(^[^:=<>*?]+\.[\pL\d_-]{1,16}$)");
    QuickItem item;
    if (raw.empty() || raw.size() > 4096 || !g_utf8_validate(raw.c_str(), -1, nullptr))
        return item;
    item.value = raw;
    if (uuid.match(raw))
        item.kind = "uuid";
    else if (hash.match(raw))
        item.kind = "hash";
    else if (url.match(raw)) {
        item.kind = "url";
        if (auto *uri = g_uri_parse(raw.c_str(), G_URI_FLAGS_PARSE_RELAXED, nullptr)) {
            if (auto *host = g_uri_get_host(uri))
                item.host = host;
            item.port = max(0, g_uri_get_port(uri));
            item.scheme = g_uri_get_scheme(uri);
            g_uri_unref(uri);
        }
    } else if (g_hostname_is_ip_address(raw.c_str())) {
        item.kind = "address";
        item.host = raw;
    } else
        endpoint.scan(raw, [&](auto g) {
            item.kind = "address";
            item.host = g(1);
            item.port = number(g(2));
            if (item.port > 65535)
                item.port = 0;
            return false;
        });
    if (!item.kind.empty() && item.kind != "url")
        return item;
    string path = raw;
    coords.scan(raw, [&](auto g) {
        if (item.kind == "url" && g(4).empty())
            return false;
        item.line = number(g(1) + g(4) + g(6));
        item.column = number(g(3) + g(7));
        item.last = number(g(2) + g(5));
        path.resize(raw.size() - g(0).size());
        return false;
    });
    if (item.kind == "url")
        return item;
    auto split = path.find_last_of("/\\");
    if (path.empty() || path == "/" || path.starts_with('-') ||
        (split == string::npos && !filename.match(path)))
        return item;
    item.kind = "path";
    if (remote.match(path))
        return item;
    item.path = path;
    item.name = path.substr(split + 1);
    if (split != string::npos)
        item.parent = path.substr(0, max<size_t>(1, split));
    if (item.line > 0 && (!item.last || item.last >= item.line)) {
        item.location = (split == string::npos ? "./" : "") + path + ":" + to_string(item.line);
        if (item.column)
            item.location += ":" + to_string(item.column);
        if (item.last)
            item.location += "-" + to_string(item.last);
        if (path.find(' ') != string::npos)
            item.location = "\"" + item.location + "\"";
    }
    return item;
}
string field_of(const QuickItem &x, const string &field) {
    if (field == "path" || field == "路径")
        return x.path;
    if (field == "name" || field == "文件名")
        return x.name;
    if (field == "parent" || field == "父目录")
        return x.parent;
    if (field == "location" || field == "位置")
        return x.location;
    if (field == "host" || field == "主机")
        return x.host;
    if (field == "line" || field == "行号")
        return x.line ? to_string(x.line) : "";
    if (field == "column" || field == "列号")
        return x.column ? to_string(x.column) : "";
    if (field == "port" || field == "端口")
        return x.port ? to_string(x.port) : "";
    if (field == "value" || field == "json")
        return x.value;
    return {};
}
vector<string> parts(const string &text) {
    vector<string> values;
    size_t i = 0;
    for (;;) {
        auto end = text.find(',', i);
        values.push_back(text.substr(i, end - i));
        if (end == string::npos)
            return values;
        i = end + 1;
    }
}
bool fuzzy(const string &text, const string &term) {
    if (text.find(term) != string::npos)
        return true;
    const char *p = text.c_str();
    for (const char *q = term.c_str(); *q; q = g_utf8_next_char(q)) {
        p = g_utf8_strchr(p, -1, g_utf8_get_char(q));
        if (!p)
            return false;
        p = g_utf8_next_char(p);
    }
    return true;
}
} // namespace

std::vector<QuickItem> scan_items(std::string snapshot) {
    if (snapshot.size() > 524288) {
        size_t pos = snapshot.size() - 524288;
        while (pos < snapshot.size() && (snapshot[pos] & 0xc0) == 0x80)
            ++pos;
        snapshot.erase(0, pos);
    }
    static const Pattern token(R"re("([^"\n]+)"(?:, line (\d+)|(:\d+(?::\d+)?))?|'([^'\n]+)'|[^\s"<>'`]+)re");
    static const Pattern grep(R"(^([^:]+/[^:]+\.\w+:\d+(?::\d+)?):(.+)$)");
    set<string> seen;
    vector<QuickItem> items;
    auto push = [&](string s, bool outside_quotes = false) {
        if (s.size() > 4096)
            return;
        auto item = classify(s);
        if (!outside_quotes && !item.path.empty() && item.value.starts_with(item.path))
            item.literal_suffix = item.value.substr(item.path.size());
        if (!item.kind.empty() && items.size() < 512 && seen.insert(item.value).second)
            items.push_back(move(item));
    };
    token.scan(snapshot, [&](auto g) {
        string s = g(0);
        if (!g(1).empty())
            s = g(1) + (g(2).empty() ? g(3) : ":" + g(2));
        else if (!g(4).empty())
            s = g(4);
        else {
            if (s.size() > 4096)
                return true;
            if (s.starts_with('('))
                s.erase(0, 1);
            while (!s.empty() && (string_view(",;:.").find(s.back()) != string_view::npos ||
                                  (s.back() == ')' && s.find('(') == string::npos)))
                s.pop_back();
        }
        grep.scan(s, [&](auto field) {
            // A final numeric component is a column, not grep output.
            if (number(field(2)))
                return false;
            push(field(1));
            s = field(2);
            return false;
        });
        push(s, !g(2).empty() || !g(3).empty());
        return items.size() < 512;
    });
    return items;
}

std::vector<QuickItem> filter_items(const std::vector<QuickItem> &items, std::string query) {
    if (g_utf8_strlen(query.c_str(), -1) > 2048)
        return {};
    auto normalized = fold(query);
    for (auto [from, to] :
         vector<pair<string, string>>{{"：", ":"}, {"，", ","}, {"、", ","}, {"“", "\""}, {"”", "\""}})
        for (size_t i = 0; (i = normalized.find(from, i)) != string::npos; ++i)
            normalized.replace(i, from.size(), to);
    vector<QuickItem> result = items;
    vector<function<bool(int)>> row_checks;
    string unique_field, repeated;
    bool singletons = false;
    int argc = 0;
    char **argv = nullptr;
    if (normalized.empty())
        return result;
    if (!g_shell_parse_argv(normalized.c_str(), &argc, &argv, nullptr))
        return {};
    vector<string> terms(argv, argv + argc);
    g_strfreev(argv);
    for (auto term : terms) {
        bool exclude = term.starts_with('-') && term.find(':') != string::npos;
        if (exclude)
            term.erase(0, 1);
        auto colon = term.find(':');
        auto key = colon == string::npos ? "" : term.substr(0, colon);
        auto arg = term.substr(colon + 1);
        if (arg.empty())
            return {};
        function<bool(const QuickItem &)> check;
        if (key == "unique" || key == "去重") {
            if (exclude || (!unique_field.empty() && arg != unique_field))
                return {};
            unique_field = arg;
            continue;
        }
        if (key == "repeated" || key == "重复") {
            if (!repeated.empty() && (repeated != arg || singletons != exclude))
                return {};
            repeated = arg;
            singletons = exclude;
            continue;
        }
        if (key == "type" || key == "类型" || key == "scheme" || key == "协议") {
            static const map<string, string> labels = {{"网址", "url"},  {"链接", "url"},
                                                       {"路径", "path"}, {"地址", "address"},
                                                       {"哈希", "hash"}, {"标识符", "uuid"}};
            bool scheme = key == "scheme" || key == "协议";
            set<string> choices;
            for (auto value : parts(arg)) {
                if (labels.contains(value))
                    value = labels.at(value);
                static const set<string> kinds = {"url", "path", "address", "hash", "uuid"};
                static const set<string> protocols = {"http",    "https", "ws",   "wss",  "git",
                                                      "git+ssh", "ftp",   "sftp", "file", "ssh"};
                if (!(scheme ? protocols : kinds).contains(value))
                    return {};
                choices.insert(value);
            }
            check = [=](auto &x) { return choices.contains(scheme ? x.scheme : x.kind); };
        } else if (key == "has" || key == "有")
            check = [=](auto &x) { return !field_of(x, arg).empty(); };
        else if (key == "line" || key == "行号" || key == "col" || key == "列号" || key == "rows" ||
                 key == "序号" || key == "port" || key == "端口") {
            vector<pair<int, int>> ranges;
            for (auto s : parts(arg)) {
                auto dash = s.find('-');
                int lo = number(s.substr(0, dash)),
                    hi = dash == string::npos ? lo : number(s.substr(dash + 1));
                if (!lo || lo > hi)
                    return {};
                ranges.emplace_back(lo, hi);
            }
            auto match = [ranges](int n, int end = 0) {
                for (auto [a, b] : ranges)
                    if (a <= max(n, end) && n <= b)
                        return true;
                return false;
            };
            if (key == "rows" || key == "序号") {
                row_checks.push_back([=](int i) { return match(i) != exclude; });
                continue;
            }
            check = [=](auto &x) {
                if (key == "line" || key == "行号")
                    return match(x.line, x.last);
                return match(key == "col" || key == "列号" ? x.column : x.port);
            };
        } else if (key == "ext" || key == "后缀")
            check = [=](auto &x) { return fold(x.name).ends_with("." + arg); };
        else if (key == "tree" || key == "目录树")
            check = [=](auto &x) { return fold(x.parent) == arg || fold(x.parent).starts_with(arg + "/"); };
        else if (key == "dir")
            check = [=](auto &x) { return fold(x.parent).find(arg) != string::npos; };
        else if (key.empty())
            check = [=](auto &x) { return fuzzy(fold(x.kind + " " + x.value), arg); };
        else {
            if (arg.find('?') != string::npos)
                return {};
            check = [=](auto &x) {
                auto field = fold(field_of(x, key));
                return !field.empty() && g_pattern_match_simple(arg.c_str(), field.c_str());
            };
        }
        erase_if(result, [&](auto &x) { return check(x) == exclude; });
    }
    if (!repeated.empty()) {
        map<string, int> counts;
        for (auto &x : result)
            ++counts[field_of(x, repeated)];
        erase_if(result, [&](auto &x) {
            auto k = field_of(x, repeated);
            return (!k.empty() && counts[k] > 1) == singletons;
        });
    }
    if (!unique_field.empty()) {
        set<string> seen;
        erase_if(result, [&](auto &x) {
            auto k = field_of(x, unique_field);
            return k.empty() || !seen.insert(k).second;
        });
    }
    int n = 0;
    erase_if(result, [&](auto &) {
        ++n;
        for (auto &f : row_checks)
            if (!f(n))
                return true;
        return false;
    });
    return result;
}

std::string copy_items(const std::vector<QuickItem> &items, std::string field) {
    string text;
    set<string> seen;
    for (auto &x : items) {
        auto value = field_of(x, field);
        if (value.empty() || !seen.insert(value).second)
            continue;
        if (field == "json") {
            auto *node = json_node_new(JSON_NODE_VALUE);
            json_node_set_string(node, value.c_str());
            text += (text.empty() ? "[" : ",") + take(json_to_string(node, false));
            json_node_free(node);
        } else
            text += (text.empty() ? "" : "\n") + value;
    }
    if (field == "json" && !text.empty())
        text += "]";
    return text;
}
namespace {
struct Picker {
    GtkWindow *win{}, *parent{};
    GtkWidget *entry{}, *list{}, *pane{}, *info{};
    string cwd;
    vector<QuickItem> items, shown;
    int index() {
        auto *r = gtk_list_box_get_selected_row(GTK_LIST_BOX(list));
        return r ? gtk_list_box_row_get_index(r) : -1;
    }
    void select(int i) {
        if (shown.empty())
            return;
        auto *r = gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), clamp(i, 0, int(shown.size()) - 1));
        gtk_list_box_select_row(GTK_LIST_BOX(list), r);
        graphene_rect_t rect;
        if (gtk_widget_compute_bounds(GTK_WIDGET(r), list, &rect))
            gtk_adjustment_clamp_page(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(pane)),
                                      rect.origin.y, rect.origin.y + rect.size.height);
    }
    void render() {
        shown = filter_items(items, gtk_editable_get_text(GTK_EDITABLE(entry)));
        gtk_list_box_remove_all(GTK_LIST_BOX(list));
        int n = 0;
        for (auto &x : shown) {
            auto *line = pad(row(12), 7);
            add(line, label(to_string(++n), "muted"));
            auto *text = add(line, expand(label(x.value, "monospace")));
            gtk_label_set_ellipsize(GTK_LABEL(text), PANGO_ELLIPSIZE_NONE);
            gtk_label_set_wrap(GTK_LABEL(text), true);
            gtk_label_set_wrap_mode(GTK_LABEL(text), PANGO_WRAP_WORD_CHAR);
            add(line, label(x.kind, "muted"));
            gtk_list_box_append(GTK_LIST_BOX(list), line);
        }
        auto tip = shown.empty() ? "No matches or invalid filter"
                                 : to_string(n) +
                                       " matches   ·   Enter  Copy     Ctrl+Enter  All     Shift+Enter  JSON";
        gtk_label_set_text(GTK_LABEL(info), tip.c_str());
        select(0);
    }
    void send(string field = "") {
        auto i = index();
        string value = field.empty() ? (i >= 0 ? shown[i].value : "") : copy_items(shown, field);
        if (value.empty()) {
            gtk_label_set_text(GTK_LABEL(info), "Nothing to copy");
            return;
        }
        copy(GTK_WIDGET(parent), value);
        gtk_window_destroy(win);
    }
    void preview() {
        int i = index();
        if (cwd.empty() || i < 0 || shown[i].path.empty())
            return;
        auto &x = shown[i];
        auto path = x.path;
        if (path.starts_with("~/"))
            path = string(g_get_home_dir()) + path.substr(1);
        preview_file(win, (filesystem::path(cwd) / path).string(), x.line, x.column, x.literal_suffix,
                     x.last);
    }
    gboolean press(guint k, GdkModifierType state) {
        auto mods = state & gtk_accelerator_get_default_mod_mask();
        bool ctrl = mods & GDK_CONTROL_MASK, alt = mods & GDK_ALT_MASK, shift = mods & GDK_SHIFT_MASK;
        k = gdk_keyval_to_lower(k);
        if (k == GDK_KEY_Return || k == GDK_KEY_KP_Enter)
            send(alt ? "parent" : ctrl && shift ? "path" : ctrl ? "value" : shift ? "json" : "");
        else if (k == GDK_KEY_Up || (ctrl && k == GDK_KEY_p))
            select(index() - 1);
        else if (k == GDK_KEY_Down || (ctrl && k == GDK_KEY_n))
            select(index() + 1);
        else if (k == GDK_KEY_Page_Up || k == GDK_KEY_Page_Down)
            select(index() + (k == GDK_KEY_Page_Up ? -1 : 1) * max(1, gtk_widget_get_height(pane) / 42));
        else if (ctrl && k == GDK_KEY_Home)
            select(0);
        else if (ctrl && k == GDK_KEY_End)
            select(shown.size());
        else if (ctrl && k == GDK_KEY_f) {
            gtk_widget_grab_focus(entry);
            gtk_editable_select_region(GTK_EDITABLE(entry), 0, -1);
        } else if (alt && k == GDK_KEY_l)
            send("location");
        else if (alt && k == GDK_KEY_n)
            send("name");
        else if (alt && k == GDK_KEY_d)
            send("parent");
        else if (alt && k >= GDK_KEY_1 && k <= GDK_KEY_9 && k - GDK_KEY_1 < shown.size()) {
            select(k - GDK_KEY_1);
            send();
        } else
            return false;
        return true;
    }
};
} // namespace
void quick_select(GtkWindow *parent, std::string snapshot, std::string cwd) {
    auto *p = new Picker;
    p->parent = parent;
    p->cwd = std::move(cwd);
    p->items = scan_items(std::move(snapshot));
    auto *box = pad(column(10), 14);
    p->win = dialog(parent, "Quick Select", 690, 520, box);
    g_object_set_data_full(G_OBJECT(p->win), "picker", p,
                           [](gpointer d) { delete static_cast<Picker *>(d); });
    p->entry = add(box, gtk_entry_new());
    gtk_entry_set_placeholder_text(GTK_ENTRY(p->entry),
                                   "Filter tokens    type:path,url    ext:rs    line:1-8    unique:path");
    p->list = gtk_list_box_new();
    gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(p->list), false);
    p->pane = add(box, scroll(p->list));
    p->info = add(box, label("", "muted"));
    auto *controls = add(box, row());
    add(controls, button("Copy", [p] { p->send(); }));
    for (auto [name, key] : vector<pair<string, string>>{{"All", "value"},
                                                         {"Paths", "path"},
                                                         {"Names", "name"},
                                                         {"Dirs", "parent"},
                                                         {"Locations", "location"},
                                                         {"Hosts", "host"},
                                                         {"JSON", "json"}})
        add(controls, button(name, [p, key] { p->send(key); }));
    if (!p->cwd.empty())
        add(controls, button("Preview", [p] { p->preview(); }));
    connect(p->entry, "changed", [p] { p->render(); });
    g_signal_connect(p->list, "row-activated",
                     G_CALLBACK(+[](GtkListBox *, GtkListBoxRow *r, Picker *picker) {
                         picker->select(gtk_list_box_row_get_index(r));
                         picker->send();
                     }),
                     p);
    auto *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed",
                     G_CALLBACK(+[](GtkEventControllerKey *, guint k, guint, GdkModifierType state,
                                    Picker *picker) { return picker->press(k, state); }),
                     p);
    gtk_widget_add_controller(GTK_WIDGET(p->win), keys);
    p->render();
    gtk_window_present(p->win);
    gtk_widget_grab_focus(p->entry);
}
} // namespace temper

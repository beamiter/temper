#include "workflows.hpp"
#include "ui.hpp"
#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <filesystem>
#include <memory>
#include <set>
#include <stdexcept>
#include <sys/stat.h>
#include <toml++/toml.h>
#include <unistd.h>
#include <yaml.h>

namespace temper {
namespace {
using namespace std;
namespace fs = std::filesystem;
constexpr size_t max_command = 65536, max_file = 262144;

string_view trim(string_view s) {
    while (!s.empty() && g_unichar_isspace(g_utf8_get_char(s.data())))
        s.remove_prefix(g_utf8_next_char(s.data()) - s.data());
    while (!s.empty()) {
        auto last = g_utf8_find_prev_char(s.data(), s.data() + s.size());
        if (!last || !g_unichar_isspace(g_utf8_get_char(last)))
            break;
        s.remove_suffix(s.data() + s.size() - last);
    }
    return s;
}

void check(string_view s, size_t limit, bool optional = false) {
    if (s.size() > limit || !g_utf8_validate(s.data(), s.size(), nullptr))
        throw runtime_error("invalid or oversized workflow field");
    if (!optional && trim(s).empty())
        throw runtime_error("empty workflow field");
    for (auto p = s.data(); p < s.data() + s.size(); p = g_utf8_next_char(p)) {
        auto c = g_utf8_get_char(p);
        if (g_unichar_iscntrl(c) || g_unichar_type(c) == G_UNICODE_FORMAT || c == 0x2028 || c == 0x2029 ||
            c == 0x034f)
            throw runtime_error("unsafe control or invisible character");
    }
}

void validate(const Workflow &w) {
    check(w.name, 256);
    check(w.description, 4096, true);
    check(w.command, max_command);
    check(w.shell, 4096, true);
    if (w.args.size() > 64 || w.tags.size() > 64)
        throw runtime_error("too many tags or arguments");
    for (auto &tag : w.tags)
        check(tag, 4096);
    set<string> names;
    for (auto &arg : w.args) {
        check(arg.name, 4096);
        if (trim(arg.name) != arg.name || !names.insert(arg.name).second)
            throw runtime_error("duplicate or padded argument name");
        check(arg.description, 4096, true);
        if (arg.initial)
            check(*arg.initial, max_command, true);
    }
}

// Both file formats go through the same structural checks. The YAML tree
// conversion has a depth and expansion budget for aliases and recursive input.
struct Yaml {
    yaml_parser_t parser{};
    yaml_document_t doc{};
    size_t remaining = max_file;
    int nodes = 2048;
    Yaml() {
        if (!yaml_parser_initialize(&parser))
            throw bad_alloc();
    }
    ~Yaml() {
        yaml_document_delete(&doc);
        yaml_parser_delete(&parser);
    }
    string scalar(yaml_node_t *n) {
        if (!n || n->type != YAML_SCALAR_NODE || n->data.scalar.length > remaining)
            throw runtime_error("invalid YAML field");
        remaining -= n->data.scalar.length;
        return string(reinterpret_cast<char *>(n->data.scalar.value), n->data.scalar.length);
    }
    template <class T> void visit(yaml_node_t *n, int depth, T &dest, const string &key = {}) {
        auto callback = [&](auto value) {
            if constexpr (std::is_same_v<T, toml::table>)
                dest.insert(key, std::move(value));
            else
                dest.push_back(std::move(value));
        };
        if (!n || depth > 3 || --nodes < 0)
            throw runtime_error("YAML too complex");
        if (n->type == YAML_SCALAR_NODE)
            callback(scalar(n));
        else if (n->type == YAML_SEQUENCE_NODE) {
            toml::array seq;
            for (auto it = n->data.sequence.items.start; it != n->data.sequence.items.top; ++it)
                visit(yaml_document_get_node(&doc, *it), depth + 1, seq);
            callback(std::move(seq));
        } else if (n->type == YAML_MAPPING_NODE)
            callback(mapping(n, depth));
        else
            throw runtime_error("unexpected YAML node");
    }
    toml::table mapping(yaml_node_t *n, int depth) {
        if (!n || n->type != YAML_MAPPING_NODE)
            throw runtime_error("expected a YAML mapping");
        toml::table table;
        for (auto it = n->data.mapping.pairs.start; it != n->data.mapping.pairs.top; ++it) {
            auto key = scalar(yaml_document_get_node(&doc, it->key));
            if (table.contains(key))
                throw runtime_error("duplicate YAML key");
            visit(yaml_document_get_node(&doc, it->value), depth + 1, table, key);
        }
        return table;
    }
    toml::table parse(const string &data) {
        yaml_parser_set_input_string(&parser, reinterpret_cast<const unsigned char *>(data.data()),
                                     data.size());
        if (!yaml_parser_load(&parser, &doc))
            throw runtime_error("invalid YAML");
        auto table = mapping(yaml_document_get_root_node(&doc), 0);
        yaml_document_t more{};
        if (!yaml_parser_load(&parser, &more))
            throw runtime_error("invalid YAML");
        bool extra = yaml_document_get_root_node(&more);
        yaml_document_delete(&more);
        if (extra)
            throw runtime_error("multiple YAML documents");
        return table;
    }
};

string read_file(const fs::path &path) {
    struct File {
        int fd;
        ~File() {
            if (fd >= 0)
                close(fd);
        }
    };
    File file{open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK)};
    struct stat st{};
    if (file.fd < 0 || fstat(file.fd, &st) || !S_ISREG(st.st_mode) || st.st_size > off_t(max_file))
        throw runtime_error("unreadable, non-regular or oversized file");
    string data;
    char buf[8192];
    for (;;) {
        auto n = read(file.fd, buf, sizeof(buf));
        if (!n)
            return data;
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 || data.size() + n > max_file)
            throw runtime_error("read failed or too large");
        data.append(buf, n);
    }
}
string field(const toml::table &t, string_view key) {
    if (!t.contains(key))
        return {};
    auto s = t[key].value_exact<string>();
    if (!s)
        throw runtime_error("expected text field");
    return *s;
}

Workflow load(const fs::path &path) {
    auto data = read_file(path);
    if (!g_utf8_validate(data.data(), data.size(), nullptr))
        throw runtime_error("invalid UTF-8");
    toml::table table;
    try {
        if (!g_ascii_strcasecmp(path.extension().c_str(), ".toml"))
            table = toml::parse(data);
        else
            table = Yaml().parse(data);
    } catch (const toml::parse_error &) {
        throw runtime_error("invalid TOML");
    }
    Workflow w;
    w.source = ui::take(g_filename_display_name(path.c_str()));
    w.name = field(table, "name");
    w.description = field(table, "description");
    w.command = field(table, "command");
    if (table.contains("shell")) {
        w.shell = field(table, "shell");
        check(w.shell, 4096);
    }
    for (auto key : {"tags", "args"})
        if (table.contains(key) && !table[key].is_array())
            throw runtime_error("expected an array");
    if (auto tags = table["tags"].as_array())
        for (auto &t : *tags) {
            if (!t.is_string())
                throw runtime_error("invalid tag");
            w.tags.push_back(t.as_string()->get());
        }
    if (auto args = table["args"].as_array())
        for (auto &arg : *args) {
            auto t = arg.as_table();
            if (!t)
                throw runtime_error("invalid argument");
            WorkflowArg a{field(*t, "name"), field(*t, "description"), nullopt};
            if (t->contains("default"))
                a.initial = field(*t, "default");
            w.args.push_back(std::move(a));
        }
    validate(w);
    return w;
}

vector<fs::path> directories() {
    vector<fs::path> dirs;
    auto add = [&](fs::path p) {
        if (dirs.size() < 64 && p.is_absolute() && find(dirs.begin(), dirs.end(), p) == dirs.end())
            dirs.push_back(p);
    };
    add(fs::path(g_get_user_config_dir()) / "temper/workflows");
    if (auto value = g_getenv("TEMPER_WORKFLOW_DIR")) {
        auto paths = g_strsplit(value, G_SEARCHPATH_SEPARATOR_S, -1);
        for (auto p = paths; *p; ++p)
            add(*p);
        g_strfreev(paths);
    }
    add(fs::path(g_get_user_data_dir()) / "temper/workflows");
    for (auto p = g_get_system_data_dirs(); *p; ++p)
        add(fs::path(*p) / "temper/workflows");
    return dirs;
}
} // namespace

WorkflowLibrary discover_workflows() {
    WorkflowLibrary result;
    set<string> names;
    for (auto &dir : directories()) {
        error_code ec;
        vector<fs::path> paths;
        int inspected = 0;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end && ++inspected <= 4096;
             it.increment(ec)) {
            auto ext = ui::take(g_ascii_strdown(it->path().extension().c_str(), -1));
            if (ext == ".yaml" || ext == ".yml" || ext == ".toml")
                paths.push_back(it->path());
        }
        sort(paths.begin(), paths.end());
        if (paths.size() > 512)
            paths.resize(512);
        for (auto &path : paths)
            try {
                auto w = load(path);
                if (names.insert(w.name).second)
                    result.entries.push_back(std::move(w));
                if (result.entries.size() == 1024)
                    return result;
            } catch (const runtime_error &e) {
                if (result.skipped++ == 0)
                    result.first_error =
                        ui::take(g_filename_display_basename(path.c_str())) + " — " + e.what();
            }
    }
    return result;
}

bool workflow_matches(const Workflow &w, const string &query) {
    if (!g_utf8_validate(query.data(), query.size(), nullptr))
        return false;
    auto fold = [](string_view text) { return ui::take(g_utf8_casefold(text.data(), text.size())); };
    auto term = fold(trim(query));
    auto matches = [&](const string &field) { return fold(field).find(term) != string::npos; };
    return term.empty() || matches(w.name) || matches(w.description) || matches(w.command) ||
           any_of(w.tags.begin(), w.tags.end(), matches);
}

namespace {
// Preview and insertion share the exact same brace parsing and safety limits.
// A preview can contain unfilled fields. Insertion always requires a complete command.
struct Expansion {
    string text, missing;

    void require_complete() const {
        if (!missing.empty())
            throw runtime_error("missing values: " + missing);
    }
};

Expansion expand_template(const Workflow &w, const map<string, string> &values) {
    validate(w);
    map<string, optional<string>, less<>> bindings;
    for (auto &a : w.args) {
        auto value = a.initial;
        if (auto p = values.find(a.name); p != values.end())
            value = p->second;
        if (value) {
            check(*value, max_command, true);
            if (!a.initial && trim(*value).empty())
                value = nullopt;
        }
        bindings.emplace(a.name, value);
    }
    // Precompute close positions so unmatched openers do not trigger repeated
    // scans of the rest of the template. Double braces may be nested.
    string_view s = w.command;
    vector<size_t> close(s.size() + 1, string::npos), pair(s.size() + 1, string::npos);
    for (size_t i = s.size(); i-- > 0;) {
        close[i] = s[i] == '}' ? i : close[i + 1];
        if (s.substr(i, 2) == "}}")
            pair[i] = i;
        else if (s.substr(i, 2) == "{{") {
            if (pair[i + 2] != string::npos)
                pair[i] = pair[pair[i + 2] + 2];
        } else
            pair[i] = pair[i + 1];
    }
    string out, missing;
    set<string_view> seen;
    for (size_t i = 0; i < s.size();) {
        if (out.size() > max_command)
            throw runtime_error("command too long");
        if (s[i] == '{') {
            bool twice = s.substr(i, 2) == "{{";
            size_t width = twice ? 2 : 1;
            size_t end = twice ? pair[i + 2] : close[i + 1];
            if (end != string::npos) {
                auto name = trim(s.substr(i + width, end - i - width));
                if (auto p = bindings.find(name); p != bindings.end()) {
                    if (p->second)
                        out += *p->second;
                    else {
                        out += s.substr(i, end + width - i);
                        if (seen.insert(name).second) {
                            if (!missing.empty())
                                missing += ", ";
                            missing += name;
                        }
                    }
                    i = end + width;
                } else if (twice) {
                    out += '{';
                    i += 2;
                } else {
                    out += s.substr(i, end - i + 1);
                    i = end + 1;
                }
                continue;
            }
        }
        if (s.substr(i, 2) == "}}")
            ++i;
        out += s[i++];
    }
    check(out, max_command);
    return {std::move(out), std::move(missing)};
}

// A delayed activation can keep a button or entry alive after its window
// closes. Never use its sibling widgets (or the insertion callback) then.
struct DialogRef {
    GWeakRef window;
    explicit DialogRef(GtkWindow *dialog) { g_weak_ref_init(&window, dialog); }
    ~DialogRef() { g_weak_ref_clear(&window); }
    GtkWindow *acquire() {
        auto *dialog = GTK_WINDOW(g_weak_ref_get(&window));
        if (dialog && !gtk_widget_get_realized(GTK_WIDGET(dialog)))
            g_clear_object(&dialog);
        return dialog;
    }
};

void arguments(GtkWindow *parent, const Workflow &w, WorkflowInsert insert, bool close_library) {
    using namespace ui;
    auto body = pad(column(12), 18);
    auto dlg = dialog(parent, w.name.c_str(), 530, 370, body);
    auto owner = make_shared<DialogRef>(dlg);
    if (!w.description.empty())
        add(body, label(w.description));
    if (!w.source.empty())
        add(body, label(w.source, "dim-label"));
    auto fields = w.args.empty() ? nullptr : column(8);
    if (fields)
        add(body, scroll(fields));
    map<string, GtkWidget *> entries;
    for (auto &arg : w.args) {
        auto item = add(fields, row());
        auto captions = add(item, expand(column(2)));
        add(captions, label(arg.name + (arg.initial ? "" : " *")));
        if (!arg.description.empty())
            add(captions, label(arg.description, "dim-label"));
        auto entry = entries[arg.name] = add(item, gtk_entry_new());
        string initial = arg.initial.value_or("");
        gtk_editable_set_text(GTK_EDITABLE(entry), initial.c_str());
        auto reset = [owner, entry, initial] {
            g_autoptr(GtkWindow) form = owner->acquire();
            if (form)
                gtk_editable_set_text(GTK_EDITABLE(entry), initial.c_str());
        };
        add(item, icon("edit-undo-symbolic", "Restore initial value", reset));
    }
    auto preview = label("", "monospace");
    gtk_label_set_selectable(GTK_LABEL(preview), true);
    gtk_label_set_wrap(GTK_LABEL(preview), true);
    gtk_label_set_wrap_mode(GTK_LABEL(preview), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_ellipsize(GTK_LABEL(preview), PANGO_ELLIPSIZE_NONE);
    auto area = add(body, scroll(preview));
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(area), 52);
    gtk_widget_set_valign(preview, GTK_ALIGN_START);
    auto error = add(body, label("", "error"));
    gtk_label_set_wrap(GTK_LABEL(error), true);
    gtk_label_set_wrap_mode(GTK_LABEL(error), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_lines(GTK_LABEL(error), 3);
    visible(error, false);
    auto submit = add(body, styled(gtk_button_new_with_label("Insert at prompt"), "suggested-action"));
    // Share one copy of the template, bindings and submission guard across
    // all signals, including synchronously emitted changes during teardown.
    auto update = [=, submitting = false](bool commit) mutable {
        if (submitting)
            return;
        g_autoptr(GtkWindow) form = owner->acquire();
        if (!form)
            return;
        visible(error, false);
        map<string, string> values;
        for (auto &[name, entry] : entries)
            values[name] = gtk_editable_get_text(GTK_EDITABLE(entry));
        Expansion result;
        bool complete = false;
        try {
            result = expand_template(w, values);
            result.require_complete();
            complete = true;
        } catch (const runtime_error &e) {
            gtk_label_set_text(GTK_LABEL(error), e.what());
            visible(error, true);
        }
        gtk_label_set_text(GTK_LABEL(preview), result.text.c_str());
        gtk_widget_set_sensitive(submit, complete);
        if (!commit || !complete)
            return;
        auto *parent = gtk_window_get_transient_for(form);
        if (!parent || !gtk_widget_get_realized(GTK_WIDGET(parent)))
            return;
        g_autoptr(GtkWindow) picker = GTK_WINDOW(g_object_ref(parent));
        submitting = true;
        auto rejection = insert(result.text);
        if (!gtk_widget_get_realized(GTK_WIDGET(form)))
            return;
        if (rejection) {
            submitting = false;
            gtk_label_set_text(GTK_LABEL(error), ("Nothing inserted. " + *rejection).c_str());
            visible(error, true);
            return;
        }
        gtk_window_destroy(form);
        if (close_library && gtk_widget_get_realized(GTK_WIDGET(picker)))
            gtk_window_destroy(picker);
    };
    auto state = make_shared<decltype(update)>(std::move(update));
    auto refresh = [state](bool commit) { (*state)(commit); };
    for (auto &[_, entry] : entries) {
        connect(entry, "changed", [refresh] { refresh(false); });
        connect(entry, "activate", [refresh] { refresh(true); });
    }
    connect(submit, "clicked", [refresh] { refresh(true); });
    gtk_window_present(dlg);
    refresh(false);
    gtk_widget_grab_focus(w.args.empty() ? submit : entries.at(w.args.front().name));
}
} // namespace

string render_workflow(const Workflow &workflow, const map<string, string> &values) {
    auto result = expand_template(workflow, values);
    result.require_complete();
    return std::move(result.text);
}

void workflow_form(GtkWindow *parent, Workflow workflow, WorkflowInsert insert) {
    arguments(parent, workflow, std::move(insert), false);
}

void workflows(GtkWindow *parent, string query, WorkflowInsert insert) {
    using namespace ui;
    auto body = pad(column(10), 16);
    auto dlg = dialog(parent, "Workflows", 570, 450, body);
    auto search = add(body, gtk_entry_new());
    gtk_entry_set_placeholder_text(GTK_ENTRY(search), "Search workflows and tags");
    if (query.starts_with(':'))
        query.erase(0, 1);
    gtk_editable_set_text(GTK_EDITABLE(search), query.c_str());
    auto list = column(6);
    add(body, scroll(list));
    auto footer = add(body, label("Loading workflows…", "dim-label"));
    struct Scan {
        shared_ptr<DialogRef> owner;
        GtkWidget *search, *list, *footer;
        WorkflowInsert insert;
        WorkflowLibrary library;
    };
    auto scan = new Scan{make_shared<DialogRef>(dlg), search, list, footer, std::move(insert), {}};
    auto task = g_task_new(
        nullptr, nullptr,
        [](GObject *, GAsyncResult *result, gpointer) {
            auto data = static_cast<Scan *>(g_task_get_task_data(G_TASK(result)));
            auto owner = data->owner;
            g_autoptr(GtkWindow) dialog = owner->acquire();
            if (!dialog)
                return;
            auto &library = data->library;
            auto hint = library.skipped ? to_string(library.skipped) + " skipped · " + library.first_error
                                        : to_string(library.entries.size()) + " workflows · " +
                                              directories().front().string();
            gtk_label_set_text(GTK_LABEL(data->footer), hint.c_str());
            vector<pair<GtkWidget *, shared_ptr<Workflow>>> rows;
            for (auto &w : library.entries) {
                auto btn = add(data->list, gtk_button_new());
                auto col = column(4);
                gtk_button_set_child(GTK_BUTTON(btn), col);
                add(col, label(w.name));
                add(col, label(w.description.empty() ? w.command : w.description, "dim-label"));
                auto workflow = make_shared<Workflow>(std::move(w));
                rows.emplace_back(btn, workflow);
                connect(btn, "clicked", [owner, workflow, insert = data->insert] {
                    g_autoptr(GtkWindow) picker = owner->acquire();
                    if (picker)
                        arguments(picker, *workflow, insert, true);
                });
            }
            auto empty =
                add(data->list,
                    label("No matching workflows. Add a YAML or TOML file to the workflow directory."));
            auto filter = [owner, rows = std::move(rows), empty, search = data->search](bool open) {
                g_autoptr(GtkWindow) picker = owner->acquire();
                if (!picker)
                    return;
                string q = gtk_editable_get_text(GTK_EDITABLE(search));
                GtkWidget *first = nullptr;
                for (auto &[btn, workflow] : rows) {
                    bool match = workflow_matches(*workflow, q);
                    visible(btn, match);
                    if (match && !first)
                        first = btn;
                }
                visible(empty, !first);
                if (open && first)
                    gtk_widget_activate(first);
            };
            connect(data->search, "changed", [filter] { filter(false); });
            connect(data->search, "activate", [filter] { filter(true); });
            filter(false);
        },
        nullptr);
    g_task_set_task_data(task, scan, [](gpointer p) { delete static_cast<Scan *>(p); });
    g_task_run_in_thread(task, [](GTask *task, gpointer, gpointer data, GCancellable *) {
        auto &lib = static_cast<Scan *>(data)->library;
        try {
            lib = discover_workflows();
        } catch (const exception &) {
            lib.skipped = 1;
            lib.first_error = "Cannot read workflow library";
        }
        g_task_return_boolean(task, true);
    });
    g_object_unref(task);
    gtk_window_present(dlg);
}
} // namespace temper

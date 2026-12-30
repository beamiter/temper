#include "review.hpp"
#include "ui.hpp"
#include <algorithm>
#include <fcntl.h>
#include <json-glib/json-glib.h>
#include <memory>
#include <stdexcept>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>

namespace temper {
using namespace std;

namespace {
constexpr size_t max_selected = 64, max_recent = 256;
string caption(const Block &b) {
    return "#" + to_string(b.id) + "  ·  exit " + (b.status < 0 ? "?" : to_string(b.status)) + "  ·  " +
           to_string(b.duration_ms) + " ms  ·  " + b.cwd;
}

vector<string_view> lines(string_view text, bool &limited) {
    vector<string_view> result;
    while (!text.empty() && result.size() < 5000) {
        auto n = text.find('\n');
        auto line = text.substr(0, n == text.npos ? n : n + 1);
        result.push_back(line);
        text.remove_prefix(line.size());
    }
    limited |= !text.empty();
    return result;
}

string fence(const string &text, const string &lang = "") {
    size_t run = 0, max_run = 2;
    for (char c : text) {
        run = c == '`' ? run + 1 : 0;
        max_run = max(run, max_run);
    }
    string delimiter(max_run + 1, '`');
    return delimiter + lang + "\n" + text + "\n" + delimiter + "\n\n";
}

string record_json(const Block &b) {
    auto *o = json_object_new();
    json_object_set_int_member(o, "id", b.id);
    json_object_set_string_member(o, "cmd", b.command.c_str());
    if (b.cwd.empty())
        json_object_set_null_member(o, "cwd");
    else
        json_object_set_string_member(o, "cwd", b.cwd.c_str());
    if (b.status < 0)
        json_object_set_null_member(o, "exit_code");
    else
        json_object_set_int_member(o, "exit_code", b.status);
    json_object_set_int_member(o, "duration_ms", b.duration_ms);
    if (b.end_ms > 0)
        json_object_set_int_member(o, "end_time_ms", b.end_ms);
    else
        json_object_set_null_member(o, "end_time_ms");
    if (b.end_ms > 0 && b.duration_ms >= 0 && b.duration_ms <= b.end_ms)
        json_object_set_int_member(o, "start_time_ms", b.end_ms - b.duration_ms);
    else
        json_object_set_null_member(o, "start_time_ms");
    json_object_set_boolean_member(o, "command_exact", false);
    json_object_set_boolean_member(o, "command_truncated", false);
    json_object_set_string_member(o, "completion_provenance", "shell_hook");
    json_object_set_string_member(o, "lifecycle_health", b.status < 0 ? "unknown" : "complete");
    json_object_set_boolean_member(o, "is_background", false);
    json_object_set_boolean_member(o, "output_available", b.output_available);
    if (b.output_available) {
        json_object_set_boolean_member(o, "output_truncated", b.output_truncated);
        json_object_set_string_member(o, "output", b.output.c_str());
    }
    auto *node = json_node_new(JSON_NODE_OBJECT);
    json_node_take_object(node, o);
    string result = ui::take(json_to_string(node, true));
    json_node_unref(node);
    return result;
}

string document(const Selection &items, bool json, bool session);
string save(const Selection &items, bool json, bool session = false) {
    const auto data = document(items, json, session);
    const auto dir = string(g_get_user_data_dir()) + "/temper/exports";
    if (g_mkdir_with_parents(dir.c_str(), 0700))
        throw runtime_error("Cannot create the exports directory.");
    const auto file = dir + (session ? "/session-" : "/selected-") + ui::take(g_uuid_string_random()) +
                      (json ? ".json" : ".md");
    auto fd = open(file.c_str(), O_WRONLY | O_CLOEXEC | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (fd < 0)
        throw runtime_error("Cannot create the export file.");
    size_t n = 0;
    while (n < data.size()) {
        ssize_t count = write(fd, data.data() + n, data.size() - n);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            break;
        n += size_t(count);
    }
    if (close(fd) != 0 || n != data.size()) {
        unlink(file.c_str());
        throw runtime_error("Could not write the complete export.");
    }
    return file;
}
string document(const Selection &items, bool json, bool session) {
    if (!session && (items.empty() || items.size() > max_selected))
        throw invalid_argument("Select 1 to 64 command records.");
    constexpr size_t budget = 8 * 1024 * 1024;
    constexpr auto error = "Export exceeds 8 MiB. Select fewer records.";
    string out =
        json ? R"({"schema_version":1,"scope":"selected_records","order":"oldest_to_newest","records":[)"
             : "# Selected Command Records\n\n" + to_string(items.size()) +
                   " selected records · oldest to newest · retained output only\n\n";
    if (session)
        out = json ? "["
                   : "# Session Command Records\n\n" + to_string(items.size()) +
                         " retained records · oldest to newest\n\n";
    for (auto *ptr : items) {
        if (!ptr)
            throw invalid_argument("Command record unavailable.");
        const auto &b = *ptr;
        if (b.command.size() + b.cwd.size() + b.output.size() > budget)
            throw length_error(error);
        if (json) {
            if (out.back() != '[')
                out += ',';
            out += record_json(b);
        } else {
            out += "## Record #" + to_string(b.id) + "\n\n**Command**\n" + fence(b.command, "sh");
            out += "**Exit code** " + (b.status < 0 ? "unknown" : to_string(b.status)) + "\n\n";
            out += "**Command capture** Best-effort shell history\n\n";
            out += "**Working directory**\n" + fence(b.cwd);
            out += "**Duration** " + to_string(b.duration_ms) + " ms\n\n";
            out += "**Output** ";
            if (!b.output_available)
                out += "unavailable\n\n";
            else
                out += string(b.output_truncated ? "(truncated)\n" : "\n") + fence(b.output);
        }
        if (out.size() > budget)
            throw length_error(error);
    }
    if (json)
        out += session ? "]\n" : "]}\n";
    if (out.size() > budget)
        throw length_error(error);
    return out;
}

} // namespace

string selected_document(const Selection &items, bool json) {
    return document(items, json, false);
}

string compare_outputs(const Block &before, const Block &after) {
    string title = "Before  " + caption(before) + "\n$ " + before.command + "\n\nAfter   " + caption(after) +
                   "\n$ " + after.command + "\n\n";
    if (!before.output_available || !after.output_available)
        return title + "Output unavailable for one or both commands.";
    if (before.output_truncated || after.output_truncated)
        title += "Truncated output. Only retained text is compared.\n";
    bool limited = false;
    const auto a = lines(before.output, limited), b = lines(after.output, limited);
    if (limited)
        title += "Comparison limited to the first 5,000 retained lines.\n";
    // Bound the LCS table independently of the output byte limit.
    const size_t stride = b.size() + 1;
    const bool coarse = (a.size() + 1) * stride > 2000000;
    vector<uint16_t> lcs;
    auto cell = [&](size_t i, size_t j) -> uint16_t & { return lcs[i * stride + j]; };
    if (coarse)
        title += "Approximate alignment. Exact comparison would exceed the memory budget.\n";
    else {
        lcs.resize((a.size() + 1) * stride);
        for (size_t i = a.size(); i-- > 0;)
            for (size_t j = b.size(); j-- > 0;)
                cell(i, j) = a[i] == b[j] ? 1 + cell(i + 1, j + 1) : max(cell(i + 1, j), cell(i, j + 1));
    }
    string diff;
    size_t same = 0;
    auto emit = [&](char op, string_view line) {
        diff += op;
        diff += ' ';
        diff += line;
        if (!line.ends_with('\n'))
            diff += "  [no final newline]\n";
    };
    for (size_t i = 0, j = 0; i < a.size() || j < b.size();) {
        if (i < a.size() && j < b.size() && a[i] == b[j]) {
            emit(' ', a[i++]);
            ++j;
            ++same;
        } else if (j == b.size() || (i < a.size() && (coarse ? i <= j : cell(i + 1, j) >= cell(i, j + 1)))) {
            emit('-', a[i++]);
        } else
            emit('+', b[j++]);
    }
    return title + "+" + to_string(b.size() - same) + " added   -" + to_string(a.size() - same) +
           " removed   " + to_string(same) + " unchanged\n\n" + diff;
}

Selection resolve_selection(const vector<Block> *blocks, const ReviewIds &ids) {
    if (!blocks || ids.empty())
        return {};
    unordered_set<uint64_t> wanted(ids.begin(), ids.end());
    if (wanted.size() != ids.size())
        return {};
    Selection result;
    for (auto &b : *blocks)
        if (wanted.contains(b.id))
            result.push_back(&b);
    if (result.size() != ids.size())
        return {};
    for (auto *b : result)
        if (!wanted.erase(b->id))
            return {};
    return result;
}

namespace {
using namespace ui;
using Lookup = unordered_map<uint64_t, const Block *>;

Lookup index_records(const vector<Block> *blocks) {
    Lookup index;
    if (blocks)
        for (const auto &b : *blocks)
            if (!index.emplace(b.id, &b).second)
                index[b.id] = nullptr;
    return index;
}

struct Entry {
    uint64_t id;
    GtkWidget *check;
    bool missing = false;
    bool active() const { return gtk_check_button_get_active(GTK_CHECK_BUTTON(check)); }
    void set(bool value) const { gtk_check_button_set_active(GTK_CHECK_BUTTON(check), value); }
    void unavailable() {
        if (!missing) {
            missing = true;
            gtk_check_button_set_child(
                GTK_CHECK_BUTTON(check),
                label("#" + to_string(id) + "  ·  Unavailable. Deselect to continue."));
            visible(check, true);
        }
        gtk_widget_set_sensitive(check, active());
    }
};

struct Review {
    ReviewContext context;
    vector<Entry> records;
    GtkWidget *preview, *notice, *compare, *markdown, *json, *recall, *copy_cmd, *copy_output;
    bool batch = false;

    ReviewIds selected() const {
        ReviewIds ids;
        for (const auto &r : records)
            if (r.active())
                ids.push_back(r.id);
        return ids;
    }

    void select(bool active) {
        if (active && ranges::count_if(records, [](const Entry &e) {
                          return e.active() || (!e.missing && gtk_widget_get_visible(e.check));
                      }) > int(max_selected))
            return status("Select up to 64 commands. Filter the list first. Selection unchanged.");
        batch = true;
        for (auto &r : records)
            if (!active || (!r.missing && gtk_widget_get_visible(r.check)))
                r.set(active);
        batch = false;
        refresh();
    }

    void show(const string &text) {
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(preview)), text.c_str(), -1);
    }

    void status(const string &text) {
        gtk_label_set_text(GTK_LABEL(notice), text.c_str());
        gtk_widget_set_tooltip_text(notice, text.c_str());
    }

    Selection current() {
        auto items = resolve_selection(context.source(), selected());
        if (items.empty())
            refresh();
        return items;
    }

    void copy_selection(bool output) {
        auto items = current();
        if (items.empty())
            return;
        string result;
        for (auto *item : items) {
            if (output && !item->output_available)
                return status("Output unavailable. Clipboard unchanged.");
            if (!output && !safe_history_text(item->command))
                return status("Unsafe or multiline command. Clipboard unchanged.");
            if (item != items.front())
                result += '\n';
            result += (output ? item->output : item->command);
            if (result.size() > (output ? 8 * 1024 * 1024 : 256 * 1024))
                return status("Selection too large. Clipboard unchanged.");
        }
        copy(preview, result);
        status("Copied " + to_string(items.size()) + (output ? " outputs" : " commands"));
    }

    void refresh(GtkWidget *changed = nullptr) {
        if (batch)
            return;
        auto ids = selected();
        if (ids.size() > max_selected && changed) {
            batch = true;
            gtk_check_button_set_active(GTK_CHECK_BUTTON(changed), false);
            batch = false;
            return status("Select up to 64 commands. Selection unchanged.");
        }
        const auto *blocks = context.source();
        auto index = index_records(blocks);
        for (auto &r : records)
            if (!index[r.id])
                r.unavailable();
        if (blocks)
            context.remember(ids);
        auto items = resolve_selection(blocks, ids);
        status(to_string(ids.size()) + " selected  ·  Export up to 64 records (8 MiB)");
        gtk_widget_set_sensitive(compare, items.size() == 2);
        for (auto *w : {markdown, json, copy_cmd})
            gtk_widget_set_sensitive(w, !items.empty());
        gtk_widget_set_sensitive(copy_output, !items.empty() && ranges::all_of(items, [](const Block *b) {
                                     return b->output_available;
                                 }));
        gtk_widget_set_sensitive(recall, items.size() == 1 && safe_history_text(items.front()->command));
        if (!ids.empty() && items.empty()) {
            status("Selection unavailable. Deselect the missing records or clear the selection.");
            return show("The original records are no longer available. No replacement was selected.");
        }
        string text;
        for (auto *b : items) {
            text += caption(*b) + "\n$ " + b->command + "\n";
            if (!b->output_available)
                text += "[Output unavailable]";
            else
                text += (b->output_truncated ? "[Truncated]\n" : "") + b->output;
            text += "\n\n";
            if (text.size() > 512 * 1024) {
                text += "[Preview limited. Export includes every selected record.]";
                break;
            }
        }
        if (items.empty())
            text = records.empty() ? "No completed commands in this pane."
                                   : "Choose a command to see its output, or two to compare them.";
        show(text);
    }

    void filter(const string &query) {
        auto needle = take(g_utf8_casefold(query.c_str(), -1));
        auto index = index_records(context.source());
        for (auto &r : records) {
            auto *b = index[r.id];
            if (!b) {
                r.unavailable();
                continue;
            }
            auto contains = [&](const string &s) {
                return take(g_utf8_casefold(s.c_str(), -1)).find(needle) != string::npos;
            };
            visible(r.check,
                    needle.empty() || contains(b->command) || contains(caption(*b)) || contains(b->output));
        }
    }
    void compare_selection() {
        auto items = current();
        if (items.size() == 2)
            show(compare_outputs(*items[0], *items[1]));
    }
    void save_selection(bool as_json) {
        auto items = current();
        if (items.empty())
            return;
        try {
            auto path = save(items, as_json);
            status("Saved " + path);
            show("Saved " + path);
        } catch (const exception &e) {
            status(e.what());
        }
    }
};
} // namespace

GtkWindow *review(GtkWindow *parent, ReviewContext context, ReviewIds checked, int action) {
    using namespace ui;
    auto *blocks = context.source();
    if (!blocks)
        return nullptr;
    const bool oversized = checked.size() > max_selected;
    if (oversized)
        checked.clear();
    const bool session = action == review_session_markdown || action == review_session_json;
    if (session || action == review_markdown || action == review_json) {
        Selection items;
        if (session) {
            for (const auto &block : *blocks)
                items.push_back(&block);
        } else
            items = resolve_selection(blocks, checked);
        if (!items.empty()) {
            try {
                context.notify("Saved " +
                               save(items, action == review_json || action == review_session_json, session));
            } catch (const exception &e) {
                context.notify(e.what());
            }
            return nullptr;
        }
    }
    auto r = make_shared<Review>();
    r->context = std::move(context);
    auto *root = pad(column(10), 14);
    auto *window = dialog(parent, "Review and compare command output", 920, 565, root);
    auto *bar = add(root, row());
    auto *query = add(bar, expand(gtk_search_entry_new()));
    gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(query),
                                          "Filter by command, output, directory or ID");
    connect(query, "search-changed", [r, query] { r->filter(gtk_editable_get_text(GTK_EDITABLE(query))); });
    add(bar, button("Select all", [r] { r->select(true); }, "Select all visible commands"));
    add(bar, button("Clear", [r] { r->select(false); }));
    auto *split = add(root, expand(gtk_paned_new(GTK_ORIENTATION_HORIZONTAL), true));
    auto *list = column(7);
    gtk_paned_set_start_child(GTK_PANED(split), scroll(list));
    gtk_paned_set_position(GTK_PANED(split), 340);
    auto *view = r->preview = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(view), false);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(view), true);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(view), 12);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(view), 10);
    gtk_paned_set_end_child(GTK_PANED(split), scroll(view));
    auto make_entry = [&](uint64_t id, bool pick, const Block *block) {
        auto *check = gtk_check_button_new();
        gtk_box_prepend(GTK_BOX(list), check);
        gtk_check_button_set_active(GTK_CHECK_BUTTON(check), pick);
        auto &entry = r->records.emplace_back(Entry{id, check});
        if (block) {
            auto *title = column(2);
            add(title, label(block->command));
            add(title, label(caption(*block), "dim-label"));
            gtk_check_button_set_child(GTK_CHECK_BUTTON(check), title);
        } else
            entry.unavailable();
        connect(check, "toggled", [r, check] { r->refresh(check); });
    };
    unordered_set<uint64_t> wanted(checked.begin(), checked.end());
    for (size_t i = 0; i < blocks->size(); ++i) {
        const auto &b = (*blocks)[i];
        bool pick = wanted.erase(b.id);
        if (pick || blocks->size() - i <= max_recent)
            make_entry(b.id, pick, &b);
    }
    for (auto id : checked)
        if (wanted.erase(id))
            make_entry(id, true, nullptr);
    r->notice = add(root, label(""));
    gtk_label_set_selectable(GTK_LABEL(r->notice), true);
    auto *controls = add(root, row());
    r->compare = add(
        controls, styled(button("Compare 2 outputs", [r] { r->compare_selection(); }), "suggested-action"));
    r->copy_cmd = add(controls, button("Copy commands", [r] { r->copy_selection(false); }));
    r->copy_output = add(controls, button("Copy output", [r] { r->copy_selection(true); }));
    r->recall = add(controls, button(
                                  "Reinput",
                                  [r, window] {
                                      auto items = r->current();
                                      if (items.size() != 1 || !safe_history_text(items.front()->command))
                                          return;
                                      string command = items.front()->command;
                                      gtk_window_destroy(window);
                                      r->context.paste(std::move(command));
                                  },
                                  "Insert one single-line command without running it"));
    add(controls, expand(label("")));
    r->markdown = add(controls, button("Export Markdown", [r] { r->save_selection(false); }));
    r->json = add(controls, button("Export JSON", [r] { r->save_selection(true); }));
    r->refresh();
    if (oversized)
        r->status("Selection exceeds 64 commands. Filter the list and choose up to 64.");
    else if (action == review_compare && checked.size() == 2)
        r->compare_selection();
    gtk_window_present(window);
    return window;
}
} // namespace temper

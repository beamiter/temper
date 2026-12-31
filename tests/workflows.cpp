#include "workflows.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <stdexcept>

using namespace temper;
namespace fs = std::filesystem;

namespace {
GtkWidget *find(GtkWidget *root, GType type, const char *text = nullptr) {
    if (g_type_is_a(G_OBJECT_TYPE(root), type)) {
        if (!text)
            return root;
        const char *label =
            GTK_IS_LABEL(root) ? gtk_label_get_text(GTK_LABEL(root)) : gtk_button_get_label(GTK_BUTTON(root));
        if (g_strcmp0(text, label) == 0)
            return root;
    }
    for (auto *c = gtk_widget_get_first_child(root); c; c = gtk_widget_get_next_sibling(c))
        if (auto *found = find(c, type, text))
            return found;
    return nullptr;
}

void form() {
    auto *parent = GTK_WINDOW(gtk_window_new());
    gtk_window_present(parent);
    auto *windows = gtk_window_get_toplevels();
    auto count = g_list_model_get_n_items(windows);
    int calls = 0;
    GtkWidget *submit = nullptr;
    workflows(parent, ":Search text", [&](const std::string &command) -> std::optional<std::string> {
        assert(g_list_model_get_n_items(windows) == count + 2);
        ++calls;
        if (calls == 1) {
            assert(command == "rg 中文 . {a,b}");
            return "Shell busy";
        }
        assert(calls == 2 && command == "rg retry . {a,b}");
        g_signal_emit_by_name(submit, "clicked"); // do not re-enter the insertion
        return std::nullopt;
    });
    g_autoptr(GtkWindow) picker = GTK_WINDOW(g_list_model_get_item(windows, count));
    GtkWidget *name = nullptr;
    auto deadline = g_get_monotonic_time() + 5 * G_TIME_SPAN_SECOND;
    while (!(name = find(GTK_WIDGET(picker), GTK_TYPE_LABEL, "Search text")) &&
           g_get_monotonic_time() < deadline) {
        g_main_context_iteration(nullptr, false);
        g_usleep(1000);
    }
    assert(name);
    auto *row = gtk_widget_get_ancestor(name, GTK_TYPE_BUTTON);
    assert(row);
    auto *filter = find(GTK_WIDGET(picker), GTK_TYPE_ENTRY);
    gtk_editable_set_text(GTK_EDITABLE(filter), "absent");
    assert(!gtk_widget_is_visible(row));
    gtk_editable_set_text(GTK_EDITABLE(filter), "GrEp-TaG");
    assert(gtk_widget_is_visible(row));
    g_signal_emit_by_name(row, "clicked");
    g_autoptr(GtkWidget) dialog = GTK_WIDGET(g_list_model_get_item(windows, count + 1));
    auto *entry = find(dialog, GTK_TYPE_ENTRY);
    submit = find(dialog, GTK_TYPE_BUTTON, "Insert at prompt");
    assert(entry && submit && !gtk_widget_is_sensitive(submit));
    assert(find(dialog, GTK_TYPE_LABEL, "rg {{ pattern }} . {a,b}"));
    assert(find(dialog, GTK_TYPE_LABEL, "missing values: pattern"));
    g_signal_emit_by_name(entry, "activate");
    assert(!calls);
    gtk_editable_set_text(GTK_EDITABLE(entry), "中文");
    assert(gtk_widget_is_sensitive(submit) && !calls);
    g_signal_emit_by_name(entry, "activate");
    assert(calls == 1 && gtk_widget_is_visible(dialog) && gtk_widget_is_sensitive(submit));
    assert(!g_strcmp0(gtk_editable_get_text(GTK_EDITABLE(entry)), "中文"));
    assert(find(dialog, GTK_TYPE_LABEL, "rg 中文 . {a,b}"));
    auto *error = find(dialog, GTK_TYPE_LABEL, "Nothing inserted. Shell busy");
    assert(error && gtk_widget_is_visible(error));
    gtk_editable_set_text(GTK_EDITABLE(entry), "retry");
    assert(!gtk_widget_is_visible(error) && calls == 1);
    g_object_ref(submit);
    g_signal_emit_by_name(submit, "clicked");
    assert(calls == 2 && g_list_model_get_n_items(windows) == count);
    g_signal_emit_by_name(submit, "clicked"); // retained widget after close
    assert(calls == 2);
    g_object_unref(submit);
    gtk_window_destroy(parent);
}

void direct_form() {
    auto *parent = GTK_WINDOW(gtk_window_new());
    gtk_window_present(parent);
    auto *windows = gtk_window_get_toplevels();
    auto count = g_list_model_get_n_items(windows);
    int calls = 0;
    Workflow w;
    w.name = "Deploy";
    w.command = "echo {service} {{ target }} {target} [{suffix}]";
    w.args = {{"service", {}, {}}, {"target", {}, {}}, {"suffix", {}, ""}};
    workflow_form(parent, w, [&](const std::string &command) -> std::optional<std::string> {
        assert(command == "echo web 测试 测试 []");
        if (++calls == 1)
            return "Busy";
        return std::nullopt;
    });
    g_autoptr(GtkWidget) form = GTK_WIDGET(g_list_model_get_item(windows, count));
    auto *submit = find(form, GTK_TYPE_BUTTON, "Insert at prompt");
    auto *service = find(form, GTK_TYPE_ENTRY);
    assert(submit && service && !gtk_widget_is_sensitive(submit));
    auto *row = gtk_widget_get_next_sibling(gtk_widget_get_parent(service));
    auto *target = find(row, GTK_TYPE_ENTRY);
    assert(target && find(form, GTK_TYPE_LABEL, "missing values: service, target"));
    gtk_editable_set_text(GTK_EDITABLE(service), "web");
    gtk_editable_set_text(GTK_EDITABLE(target), "　");
    assert(find(form, GTK_TYPE_LABEL, "echo web {{ target }} {target} []"));
    assert(find(form, GTK_TYPE_LABEL, "missing values: target"));
    g_signal_emit_by_name(submit, "clicked"); // bypass sensitivity to exercise strict submission
    assert(!calls && !gtk_widget_is_sensitive(submit));
    gtk_editable_set_text(GTK_EDITABLE(target), "测试");
    assert(gtk_widget_is_sensitive(submit));
    g_signal_emit_by_name(gtk_widget_get_next_sibling(target), "clicked");
    assert(!gtk_widget_is_sensitive(submit));
    assert(find(form, GTK_TYPE_LABEL, "echo web {{ target }} {target} []"));
    gtk_editable_set_text(GTK_EDITABLE(target), "bad\u202etext");
    g_signal_emit_by_name(target, "activate");
    assert(!calls && !gtk_widget_is_sensitive(submit));
    assert(!find(form, GTK_TYPE_LABEL, "echo web {{ target }} {target} []"));
    assert(find(form, GTK_TYPE_LABEL, "unsafe control or invisible character"));
    gtk_editable_set_text(GTK_EDITABLE(target), "测试");
    g_signal_emit_by_name(target, "activate");
    assert(calls == 1 && gtk_widget_is_visible(form));
    assert(find(form, GTK_TYPE_LABEL, "Nothing inserted. Busy"));
    assert(find(form, GTK_TYPE_LABEL, "echo web 测试 测试 []"));
    g_signal_emit_by_name(submit, "clicked");
    assert(calls == 2 && g_list_model_get_n_items(windows) == count);
    assert(gtk_widget_is_visible(GTK_WIDGET(parent)));

    w.args.clear();
    w.command = "echo {{a,b}}";
    auto insert = [&](const std::string &text) {
        assert(text == "echo {a,b}");
        ++calls;
        return std::nullopt;
    };
    workflow_form(parent, w, insert);
    g_autoptr(GtkWidget) preview = GTK_WIDGET(g_list_model_get_item(windows, count));
    assert(calls == 2 && find(preview, GTK_TYPE_LABEL, "echo {a,b}"));
    g_signal_emit_by_name(find(preview, GTK_TYPE_BUTTON, "Insert at prompt"), "clicked");
    assert(calls == 3 && g_list_model_get_n_items(windows) == count);
    workflow_form(parent, w, insert);
    g_autoptr(GtkWidget) stale = GTK_WIDGET(g_list_model_get_item(windows, count));
    g_autoptr(GtkWidget) late = GTK_WIDGET(g_object_ref(find(stale, GTK_TYPE_BUTTON, "Insert at prompt")));
    gtk_window_destroy(parent);
    g_signal_emit_by_name(late, "clicked");
    assert(calls == 3);
}
} // namespace

int main() {
    auto temp = g_dir_make_tmp("temper-workflows-XXXXXX", nullptr);
    assert(temp);
    fs::path root(temp);
    g_free(temp);
    auto user = root / "temper/workflows", extra = root / "extra";
    fs::create_directories(user);
    fs::create_directory(extra);
    g_setenv("XDG_CONFIG_HOME", root.c_str(), true);
    g_setenv("XDG_DATA_HOME", root.c_str(), true);
    g_setenv("XDG_DATA_DIRS", root.c_str(), true);
    g_setenv("TEMPER_WORKFLOW_DIR", extra.c_str(), true);
    std::ofstream(user / "find.yml") << R"(name: Search text
description: Search recursively
command: "rg {{ pattern }} {路径} {{a,b}}"
tags: [grep-tag, Straße]
args:
  - name: pattern
  - name: 路径
    description: Directory
    default: "."
)";
    std::ofstream(extra / "search.toml") << "name='Search text'\ncommand='shadowed'\n";
    std::ofstream(extra / "report.TOML") << R"(name="Report"
command="awk '{{print $1}' {{log}}"
[[args]]
name="log"
default=""
)";
    fs::create_symlink(user / "find.yml", user / "symlink.yaml");
    std::ofstream(user / "bad.yml") << "name: Bad\ncommand: [not, scalar]";
    std::ofstream(user / "wrong.toml") << "name='Wrong'\ncommand='x'\n[[args]]\nname=' a '";
    std::ofstream(user / "unsafe.yaml") << "name: unsafe\ncommand: \"hello\\nworld\"\n";
    auto lib = discover_workflows();
    assert(lib.entries.size() == 2 && lib.skipped == 4);
    auto &search = lib.entries[0];
    assert(search.tags.size() == 2 && search.tags.front() == "grep-tag");
    for (auto query : {"", " Search TEXT ", "RECURSIVELY", "{路径}", "GreP-TaG", "STRASSE"})
        assert(workflow_matches(search, query));
    assert(!workflow_matches(search, "not present") && !workflow_matches(search, "find.yml"));
    assert(render_workflow(search, {{"pattern", "foo"}}) == "rg foo . {a,b}");
    assert(render_workflow(search, {{"pattern", "foo"}, {"路径", ""}}) == "rg foo  {a,b}");
    assert(render_workflow(lib.entries[1], {}) == "awk '{{print $1}' ");
    for (auto invalid : {"", "　", "\n", "abc\033", "a\u202eb", "a\u200bb"}) {
        try {
            render_workflow(search, {{"pattern", invalid}});
            assert(false);
        } catch (const std::runtime_error &) {
        }
    }
    search.command = "{{pattern}}{{pattern}}";
    try {
        render_workflow(search, {{"pattern", std::string(40000, 'a')}});
        assert(false);
    } catch (const std::runtime_error &) {
    }
    if (gtk_init_check()) {
        form();
        direct_form();
    }
    fs::remove_all(root);
}

#include "gitbar.hpp"

#include <git2.h>
#include <memory>

namespace temper {
namespace {
using std::string;
constexpr auto key = "temper-git-status";

struct State {
    string cwd;
    guint64 generation = 0;
    gint64 next = 0;
    bool busy = false;
};

struct Probe {
    GWeakRef label;
    string cwd;
    guint64 generation;
    string result;

    Probe(GtkWidget *widget, const State &state) : cwd(state.cwd), generation(state.generation) {
        g_weak_ref_init(&label, widget);
    }
    ~Probe() { g_weak_ref_clear(&label); }
};

// libgit2 reads the index and worktree directly. No Git subprocess,
// repository hooks, user-defined external filters or pager run here.
string describe(const string &cwd) {
    if (git_libgit2_init() < 0)
        return {};
    struct Shutdown {
        ~Shutdown() { git_libgit2_shutdown(); }
    } shutdown;
    git_repository *raw = nullptr;
    if (git_repository_open_ext(&raw, cwd.c_str(), 0, nullptr) < 0)
        return {};
    std::unique_ptr<git_repository, decltype(&git_repository_free)> repo(raw, git_repository_free);
    if (git_repository_is_bare(raw))
        return {};

    git_reference *head = nullptr;
    if (git_reference_lookup(&head, raw, "HEAD") < 0)
        return {};
    std::unique_ptr<git_reference, decltype(&git_reference_free)> reference(head, git_reference_free);

    string name;
    if (const auto *symbolic = git_reference_symbolic_target(head)) {
        name = symbolic;
        if (name.starts_with("refs/heads/"))
            name.erase(0, 11);
    } else if (const auto *oid = git_reference_target(head)) {
        name = string(git_oid_tostr_s(oid), 8);
    }
    if (name.empty() || !g_utf8_validate(name.c_str(), -1, nullptr))
        return {};
    if (g_utf8_strlen(name.c_str(), -1) > 36) {
        name.resize(g_utf8_offset_to_pointer(name.c_str(), 35) - name.c_str());
        name += "…";
    }
    git_status_options options{};
    git_status_options_init(&options, GIT_STATUS_OPTIONS_VERSION);
    options.flags = GIT_STATUS_OPT_INCLUDE_UNTRACKED | GIT_STATUS_OPT_EXCLUDE_SUBMODULES;
    git_status_list *list = nullptr;
    if (git_status_list_new(&list, raw, &options) < 0)
        return "Git  " + name + "  ?";
    bool dirty = git_status_list_entrycount(list) != 0;
    git_status_list_free(list);
    return "Git  " + name + (dirty ? "  ●" : "");
}

void probe(GTask *task, gpointer, gpointer data, GCancellable *) {
    auto *request = static_cast<Probe *>(data);
    request->result = describe(request->cwd);
    g_task_return_boolean(task, true);
}

void finished(GObject *, GAsyncResult *result, gpointer) {
    auto *request = static_cast<Probe *>(g_task_get_task_data(G_TASK(result)));
    auto *label = g_weak_ref_get(&request->label);
    if (!label)
        return;
    auto *state = static_cast<State *>(g_object_get_data(G_OBJECT(label), key));
    state->busy = false;
    if (state->generation == request->generation) {
        gtk_label_set_text(GTK_LABEL(label), request->result.c_str());
        state->next = g_get_monotonic_time() + 2 * G_USEC_PER_SEC;
    }
    g_object_unref(label);
}

} // namespace

void git_status(GtkWidget *label, const string &cwd) {
    auto *state = static_cast<State *>(g_object_get_data(G_OBJECT(label), key));
    if (!state) {
        state = new State;
        g_object_set_data_full(G_OBJECT(label), key, state,
                               [](gpointer data) { delete static_cast<State *>(data); });
    }
    if (state->cwd != cwd) {
        state->cwd = cwd;
        ++state->generation;
        state->next = 0;
        gtk_label_set_text(GTK_LABEL(label), "");
    }
    if (!cwd.starts_with('/') || cwd.size() > 16384 || cwd.find('\0') != string::npos || state->busy ||
        g_get_monotonic_time() < state->next)
        return;
    state->busy = true;
    auto *task = g_task_new(nullptr, nullptr, finished, nullptr);
    g_task_set_task_data(task, new Probe(label, *state),
                         [](gpointer data) { delete static_cast<Probe *>(data); });
    g_task_run_in_thread(task, probe);
    g_object_unref(task);
}
} // namespace temper

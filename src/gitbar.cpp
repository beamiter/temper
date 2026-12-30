#include "gitbar.hpp"
#include "history.hpp"

#include <deque>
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

// Only the footer reads the index and worktree. A card needs just the
// symbolic HEAD (also works before the first commit) or a detached short ID.
string describe(const string &cwd, bool include_status) {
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
        else if (!include_status)
            return {};
    } else if (const auto *oid = git_reference_target(head)) {
        char short_id[9]{};
        name = git_oid_tostr(short_id, sizeof short_id, oid);
    }
    if (!safe_history_text(name))
        return {};
    if (!include_status)
        return name.size() <= 512 ? name : string{};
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
    request->result = describe(request->cwd, true);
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

constexpr auto epoch_key = "temper-card-git-epoch";
struct CardProbe {
    GWeakRef owner;
    GCancellable *epoch;
    string cwd, result;
    std::function<void(string)> apply;
    CardProbe(GObject *pane, GCancellable *token, const string &cwd, std::function<void(string)> fn)
        : epoch(G_CANCELLABLE(g_object_ref(token))), cwd(cwd), apply(std::move(fn)) {
        g_weak_ref_init(&owner, pane);
    }
    ~CardProbe() {
        g_object_unref(epoch);
        g_weak_ref_clear(&owner);
    }
};

// GTK owns the FIFO. Limit the number of outstanding lookups and run only
// one at a time, even when several panes complete a batch of commands.
std::deque<std::unique_ptr<CardProbe>> pending;
bool probing = false;

void card_finished(GObject *, GAsyncResult *, gpointer);
void next_card() {
    while (!probing && !pending.empty()) {
        auto item = std::move(pending.front());
        pending.pop_front();
        if (g_cancellable_is_cancelled(item->epoch))
            continue;
        probing = true;
        auto *task = g_task_new(nullptr, item->epoch, card_finished, nullptr);
        g_task_set_task_data(task, item.release(),
                             [](gpointer ptr) { delete static_cast<CardProbe *>(ptr); });
        g_task_run_in_thread(task, [](GTask *task, gpointer, gpointer data, GCancellable *epoch) {
            auto *request = static_cast<CardProbe *>(data);
            if (!g_cancellable_is_cancelled(epoch))
                request->result = describe(request->cwd, false);
            g_task_return_boolean(task, true);
        });
        g_object_unref(task);
    }
}

void card_finished(GObject *, GAsyncResult *result, gpointer) {
    auto *task = G_TASK(result);
    auto *request = static_cast<CardProbe *>(g_task_get_task_data(task));
    if (auto *owner = g_weak_ref_get(&request->owner)) {
        auto *epoch = g_task_get_cancellable(task);
        if (!request->result.empty() && !g_cancellable_is_cancelled(epoch) &&
            g_object_get_data(G_OBJECT(owner), epoch_key) == epoch)
            request->apply(std::move(request->result));
        g_object_unref(owner);
    }
    probing = false;
    next_card();
}

} // namespace

void request_card_branch(GObject *owner, const string &cwd, std::function<void(string)> apply) {
    if (!owner || !apply || pending.size() >= 32 || !cwd.starts_with('/') || cwd.size() > 16384 ||
        !safe_history_text(cwd))
        return;
    auto *epoch = static_cast<GCancellable *>(g_object_get_data(owner, epoch_key));
    if (!epoch) {
        epoch = g_cancellable_new();
        g_object_set_data_full(owner, epoch_key, epoch, [](gpointer ptr) {
            g_cancellable_cancel(G_CANCELLABLE(ptr));
            g_object_unref(ptr);
        });
    }
    pending.push_back(std::make_unique<CardProbe>(owner, epoch, cwd, std::move(apply)));
    next_card();
}

void cancel_card_branches(GObject *owner) {
    g_object_set_data(owner, epoch_key, nullptr);
    std::erase_if(pending, [](const auto &item) { return g_cancellable_is_cancelled(item->epoch); });
}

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

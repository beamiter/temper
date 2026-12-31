#include "eva_materials_ui.hpp"
#include "file_access.hpp"
#include "ui.hpp"
#include "workspace_ui.hpp"
#include <algorithm>
#include <filesystem>
#include <limits>
#include <stdexcept>

namespace temper::materials {
namespace {
using namespace std;
using namespace ui;
string contents(GtkTextBuffer *buffer, size_t limit) {
    if (gtk_text_buffer_get_char_count(buffer) > int(limit))
        throw runtime_error("Shorten the text before continuing.");
    GtkTextIter a, b;
    gtk_text_buffer_get_bounds(buffer, &a, &b);
    auto text = take(gtk_text_buffer_get_text(buffer, &a, &b, true));
    if (text.size() > limit)
        throw runtime_error("The text exceeds the UTF-8 byte limit.");
    return text;
}
GtkWidget *info(GtkWidget *box, const string &text, const char *style = "muted") {
    auto *w = add(box, label(text, style));
    gtk_label_set_ellipsize(GTK_LABEL(w), PANGO_ELLIPSIZE_NONE);
    gtk_label_set_wrap(GTK_LABEL(w), true);
    gtk_label_set_wrap_mode(GTK_LABEL(w), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_max_width_chars(GTK_LABEL(w), 62);
    return w;
}
GtkTextBuffer *editor(GtkWidget *box, const char *name, int height = 0, bool editable = true,
                      GtkTextBuffer *shared = nullptr, GtkTextView **widget = nullptr) {
    auto *w = shared ? gtk_text_view_new_with_buffer(shared) : gtk_text_view_new();
    auto *view = GTK_TEXT_VIEW(w);
    if (widget)
        *widget = view;
    if (!height)
        gtk_text_view_set_monospace(view, true);
    gtk_accessible_update_property(GTK_ACCESSIBLE(w), GTK_ACCESSIBLE_PROPERTY_LABEL, name, -1);
    gtk_text_view_set_editable(view, editable);
    gtk_text_view_set_cursor_visible(view, editable);
    gtk_text_view_set_wrap_mode(view, GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_top_margin(view, 8);
    gtk_text_view_set_bottom_margin(view, 8);
    gtk_text_view_set_left_margin(view, 10);
    gtk_text_view_set_right_margin(view, 10);
    auto *container = add(box, scroll(w));
    gtk_scrolled_window_set_has_frame(GTK_SCROLLED_WINDOW(container), true);
    if (height) {
        gtk_widget_set_vexpand(container, false);
        gtk_widget_set_size_request(container, -1, height);
    }
    auto *b = gtk_text_view_get_buffer(view);
    gtk_text_buffer_set_enable_undo(b, false);
    return b;
}

struct Panel final : Editor, enable_shared_from_this<Panel> {
    shared_ptr<EvaChannel> channel;
    Submit submit;
    Store store;
    Upload upload;
    Packet packet;
    GtkWidget *root = pad(column(8), 14), *stack = add(root, expand(gtk_stack_new(), true));
    GtkWidget *home{}, *detail{}, *check{}, *prompt{}, *summary{}, *list{}, *review{}, *prepare{}, *send{},
        *label_input{}, *kind{}, *alert{}, *receipt{}, *notice{}, *sess{};
    GtkTextBuffer *text{}, *question{}, *preview{};
    GtkTextView *question_view{};
    array<GtkTextBuffer *, 4> notes{};
    bool allowed = false, single = true;
    size_t edit_index = 0;
    unsigned generation = 0;
    string pending_question;
    Action decision;
    GtkWidget *browse{}, *return_button{};
    GtkWindow *picker{};
    shared_ptr<const workspace::Context> source;
    shared_ptr<atomic_bool> verifying;
    ~Panel() override {
        if (verifying)
            *verifying = true;
    }
    void close_picker() {
        if (picker)
            gtk_window_destroy(exchange(picker, nullptr));
    }
    Panel(GtkTextBuffer *q, shared_ptr<EvaChannel> c, Submit s)
        : channel(std::move(c)), submit(std::move(s)), store(channel->context()), upload(channel),
          question(q) {
        packet.project = channel->context().project_id;
        packet.conversation = "temper-" + take(g_uuid_string_random());
    }
    GtkWidget *widget() const override { return root; }
    void say(const string &message) {
        gtk_label_set_text(GTK_LABEL(notice), message.c_str());
        visible(notice, !message.empty());
    }
    void set_page(GtkWidget *page) {
        ++generation;
        decision = {};
        visible(alert, false);
        gtk_widget_set_sensitive(home, true);
        say("");
        gtk_stack_set_visible_child(GTK_STACK(stack), page);
    }
    void enable(bool available, bool paused) override {
        if ((!available || paused != single) && gtk_stack_get_visible_child(GTK_STACK(stack)) == check)
            back();
        if (!available || paused != single)
            close_picker();
        allowed = available;
        single = paused;
        gtk_widget_set_sensitive(review, allowed);
        gtk_widget_set_sensitive(browse, allowed);
        gtk_text_view_set_editable(question_view, allowed);
        gtk_label_set_text(GTK_LABEL(sess),
                           !allowed ? "Wait for the current conversation operation to finish."
                           : paused
                               ? "Single question. Only the reviewed snapshot is attached."
                               : "Continuous dialogue. Earlier exchanges may also accompany your question.");
    }
    void back() {
        close_picker();
        if (verifying)
            *verifying = true;
        verifying.reset();
        source.reset();
        upload.cancel();
        pending_question.clear();
        gtk_text_buffer_set_text(preview, "", 0);
        gtk_text_buffer_set_text(text, "", 0);
        gtk_editable_set_text(GTK_EDITABLE(label_input), "");
        set_page(home);
    }
    void reset() override {
        back();
        store = Store(channel->context());
        packet = Packet{};
        packet.project = channel->context().project_id;
        packet.conversation = "temper-" + take(g_uuid_string_random());
        populate();
    }
    void populate() {
        for (size_t i = 0; i < notes.size(); ++i)
            gtk_text_buffer_set_text(notes[i], packet.notes[i].c_str(), -1);
        rebuild();
    }
    void rebuild() {
        clear(list);
        count();
        if (packet.items.empty())
            info(list, "Add text or a file excerpt. Files stay local until you approve a review.");
        for (size_t i = 0; i < packet.items.size(); ++i) {
            auto &item = packet.items[i];
            auto *line = add(list, row(4));
            auto *name = add(line, expand(label(item.label)));
            gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_MIDDLE);
            gtk_widget_set_tooltip_text(name, item.label.c_str());
            add(line, label(item.display_kind() + "  ·  " + to_string(item.text.size()) + " B", "caption"));
            add(line, button("Edit", [this, i] {
                    if (i < packet.items.size())
                        edit(i, packet.items[i]);
                }));
            add(line, icon("user-trash-symbolic", "Remove from draft", [this, i] {
                    if (i >= packet.items.size())
                        return;
                    packet.items.erase(packet.items.begin() + i);
                    changed();
                }));
        }
    }
    void count() {
        size_t bytes = 0;
        for (const auto &item : packet.items)
            bytes += item.label.size() + item.text.size();
        for (auto *note : notes) {
            if (gtk_text_buffer_get_char_count(note) > int(max_bytes)) {
                bytes = max_bytes + 1;
                break;
            }
            GtkTextIter a, b;
            gtk_text_buffer_get_bounds(note, &a, &b);
            bytes += take(gtk_text_buffer_get_text(note, &a, &b, true)).size();
        }
        auto stats = to_string(packet.items.size()) + " / 16 materials   ·   " +
                     (bytes > max_bytes ? "Over 65,536 bytes" : to_string(bytes) + " / 65,536 bytes");
        gtk_label_set_text(GTK_LABEL(summary), stats.c_str());
    }
    void changed() {
        if (packet.revision == numeric_limits<int64_t>::max()) {
            packet.revision = 1;
            packet.conversation = "temper-" + take(g_uuid_string_random());
        } else
            ++packet.revision;
        rebuild();
        say("Draft changed. Save to keep a local copy across sessions.");
    }
    void collect() {
        auto replacement = packet.notes;
        for (size_t i = 0; i < notes.size(); ++i)
            replacement[i] = contents(notes[i], max_bytes);
        if (replacement != packet.notes) {
            packet.notes = std::move(replacement);
            changed();
        }
    }
    void edit(size_t index, const Item &item) {
        edit_index = index;
        gtk_editable_set_text(GTK_EDITABLE(label_input), item.label.c_str());
        gtk_drop_down_set_selected(GTK_DROP_DOWN(kind), ranges::find(kinds, item.kind) - kinds.begin());
        gtk_text_buffer_set_text(text, item.text.c_str(), -1);
        set_page(detail);
    }
    void accept_item() {
        try {
            auto type = gtk_drop_down_get_selected(GTK_DROP_DOWN(kind));
            if (type >= kinds.size() || edit_index > packet.items.size())
                return;
            Item item{kinds[type], gtk_editable_get_text(GTK_EDITABLE(label_input)),
                      contents(text, max_bytes)};
            collect();
            auto next = packet;
            if (edit_index == packet.items.size())
                next.items.push_back(std::move(item));
            else {
                item.truncated = next.items[edit_index].truncated;
                next.items[edit_index] = std::move(item);
            }
            next.encode();
            packet = std::move(next);
            back();
            changed();
        } catch (const exception &e) {
            say(e.what());
        }
    }
    void keep_selection() {
        GtkTextIter start, end;
        if (!gtk_text_buffer_get_selection_bounds(text, &start, &end))
            return say("Highlight the lines or words to keep in this excerpt.");
        auto value = take(gtk_text_buffer_get_text(text, &start, &end, true));
        gtk_text_buffer_set_text(text, value.c_str(), -1);
        say("");
    }
    void choose_file() {
        if (packet.items.size() >= max_items)
            return say("Remove a material first. The limit is 16.");
        struct Request {
            weak_ptr<Panel> owner;
            unsigned generation;
            string file;
            shared_ptr<Panel> get() {
                auto p = owner.lock();
                return p && p->generation == generation && p->channel->active() ? p : nullptr;
            }
        };
        auto *req = new Request{weak_from_this(), ++generation, {}};
        g_autoptr(GtkFileDialog) chooser = gtk_file_dialog_new();
        gtk_file_dialog_set_title(chooser, "Select a local UTF-8 file for review");
        gtk_file_dialog_open(
            chooser, GTK_WINDOW(gtk_widget_get_root(root)), nullptr,
            [](GObject *d, GAsyncResult *r, gpointer data) {
                unique_ptr<Request> req(static_cast<Request *>(data));
                g_autoptr(GFile) file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(d), r, nullptr);
                auto self = req->get();
                if (!self || !file)
                    return;
                req->file = take(g_file_get_path(file));
                if (req->file.empty() || !g_utf8_validate(req->file.data(), req->file.size(), nullptr))
                    return self->say("Choose a local file with a UTF-8 name.");
                self->say("Reading the local file…");
                g_autoptr(GTask) task = g_task_new(
                    nullptr, nullptr,
                    [](GObject *, GAsyncResult *result, gpointer) {
                        auto *task = G_TASK(result);
                        auto *req = static_cast<Request *>(g_task_get_task_data(task));
                        auto self = req->get();
                        if (!self)
                            return;
                        g_autoptr(GError) error = nullptr;
                        unique_ptr<string> value(
                            static_cast<string *>(g_task_propagate_pointer(task, &error)));
                        if (!value)
                            return self->say(error ? error->message : "File unavailable.");
                        self->edit(self->packet.items.size(),
                                   {"FileExcerpt", filesystem::path(req->file).filename().string(),
                                    std::move(*value)});
                    },
                    nullptr);
                g_task_set_task_data(task, req.release(),
                                     [](gpointer data) { delete static_cast<Request *>(data); });
                g_task_run_in_thread(task, [](GTask *task, gpointer, gpointer data, GCancellable *) {
                    try {
                        auto *value = new string(read_excerpt(static_cast<Request *>(data)->file));
                        g_task_return_pointer(task, value,
                                              [](gpointer p) { delete static_cast<string *>(p); });
                    } catch (const exception &e) {
                        g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_FAILED, "%s", e.what());
                    }
                });
            },
            req);
    }

    void confirm(const char *message, Action callback) {
        back();
        decision = std::move(callback);
        gtk_label_set_text(GTK_LABEL(prompt), message);
        gtk_widget_set_sensitive(home, false);
        visible(alert, true);
    }
    void pick_workspace() {
        if (!allowed || !channel->active() || picker || !gtk_widget_get_mapped(home))
            return;
        const auto &scope = channel->context();
        if (!scope.task_id.empty() && !g_uuid_string_is_valid(scope.task_id.c_str()))
            return say("Finish the shell watch before reviewing materials from another task.");
        // Retire any pending local file excerpt before opening another source.
        ++generation;
        say("");
        auto parent = GTK_WINDOW(gtk_widget_get_root(root));
        auto weak = weak_from_this();
        picker = workspace::browse_materials(
            parent, scope.project_id, scope.task_id, question,
            [weak, rev = generation](shared_ptr<const workspace::Context> snapshot) {
                auto self = weak.lock();
                if (!self || rev != self->generation || !self->allowed || !self->channel->active() ||
                    !gtk_widget_get_mapped(self->home))
                    return;
                self->start_review(std::move(snapshot));
            });
        connect(GTK_WIDGET(picker), "unrealize", [weak] {
            if (auto self = weak.lock())
                self->picker = nullptr;
        });
    }
    void start_review(shared_ptr<const workspace::Context> saved = {}) {
        try {
            if (!allowed)
                return;
            if (!saved) {
                collect();
                packet.encode();
                store.verify();
            }
            auto q = contents(question, 8192);
            auto *p = q.c_str();
            while (*p && g_unichar_isspace(g_utf8_get_char(p)))
                p = g_utf8_next_char(p);
            if (!*p)
                return say("Write a question first.");
            pending_question = q;
            string value = "Question\n" + q + "\n\n";
            if (saved) {
                value += workspace_preview(*saved);
                source = std::move(saved);
            } else
                value += "Materials   ·   " + to_string(packet.bytes()) + " bytes\n" + packet.preview();
            gtk_button_set_label(GTK_BUTTON(return_button), source ? "Back to draft" : "Back to edit");
            const auto &task = channel->context().task_id;
            if (!task.empty())
                value = "Task   " + task + "\n\n" + value;
            gtk_text_buffer_set_text(preview, value.c_str(), -1);
            set_page(check);
            refresh();
        } catch (const exception &e) {
            say(e.what());
        }
    }
    void refresh() {
        bool ready = allowed && !verifying && upload.ready();
        gtk_widget_set_sensitive(send, ready);
        if (ready)
            gtk_widget_add_css_class(send, "suggested-action");
        else
            gtk_widget_remove_css_class(send, "suggested-action");
        gtk_widget_set_sensitive(prepare, allowed && !verifying && !upload.busy());
        if (verifying) {
            gtk_label_set_text(GTK_LABEL(receipt), "Rechecking the saved task, revision and sources…");
            return;
        }
        gtk_label_set_text(GTK_LABEL(receipt), upload.status().empty()
                                                   ? "Check the full text below. Prepare sends the materials "
                                                     "to the local coordinator for 60 seconds."
                                                   : upload.status().c_str());
    }
    void receive(JsonObject *message) override {
        if (upload.observe(message))
            refresh();
    }
    void tick() {
        if (upload.expire())
            refresh();
        if (!upload.busy())
            return;
        later(
            [weak = weak_from_this(), rev = generation] {
                if (auto p = weak.lock(); p && p->generation == rev)
                    p->tick();
            },
            500);
    }
    bool active_review() const {
        return allowed && channel->active() && gtk_stack_get_visible_child(GTK_STACK(stack)) == check &&
               gtk_widget_get_mapped(check);
    }
    void proceed(bool approve) {
        if (!active_review() || verifying || (approve ? !upload.ready() : upload.busy()))
            return;
        if (!source)
            return complete(approve);
        // Both prepare and send require a fresh check. A delayed response
        // from an earlier dialog must never submit a different question.
        verifying = make_shared<atomic_bool>(false);
        refresh();
        local::background<string>(
            root,
            [saved = source, token = verifying] {
                try {
                    workspace::verify_context(*saved, *token);
                    return string{};
                } catch (const exception &e) {
                    return string(e.what());
                }
            },
            [weak = weak_from_this(), token = verifying, rev = generation, approve](string error) {
                auto self = weak.lock();
                if (!self || *token || token != self->verifying || rev != self->generation)
                    return;
                self->verifying.reset();
                if (!self->active_review()) {
                    self->back();
                    return;
                }
                if (!error.empty()) {
                    self->back();
                    return self->say(error + " Reopen Workspace to review the current materials.");
                }
                self->complete(approve);
            });
    }
    void complete(bool approve) {
        if (!active_review())
            return;
        try {
            if (contents(question, 8192) != pending_question)
                throw runtime_error("The question changed. Review the current draft again.");
            if (!source)
                store.verify();
            if (!approve) {
                if (source ? upload.begin_workspace(*source) : upload.begin(packet))
                    tick();
                refresh();
            } else if (upload.ready()) {
                // A successful submit switches pages synchronously; do not
                // retain references to widget state across that callback.
                auto q = pending_question;
                if (!submit(q, upload)) {
                    back();
                    say("Unable to submit. Review the materials again.");
                }
            } else {
                upload.expire();
                refresh();
            }
        } catch (const exception &e) {
            back();
            say(e.what());
        }
    }
    void build() {
        home = column(6);
        auto *head = add(home, row(4));
        gtk_stack_add_named(GTK_STACK(stack), home, "home");
        auto title = channel->context().project_id;
        if (!channel->context().task_id.empty())
            title += "  ·  " + channel->context().task_id;
        auto *scope = add(head, expand(label(title, "title")));
        gtk_widget_set_tooltip_text(scope, title.c_str());
        browse = add(head, button(
                               "Workspace…", [this] { pick_workspace(); },
                               "Review saved Anvil or Forge task materials separately from this draft"));
        add(head, button("Load saved", [this] {
                confirm("Replace this draft with the saved project materials?", [this] {
                    packet = store.load();
                    populate();
                    say("Loaded the local copy. Review it before sending.");
                });
            }));
        add(head, button(
                      "Save locally", [this] { collect_safely(); },
                      "Save notes and excerpts as a private file on this computer"));
        add(head, icon("user-trash-symbolic", "Delete the saved set", [this] {
                confirm("Delete the saved set from this computer? Your open draft stays here.", [this] {
                    store.remove();
                    say("Saved set removed. Closing the dialog will discard this draft.");
                });
            }));
        alert = add(root, row(6));
        prompt = expand(info(alert, ""));
        add(alert, button("Cancel", [this] { set_page(home); }));
        add(alert, button("Confirm", [this] {
                auto action = exchange(decision, {});
                set_page(home);
                try {
                    if (action)
                        action();
                } catch (const exception &e) {
                    say(e.what());
                }
            }));
        visible(alert, false);
        auto *pages = add(home, gtk_notebook_new());
        constexpr array titles{"Goal", "Completed", "Remaining", "Constraints"};
        for (size_t i = 0; i < notes.size(); ++i) {
            auto *box = column(0);
            notes[i] = editor(box, titles[i], 72);
            gtk_notebook_append_page(GTK_NOTEBOOK(pages), box, gtk_label_new(titles[i]));
        }
        auto *tools = add(home, row());
        summary = add(tools, expand(label("", "caption")));
        for (auto *note : notes)
            g_signal_connect(note, "changed",
                             G_CALLBACK(+[](GtkTextBuffer *, Panel *panel) { panel->count(); }), this);
        add(tools, button("Add text", [this] {
                if (packet.items.size() >= max_items)
                    return say("Remove a material first. The limit is 16.");
                edit(packet.items.size(), {"Note", "", ""});
            }));
        add(tools, button("Add file…", [this] { choose_file(); }));
        list = column(4);
        auto *sc = add(home, scroll(list));
        gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(sc), 60);
        info(home, "Question   ·   Shared with the Ask Eva draft", "caption");
        editor(home, "Question about materials", 76, true, question, &question_view);
        sess = info(home, "");
        auto *bar = add(home, row());
        expand(info(bar, "Unsaved materials are discarded on close.", "caption"));
        review = add(bar, styled(button("Review materials", [this] { start_review(); }), "suggested-action"));

        detail = column(10);
        gtk_stack_add_named(GTK_STACK(stack), detail, "edit");
        add(detail, label("Edit material", "title"));
        info(detail, "This is a snapshot. Edits here do not change the original file. Review the text and "
                     "remove private details.");
        auto *settings = add(detail, row());
        const char *options[] = {"Note", "File excerpt", "Diff", "Log", "Conversation excerpt", nullptr};
        kind = add(settings, gtk_drop_down_new_from_strings(options));
        label_input = add(settings, expand(gtk_entry_new()));
        gtk_editable_set_enable_undo(GTK_EDITABLE(label_input), false);
        gtk_entry_set_placeholder_text(GTK_ENTRY(label_input), "Label for this material");
        text = editor(detail, "Material text");
        auto *buttons = add(detail, row());
        add(buttons, button("Keep selection", [this] { keep_selection(); }));
        add(buttons, expand(label("")));
        add(buttons, button("Go back", [this] { back(); }));
        add(buttons, styled(button("Use in draft", [this] { accept_item(); }), "suggested-action"));

        check = column(10);
        gtk_stack_add_named(GTK_STACK(stack), check, "review");
        add(check, label("Review this question", "title"));
        receipt = info(check, "");
        preview = editor(check, "Question and all project materials", 0, false);
        info(check, "Send once lets Eva process this question and the reviewed materials with its configured "
                    "provider. Replies can include excerpts.");
        auto *actions = add(check, row());
        return_button = add(actions, button("Back to edit", [this] { back(); }));
        add(actions, expand(label("")));
        prepare = add(actions, button("Prepare locally", [this] { proceed(false); }));
        send = add(actions, button("Send once", [this] { proceed(true); }));
        notice = info(root, "", "caption");
        visible(notice, false);
        populate();
        enable(false, true);
        connect(root, "unmap", [this] {
            close_picker();
            if (gtk_stack_get_visible_child(GTK_STACK(stack)) == check || decision)
                back();
            else
                ++generation;
        });
    }
    void collect_safely() {
        try {
            collect();
            store.save(packet);
            say("Saved locally for this project and task. Nothing sent to Eva.");
        } catch (const exception &e) {
            say(e.what());
        }
    }
};
} // namespace
shared_ptr<Editor> materials_page(GtkTextBuffer *question, shared_ptr<EvaChannel> channel,
                                  Editor::Submit submit, const Packet *draft) {
    auto page = make_shared<Panel>(question, std::move(channel), std::move(submit));
    if (draft)
        page->packet = *draft;
    page->build();
    g_object_set_data_full(G_OBJECT(page->root), "temper-materials", new shared_ptr<Panel>(page),
                           [](gpointer data) { delete static_cast<shared_ptr<Panel> *>(data); });
    return page;
}
} // namespace temper::materials

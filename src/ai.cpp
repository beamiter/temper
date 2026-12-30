#include "window.hpp"
#include <curl/curl.h>
#include <json-glib/json-glib.h>

#include <algorithm>
#include <cstring>
#include <sstream>
#include <stdexcept>

namespace temper {
namespace {
using namespace ui;
using std::runtime_error;
using std::string;
using Messages = std::vector<std::pair<string, string>>;

// Exclude whole lines rather than trying to infer where a credential ends.
// This is a heuristic. The user can edit the exact prompt before sending it.
string redact(const string &input) {
    std::istringstream lines(input);
    string result, line;
    bool key = false, first = true;
    while (std::getline(lines, line)) {
        auto lower = take(g_ascii_strdown(line.c_str(), -1));
        if (lower.find("-----begin") != string::npos && lower.find("private key") != string::npos)
            key = true;
        auto compact = lower;
        std::erase_if(compact, [](char ch) { return ch == ' ' || ch == '\t' || ch == '"' || ch == '\''; });
        bool hide = key || (line.find("://") != string::npos && line.find('@') != string::npos);
        for (auto hint :
             {"password=", "passwd=",     "password:",         "secret=", "secret:",        "token=",
              "token:",    "api_key",     "api-key",           "apikey",  "authorization:", "bearer ",
              "ghp_",      "github_pat_", "sk-proj-",          "sk-ant-", "aws_access_key", "sshpass ",
              "curl -u ",  "cookie:",     "-----begin private"})
            if (lower.find(hint) != string::npos || compact.find(hint) != string::npos)
                hide = true;
        auto prefix = lower.find("sk-");
        if (prefix != string::npos && (prefix == 0 || !g_ascii_isalnum(lower[prefix - 1])) &&
            lower.size() - prefix >= 18)
            hide = true;
        if (!first)
            result.push_back('\n');
        first = false;
        result += hide ? "[redacted]" : line;
        if (lower.find("-----end") != string::npos)
            key = false;
    }
    if (input.ends_with('\n'))
        result.push_back('\n');
    return result;
}

struct Endpoint {
    bool anthropic = false, official = false;
    string url, model, key_name;
    int tokens = 1024;
    explicit Endpoint(const Config &c) {
        anthropic = c.ai_provider == "anthropic";
        bool local = c.ai_provider == "ollama";
        if (!anthropic && !local && c.ai_provider != "openai")
            throw runtime_error("Choose openai, anthropic or ollama in ai_provider.");
        model = c.ai_model;
        if (model.empty())
            model = anthropic ? "claude-sonnet-4-6" : local ? "llama3.2" : "gpt-4o-mini";
        tokens = c.ai_max_tokens;
        auto origin = anthropic ? "https://api.anthropic.com"
                      : local   ? "http://127.0.0.1:11434"
                                : "https://api.openai.com";
        url = c.ai_base_url.empty() ? origin : c.ai_base_url;
        while (url.ends_with('/'))
            url.pop_back();
        std::unique_ptr<GUri, decltype(&g_uri_unref)> uri(g_uri_parse(url.c_str(), G_URI_FLAGS_NONE, nullptr),
                                                          g_uri_unref);
        if (!uri || !g_uri_get_host(uri.get()) || g_uri_get_userinfo(uri.get()) ||
            g_uri_get_fragment(uri.get()) || g_uri_get_query(uri.get()) ||
            url.find_first_of("\r\n\t \\") != string::npos)
            throw runtime_error("Invalid ai_base_url. Supply a server URL without credentials or query.");
        const string host = g_uri_get_host(uri.get());
        bool loopback = host == "localhost" || host == "127.0.0.1" || host == "::1";
        if (!url.starts_with("https://") && !(loopback && url.starts_with("http://")))
            throw runtime_error("Use HTTPS or a local loopback server.");
        // Never forward a provider's API key to a configured proxy.
        official = !local && (url == origin || url == string(origin) + "/v1");
        key_name = official ? (anthropic ? "ANTHROPIC_API_KEY" : "OPENAI_API_KEY") : "TEMPER_AI_API_KEY";
        string suffix = anthropic ? "/messages" : "/chat/completions";
        if (!url.ends_with(suffix))
            url += (url.ends_with("/v1") ? "" : "/v1") + suffix;
    }

    string payload(const Messages &messages) const {
        JsonBuilder *b = json_builder_new();
        json_builder_begin_object(b);
        auto field = [b](const char *key, const string &value) {
            json_builder_set_member_name(b, key);
            json_builder_add_string_value(b, value.c_str());
        };
        field("model", model);
        json_builder_set_member_name(b, "max_tokens");
        json_builder_add_int_value(b, tokens);
        json_builder_set_member_name(b, "messages");
        json_builder_begin_array(b);
        for (const auto &[role, content] : messages) {
            json_builder_begin_object(b);
            field("role", role);
            field("content", content);
            json_builder_end_object(b);
        }
        json_builder_end_array(b);
        json_builder_end_object(b);
        auto *root = json_builder_get_root(b);
        auto data = take(json_to_string(root, false));
        json_node_unref(root);
        g_object_unref(b);
        return data;
    }

    string parse(const string &data) const {
        std::unique_ptr<JsonNode, decltype(&json_node_unref)> root(json_from_string(data.c_str(), nullptr),
                                                                   json_node_unref);
        if (!root || !JSON_NODE_HOLDS_OBJECT(root.get()))
            return {};
        auto *list =
            json_object_get_member(json_node_get_object(root.get()), anthropic ? "content" : "choices");
        if (!list || !JSON_NODE_HOLDS_ARRAY(list))
            return {};
        auto *arr = json_node_get_array(list);
        string text;
        for (guint i = 0; i < json_array_get_length(arr); i++) {
            auto *item = json_array_get_element(arr, i);
            if (!item || !JSON_NODE_HOLDS_OBJECT(item))
                continue;
            if (!anthropic)
                item = json_object_get_member(json_node_get_object(item), "message");
            if (!item || !JSON_NODE_HOLDS_OBJECT(item))
                continue;
            auto *part = json_object_get_member(json_node_get_object(item), anthropic ? "text" : "content");
            if (!part || json_node_get_value_type(part) != G_TYPE_STRING)
                continue;
            if (!text.empty())
                text += '\n';
            text += json_node_get_string(part);
            if (!anthropic)
                break;
        }
        return text;
    }
};

struct Dialog {
    GtkWindow *window{};
    GtkWidget *log{}, *prompt{}, *candidate{}, *send{}, *status{};
    Messages messages;
    GCancellable *stop = g_cancellable_new();
    ~Dialog() {
        g_cancellable_cancel(stop);
        g_object_unref(stop);
    }
    void say(const string &text) { gtk_label_set_text(GTK_LABEL(status), text.c_str()); }
    void show(const string &text) {
        auto *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(log));
        GtkTextIter end;
        gtk_text_buffer_get_end_iter(b, &end);
        gtk_text_buffer_insert(b, &end, text.c_str(), -1);
        gtk_text_buffer_place_cursor(b, &end);
        gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(log), gtk_text_buffer_get_insert(b), 0, false, 0, 0);
    }
    void draft(const string &text) {
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(prompt)), text.c_str(), -1);
    }
    string read() const {
        auto *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(prompt));
        GtkTextIter begin, end;
        gtk_text_buffer_get_bounds(b, &begin, &end);
        return take(gtk_text_buffer_get_text(b, &begin, &end, false));
    }
};

struct Request {
    std::weak_ptr<Dialog> dialog;
    Endpoint endpoint;
    string question, body, key, reply, error;
    static size_t collect(char *bytes, size_t size, size_t count, void *target) {
        auto &buffer = *static_cast<string *>(target);
        if (size * count > 1024 * 1024 - buffer.size())
            return 0;
        buffer.append(bytes, size * count);
        return size * count;
    }
    static int cancelled(void *obj, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
        return g_cancellable_is_cancelled(G_CANCELLABLE(obj));
    }
    void send(GCancellable *stop) {
        if (g_cancellable_is_cancelled(stop))
            return;
        std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> handle(curl_easy_init(), curl_easy_cleanup);
        if (!handle)
            throw runtime_error("Cannot start HTTP client");
        auto *h = handle.get();
        curl_slist *headers = curl_slist_append(nullptr, "Content-Type: application/json");
        if (!key.empty()) {
            auto value = (endpoint.anthropic ? "x-api-key: " : "Authorization: Bearer ") + key;
            headers = curl_slist_append(headers, value.c_str());
        }
        if (endpoint.anthropic)
            headers = curl_slist_append(headers, "anthropic-version: 2023-06-01");
        std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> guard(headers, curl_slist_free_all);
        curl_easy_setopt(h, CURLOPT_URL, endpoint.url.c_str());
        curl_easy_setopt(h, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(h, CURLOPT_POSTFIELDS, body.c_str());
        curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, 10L);
        curl_easy_setopt(h, CURLOPT_TIMEOUT, 90L);
        curl_easy_setopt(h, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(h, CURLOPT_XFERINFOFUNCTION, cancelled);
        curl_easy_setopt(h, CURLOPT_XFERINFODATA, stop);
        curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, collect);
        string buffer;
        curl_easy_setopt(h, CURLOPT_WRITEDATA, &buffer);
        auto result = curl_easy_perform(h);
        if (result != CURLE_OK)
            throw runtime_error(curl_easy_strerror(result));
        long code = 0;
        curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &code);
        if (code < 200 || code >= 300)
            throw runtime_error("Provider returned HTTP " + std::to_string(code));
        reply = endpoint.parse(buffer);
        if (reply.empty())
            throw runtime_error("No text in provider response.");
    }
    static void run(GTask *task, gpointer, gpointer data, GCancellable *stop) {
        auto *req = static_cast<Request *>(data);
        try {
            req->send(stop);
        } catch (const std::exception &e) {
            req->error = e.what();
        }
        g_task_return_boolean(task, true);
    }
    static void finish(GObject *, GAsyncResult *result, gpointer) {
        auto *req = static_cast<Request *>(g_task_get_task_data(G_TASK(result)));
        auto d = req->dialog.lock();
        if (!d)
            return;
        gtk_widget_set_sensitive(d->send, true);
        gtk_widget_set_sensitive(d->prompt, true);
        if (!req->error.empty()) {
            d->say(req->error);
            return;
        }
        d->show("You\n" + req->question + "\n\nAssistant\n" + req->reply + "\n\n");
        d->messages.emplace_back("user", req->question);
        d->messages.emplace_back("assistant", redact(req->reply));
        if (d->messages.size() > 16)
            d->messages.erase(d->messages.begin(), d->messages.begin() + 2);
        d->draft("");
        gtk_widget_grab_focus(d->prompt);
        d->say("Review before inserting. No command has run.");
    }
};
} // namespace

void Window::ai(std::string query) try {
    if (!cfg.ai_enabled || launch.safe || !active() || current->privacy) {
        notify("AI unavailable in this pane");
        return;
    }
    auto endpoint = Endpoint(cfg);
    auto d = std::make_shared<Dialog>();
    auto *content = pad(column(10), 16);
    d->window = dialog(win, "Temper · Ask AI", 680, 560, content);
    auto source = std::weak_ptr(active()->term);
    auto valid = [this, source] {
        auto original = source.lock();
        return !closing && original && active() && active()->term == original && !current->privacy &&
               cfg.ai_enabled && !launch.safe;
    };
    add(content, label(endpoint.model + "   ·   " + endpoint.url, "caption"));
    d->log = gtk_text_view_new();
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(d->log), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_editable(GTK_TEXT_VIEW(d->log), false);
    add(content, scroll(d->log));
    d->show("Send shares your draft and the last 8 exchanges with this provider.\n"
            "The conversation is discarded when you close this window.\n\n");
    d->prompt = gtk_text_view_new();
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(d->prompt), GTK_WRAP_WORD_CHAR);
    auto *edit = add(content, scroll(d->prompt));
    gtk_widget_set_vexpand(edit, false);
    gtk_widget_set_size_request(edit, -1, 112);
    d->draft(redact(query));
    auto *actions = add(content, row());
    if (cfg.ai_share_command_context && !active()->blocks.empty() && !active()->external) {
        const auto &block =
            active()->blocks[active()->index < 0 ? active()->blocks.size() - 1 : active()->index];
        auto context = redact(block.command + "\n" + block.output.substr(0, 8192));
        add(actions, button("Add block to draft", [this, d, context, valid] {
                if (valid() && cfg.ai_share_command_context)
                    d->draft(d->read() + "\n\n" + take(g_utf8_make_valid(context.c_str(), -1)));
            }));
    }
    d->status = add(actions, expand(label("Review your draft for sensitive data", "muted")));
    d->send =
        add(actions,
            styled(button("Send",
                          [d, valid, endpoint] {
                              if (!valid()) {
                                  d->say("Source unavailable");
                                  return;
                              }
                              auto draft = d->read();
                              if (draft.empty() || draft.size() > 65536) {
                                  d->say("Enter up to 64 KiB.");
                                  return;
                              }
                              const auto clean = redact(draft);
                              if (draft != clean) {
                                  d->draft(clean);
                                  d->say("Draft adjusted. Review before sending.");
                                  return;
                              }
                              static const auto curl_status = curl_global_init(CURL_GLOBAL_DEFAULT);
                              if (curl_status != CURLE_OK) {
                                  d->say("HTTP client unavailable");
                                  return;
                              }
                              auto *value = g_getenv(endpoint.key_name.c_str());
                              if ((!value || !*value) && endpoint.official)
                                  value = g_getenv("TEMPER_AI_API_KEY");
                              if (endpoint.official && (!value || !*value)) {
                                  d->say("Set " + endpoint.key_name);
                                  return;
                              }
                              if (value && strpbrk(value, "\r\n")) {
                                  d->say("Invalid key format");
                                  return;
                              }
                              Messages messages = d->messages;
                              messages.emplace_back("user", draft);
                              auto *request = new Request{
                                  d, endpoint, draft, endpoint.payload(messages), value ? value : "", {}, {}};
                              d->say("Waiting for response…");
                              gtk_widget_set_sensitive(d->send, false);
                              gtk_widget_set_sensitive(d->prompt, false);
                              auto *task = g_task_new(nullptr, d->stop, Request::finish, nullptr);
                              g_task_set_task_data(task, request,
                                                   [](void *p) { delete static_cast<Request *>(p); });
                              g_task_run_in_thread(task, Request::run);
                              g_object_unref(task);
                          }),
                   "suggested-action"));
    auto *review = add(content, row());
    d->candidate = add(review, expand(gtk_entry_new()));
    gtk_entry_set_placeholder_text(GTK_ENTRY(d->candidate),
                                   "Select a command in the reply, then review here");
    add(review, button("Use selection", [d] {
            auto *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(d->log));
            GtkTextIter begin, end;
            if (!gtk_text_buffer_get_selection_bounds(b, &begin, &end)) {
                d->say("Select one line");
                return;
            }
            auto cmd = take(gtk_text_buffer_get_text(b, &begin, &end, false));
            if (!safe_history_text(cmd)) {
                d->say("Select a single line without controls");
                return;
            }
            gtk_editable_set_text(GTK_EDITABLE(d->candidate), cmd.c_str());
        }));
    add(review, button("Insert only", [this, d, valid] {
            string cmd = gtk_editable_get_text(GTK_EDITABLE(d->candidate));
            if (!valid() || active()->external || !active()->term->alive() || active()->term->busy() ||
                !safe_history_text(cmd)) {
                d->say("Select a single line and an idle local shell");
                return;
            }
            active()->term->paste(cmd);
            gtk_window_destroy(d->window);
        }));
    gtk_window_present(d->window);
    gtk_widget_grab_focus(d->prompt);
} catch (const std::exception &e) {
    notify(e.what());
}
} // namespace temper

#include "eva_reports.hpp"

#include <cassert>
#include <string_view>

using namespace std;
using namespace temper;
namespace {
using Packet = shared_ptr<JsonObject>;
const EvaContext here{"host", "pane", "project", 4, "task"};
const string catalog_hash(64, 'c'), approval(64, 'e'), ticket(32, 'b');
const string first = R"({"plan_id":"plan0","body":"测试)";
const string last = R"( data\u202e","origin":{"host_id":"previous"}})";

void put(JsonObject *o, const char *key, const string &value) {
    json_object_set_string_member(o, key, value.c_str());
}
string get(JsonObject *o, const char *key) {
    return json_object_get_string_member(o, key);
}
Packet packet(const string &type) {
    Packet p(json_object_new(), json_object_unref);
    put(p.get(), "type", type);
    json_object_set_object_member(p.get(), "context", here.encode());
    return p;
}
string sha(const string &data) {
    g_autofree char *hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, data.data(), data.size());
    return hash;
}
GtkWidget *find(GtkWidget *root, string_view name) {
    if ((GTK_IS_BUTTON(root) && gtk_button_get_label(GTK_BUTTON(root)) &&
         name == gtk_button_get_label(GTK_BUTTON(root))) ||
        (GTK_IS_DROP_DOWN(root) && name == "picker") || (GTK_IS_TEXT_VIEW(root) && name == "body") ||
        name == gtk_widget_get_name(root))
        return root;
    for (auto *w = gtk_widget_get_first_child(root); w; w = gtk_widget_get_next_sibling(w))
        if (auto *result = find(w, name))
            return result;
    return nullptr;
}
GtkWindow *dialog() {
    auto *windows = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(windows); ++i) {
        g_autoptr(GtkWindow) win = GTK_WINDOW(g_list_model_get_item(windows, i));
        if (!g_strcmp0(gtk_window_get_title(win), "Shared Eva · Retained reports"))
            return win;
    }
    return nullptr;
}

struct Fixture {
    GtkWindow *parent = GTK_WINDOW(gtk_window_new());
    shared_ptr<EvaChannel> channel;
    Packet request;
    int count = 0;
    string hash = sha(first + last);
    Fixture() {
        auto transmit = [this](JsonObject *body) {
            assert(here.matches(body));
            request = Packet(json_object_ref(body), json_object_unref);
            ++count;
            return true;
        };
        gtk_window_present(parent);
        eva_reports(parent, make_shared<EvaChannel>(here, transmit, true, false));
        assert(!dialog());
        channel = make_shared<EvaChannel>(here, transmit, true, true);
        eva_reports(parent, channel);
        auto *window = dialog();
        eva_reports(parent, channel);
        assert(window && dialog() == window && !count);
    }
    ~Fixture() {
        channel->invalidate();
        gtk_window_destroy(parent);
    }
    GtkWidget *widget(string_view name) {
        auto *w = find(GTK_WIDGET(dialog()), name);
        assert(w);
        return w;
    }
    bool sensitive(string_view name) { return gtk_widget_is_sensitive(widget(name)); }
    void click(string_view name) {
        assert(sensitive(name));
        g_signal_emit_by_name(widget(name), "clicked");
    }
    void expect(string_view type) { assert(get(request.get(), "type") == type); }
    void receive(const Packet &p) { channel->receive(p.get()); }
    void select(unsigned row) { gtk_drop_down_set_selected(GTK_DROP_DOWN(widget("picker")), row + 1); }
    string body() {
        auto *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget("body")));
        assert(!gtk_text_buffer_get_enable_undo(buffer));
        GtkTextIter a, b;
        gtk_text_buffer_get_bounds(buffer, &a, &b);
        g_autofree char *text = gtk_text_buffer_get_text(buffer, &a, &b, false);
        return text;
    }
    Packet catalog(int offset = 0, int n = 2, bool more = false) {
        auto p = packet("plan_report_catalog_page");
        auto *rows = json_array_new();
        json_object_set_array_member(p.get(), "reports", rows);
        put(p.get(), "catalog_digest", catalog_hash);
        json_object_set_int_member(p.get(), "offset", offset);
        if (more)
            json_object_set_int_member(p.get(), "next_offset", offset + n);
        else
            json_object_set_null_member(p.get(), "next_offset");
        for (int i = offset; i < offset + n; ++i) {
            auto *entry = json_object_new();
            put(entry, "plan_id", "plan" + to_string(i));
            put(entry, "report_digest", hash);
            json_object_set_boolean_member(entry, "available", i != 1);
            if (i == 1)
                json_object_set_null_member(entry, "label");
            else
                put(entry, "label", "Verified");
            json_array_add_object_element(rows, entry);
        }
        return p;
    }
    void load(int row = 0) {
        click("Load catalog");
        expect("plan_report_catalog");
        assert(json_object_get_null_member(request.get(), "catalog_digest"));
        receive(catalog());
        select(row);
    }
    Packet page(const string &data, size_t offset = 0, bool more = false) {
        auto p = packet("plan_report_page");
        put(p.get(), "plan_id", "plan0");
        put(p.get(), "data", data);
        put(p.get(), "digest", hash);
        json_object_set_int_member(p.get(), "offset", offset);
        if (more)
            json_object_set_int_member(p.get(), "next_offset", offset + data.size());
        else
            json_object_set_null_member(p.get(), "next_offset");
        return p;
    }
    Packet release_review() {
        auto p = packet("plan_report_release_review");
        put(p.get(), "plan_id", "plan0");
        put(p.get(), "report_digest", hash);
        put(p.get(), "release_digest", approval);
        return p;
    }
};

void pages() {
    Fixture f;
    f.click("Load catalog");
    auto stale = f.catalog();
    json_object_set_int_member(json_object_get_object_member(stale.get(), "context"), "revision", 3);
    f.receive(stale);
    assert(!f.sensitive("Load catalog") && !f.sensitive("Read report"));
    f.receive(f.catalog(0, 8, true));
    assert(!f.sensitive("picker") && f.count == 2);
    assert(json_object_get_int_member(f.request.get(), "offset") == 8 &&
           get(f.request.get(), "catalog_digest") == catalog_hash);
    f.receive(f.catalog(8, 1));
    auto *model = gtk_drop_down_get_model(GTK_DROP_DOWN(f.widget("picker")));
    assert(g_list_model_get_n_items(model) == 10 && !f.sensitive("Read report"));
    assert(g_str_has_prefix(gtk_string_list_get_string(GTK_STRING_LIST(model), 1), "Verified"));
    f.select(1);
    assert(!f.sensitive("Read report") && f.sensitive("Review release"));
    f.select(0);
    f.click("Read report");
    f.expect("plan_report_read");
    assert(get(f.request.get(), "report_digest") == f.hash);
    f.receive(f.page(first, 0, true));
    assert(f.body().empty() && !f.sensitive("picker"));
    assert(json_object_get_int_member(f.request.get(), "offset") == gint64(first.size()));
    f.receive(f.page(last, first.size()));
    assert(f.body().find("测试 data\\u202e") != string::npos);
    f.select(1);
    assert(f.body().empty());
    f.click("Load catalog");
    f.receive(f.catalog(0, 8, true));
    auto swapped = f.catalog(8, 1);
    put(swapped.get(), "catalog_digest", approval);
    f.receive(swapped);
    assert(!f.sensitive("picker"));
    f.click("Load catalog");
    f.receive(f.catalog(0, 1, true));
    assert(!f.sensitive("picker") && f.sensitive("Load catalog"));
    f.click("Load catalog");
    auto repeated = f.catalog();
    put(json_array_get_object_element(json_object_get_array_member(repeated.get(), "reports"), 1), "plan_id",
        "plan0");
    f.receive(repeated);
    assert(!f.sensitive("picker"));
    f.load();
    f.click("Read report");
    auto swapped_data = f.page(first + last);
    put(swapped_data.get(), "digest", catalog_hash);
    f.receive(swapped_data);
    assert(f.body().empty() && !f.sensitive("picker"));
    f.load();
    f.click("Read report");
    auto split = f.page(first, 0, true);
    json_object_set_int_member(split.get(), "next_offset", first.size() - 1);
    f.receive(split);
    assert(f.body().empty() && !f.sensitive("picker"));
    for (auto invalid : {f.page(first + last, 1), f.page(first + "bad"), f.page(string(4097, 'x'))}) {
        f.load();
        f.click("Read report");
        f.receive(invalid);
        assert(f.body().empty() && !f.sensitive("picker"));
    }
    for (auto bad :
         {R"({"plan_id":"plan0","x":{"a":1,"a":2}})", R"({"plan_id":"wrong"})",
          R"({"plan_id":"plan0\u0000other"})", "{\"plan_id\":\"plan0\",\"hidden\":\"\u202e\"}", "invalid"}) {
        f.hash = sha(bad);
        f.load();
        f.click("Read report");
        f.receive(f.page(bad));
        assert(f.body().empty() && !f.sensitive("picker"));
    }
}

void release() {
    Fixture f;
    f.load();
    f.click("Review release");
    f.expect("plan_report_release_preview");
    auto review = f.release_review();
    auto bad = f.release_review();
    put(bad.get(), "report_digest", approval);
    f.receive(bad);
    assert(f.body().empty() && !f.sensitive("picker"));
    f.load();
    f.click("Review release");
    gtk_window_destroy(dialog());
    eva_reports(f.parent, f.channel);
    f.load();
    auto before = f.count;
    f.click("Review release");
    assert(f.channel->report_draining() && f.count == before);
    f.receive(review);
    assert(!f.channel->report_draining() && f.body().empty());
    f.click("Review release");
    f.receive(review);
    assert(f.body().find(approval) != string::npos && f.body().find(f.hash) != string::npos &&
           f.count == before + 1);
    f.click("Cancel");
    g_signal_emit_by_name(f.widget("Release access"), "clicked");
    assert(f.count == before + 1 && f.body().empty());
    f.click("Review release");
    f.receive(review);
    auto event = packet("retained_plan_report_released");
    put(event.get(), "plan_id", "plan0");
    put(event.get(), "report_digest", f.hash);
    f.receive(event);
    g_signal_emit_by_name(f.widget("Release access"), "clicked");
    assert(f.count == before + 2 && f.body().empty() && !f.sensitive("picker"));
    f.load();
    f.click("Review release");
    f.receive(review);
    f.click("Release access");
    f.expect("plan_report_release");
    assert(get(f.request.get(), "release_digest") == approval);
    before = f.count;
    g_signal_emit_by_name(f.widget("Release access"), "clicked");
    assert(before == f.count);
    auto result = packet("plan_report_release_result");
    put(result.get(), "plan_id", "plan0");
    put(result.get(), "action", "release");
    put(result.get(), "status", "plan_report_access_released");
    f.receive(result);
    assert(!f.sensitive("picker") && f.sensitive("Load catalog"));
}
void recovery() {
    Fixture f;
    f.load(1);
    auto *input = GTK_EDITABLE(f.widget("temper-report-code"));
    auto *offer = GTK_EDITABLE(f.widget("temper-report-offer"));
    assert(!gtk_entry_get_visibility(GTK_ENTRY(input)) && !gtk_editable_get_editable(offer));
    f.click("Create recovery code…");
    assert(f.count == 1);
    f.click("Create code");
    f.expect("plan_report_recovery_export");
    assert(get(f.request.get(), "catalog_digest") == catalog_hash &&
           get(f.request.get(), "report_digest") == f.hash);
    auto request = get(f.request.get(), "request_id");
    auto code = packet("plan_report_recovery_offer");
    put(code.get(), "plan_id", "plan1");
    put(code.get(), "report_digest", f.hash);
    put(code.get(), "code", ticket);
    put(code.get(), "request_id", "wrong");
    f.receive(code);
    assert(!*gtk_editable_get_text(offer) && !f.sensitive("Load catalog"));
    put(code.get(), "request_id", request);
    f.receive(code);
    assert(gtk_editable_get_text(offer) == ticket && f.body().empty());
    f.click("Revoke recovery code…");
    assert(!*gtk_editable_get_text(offer));
    f.click("Revoke code");
    f.expect("plan_report_recovery_cancel");
    assert(get(f.request.get(), "request_id") != request);
    auto result = packet("plan_report_recovery_result");
    put(result.get(), "action", "cancel");
    put(result.get(), "plan_id", "plan1");
    put(result.get(), "status", "report_recovery_cancelled");
    put(result.get(), "request_id", get(f.request.get(), "request_id"));
    f.receive(result);
    assert(f.sensitive("picker"));
    gtk_editable_set_text(input, string(32, 'A').c_str());
    assert(!f.sensitive("Recover access…"));
    gtk_editable_set_text(input, ticket.c_str());
    f.click("Recover access…");
    assert(f.body().find(ticket) == string::npos);
    f.click("Recover access");
    f.expect("plan_report_recovery_claim");
    assert(!*gtk_editable_get_text(input) && get(f.request.get(), "code") == ticket);
    f.receive(result);
    assert(!f.sensitive("Load catalog"));
    put(result.get(), "request_id", get(f.request.get(), "request_id"));
    put(result.get(), "action", "claim");
    put(result.get(), "status", "report_access_recovered");
    f.receive(result);
    assert(!f.sensitive("picker") && f.sensitive("Load catalog"));
    f.load();
    f.click("Read report");
    f.receive(f.page(first + last));
    assert(!f.body().empty());
    f.channel->invalidate();
    assert(!dialog());
}
} // namespace

int main() {
    if (gtk_init_check()) {
        pages();
        release();
        recovery();
    }
}

// All replies are local fixtures. No coordinator, provider or key store.
#include "eva_provider.hpp"
#include <cassert>
#include <string_view>

using namespace std;
using namespace temper;
namespace {
GtkWidget *find(GtkWidget *w, string_view name, bool button = true) {
    if (button && GTK_IS_BUTTON(w)) {
        auto *text = gtk_button_get_label(GTK_BUTTON(w));
        if (text && name == text)
            return w;
    }
    if (!button && GTK_IS_LABEL(w) &&
        string_view(gtk_label_get_text(GTK_LABEL(w))).find(name) != string_view::npos)
        return w;
    for (auto *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c))
        if (auto *found = find(c, name, button))
            return found;
    return nullptr;
}
struct Sink {
    JsonObject *last{};
    unsigned count{};
    ~Sink() {
        if (last)
            json_object_unref(last);
    }
    bool save(JsonObject *object) {
        assert(!json_object_has_member(object, "context"));
        if (last)
            json_object_unref(last);
        last = json_object_ref(object);
        ++count;
        return true;
    }
    string get(const char *key) const { return json_object_get_string_member(last, key); }
    void check(unsigned n, string_view type, unsigned fields) const {
        assert(count == n && get("type") == type && json_object_get_size(last) == fields);
    }
};
void controls() {
    Sink sink;
    auto channel = make_shared<EvaChannel>(EvaContext{"host", "pane", "project", 1},
                                           [&](JsonObject *o) { return sink.save(o); });
    auto *windows = gtk_window_get_toplevels();
    auto *parent = GTK_WINDOW(gtk_window_new());
    gtk_window_present(parent);
    auto count = g_list_model_get_n_items(windows);
    eva_provider(parent, channel);
    eva_provider(parent, channel);
    assert(g_list_model_get_n_items(windows) == count + 1);
    g_autoptr(GtkWindow) dialog = GTK_WINDOW(g_list_model_get_item(windows, count));
    auto *root = GTK_WIDGET(dialog);
    auto button = [&](string_view name) {
        auto *w = find(root, name);
        assert(w);
        return w;
    };
    auto click = [&](string_view name) {
        auto *w = button(name);
        assert(gtk_widget_is_visible(w) && gtk_widget_is_sensitive(w));
        g_signal_emit_by_name(w, "clicked");
    };
    auto enabled = [&](string_view name) { return gtk_widget_is_sensitive(button(name)); };
    auto receive = [&](const char *text) {
        g_autoptr(JsonNode) n = json_from_string(text, nullptr);
        assert(n);
        channel->receive(json_node_get_object(n));
    };
    auto state = [&](const char *mode, const char *maximum = "limited", int limit = 10000) {
        g_autoptr(JsonNode) n = json_from_string(R"({"type":"provider_state","view":{
        "credential_source":"environment","credential_status":"unchecked",
        "models":[{"role":"work","model":"test-model","input_micro_usd_per_mtok":1000000,
        "output_micro_usd_per_mtok":2000000,"price_version":"test-v1","max_output_tokens":4096}],
        "remaining_today_micro_usd":1210000,"remaining_month_micro_usd":null,"unknown_billing":0}})",
                                                 nullptr);
        auto *obj = json_node_get_object(n);
        auto *v = json_object_get_object_member(obj, "view");
        json_object_set_string_member(v, "mode", mode);
        json_object_set_string_member(v, "maximum_mode", maximum);
        json_object_set_int_member(v, "connection_test_limit_micro_usd", limit);
        channel->receive(obj);
    };
    const auto *checking =
        R"({"type":"provider_check_result","view":{"role":"work","phase":"checking","status":"checking","estimated_micro_usd":null,"usage_reported":false}})";
    const auto *connected =
        R"({"type":"provider_check_result","view":{"role":"work","phase":"finished","status":"connected","estimated_micro_usd":123,"usage_reported":true}})";
    sink.check(1, "provider_inspect", 1);
    assert(!enabled("Cloud on demand") && !enabled("Test connection"));
    state("local");
    assert(!enabled("Pause cloud") && !enabled("Test connection") && enabled("Local status"));
    assert(find(root, "$1.21 today", false) && find(root, "test-model", false));
    click("Cloud on demand");
    assert(gtk_window_get_focus(dialog) == button("Cancel"));
    click("Cancel");
    click("Limited suggestions");
    auto *approve = button("Allow suggestions");
    state("local", "on_demand");
    g_signal_emit_by_name(approve, "clicked");
    assert(!enabled("Limited suggestions") && !gtk_widget_is_visible(approve));
    sink.check(1, "provider_inspect", 1);
    click("Cloud on demand");
    click("Enable on demand");
    g_signal_emit_by_name(approve, "clicked");
    sink.check(2, "provider_set_mode", 2);
    assert(sink.get("mode") == "on_demand" && !enabled("Test connection") && enabled("Pause cloud"));
    state("on_demand");
    click("Test connection");
    assert(find(root, "$0.01", false));
    state("on_demand", "limited", 10001);
    assert(!enabled("Test connection") && !gtk_widget_is_visible(approve));
    state("on_demand");
    click("Test connection");
    assert(sink.count == 2);
    click("Send test");
    sink.check(3, "provider_check", 3);
    assert(sink.get("role") == "work" && json_object_get_boolean_member(sink.last, "live"));
    receive(checking);
    receive(
        R"({"type":"provider_check_result","view":{"role":"deep","phase":"finished","status":"connected","estimated_micro_usd":123,"usage_reported":true}})");
    assert(!enabled("Test connection") && !find(root, "verified", false));
    receive(connected);
    assert(enabled("Test connection") && find(root, "$0.000123", false));
    click("Local status");
    assert(sink.count == 3);
    click("Check locally");
    sink.check(4, "provider_check", 3);
    assert(!json_object_get_boolean_member(sink.last, "live"));
    receive(checking);
    receive(
        R"({"type":"provider_check_result","view":{"role":"work","phase":"finished","status":"credential_available","estimated_micro_usd":null,"usage_reported":false}})");
    assert(find(root, "available locally", false));
    click("Limited suggestions");
    click("Allow suggestions");
    sink.check(5, "provider_set_mode", 2);
    assert(sink.get("mode") == "limited");
    eva_pause_cloud(parent, channel);
    assert(sink.count == 5);
    click("Confirm pause");
    sink.check(6, "provider_set_mode", 2);
    assert(sink.get("mode") == "local");
    state("limited");
    assert(!enabled("Test connection"));
    state("local", "local");
    assert(!enabled("Limited suggestions") && !enabled("Cloud on demand"));
    state("limited");
    click("Test connection");
    receive(R"({"type":"provider_state","view":null})");
    g_signal_emit_by_name(approve, "clicked");
    assert(sink.count == 6 && !enabled("Cloud on demand") && !enabled("Test connection"));
    state("local", "invalid");
    assert(!enabled("Cloud on demand") && enabled("Pause cloud"));
    gtk_window_destroy(dialog);
    eva_pause_cloud(parent, channel);
    sink.check(7, "provider_inspect", 1);
    g_autoptr(GtkWindow) next = GTK_WINDOW(g_list_model_get_item(windows, count));
    root = GTK_WIDGET(next);
    state("on_demand");
    click("Confirm pause");
    sink.check(8, "provider_set_mode", 2);
    assert(sink.get("mode") == "local");
    receive(R"({"type":"operation_error","operation":"provider_mode","reason":"mode_not_saved"})");
    state("local");
    assert(!enabled("Test connection") && find(root, "Saving failed", false));
    channel->invalidate();
    assert(!gtk_widget_get_mapped(root));
    gtk_window_destroy(parent);
}
} // namespace
int main() {
    if (gtk_init_check())
        controls();
}

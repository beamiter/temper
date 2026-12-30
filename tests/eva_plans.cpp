#include "eva_plans.hpp"
#include <cassert>
#include <stdexcept>

using namespace std;
using namespace temper;
using namespace temper::plans;

namespace {
const EvaContext source{"desktop", "pane-A", "project", 7};
const EvaContext receiver{"desktop-2", "pane-B", "project", 4};
const Graph graph{{"inspect", "research", "Inspect a local file", {}},
                  {"verify", "testing", "Verify the result", {"inspect"}}};
const string digest(64, 'a'), ticket(32, 'b');

template <typename F> void rejects(F f) {
    try {
        f();
        assert(false);
    } catch (const invalid_argument &) {
    }
}
string text(JsonObject *o, const char *key) {
    return json_object_get_string_member(o, key);
}
JsonObject *packet(const char *type, const string &payload = "{}", const EvaContext &scope = source) {
    g_autoptr(JsonNode) root = json_from_string(payload.c_str(), nullptr);
    assert(root);
    auto *o = json_node_dup_object(root);
    json_object_set_string_member(o, "type", type);
    if (string(type) != "plan_result")
        json_object_set_object_member(o, "context", scope.encode());
    return o;
}

JsonObject *catalog() {
    auto *o = packet(
        "plan_catalog",
        R"({"plans":[{"plan_id":"p","label":"Inspect","node_count":2,"state":"unstarted","counts":{"ready":1,"blocked":1,"in_flight":0,"completed":0,"failed":0,"cancelled":0,"unknown":0},"retirable":false}]})");
    auto *entry = json_array_get_object_element(json_object_get_array_member(o, "plans"), 0);
    json_object_set_object_member(entry, "origin", source.encode());
    return o;
}
JsonObject *view() {
    auto *o = packet(
        "plan_view",
        R"({"plan_id":"p","nodes":[{"node_id":"inspect","operation_id":null,"state":"ready"},{"node_id":"verify","operation_id":null,"state":"blocked"}]})");
    json_object_set_string_member(o, "plan_json", encode(graph).c_str());
    json_object_set_string_member(o, "evidence_digest", digest.c_str());
    return o;
}
JsonObject *page(unsigned offset) {
    auto *o = packet(
        "plan_proof_page",
        offset == 0
            ? R"({"plan_id":"p","offset":0,"next_offset":1,"nodes":[{"node_id":"inspect","operation_id":null,"state":"ready"}]})"
            : R"({"plan_id":"p","offset":1,"next_offset":null,"nodes":[{"node_id":"verify","operation_id":null,"state":"blocked"}]})");
    json_object_set_string_member(o, "digest", digest.c_str());
    return o;
}
JsonObject *offer(int ms) {
    auto *o = packet("plan_transfer_offer", R"({"plan_id":"p","status":"plan_transfer_offered"})");
    json_object_set_string_member(o, "code", ticket.c_str());
    json_object_set_int_member(o, "expires_in_ms", ms);
    json_object_set_object_member(o, "receiver", receiver.encode());
    return o;
}

void protocol() {
    vector<string> sent;
    Session other(receiver, [](JsonObject *o) {
        json_object_unref(o);
        return false;
    });
    Session plans(source, [&](JsonObject *body) {
        assert(source.matches(body));
        auto type = text(body, "type");
        if (type == "plan_create")
            assert(decode(text(body, "plan_json")) == graph);
        else if (type == "plan_proof_read")
            assert(text(body, "digest") == digest && text(body, "plan_id") == "p");
        else if (type == "plan_transfer_export") {
            assert(text(body, "evidence_digest") == digest && text(body, "plan_id") == "p");
            auto *to = json_object_get_object_member(body, "receiver");
            assert(text(to, "pane_id") == receiver.pane_id && text(to, "project_id") == source.project_id);
        } else if (type == "plan_transfer_claim")
            assert(text(body, "code") == ticket);
        else
            assert(type == "plan_catalog" || type == "plan_review");
        sent.push_back(type);
        json_object_unref(body);
        return true;
    });
    auto receive = [&](JsonObject *msg) {
        g_autoptr(JsonObject) owned = msg;
        return plans.observe(owned);
    };
    rejects([&] { plans.create(graph); });
    plans.refresh();
    auto *stale = catalog();
    auto old = source;
    --old.revision;
    json_object_set_object_member(stale, "context", old.encode());
    assert(!receive(stale) && !plans.loaded() && plans.busy());
    assert(receive(catalog()) && plans.loaded() && plans.catalog().size() == 1);
    auto read = [&] {
        plans.review("p");
        assert(receive(view()) && plans.reviewed().empty() && sent.back() == "plan_proof_read");
        rejects([&] { plans.offer(other.address()); });
        assert(receive(page(0)) && plans.reviewed().empty());
        assert(receive(page(1)) && plans.reviewed() == "p" && !plans.busy());
        assert(plans.detail().find("Verify the result") != string::npos);
    };
    read();
    rejects([&] { plans.offer(plans.address()); });
    rejects([&] { plans.offer(R"({"host_id":"other","pane_id":"p","project_id":"wrong","revision":3})"); });
    plans.offer(other.address());
    auto *wrong = offer(1000);
    auto changed = receiver;
    ++changed.revision;
    json_object_set_object_member(wrong, "receiver", changed.encode());
    assert(!receive(wrong) && plans.code().empty() && plans.busy());
    assert(receive(offer(1)) && plans.code() == ticket);
    g_usleep(3000);
    assert(plans.tick() && plans.code().empty());
    plans.offer(other.address());
    assert(receive(offer(300000)) && plans.code() == ticket);
    auto *moved = packet("plan_control_transferred", R"({"plan_id":"p"})");
    json_object_set_object_member(moved, "receiver", receiver.encode());
    assert(receive(moved) && plans.code().empty() && plans.reviewed().empty());
    rejects([&] { plans.offer(other.address()); });
    plans.refresh();
    assert(receive(catalog()));
    plans.review("p");
    assert(receive(view()));
    auto *tampered = page(0);
    json_object_set_string_member(tampered, "digest", string(64, 'f').c_str());
    assert(receive(tampered) && !plans.loaded() && plans.reviewed().empty());
    plans.refresh();
    assert(receive(catalog()));
    plans.create(graph);
    assert(sent.back() == "plan_create");
    assert(receive(packet("plan_result", R"({"status":"plan_saved","plan_id":"p"})")));
    assert(sent.back() == "plan_catalog");
    assert(receive(catalog()));
    rejects([&] { plans.claim("invalid"); });
    plans.claim(ticket);
    auto *result =
        packet("plan_transfer_result", R"({"status":"plan_transfer_claimed","plan_id":"p","code":"wrong"})");
    assert(!plans.observe(result) && plans.busy());
    json_object_set_string_member(result, "code", ticket.c_str());
    assert(receive(result) && sent.back() == "plan_catalog");
}

GtkWidget *find(GtkWidget *root, const char *name) {
    if ((GTK_IS_BUTTON(root) && g_strcmp0(gtk_button_get_label(GTK_BUTTON(root)), name) == 0) ||
        (GTK_IS_ENTRY(root) && g_strcmp0(gtk_entry_get_placeholder_text(GTK_ENTRY(root)), name) == 0))
        return root;
    for (auto *w = gtk_widget_get_first_child(root); w; w = gtk_widget_get_next_sibling(w))
        if (auto *match = find(w, name))
            return match;
    return nullptr;
}
GtkWindow *child(GtkWindow *parent) {
    auto *list = gtk_window_get_toplevels();
    GtkWindow *result = nullptr;
    for (guint i = 0; i < g_list_model_get_n_items(list); ++i) {
        g_autoptr(GtkWindow) item = GTK_WINDOW(g_list_model_get_item(list, i));
        if (gtk_window_get_transient_for(item) == parent) {
            assert(!result);
            result = item;
        }
    }
    return result;
}
void gui() {
    if (!gtk_init_check())
        return;
    auto *parent = GTK_WINDOW(gtk_window_new());
    vector<string> sent;
    auto channel = make_shared<EvaChannel>(source, [&](JsonObject *o) {
        sent.push_back(text(o, "type"));
        return true;
    });
    eva_plans(parent, channel);
    eva_plans(parent, channel);
    auto *panel = child(parent);
    assert(panel && sent == vector<string>{"plan_catalog"});
    g_autoptr(JsonObject) initial = catalog();
    channel->receive(initial);
    auto *w = GTK_WIDGET(panel);
    gtk_editable_set_text(GTK_EDITABLE(find(w, "Task ID")), "t");
    gtk_editable_set_text(GTK_EDITABLE(find(w, "Task description")), "Draft only");
    g_signal_emit_by_name(find(w, "Review plan"), "clicked");
    auto *prompt = child(panel);
    assert(prompt && sent.size() == 1);
    g_signal_emit_by_name(find(GTK_WIDGET(prompt), "Cancel"), "clicked");
    assert(sent.size() == 1);
    g_signal_emit_by_name(find(w, "Review plan"), "clicked");
    g_signal_emit_by_name(find(GTK_WIDGET(child(panel)), "Save plan"), "clicked");
    assert(sent.size() == 2 && sent.back() == "plan_create");
    channel->invalidate();
    assert(!child(parent));
    gtk_window_destroy(parent);
}
} // namespace

int main() {
    assert(decode(encode(graph)) == graph);
    rejects([] { encode({}); });
    rejects([] {
        auto g = graph;
        g[1].id = g[0].id;
        encode(g);
    });
    rejects([] {
        auto g = graph;
        g[0].role = "other";
        encode(g);
    });
    rejects([] {
        auto g = graph;
        g[0].dependencies = {"verify"};
        encode(g);
    });
    rejects([] {
        auto g = graph;
        g[1].dependencies = {"inspect", "inspect"};
        encode(g);
    });
    rejects([] {
        auto g = graph;
        g[0].dependencies = {"missing"};
        encode(g);
    });
    rejects([] {
        auto g = graph;
        g[0].description = string(4097, 'x');
        encode(g);
    });
    rejects([] {
        auto g = graph;
        g[0].id = "a\nb";
        encode(g);
    });
    rejects([] {
        decode(
            R"({"schema_version":1,"tasks":[],"tasks":[{"id":"a","role":"coding","description":"hi","dependencies":[]}]})");
    });
    protocol();
    gui();
}

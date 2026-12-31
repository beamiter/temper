#include "workspace_search.hpp"
#include "workspace_wire.hpp"
#include <cassert>
#include <json-glib/json-glib.h>
#include <stdexcept>

namespace history = temper::workspace::search;
namespace {
using namespace std;
atomic_bool stopped{};
bool cancel_in_flight = false;
string expected, response;

const string hit = R"({
  "row":{"id":"jterm:api:sample","kind":"Api","title":"复核","provider":"API","cwd":"",
    "preview":"","updated_at_ms":123,"archived":false,"pinned":true,"tags":["test"],"runtime":"Idle",
    "facts":{"capabilities":{"known":true}}},
  "anchor":{"event_id":"message:42","message_sequence":42,"revision":"message-v1:42"},
  "source":"ApiMessage","snippet":"库存复核","truncated":true})";
const string other = R"({
  "row":{"id":"jterm:task:v1:[\"local\",\"demo\",\"task\"]","kind":"Task","title":"库存",
    "provider":"Claude","cwd":"/tmp/演示","preview":"saved","updated_at_ms":456,"archived":true,
    "pinned":false,"tags":[],"runtime":"Exited"},
  "anchor":{"event_id":"external:1","message_sequence":null,"revision":"v1"},
  "source":"ImportedHistory","snippet":"复核记录","truncated":false})";
const string query = R"({"Search":{"request":{"query":"body:\"复核\"","conversation":null,
    "before":null,"limit":30,"include_archived":false}}})";
const string more = R"({"Search":{"request":{"query":"body:\"复核\"","conversation":"jterm:api:sample",
    "before":20,"limit":1,"include_archived":false}}})";
const string read_command = R"({"ReadSearchDocument":{"conversation":"jterm:api:sample",
    "event_id":"message:42","revision":"message-v1:42"}})";
const string document = R"({"Reply":{"Ok":{"SearchDocument":{"document":{
    "conversation":"jterm:api:sample","event_id":"message:42","revision":"message-v1:42",
    "source":"ApiMessage","message_sequence":42,"text":"库存复核\n记录\t12","truncated":true}}}}})";
const history::Query first{R"(body:"复核")", "", nullopt};
const history::Query second{first.query, "jterm:api:sample", 20, false, 1};

string replace_one(string s, const string &pattern, const string &replacement) {
    auto pos = s.find(pattern);
    assert(pos != string::npos);
    return s.replace(pos, pattern.size(), replacement);
}
string page(const string &body, string next = "null") {
    return R"({"Reply":{"Ok":{"Search":{"page":{"hits":[)" + body + R"(],"next_before":)" + next +
           R"(,"coverage":{"conversations":4,"indexed_documents":52,"pending_conversations":1,
    "pending_messages":2,"external_documents":3,"provider_history_complete":false}}}}}})";
}
void mock(string command, string reply) {
    assert(expected.empty());
    expected = std::move(command);
    response = std::move(reply);
}
void reject(auto run) {
    try {
        run();
        assert(false);
    } catch (const runtime_error &e) {
        assert(*e.what() && string(e.what()).find("HOST-PRIVATE") == string::npos);
    }
    assert(expected.empty());
}

void success() {
    auto all = first;
    all.include_archived = true;
    mock(replace_one(query, "false", "true"), page(hit + "," + other, "20"));
    auto p = history::fetch(all, stopped);
    assert(p.next_before == 20 && p.hits.size() == 2);
    auto &c = p.coverage;
    assert(c.conversations == 4 && c.indexed_documents == 52 && c.pending_conversations == 1 &&
           c.pending_messages == 2 && c.external_documents == 3 && !c.provider_history_complete);
    auto h = p.hits[0];
    assert(h.conversation == "jterm:api:sample" && h.message_sequence == 42 && h.event_id == "message:42" &&
           h.revision == "message-v1:42" && h.kind == "Api" && h.title == "复核" && h.provider == "API" &&
           h.cwd.empty() && h.source == "ApiMessage" && h.snippet == "库存复核" && h.truncated &&
           !h.archived);
    auto task = p.hits[1];
    assert(task.conversation == R"(jterm:task:v1:["local","demo","task"])" && !task.message_sequence &&
           task.archived && !task.truncated && task.cwd == "/tmp/演示");
    mock(read_command, document);
    auto d = history::read(h, stopped);
    assert(d.text == "库存复核\n记录\t12" && d.truncated);
    auto copy = h;
    copy.title = "New title";
    assert(copy.same_anchor(h));
    for (auto field : {&history::Hit::event_id, &history::Hit::revision, &history::Hit::conversation}) {
        copy = h;
        copy.*field += "x";
        assert(!copy.same_anchor(h));
    }
    copy = h;
    ++*copy.message_sequence;
    assert(!copy.same_anchor(h));
    mock(more, page("", "15")); // A scan limit may be reached before the next match.
    auto partial = history::fetch(second, stopped);
    assert(partial.next_before == 15 && partial.hits.empty());
    mock(replace_one(more, "20", "15"), page(hit));
    auto last = second;
    last.before = partial.next_before;
    auto result = history::fetch(last, stopped);
    assert(!result.next_before && result.hits.at(0).same_anchor(h));
    mock(query, page(""));
    auto empty = history::fetch(first, stopped);
    assert(empty.hits.empty() && !empty.next_before);
}

void filters() {
    using Kind = history::Filters::Kind;
    history::Filters f;
    assert(!f.count() && f.qualify(first.query) == first.query);
    f.provider = "Local";
    f.project = R"(/tmp/库存 "review"\2026)";
    f.kind = Kind::Task;
    f.running = f.pinned = f.attention = true;
    assert(f.count() == 6);
    assert(
        f.qualify(first.query) ==
        R"(body:"复核" provider:"Local" project:"/tmp/库存 \"review\"\\2026" is:attention is:running is:pinned kind:task)");
    f = {};
    f.kind = Kind::Api;
    assert(f.count() == 1 && f.qualify("α") == "α kind:api");
    f.kind = Kind::Cli;
    assert(f.qualify("title:test") == "title:test kind:cli");
    f.project = string(4096, 'x');
    auto q = first;
    q.query = f.qualify(q.query);
    reject([&] { history::fetch(q, stopped); });
}

void display_metadata() {
    // Preview and tags may contain ordinary emoji even if the indexed
    // excerpt was already normalized by the host.
    auto row = replace_one(hit, R"("preview":"")", R"("preview":"⚠️ 复核")");
    row = replace_one(row, R"(["test"])", R"(["⚠️"])");
    row = replace_one(row, R"("title":"复核")", R"("title":"orchard\rwest")");
    row = replace_one(row, R"("cwd":"")", R"("cwd":"/tmp/\u202efoo")");
    row = replace_one(row, "库存复核", "库存复核�");
    mock(query, page(row + "," + other, "20"));
    auto p = history::fetch(first, stopped);
    assert(p.next_before == 20 && p.hits.size() == 2);
    auto &h = p.hits.front();
    assert(h.title == "orchard west" && h.cwd == R"(/tmp/\u{202E}foo)");
    assert(h.snippet == "库存复核�");
    mock(read_command, replace_one(document, "库存复核", "库存复核�"));
    assert(history::read(h, stopped).text == "库存复核�\n记录\t12");
}

void invalid_pages() {
    auto fail = [](string data) {
        mock(query, std::move(data));
        reject([] { history::fetch(first, stopped); });
    };
    for (auto value : {"0", "-1", "1.2", "true", "\"1\"", "9223372036854775807", "18446744073709551616"})
        fail(page(hit, value));
    for (auto bad : {page(hit, "20"), page("", "21"), page(other), page(hit + "," + other)}) {
        mock(more, bad);
        reject([] { history::fetch(second, stopped); });
    }
    fail(page(hit + "," + hit));
    fail(page(hit + "," + replace_one(hit, "message-v1", "message-v2")));
    for (auto [key, value] : initializer_list<pair<string, string>>{
             {"ApiMessage", "Unknown"},
             {"jterm:api:", "jterm:task:v1:"},
             {"message-v1:42", ""},
             {"message:42", "unsafe\\u202e"},
             {"message:42", "unsafe�"},
             {"\"preview\":\"\"", "\"preview\":false"},
             {"\"tags\":[\"test\"]", "\"tags\":[null]"},
             {"\"tags\":[\"test\"]", "\"tags\":[\"" + string(65, 'x') + "\"]"},
             {"库存复核", string(303, 'x')},
             {"\"message_sequence\":42", "\"message_sequence\":null"},
             {"\"message_sequence\":42", "\"message_sequence\":false"},
             {"\"archived\":false", "\"archived\":0"},
             {"\"truncated\":true", "\"truncated\":1"},
             {"\"source\":", "\"source\":\"Validation\",\"source\":"},
             {"\"pending_messages\":2", "\"pending_messages\":-1"},
             {"\"indexed_documents\":52", "\"indexed_documents\":false"},
             {"\"provider_history_complete\":false", "\"provider_history_complete\":null"},
             {"next_before", "next_after"},
             {"hits", "rows"},
             {"Search", "SearchDocument"},
             {"\"Ok\":", "\"Err\":\"HOST-PRIVATE\",\"Ok\":"}})
        fail(replace_one(page(hit), key, value));
    for (auto bad : {"", "[]", R"({"Error":"HOST-PRIVATE"})", R"({"Reply":{"Err":"HOST-PRIVATE"}})"})
        fail(bad);
}

void invalid_documents() {
    mock(query, page(hit));
    auto h = history::fetch(first, stopped).hits.at(0);
    auto fail = [&](string wire) {
        mock(read_command, std::move(wire));
        reject([&] { history::read(h, stopped); });
    };
    fail(R"({"Reply":{"Err":"HOST-PRIVATE"}})");
    fail(page(hit));
    for (auto [key, value] :
         initializer_list<pair<string, string>>{{"sample", "other"},
                                                {"message:42", "message:43"},
                                                {"message-v1:42", "message-v2:42"},
                                                {"ApiMessage", "ImportedHistory"},
                                                {"true", "false"},
                                                {"true", "0"},
                                                {"\"message_sequence\":42", "\"message_sequence\":43"},
                                                {"\"message_sequence\":42", "\"message_sequence\":null"},
                                                {"库存复核", "\\u0000"},
                                                {"库存复核", "\\u202e"},
                                                {"库存复核", string(256 * 1024 + 1, 'x')}})
        fail(replace_one(document, key, value));
    mock(read_command, replace_one(document, R"(库存复核\n记录\t12)", string(256 * 1024, 'x')));
    assert(history::read(h, stopped).text.size() == 256 * 1024);
    h.event_id.clear();
    reject([&] { history::read(h, stopped); });
}

void invalid_requests() {
    auto fail = [](history::Query q) { reject([&] { history::fetch(q, stopped); }); };
    for (string text : {string{}, string(" \t\n"), string("a\0b", 3), string("\u202E"), string(4097, 'x')})
        fail({text, "", nullopt});
    fail({"x", "", nullopt, false, 0});
    fail({"x", "", nullopt, false, 101});
    fail({"x", "", 0});
    fail({"x", "", INT64_MAX});
    fail({"x", "unsafe\nid", nullopt});
    stopped = true;
    fail(first);
    stopped = false;
    cancel_in_flight = true;
    mock(query, page(hit));
    fail(first);
}
} // namespace

// The only transport in this test. Neither a shell nor a Workspace host is started.
std::string temper::workspace::request(const std::string &command, const std::atomic_bool &) {
    assert(!expected.empty());
    g_autoptr(JsonNode) sent = json_from_string(command.c_str(), nullptr);
    g_autoptr(JsonNode) want = json_from_string(expected.c_str(), nullptr);
    assert(sent && want && json_node_equal(sent, want));
    expected.clear();
    if (cancel_in_flight)
        stopped = true;
    return response;
}
int main() {
    success();
    filters();
    display_metadata();
    invalid_pages();
    invalid_documents();
    invalid_requests();
}

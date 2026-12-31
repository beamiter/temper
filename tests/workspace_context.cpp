#include "workspace_context.hpp"
#include "workspace_wire.hpp"
#include <cassert>
#include <deque>
#include <json-glib/json-glib.h>
#include <stdexcept>
#include <utility>

using namespace std;
using namespace temper::workspace;

namespace {
const atomic_bool running{false};
const Task task{"alpha",
                R"(jterm:task:v1:["anvil","test","683ea297-ead2-42b9-9925-fb25f5488e0f"])",
                "683ea297-ead2-42b9-9925-fb25f5488e0f",
                "e611c393-20da-4cd4-9fee-0b32c1642ef1",
                7,
                19,
                "/fixture/project"};
const Context saved{task,
                    "/fixture/project",
                    3,
                    {"检查", "done", "next", "local only"},
                    {{"change", "Diff", "Delta", "-old\n+new", {}, {}, {}, false},
                     {"failure", "Log", "日志", "step\t1", task.conversation, "turn:1", "rev1", true}}};

// The wire returns a single frame. Commands must match exactly, independent of
// object key order.
string fixture(string json) {
    erase(json, '\n');
    for (auto [key, value] :
         {pair<string, string>{"@task", task.task_id},
          {"@run", task.run_id},
          {"@cid", R"(jterm:task:v1:[\"anvil\",\"test\",\"683ea297-ead2-42b9-9925-fb25f5488e0f\"])"}}) {
        size_t pos;
        while ((pos = json.find(key)) != string::npos)
            json.replace(pos, key.size(), value);
    }
    return json;
}

string change(string text, const string &key, const string &replacement) {
    auto at = text.find(key);
    assert(at != string::npos);
    return text.replace(at, key.size(), replacement);
}

const string read_mission = R"({"ReadMission":{"id":"alpha"}})";
const string inspect = R"({"InspectNative":{"id":"@cid"}})";
const string context = R"({"ReadContext":{"id":"@cid"}})";
const string reviewed =
    R"({"ReadReviewedContext":{"id":"@cid","expected_revision":3,
    "expected_cwd":"/fixture/project","expected_mission":"alpha",
    "expected_mission_revision":7,"expected_incarnation":"@run"}})";
const string mission =
    R"({"Mission":{"mission":{"id":"alpha","revision":7,"title":"Local test",
    "goal":"verify","required_environment":"local","updated_at_ms":20,"preset":"custom",
    "repositories":[{"identity":{"full_name":"test/project","github_id":0},"path":"/fixture/project",
    "baseline":"","candidate":null,"target_ref":"refs/heads/main","required_core_pin":null,
    "required_checks":["validation"],"tasks":[{"conversation":"@cid","task_id":"@task",
    "run_id":"@run","source_sequence":19}]}]},"report":null}})";
const string native =
    R"({"Native":{"snapshot":{"id":"@cid","namespace":"test","incarnation":"@run",
    "sequence":20,"task":{"id":"@task","title":"Synthetic","provider":"codex",
    "status":"ready_for_review","repo_root":"/fixture/project","worktree_path":"/fixture/worktree",
    "branch":"task/test","base_commit":"1234567890123456789012345678901234567890",
    "created_at_ms":9,"updated_at_ms":10},"view":null,"preparing":false,"live":false,
    "ownership_locked":false,"interrupted":false,"handoff_pending":false,"events":[],
    "operations":[],"can_prompt":false,"can_resume":false,"can_continue_in_terminal":false,
    "source_profile":"/fixture/profile","provider_home":"/fixture/provider"},"control":null}})";
const string packet =
    R"({"Context":{"context":{"conversation":"@cid","revision":3,"goal":"检查",
    "completed":"done","remaining":"next","constraints":"local only","materials":[
    {"id":"change","kind":"Diff","label":"Delta","text":"-old\n+new","source":null,"truncated":false},
    {"id":"failure","kind":"Log","label":"日志","text":"step\t1","truncated":true,
    "source":{"conversation":"@cid","event_id":"turn:1","revision":"rev1"}}]}}})";

deque<pair<string, string>> replies;
void expect(const string &command, const string &body) {
    replies.emplace_back(fixture(command), fixture(R"({"Reply":{"Ok":)" + body + "}}"));
}

void rejects(auto f) {
    try {
        f();
        assert(false);
    } catch (const runtime_error &e) {
        assert(string(e.what()).find("fixture-error") == string::npos);
    }
    assert(replies.empty());
}

void catalog() {
    const string command = R"("MissionList")";
    const string empty = R"({"Missions":{"missions":[]}})";
    auto rows = [&](const string &content) { expect(command, change(empty, "[]", "[" + content + "]")); };
    const string demo = R"({"id":"alpha","revision":7,"title":"仓库盘点","goal":"Verify\ncount",
                "required_environment":"local","repositories":[]})";
    auto begin = mission.find(R"({"id":"alpha")");
    auto real = mission.substr(begin, mission.find(R"(,"report")") - begin);
    expect(command, empty);
    assert(list_missions(running).empty());
    rows(real + "," + change(demo, "alpha", "beta"));
    auto items = list_missions(running);
    assert(items.size() == 2 && items[0].id == "alpha" && items[0].revision == 7);
    assert(items[0].repositories.size() == 1);
    auto &r = items[0].repositories.front();
    assert(r.name == "test/project" && r.path == "/fixture/project" && r.runs == 1);
    assert(items[1].title == "仓库盘点" && items[1].goal == "Verify\ncount" && items[1].repositories.empty());
    for (const auto &bad : {demo + "," + demo, change(demo, "alpha", "a.b"), change(demo, "alpha", ""),
                            change(demo, "仓库盘点", R"(\u202e)"), change(demo, "Verify", string(16385, 'x')),
                            change(demo, "7", "0"), change(real, "/fixture/project", "relative")}) {
        rows(bad);
        rejects([] { list_missions(running); });
    }
    string large;
    for (int i = 0; i < 65; ++i)
        large += (i ? "," : "") + change(demo, "alpha", to_string(i));
    rows(large);
    rejects([] { list_missions(running); });
    const atomic_bool stop{true};
    rejects([&] { list_missions(stop); });
    expect(read_mission, mission);
    rejects([] { list_tasks("alpha", running, 6); });
    expect(read_mission, mission);
    assert(list_tasks("alpha", running, 7) == vector<Task>{task});
}

void success() {
    expect(read_mission, mission);
    assert(list_tasks("alpha", running) == vector<Task>{task});
    expect(inspect, native);
    expect(context, packet);
    expect(reviewed, packet);
    auto result = load_context(task, running);
    assert(result == saved && replies.empty());
    // A later snapshot of the same run can still cover the saved mission link.
    expect(inspect, change(native, "\"sequence\":20", "\"sequence\":21"));
    expect(reviewed, packet);
    verify_context(result, running);
    assert(replies.empty());
}

void membership() {
    auto unnamed = task;
    unnamed.repository.clear();
    for (const auto &body : {change(mission, R"("path":"/fixture/project",)", ""),
                             change(mission, "/fixture/project", R"(/fixture/\u202eproject)")}) {
        expect(read_mission, body);
        assert(list_tasks("alpha", running) == vector<Task>{unnamed});
    }
    // One task can be linked at distinct runs. A stale run never substitutes
    // for the current one, even if the task and conversation are identical.
    auto linked = mission.substr(mission.find(R"({"conversation")"));
    linked.resize(linked.find('}') + 1);
    auto older = task;
    older.run_id = "6a82a586-d81e-4086-9ffa-e4f56c3a0278";
    expect(read_mission, change(mission, linked, change(linked, "@run", older.run_id) + "," + linked));
    assert((list_tasks("alpha", running) == vector<Task>{older, task}));
    expect(inspect, native);
    rejects([&] { load_context(older, running); });
    // A second repository can link the same run as independent evidence.
    auto shared = task;
    shared.repository = "/fixture/other";
    auto repo = mission.substr(mission.find(R"({"identity")"));
    repo.resize(repo.find("}]}") + 3);
    auto other = change(change(repo, "/fixture/project", shared.repository), "test/project", "test/other");
    expect(read_mission, change(mission, repo, repo + "," + other));
    assert((list_tasks("alpha", running) == vector<Task>{task, shared}));
    expect(read_mission, change(mission, linked, linked + "," + linked));
    rejects([] { list_tasks("alpha", running); });
}

void anchors() {
    const atomic_bool stopped{true};
    rejects([&] { list_tasks("alpha", stopped); });
    rejects([&] { load_context(task, stopped); });
    rejects([&] { verify_context(saved, stopped); });
    rejects([] { list_tasks("bad/project", running); });
    for (auto number : {INT64_C(-1), INT64_MAX}) {
        auto invalid = saved;
        invalid.revision = number;
        rejects([&] { verify_context(invalid, running); });
        auto t = task;
        t.project_revision = number;
        rejects([&] { load_context(t, running); });
        t = task;
        t.source_sequence = number;
        rejects([&] { load_context(t, running); });
    }
    for (auto &bad : {change(mission, "alpha", "beta"), change(mission, "@task", "@run"),
                      change(mission, "@cid", "jterm:task:v1:[]"), change(mission, "@run", "   "),
                      change(mission, "\"source_sequence\":19", "\"source_sequence\":9223372036854775807"),
                      change(mission, "\"revision\":7", "\"revision\":7.0"),
                      change(mission, "\"revision\":7", "\"revision\":18446744073709551615"),
                      change(mission, "\"revision\":7", "\"revision\":7,\"revision\":7"),
                      change(mission, "\"revision\":7", "\"revision\":0")}) {
        expect(read_mission, bad);
        rejects([] { list_tasks("alpha", running); });
    }
    for (auto &bad :
         {change(native, "@cid", "different"), change(native, "@task", "@run"),
          change(native, "@run", "@task"), change(native, "/fixture/project", "relative/directory"),
          change(native, "/fixture/project", "/fixture/../other"),
          change(native, "ready_for_review", "archived"), change(native, "ready_for_review", "unknown"),
          change(native, R"("namespace":"test")", R"("namespace":"other")"),
          change(native, "\"sequence\":20", "\"sequence\":18"),
          change(native, "\"sequence\":20", "\"sequence\":9223372036854775808"),
          change(native, "\"ownership_locked\":false", "\"ownership_locked\":true"),
          change(native, "\"ownership_locked\":false", "\"ownership_locked\":0"),
          change(native, "\"ownership_locked\":false,", ""), change(native, ",\"control\":null", ""),
          change(native, "\"control\":null", "\"control\":{}")}) {
        expect(inspect, bad);
        rejects([] { load_context(task, running); });
        expect(inspect, bad);
        rejects([] { verify_context(saved, running); });
    }
    expect(inspect, change(native, "/fixture/project", "/fixture/other"));
    rejects([] { verify_context(saved, running); });
    for (auto &bad : {change(packet, "@cid", "other"), change(packet, "\"revision\":3", "\"revision\":0"),
                      change(packet, "\"revision\":3", "\"revision\":9223372036854775807")}) {
        expect(inspect, native);
        expect(context, bad);
        rejects([] { load_context(task, running); });
    }
    expect(inspect, native);
    replies.emplace_back(fixture(reviewed), R"({"Reply":{"Err":"fixture-error"}})");
    rejects([] { verify_context(saved, running); });
}

void stale() {
    // Same saved revision is insufficient. Recheck every field, including source
    // identities.
    for (auto &bad :
         {change(packet, "\"revision\":3", "\"revision\":4"), change(packet, "@cid", "other"),
          change(packet, "next", "later"), change(packet, "Delta", "altered"),
          change(packet, "change", "renamed"), change(packet, "Diff", "Note"),
          change(packet, "+new", "+modified"), change(packet, "true", "false"),
          change(packet, "turn:1", "turn:2"), change(packet, "rev1", "rev2"),
          change(packet, R"("source":{"conversation":"@cid")", R"("source":{"conversation":"else")")}) {
        expect(inspect, native);
        expect(reviewed, bad);
        rejects([] { verify_context(saved, running); });
        expect(inspect, native);
        expect(context, packet);
        expect(reviewed, bad);
        rejects([] { load_context(task, running); });
    }
}

void limits() {
    // IDs and source anchors do not count towards the 64 KiB aggregate text
    // budget.
    string items;
    for (int i = 1; i <= 17; ++i) {
        if (i > 1)
            items += ',';
        items += R"({"id":"item)" + to_string(i) +
                 R"(","kind":"Note","label":"x","text":"y","source":null,"truncated":false})";
        if (i == 16) {
            auto many = packet.substr(0, packet.find('[')) + "[" + items + "]}}}";
            expect(inspect, native);
            expect(context, many);
            expect(reviewed, many);
            assert(load_context(task, running).materials.size() == 16);
        }
    }
    size_t bytes = 0;
    for (const auto &line : saved.notes)
        bytes += line.size();
    for (const auto &m : saved.materials)
        bytes += m.label.size() + m.text.size();
    string full = change(packet, "+new", "+new" + string(65536 - bytes, 'z'));
    expect(inspect, native);
    expect(context, full);
    expect(reviewed, full);
    assert(load_context(task, running).materials[0].text.size() ==
           65536 - bytes + saved.materials[0].text.size());
    auto bound = change(change(packet, "turn:1", string(512, 'a')), "rev1", string(256, 'b'));
    expect(inspect, native);
    expect(context, bound);
    expect(reviewed, bound);
    assert(load_context(task, running).materials[1].event_id.size() == 512);
    for (auto &bad : {packet.substr(0, packet.find('[')) + "[" + items + "]}}}",
                      change(full, "+new", "+new!"),
                      change(packet, "Delta", string(257, 'x')),
                      change(packet, "failure", "change"),
                      change(packet, "failure", string(129, 'x')),
                      change(packet, "Diff", "Command"),
                      change(packet, "+new", R"(\u001b)"),
                      change(packet, "+new", R"(\u202e)"),
                      change(packet, "+new", R"(\u0000)"),
                      change(packet, "turn:1", string(513, 'x')),
                      change(packet, "rev1", string(257, 'x')),
                      change(packet, "failure", "not valid"),
                      change(packet, "step", R"(\ufff8)"),
                      change(packet, R"("goal":"检查")", R"("goal":"检查","schema_version":2)"),
                      change(packet, R"("source":null,)", ""),
                      change(packet, R"("source":null)", R"("source":null,"extra":1)"),
                      change(packet, R"("event_id":"turn:1",)", ""),
                      change(packet, R"("event_id":"turn:1")", R"("event_id":"turn:1","extra":1)"),
                      change(packet, "turn:1", ""),
                      change(packet, "true", "1")}) {
        expect(inspect, native);
        expect(context, bad);
        rejects([] { load_context(task, running); });
    }
}
} // namespace

string temper::workspace::request(const string &command_json, const atomic_bool &cancelled) {
    assert(!cancelled && !replies.empty());
    auto [expected, response] = std::move(replies.front());
    replies.pop_front();
    auto *want = json_from_string(expected.c_str(), nullptr);
    auto *got = json_from_string(command_json.c_str(), nullptr);
    assert(want && got && json_node_equal(want, got));
    json_node_free(want);
    json_node_free(got);
    return response;
}

int main() {
    catalog();
    success();
    membership();
    anchors();
    stale();
    limits();
    assert(replies.empty());
}

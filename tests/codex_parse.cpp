#include "codex.hpp"
#include <cassert>
#include <glib.h>
#include <stdexcept>

using namespace std;
using namespace temper::codex;
namespace {
const string project = "/fixture/北 山";
const string id = "thread_1-a";

void rejects(auto fn) {
    try {
        fn();
        assert(false);
    } catch (const runtime_error &e) {
        string why = e.what();
        assert(!why.empty() && why.find(project) == string::npos && why.find("SECRET") == string::npos);
    }
}

string read_result(const string &turns, const string &extra = "") {
    return R"({"thread":{"cwd":"/fixture/北 山","id":"thread_1-a","preview":"摘要","turns":[)" + turns + "]" +
           extra + "}}";
}

Conversation conversation(const string &items) {
    return parse_read(read_result(R"({"id":"t:1","items":[)" + items + "]}"), project, id);
}

void listing() {
    auto p = parse_list(R"({"nextCursor":"two+/==","data":[
        {"id":"t0","cwd":"/fixture/北 山/other","preview":"SECRET"},
        {"id":"t0","cwd":"/fixture/北 山","name":"  窗口\n\t  导航 👋  ","preview":"SECRET","updatedAt":42,"source":"cli"},
        {"id":"t0","cwd":"/fixture/北 山","name":"SECRET"},
        {"id":"t1","cwd":"/fixture/北 山","name":"\t  ","preview":"之前的对话","source":{"custom":"local"}},
        {"id":"t2","cwd":"/fixture/北 山","name":null,"preview":"","path":"SECRET"},
        {"id":"t3","cwd":"/fixture/北 山","source":{"subAgent":"review"},"preview":"SECRET"},
        {"id":"t4","cwd":"/fixture/北 山","ephemeral":true,"preview":"SECRET"},
        {"id":"t5","cwd":"/fixture/other/../北 山","preview":"SECRET"},
        {"id":"t6","cwd":"/fixture/北 山2","preview":"SECRET"},
        {"id":"bad:id","cwd":"/fixture/北 山"},
        {"id":"bad","cwd":false},null,42
    ]})",
                        project);
    assert(p.next == "two+/==" && p.threads.size() == 3);
    assert(p.threads[0].id == "t0" && p.threads[0].title == "窗口 导航 👋" && p.threads[0].updated == 42);
    assert(p.threads[1].title == "之前的对话" && p.threads[2].title == "Untitled conversation");
    assert(parse_list(R"({"data":[],"nextCursor":null})", project).next.empty());
    assert(parse_list(R"({"data":[],"nextCursor":"\\u0000"})", project).next == "\\u0000");
    string long_title(176, 'x');
    auto title =
        parse_list(R"({"data":[{"cwd":"/fixture/北 山","id":"t3","name":")" + long_title + "中文标题\"}]}",
                   project)
            .threads.front()
            .title;
    assert(title.ends_with("…") && title.size() <= 180 &&
           g_utf8_validate(title.data(), title.size(), nullptr));
}

void visible_messages() {
    auto chat = conversation(R"(
        {"id":"u","type":"userMessage","content":[
            {"type":"text","text":"查看 src/天气.py\r\n","text_elements":[{"placeholder":"SECRET"}]},
            {"type":"localImage","path":"SECRET"},{"type":"skill","name":"SECRET","path":"SECRET"},
            {"type":"text","text":"第二段 🌤️"}]},
        {"id":"q","type":"reasoning","summary":["SECRET"],"text":"SECRET"},
        {"id":"hook","type":"hookPrompt","text":"SECRET"},
        {"id":"cmd","type":"commandExecution","aggregatedOutput":"SECRET","text":"SECRET"},
        {"id":"reply","type":"agentMessage","text":"你好\tworld","phase":"final_answer",
         "memoryCitation":{"text":"SECRET"}},
        {"id":"a","type":"agentMessage","text":"可见","moderation":{"moderated":true,
          "display":{"mode":"show","version":1,"trustedContacts":"skip"}}},
        {"id":"m","type":"agentMessage","text":"SECRET","moderation":{"moderated":false,"display":{"mode":"hide"}}},
        {"id":"n","type":"agentMessage","text":"SECRET","moderation":{"moderated":true,"display":{"mode":"block"}}},
        {"id":"o","type":"agentMessage","text":"SECRET","moderation":{"moderated":true}},
        {"id":"p","type":"agentMessage","text":"SECRET","moderation":{"moderated":true,"display":{"mode":"show","version":2}}},
        {"id":"private","type":"agentMessage","text":"SECRET","phase":"analysis"}
    )");
    assert(chat.thread.id == id && chat.thread.title == "摘要" && !chat.truncated &&
           chat.messages.size() == 3);
    auto &u = chat.messages[0];
    assert(u.role == "user" && u.id == "u" && u.turn == "t:1" && u.text == "查看 src/天气.py\n\n第二段 🌤️");
    assert(chat.messages[1].role == "assistant" && chat.messages[1].text == "你好\tworld");
    assert(chat.messages[2].text == "可见");
    for (auto &m : chat.messages)
        assert(!m.complete && m.paths.empty() && m.status.empty() && m.text.find("SECRET") == string::npos);
}

void patches() {
    auto chat = conversation(R"(
      {"id":"d","type":"fileChange","status":"completed","changes":[
        {"path":"src/file.cpp","kind":{"type":"add"},"diff":"+example\n"},
        {"path":"./src/file.cpp","kind":{"type":"update"},"diff":"@@ -1 +1 @@\r\n-a\r\n+b"},
        {"path":"/fixture/北 山/from.py","kind":{"type":"update","move_path":"to 新.py"},"diff":""},
        {"path":"src/old.txt","kind":{"type":"delete"},"diff":"-old"}]},
      {"id":"e","type":"fileChange","status":"declined","changes":[
        {"path":"a","kind":{"type":"update","move_path":null},"diff":"not applied"}]}
    )");
    assert(!chat.truncated && chat.messages.size() == 2);
    auto &m = chat.messages[0];
    assert(m.id == "d" && m.role == "change" && m.status == "completed");
    assert((m.paths == vector<string>{"src/file.cpp", project + "/from.py", "to 新.py", "src/old.txt"}));
    assert(m.text.starts_with("Add src/file.cpp\n+example"));
    assert(m.text.find("Update src/file.cpp\n@@ -1 +1 @@\n-a\n+b") != string::npos);
    assert(m.text.find("Move from.py → to 新.py") != string::npos && m.text.find(project) == string::npos);
    assert(m.text.ends_with("Delete src/old.txt\n-old") && chat.messages.back().status == "declined");
    assert(!m.complete && !chat.messages.back().complete);
    auto partial = conversation(R"(
      {"id":"d","type":"fileChange","status":"failed","changes":[
        {"path":"../foo","kind":{"type":"add"},"diff":"SECRET"},
        {"path":"/fixture/北 山2/x","kind":{"type":"delete"},"diff":"SECRET"},
        {"path":"b\nc","kind":{"type":"add"},"diff":"SECRET"},
        {"path":"b\u202ec","kind":{"type":"add"},"diff":"SECRET"},
        {"path":"from.py","kind":{"type":"update","move_path":"a/../outside.py"},"diff":"SECRET"},
        {"path":"x","kind":{"type":"unknown"},"diff":"SECRET"},
        {"path":"valid.py","kind":{"type":"update"},"diff":"safe"}]},
      {"id":"z","type":"fileChange","status":"SECRET","changes":[]}
    )");
    assert(partial.truncated && partial.messages.size() == 1);
    assert(partial.messages[0].paths == vector<string>{"valid.py"});
    assert(partial.messages[0].status == "failed" && partial.messages[0].text == "Update valid.py\nsafe");
    auto locations = conversation(R"(
      {"id":"a","type":"agentMessage","text":"see ./foo.cpp:3:5"},
      {"id":"d","type":"fileChange","status":"completed","changes":[
        {"path":"./foo.cpp:3","kind":{"type":"add"},"diff":"SECRET"},
        {"path":"okay","kind":{"type":"update","move_path":"bar:2"},"diff":"SECRET"}]}
    )");
    assert(locations.truncated && locations.messages.size() == 1);
    assert(locations.messages[0].text == "see ./foo.cpp:3:5");
}

void review_evidence() {
    const string first = R"({"path":"x","kind":{"type":"add"},"diff":"+first"})";
    auto change = [](const string &files, const string &status = "completed", const string &key = "i") {
        return R"({"type":"fileChange","id":")" + key + R"(","status":")" + status + R"(","changes":[)" +
               files + "]}";
    };
    auto pair =
        change(first + R"(,{"path":"y","kind":{"type":"update","move_path":"z"},"diff":"-old\n+新"})");
    auto full = conversation(pair);
    assert(!full.truncated && full.messages.at(0).complete && full.messages.at(0).paths.size() == 3);
    for (auto status : {"failed", "declined", "inProgress"}) {
        auto c = conversation(change(first, status));
        assert(!c.truncated && !c.messages.at(0).complete && c.messages.at(0).status == status);
    }
    for (auto diff : {"", "  \\n\\t　", "prefix…suffix", "+first\\r\\n", "foo\\u001bbar", "�"}) {
        auto c =
            conversation(change(first + R"(,{"path":"y","kind":{"type":"delete"},"diff":")" + diff + "\"}"));
        assert(!c.messages.at(0).complete && c.messages[0].text.find("Delete y") != string::npos);
    }
    // An incomplete activity does not invalidate an unrelated full patch.
    for (auto bad : {R"({"path":"y","kind":{"type":"update"}})",
                     R"({"path":"../y","kind":{"type":"add"},"diff":"+bad"})",
                     R"({"path":"y","kind":{"type":"delete"},"diff":false})", "null"}) {
        auto c = conversation(pair + "," + change(string(bad) + "," + first, "completed", "j"));
        assert(c.truncated && c.messages.size() == 2 && c.messages[0].complete);
        assert(!c.messages[1].complete && c.messages[1].text == "Add x\n+first");
    }
    auto large = conversation(
        change(first + R"(,{"path":"y","kind":{"type":"add"},"diff":")" + string(65536, 'a') + "\"}"));
    assert(large.truncated && !large.messages.at(0).complete && large.messages[0].text.ends_with("…"));
    string paths = first;
    for (int i = 0; i < 128; ++i)
        paths += R"(,{"path":")" + to_string(i) + R"(","kind":{"type":"add"},"diff":"+y"})";
    auto many = conversation(change(paths));
    assert(many.truncated && !many.messages.at(0).complete && many.messages[0].paths.size() == 128);

    auto turn = [&](const string &view) {
        return R"({"id":"a","itemsView":")" + view + R"(","items":[)" + pair + "]}";
    };
    assert(parse_read(read_result(turn("full")), project, id).messages.at(0).complete);
    for (auto c : {parse_read(read_result(turn("summary")), project, id),
                   parse_read(read_result(turn("full") + "," + turn("full")), project, id),
                   conversation(pair + "," + pair)})
        assert(c.truncated && c.messages.size() == 1 && !c.messages[0].complete);
}

void boundaries() {
    for (auto json : {R"({})", "[]", R"({"data":false})", R"({"data":[],"nextCursor":false})",
                      R"({"data":[],"nextCursor":"SECRET\u0000tail"})", R"({"data":[],"nextCursor":"x\n"})",
                      R"({"data":[],"da\u0074a":[]})", R"({"data":[{"cwd":1,"cwd":2}]})", R"({"data":[]} {})",
                      R"({"data":["SECRET",]})", R"({"data":["SECRET)", "{\xff}"})
        rejects([&] { parse_list(json, project); });
    rejects([&] { parse_list(R"({"data":[]})", "relative"); });
    rejects([&] { parse_list(R"({"data":[]})", "/a/../b"); });
    rejects([&] { parse_list(R"({"data":[],"nextCursor":")" + string(4097, 'a') + "\"}", project); });
    rejects([&] { parse_list("{\"data\":" + string(70, '[') + string(70, ']') + "}", project); });
    rejects([&] { parse_list(string(16 * 1024 * 1024 + 1, ' '), project); });
    rejects([&] { parse_read(read_result(""), project + "/other", id); });
    rejects([&] { parse_read(read_result(""), project, "SECRET"); });
    rejects([&] { parse_read(read_result("", ",\"ephemeral\":true"), project, id); });
    rejects([&] { parse_read(read_result("", R"(,"source":{"subAgent":"review"})"), project, id); });
    rejects([&] { parse_read(R"({"thread":{"id":"t","cwd":"/"}})", "/", "t"); });
    assert(parse_read(read_result(""), project, id).messages.empty());

    auto data = parse_read(read_result(R"(
       {"id":"old","itemsView":"notLoaded","items":[]},
       {"id":"t","itemsView":"summary","items":[{"type":"agentMessage","id":"i","text":"first"}]},
       {"id":"t2","items":[null,{"type":"agentMessage","text":"bad id"},
        {"type":"agentMessage","id":"i","text":"obsolete"},
        {"type":"agentMessage","id":"i","text":"newest"}]}
    )"),
                           project, id);
    assert(data.truncated && data.messages.size() == 2);
    assert(data.messages[0].text == "first" && data.messages[1].text == "newest");

    auto long_text =
        conversation(R"({"type":"agentMessage","id":"m","text":")" + string(65534, 'x') + "测试\"}");
    auto &body = long_text.messages.at(0).text;
    assert(long_text.truncated && body.size() <= 65536 && body.ends_with("…"));
    assert(g_utf8_validate(body.data(), body.size(), nullptr));
    auto many = [](int count, size_t size) {
        string items;
        for (int i = 0; i < count; ++i) {
            if (i)
                items += ',';
            items += R"({"type":"agentMessage","id":")" + to_string(i) + R"(","text":")" + string(size, 'x') +
                     "\"}";
        }
        return conversation(items);
    };
    auto messages = many(1002, 1);
    assert(messages.truncated && messages.messages.size() == 1000);
    assert(messages.messages.front().id == "2" && messages.messages.back().id == "1001");
    auto bytes = many(33, 65536);
    assert(bytes.truncated && bytes.messages.size() == 32 && bytes.messages.front().id == "1");
}
} // namespace

int main() {
    listing();
    visible_messages();
    patches();
    review_evidence();
    boundaries();
}

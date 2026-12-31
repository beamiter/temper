#include "clipboard_text.hpp"
#include <cassert>
#include <cstring>
#include <gtk/gtk.h>
#include <memory>

namespace {
using namespace std;

GdkContentProvider *bytes(const char *type, const string &data) {
    g_autoptr(GBytes) value = g_bytes_new(data.data(), data.size());
    return gdk_content_provider_new_for_bytes(type, value);
}

optional<string> read(GdkClipboard *clipboard, GCancellable *cancel = nullptr, bool interrupt = false) {
    optional<string> value;
    bool complete = false;
    auto *thread = g_thread_self();
    auto keep = make_shared<int>(0);
    weak_ptr<int> released = keep;
    temper::read_clipboard_text(clipboard, cancel, [&, keep](optional<string> result) {
        assert(thread == g_thread_self() && !complete);
        value = std::move(result);
        complete = true;
    });
    keep.reset();
    assert(!complete);
    if (interrupt) {
        g_main_context_iteration(nullptr, false);
        assert(!complete);
        g_cancellable_cancel(cancel);
    }
    auto deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
    while (!complete) {
        assert(g_get_monotonic_time() < deadline);
        if (!g_main_context_iteration(nullptr, false))
            g_usleep(1000);
    }
    assert(released.expired());
    return value;
}
} // namespace

int main(int argc, char **argv) {
    // Never replace a developer's clipboard during a normal local test run.
    auto *auth = g_getenv("XAUTHORITY");
    if (!auth || !strstr(auth, "xvfb-run.") || !gtk_init_check())
        return argc == 1 ? 0 : 1;
    auto *clipboard = gdk_display_get_clipboard(gdk_display_get_default());
    string exact(16383, 'a');
    exact += "文";
    exact.resize(1024 * 1024, 'b');
    // The opt-in live test supplies an independent Tk selection owner.
    if (argc == 2) {
        assert(!gdk_clipboard_is_local(clipboard));
        string mode = argv[1];
        if (mode == "--external")
            assert(read(clipboard) == exact);
        else if (mode == "--oversize")
            assert(!read(clipboard));
        else if (mode == "--stalled") {
            g_autoptr(GCancellable) cancel = g_cancellable_new();
            g_timeout_add(
                100,
                [](gpointer token) {
                    g_cancellable_cancel(G_CANCELLABLE(token));
                    return G_SOURCE_REMOVE;
                },
                cancel);
            assert(!read(clipboard, cancel) && g_cancellable_is_cancelled(cancel));
        } else
            return 1;
        return 0;
    }
    auto set = [clipboard](GdkContentProvider *provider) {
        assert(gdk_clipboard_set_content(clipboard, provider));
        g_object_unref(provider);
    };
    gdk_clipboard_set_text(clipboard, "本地\ntext\r\n");
    assert(read(clipboard) == "本地\ntext\r\n");
    set(gdk_content_provider_new_typed(G_TYPE_STRING, ""));
    assert(read(clipboard) == "");
    for (auto *mime :
         {"text/plain", "text/plain;charset=UTF-8", "text/plain; charset=utf-8", "UTF8_STRING"}) {
        set(bytes(mime, "plain 文"));
        assert(read(clipboard) == "plain 文");
    }
    GdkContentProvider *formats[] = {bytes("text/plain", "fallback"),
                                     bytes("text/plain;charset=utf-8", "preferred")};
    set(gdk_content_provider_new_union(formats, 2));
    assert(read(clipboard) == "preferred");
    set(bytes("text/html", "<b>rich</b>"));
    assert(!read(clipboard));
    for (auto invalid : {string("a\0b", 3), string("a\0", 2), string("\xc0\xaf"), string("\xe6\x96")}) {
        set(bytes("text/plain", invalid));
        assert(!read(clipboard));
    }

    set(bytes("text/plain", exact));
    assert(read(clipboard) == exact);
    set(bytes("text/plain", exact + "x"));
    assert(!read(clipboard));
    gdk_clipboard_set_text(clipboard, (exact + exact).c_str());
    assert(!read(clipboard));

    g_autoptr(GCancellable) early = g_cancellable_new();
    g_cancellable_cancel(early);
    assert(!read(clipboard, early));
    g_autoptr(GCancellable) active = g_cancellable_new();
    set(bytes("text/plain", exact));
    assert(!read(clipboard, active, true));
    assert(read(clipboard) == exact);
    g_autoptr(GCancellable) late = g_cancellable_new();
    assert(read(clipboard, late) == exact);
    assert(!g_cancellable_is_cancelled(late));
    g_cancellable_cancel(late);

    while (g_main_context_iteration(nullptr, false)) {
    }
}

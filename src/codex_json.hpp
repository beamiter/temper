#pragma once
#include <json-glib/json-glib.h>
#include <memory>
#include <stdexcept>
#include <string_view>

namespace temper::codex {
inline auto parse_codex_object(std::string_view raw) {
    auto require = [](bool ok) {
        if (!ok)
            throw std::runtime_error("Invalid or oversized Codex response.");
    };
    require(!raw.empty() && raw.size() <= 16 * 1024 * 1024 &&
            g_utf8_validate(raw.data(), raw.size(), nullptr));
    // Bound even discarded metadata before building the DOM. JSON-GLib
    // exposes NUL-terminated strings, so reject a real escaped NUL too.
    bool quoted = false, started = false;
    int depth = 0;
    size_t tokens = 0;
    for (size_t i = 0; i < raw.size(); ++i) {
        char c = raw[i];
        if (quoted) {
            require(static_cast<unsigned char>(c) >= 32);
            if (c == '\\') {
                require(raw.substr(i, 6) != "\\u0000");
                ++i;
            } else if (c == '"')
                quoted = false;
            continue;
        }
        if (!depth && !g_ascii_isspace(c)) {
            require(!started && c == '{');
            started = true;
        }
        if (c == '"')
            quoted = true;
        else if (c == '[' || c == '{')
            require(++depth <= 64);
        else if (c == ']' || c == '}')
            require(--depth >= 0);
        else if (c == ',' || c == ':')
            require(++tokens <= 500000);
    }
    require(started && !quoted && !depth);
    std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser(json_parser_new(), g_object_unref);
#if JSON_CHECK_VERSION(1, 10, 0)
    json_parser_set_strict(parser.get(), true);
#endif
    // Duplicate field names are ambiguous, including escaped spellings.
    // The parser reports every member, but only distinct keys survive.
    int members = 0;
    g_signal_connect(parser.get(), "object-member",
                     G_CALLBACK(+[](JsonParser *, JsonObject *, const char *, int *n) { ++*n; }), &members);
    g_signal_connect(parser.get(), "object-end",
                     G_CALLBACK(+[](JsonParser *, JsonObject *o, int *n) { *n -= json_object_get_size(o); }),
                     &members);
    bool ok = json_parser_load_from_data(parser.get(), raw.data(), raw.size(), nullptr);
    g_signal_handlers_disconnect_by_data(parser.get(), &members);
    require(ok && !members);
    auto *root = json_parser_get_root(parser.get());
    require(root && JSON_NODE_HOLDS_OBJECT(root));
    return parser;
}

} // namespace temper::codex

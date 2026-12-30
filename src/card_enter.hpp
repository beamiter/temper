#pragma once
#include <gdk/gdk.h>
#include <map>
#include <utility>

namespace temper {
// Only a card action can claim Enter. Once recall clears the selection,
// repeats of that same physical key must not submit the new prompt draft.
class CardEnter {
    using Key = std::pair<guint, guint>;
    std::map<Key, guint32> held;

    static Key id(guint key, guint code) {
        return {code, code ? 0u : (key == GDK_KEY_ISO_Enter ? GDK_KEY_Return : key)};
    }

  public:
    static bool matches(guint key) {
        return key == GDK_KEY_Return || key == GDK_KEY_KP_Enter || key == GDK_KEY_ISO_Enter;
    }

    void claim(guint key, guint code) { held[id(key, code)] = 0; }

    bool repeat(guint key, guint code, guint32 time) {
        auto it = held.find(id(key, code));
        if (it == held.end())
            return false;
        // Classic X11 autorepeat can send a release/press pair with the
        // same timestamp. A later physical press needs no debounce delay.
        if (it->second && it->second != time) {
            held.erase(it);
            return false;
        }
        it->second = 0;
        return true;
    }

    void release(guint key, guint code, guint32 time) {
        if (auto it = held.find(id(key, code)); it != held.end()) {
            if (time)
                it->second = time;
            else
                held.erase(it);
        }
    }
};
} // namespace temper

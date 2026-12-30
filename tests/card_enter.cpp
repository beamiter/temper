#include "card_enter.hpp"
#include <cassert>

int main() {
    temper::CardEnter guard;
    constexpr guint main = GDK_KEY_Return, iso = GDK_KEY_ISO_Enter, pad = GDK_KEY_KP_Enter;
    assert(guard.matches(main) && guard.matches(iso) && guard.matches(pad));
    assert(!guard.matches(GDK_KEY_space));

    // Ordinary terminal key presses never arm the guard.
    assert(!guard.repeat(main, 36, 100));
    assert(!guard.repeat(main, 36, 180));
    guard.release(main, 36, 200);
    assert(!guard.repeat(main, 36, 200));

    guard.claim(main, 36);
    assert(guard.repeat(main, 36, 500));
    // Dropping Ctrl or changing the keymap cannot transfer the same held
    // key to the terminal. Other physical keys remain independent.
    assert(guard.repeat(iso, 36, 520));
    assert(!guard.repeat(pad, 104, 525));
    guard.claim(pad, 104);
    guard.release(pad, 104, 527);
    assert(!guard.repeat(pad, 104, 528));
    assert(guard.repeat(main, 36, 540));
    guard.release(main, 36, 550);
    assert(guard.repeat(main, 36, 550)); // X11 autorepeat pair
    assert(guard.repeat(main, 36, 590));
    guard.release(main, 36, 600);
    assert(!guard.repeat(main, 36, 601)); // deliberate second press

    // Without a hardware keycode, keep keypad and main Return separate.
    guard.claim(iso, 0);
    assert(guard.repeat(main, 0, 0));
    assert(!guard.repeat(pad, 0, 0));
    guard.release(main, 0, 0);
    assert(!guard.repeat(main, 0, 0));

    // The Delete action claims only the key that removed a visible card.
    // Once the selection disappears, held repeats must not reach the PTY.
    assert(!guard.repeat(GDK_KEY_Delete, 119, 700));
    guard.claim(GDK_KEY_Delete, 119);
    assert(guard.repeat(GDK_KEY_Delete, 119, 800));
    assert(!guard.repeat(GDK_KEY_KP_Delete, 91, 801));
    guard.release(GDK_KEY_Delete, 119, 820);
    assert(guard.repeat(GDK_KEY_Delete, 119, 820));
    guard.release(GDK_KEY_Delete, 119, 840);
    assert(!guard.repeat(GDK_KEY_Delete, 119, 841));
}

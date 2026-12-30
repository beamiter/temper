#pragma once
#include <algorithm>
#include <string_view>

namespace temper {
// VTE text extraction includes SGR 8 (concealed) cells. Watch the exact
// bytes fed to VTE, across read boundaries, rather than sending such cells.
// Resetting SGR doesn't erase a concealed cell from an earlier row.
class PhoneGuard {
    enum class Phase { text, escape, csi } phase = Phase::text;
    int parameter = 0;
    bool private_mode = false, conceal = false, alternate_mode = false;
    bool allowed = true, alternate = false;

    void start() {
        phase = Phase::csi;
        private_mode = conceal = alternate_mode = false;
        parameter = 0;
    }
    void finish_parameter() {
        conceal |= parameter == 8;
        alternate_mode |= parameter == 47 || parameter == 1047 || parameter == 1049;
        parameter = 0;
    }

  public:
    bool safe() const { return allowed; }
    bool in_alternate() const { return alternate; }
    void inspect(std::string_view bytes) {
        if (!allowed)
            return;
        for (unsigned char c : bytes) {
            if (c == 0x1b) {
                phase = Phase::escape;
                continue;
            }
            if (c == 0x9b) {
                start();
                continue;
            }
            if (c == 0x18 || c == 0x1a) {
                phase = Phase::text;
                continue;
            }
            if (c < 0x20 || c == 0x7f)
                continue;
            if (phase == Phase::text)
                continue;
            if (phase == Phase::escape) {
                if (c == '[')
                    start();
                else {
                    if (c == 'c')
                        alternate = false;
                    phase = Phase::text;
                }
                continue;
            }
            if (c >= '0' && c <= '9') {
                parameter = std::min(65536, parameter * 10 + c - '0');
                continue;
            }
            if (c == '?')
                private_mode = true;
            finish_parameter();
            if (c >= 0x40 && c <= 0x7e) {
                if (c == 'm' && conceal)
                    allowed = false;
                if (private_mode && alternate_mode && (c == 'h' || c == 'l'))
                    alternate = c == 'h';
                phase = Phase::text;
            }
        }
    }
};
} // namespace temper

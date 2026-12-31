#include "completion.hpp"
#include "managed.hpp"
#include "saved_windows.hpp"
#include "shells.hpp"
#include "window.hpp"
#include <iostream>

int main(int argc, char **argv) {
    using namespace temper;
    // Capture the picker’s one-shot value before starting GTK or any PTY.
    g_autofree char *reviewed = g_strdup(g_getenv(reviewed_window_env));
    if (reviewed)
        g_unsetenv(reviewed_window_env);
    if (argc == 3 && std::string_view(argv[1]) == "--shell-integration") {
        auto hook = shell_integration(argv[2]);
        if (hook.empty()) {
            std::cerr << "Expected bash, fish, zsh or pwsh\n";
            return 2;
        }
        std::cout << hook;
        return 0;
    }
    for (std::string option : {"--generate-completion", "--completion"}) {
        if (argc == 3 && argv[1] == option)
            return generate_completion(argv[2]);
        if (argc == 2 && std::string_view(argv[1]).starts_with(option + "="))
            return generate_completion(std::string(argv[1]).substr(option.size() + 1));
    }
    Launch options;
    auto managed = managed_cli(argc, argv, options);
    int status = managed ? *managed : parse_cli(argc, argv, options, reviewed);
    if (status >= 0)
        return status;
    g_set_prgname("temper");
    g_set_application_name("Temper");
    auto *app = gtk_application_new("io.github.beamiter.Temper", G_APPLICATION_NON_UNIQUE);
    struct State {
        Launch options;
        std::unique_ptr<Window> window;
    };
    State state{options, nullptr};
    g_signal_connect(app, "activate", G_CALLBACK(+[](GtkApplication *app, State *state) {
                         if (!state->window)
                             state->window = std::make_unique<Window>(app, state->options);
                     }),
                     &state);
    status = g_application_run(G_APPLICATION(app), 1, argv);
    state.window.reset();
    g_object_unref(app);
    return status;
}

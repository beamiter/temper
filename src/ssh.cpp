#include "sftp.hpp"
#include "ssh_profile.hpp"
#include "ssh_session.hpp"
#include "window.hpp"

namespace temper {
using namespace ui;
using std::string;

void Window::ssh(unsigned profile) {
    if (launch.safe)
        return notify("SSH is unavailable in safe mode");
    auto connect_ssh = [this](const ssh_profile::Profile &host, GtkWindow *picker) -> string {
        auto ssh_path = take(g_find_program_in_path("ssh"));
        if (ssh_path.empty())
            return "Install the OpenSSH client to connect.";
        ssh_session::Target session{ssh_path,       host.target,   host.port, g_get_user_runtime_dir(),
                                    host.multiplex, host.reconnect};
        auto args = session.arguments();
        if (!args)
            return "Check the SSH profile and private runtime directory for connection reuse.";
        if (picker)
            gtk_window_destroy(picker);
        if (closing || !active())
            return {};
        auto dir = cwd();
        new_tab("shell", dir, std::move(*args));
        auto *p = active();
        ssh_session::watch(session, dir, p->term, p->root, [this, p, weak = std::weak_ptr(p->term)] {
            auto owner = weak.lock();
            return owner && !closing && has(p) && p->term == owner;
        });
        return {};
    };
    if (profile) {
        auto host = ssh_profile::indexed(launch.config, profile);
        if (!host)
            return notify("SSH profile " + std::to_string(profile) +
                          " is missing or unsupported. Check [[remote_hosts]].");
        if (auto error = connect_ssh(*host, nullptr); !error.empty())
            notify(error);
        return;
    }
    auto *body = pad(column(12), 18);
    auto *d = dialog(win, "Connect over SSH", 525, 510, body);
    auto *fields = add(body, row());
    auto *target = add(fields, expand(gtk_entry_new()));
    gtk_entry_set_placeholder_text(GTK_ENTRY(target), "[user@]host or SSH alias");
    gtk_entry_set_max_length(GTK_ENTRY(target), 512);
    auto *port = add(fields, gtk_entry_new());
    gtk_entry_set_placeholder_text(GTK_ENTRY(port), "Port");
    gtk_entry_set_input_purpose(GTK_ENTRY(port), GTK_INPUT_PURPOSE_DIGITS);
    gtk_editable_set_width_chars(GTK_EDITABLE(port), 7);
    auto *hint = add(body, label("Leave the port blank to use your OpenSSH settings.", "muted"));
    auto *reuse =
        add(body, gtk_check_button_new_with_label("Reuse this SSH connection for up to 120 s after logout"));
    auto *retry =
        add(body, gtk_check_button_new_with_label("Reconnect after shared transport loss (up to 3 times)"));
    gtk_widget_set_tooltip_text(
        retry, "Opens a fresh noninteractive login in the same tab. No terminal input is replayed.");
    gtk_widget_set_sensitive(retry, false);
    connect(reuse, "toggled", [reuse, retry] {
        bool on = gtk_check_button_get_active(GTK_CHECK_BUTTON(reuse));
        gtk_widget_set_sensitive(retry, on);
        if (!on)
            gtk_check_button_set_active(GTK_CHECK_BUTTON(retry), false);
    });
    auto *filter = add(body, gtk_search_entry_new());
    gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(filter), "Find a profile or SSH alias");
    auto *list = column(4);
    add(body, scroll(list));
    auto items = ssh_profile::picker(launch.config, string(g_get_home_dir()) + "/.ssh/config");
    if (items.empty())
        add(list, label("No profiles in config.toml or aliases in ~/.ssh/config", "muted"));
    for (const auto &item : items) {
        auto title = item.name;
        if (item.name != item.target)
            title += "    " + item.target;
        if (!item.port.empty())
            title += "    ·    " + item.port;
        auto *select =
            add(list, styled(button("",
                                    [item, target, port, reuse, retry] {
                                        gtk_editable_set_text(GTK_EDITABLE(target), item.target.c_str());
                                        gtk_editable_set_text(GTK_EDITABLE(port), item.port.c_str());
                                        gtk_check_button_set_active(GTK_CHECK_BUTTON(reuse), item.multiplex);
                                        gtk_check_button_set_active(GTK_CHECK_BUTTON(retry),
                                                                    item.multiplex && item.reconnect);
                                        gtk_widget_grab_focus(target);
                                    }),
                             "flat"));
        gtk_button_set_child(GTK_BUTTON(select), label(title));
    }
    connect(filter, "changed", [filter, list] {
        auto query = take(g_utf8_casefold(gtk_editable_get_text(GTK_EDITABLE(filter)), -1));
        for (auto *w = gtk_widget_get_first_child(list); w; w = gtk_widget_get_next_sibling(w)) {
            if (!GTK_IS_BUTTON(w))
                continue;
            auto title = gtk_label_get_text(GTK_LABEL(gtk_button_get_child(GTK_BUTTON(w))));
            visible(w, take(g_utf8_casefold(title, -1)).find(query) != string::npos);
        }
    });
    auto open = [connect_ssh, d, target, port, hint, reuse, retry](bool files) {
        string address = gtk_editable_get_text(GTK_EDITABLE(target));
        string number = gtk_editable_get_text(GTK_EDITABLE(port));
        if (!sftp::root_uri(address, {}))
            return gtk_label_set_text(GTK_LABEL(hint), "Enter [user@]host, an alias, or an IPv6 address.");
        if (number.size() > 5 || !sftp::root_uri(address, number))
            return gtk_label_set_text(GTK_LABEL(hint), "Enter a port from 1 to 65535 or leave it blank.");
        if (files) {
            if (!g_strv_contains(g_vfs_get_supported_uri_schemes(g_vfs_get_default()), "sftp"))
                return gtk_label_set_text(GTK_LABEL(hint),
                                          "SFTP needs the GVfs SFTP backend (gvfs-backends).");
            return sftp::browse(d, address, number);
        }
        ssh_profile::Profile host{"", address, number,
                                  bool(gtk_check_button_get_active(GTK_CHECK_BUTTON(reuse))),
                                  bool(gtk_check_button_get_active(GTK_CHECK_BUTTON(retry)))};
        if (auto error = connect_ssh(host, d); !error.empty())
            gtk_label_set_text(GTK_LABEL(hint), error.c_str());
    };
    auto accept = [open] { open(false); };
    connect(target, "activate", accept);
    connect(port, "activate", accept);
    auto *actions = add(body, row());
    add(actions, expand(button(
                     "Browse files via SFTP", [open] { open(true); },
                     "Browse, preview and transfer single files via the system SFTP backend")));
    add(actions, expand(styled(button("Connect in new tab", accept), "suggested-action")));
    gtk_window_present(d);
    gtk_widget_grab_focus(target);
}
} // namespace temper

#pragma once
#include "vim_picker.hpp"
#include <functional>
#include <gtk/gtk.h>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace temper::project_search {
enum class Case { Smart, Match, Ignore };
struct Options {
    std::string query;
    Case mode = Case::Smart;
    bool regex = false, whole = false;
    std::string glob;
    bool changes_only = false;
};
struct Match {
    std::string path;
    int line = 0;
    std::string snippet;
    // An empty path with a position means the current buffer. Byte columns start at 1.
    int column = 0;
};
struct Results {
    std::vector<Match> items;
    std::string error;
    bool capped = false;
    size_t skipped = 0;
};

// Owned by one non-private Vim session. Only the most recent scan can
// publish, and only file names (never buffer contents) are retained.
struct FileIndex {
    std::string root;
    std::optional<Results> snapshot;
    size_t revision = 0;
};

// With no options Quick open indexes filenames only.
Results scan(const std::string &root, const std::optional<Options> &search, GCancellable *cancel,
             gint64 timeout_us = 15 * G_USEC_PER_SEC);
// Search a bounded, explicit list of repository-relative working files.
// The caller selects Git candidates, including tracked dotfiles.
Results scan_files(const std::string &root, const std::vector<std::string> &relative_paths,
                   const Options &search, GCancellable *cancel, gint64 timeout_us = 15 * G_USEC_PER_SEC);
struct QuickQuery {
    std::string filter;
    int line = 0, column = 0;
    bool exact = false;
    bool current() const { return filter.empty() && line > 0; }
};
std::optional<QuickQuery> quick_query(const std::string &root, const Results &index, std::string text);
struct Command {
    std::string title, aliases;
    std::function<bool()> available;
    // Only a matching shortcut supplies an argument. >command is always a filter.
    std::function<void(const std::string &)> run;
    char prefix = 0;
};
Command history_command(std::function<bool()> available, std::function<void(const std::string &)> open);
GtkWindow *picker(GtkWindow *parent, const std::string &root, bool search,
                  std::function<bool(const Match &)> open, std::vector<Command> commands = {},
                  std::function<void(const std::vector<Match> &)> publish = {}, vim::Picker vim_picker = {},
                  Options initial = {}, std::shared_ptr<FileIndex> index = {});
} // namespace temper::project_search

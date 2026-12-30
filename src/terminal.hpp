#pragma once
#include "config.hpp"
#include "history.hpp"
#include <functional>
#include <memory>
#include <vte/vte.h>

namespace temper {
std::string bash_integration();

class Terminal : public std::enable_shared_from_this<Terminal> {
  public:
    Terminal();
    ~Terminal();
    Terminal(const Terminal &) = delete;
    Terminal &operator=(const Terminal &) = delete;
    VteTerminal *const vte;
    GtkWidget *widget() const { return GTK_WIDGET(vte); }
    void spawn(std::string cwd, std::vector<std::string> argv, bool integrate, int directory_fd = -1);
    void apply(const Config &);
    bool busy() const;
    unsigned last_sequence() const { return sequence_; }
    unsigned running_sequence() const { return begin_ ? sequence_ : 0; }
    void mark_running_private() {
        if (begin_)
            private_record_ = true;
    }
    bool alive() const { return pid_ > 0; }
    std::string cwd() const;
    std::string title() const;
    std::string text() const;
    void note_input();
    // Row numbers are absolute VTE coordinates from one column layout.
    bool row_current(std::uint64_t record);
    void paste(const std::string &) const;
    std::function<void(Block, long)> completed;
    std::function<void(int)> exited;
    std::function<void()> started;

  private:
    void observe_columns();
    void consume();
    void event(const std::vector<std::string> &fields);
    void finish(Block block, long first, unsigned sequence, unsigned attempts = 0);
    std::string buffer_, cwd_, command_, before_;
    int pipe_ = -1, pid_ = 0;
    bool explicit_command_ = false, private_record_ = false;
    long first_ = -1;
    long columns_ = 0;
    unsigned reflow_through_ = 0;
    gint64 begin_ = 0;
    guint source_ = 0, sequence_ = 0;
    GCancellable *cancel_ = g_cancellable_new();
};
} // namespace temper

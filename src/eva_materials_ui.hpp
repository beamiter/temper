#pragma once
#include "eva_materials.hpp"
namespace temper::materials {
// The page uses the same question buffer as Ask Eva, but only its explicit
// one-use send action can attach materials to a new turn.
struct Editor {
    using Submit = std::function<bool(const std::string &, Upload &)>;
    virtual ~Editor() = default;
    virtual GtkWidget *widget() const = 0;
    virtual void receive(JsonObject *message) = 0;
    virtual void enable(bool available, bool paused) = 0;
    virtual void reset() = 0;
};
std::shared_ptr<Editor> materials_page(GtkTextBuffer *question, std::shared_ptr<EvaChannel> channel,
                                       Editor::Submit submit, const Packet *draft = nullptr);
} // namespace temper::materials

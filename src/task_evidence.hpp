#pragma once
#include "eva_materials.hpp"
#include "task_diff.hpp"
#include "tasks.hpp"

namespace temper::task_evidence {
// Output belongs to one verification attempt. Store bytes until the attempt
// finishes so a UTF-8 code point split over two pipe reads stays intact.
struct Log {
    std::string bytes, captured;
    bool clipped = false;
    void finish();
};
struct Origin {
    std::string name, run;
    unsigned attempt;
};
materials::Item validation(const Origin &, const Log &, TaskCheck, const std::string &fingerprint);
materials::Item diff(const Origin &, const task_diff::Snapshot &);
bool append(materials::Packet &, materials::Item);
} // namespace temper::task_evidence

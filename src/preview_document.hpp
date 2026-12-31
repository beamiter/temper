#pragma once
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <memory>
#include <string>
#include <string_view>

namespace temper::local::document {
// One-based page numbers. A missing page on reload returns page 1.
// Errors throw std::runtime_error without exposing any document contents.
struct Page {
    std::string label, text;
    unsigned number = 1, pages = 1;
    bool truncated = false;
    std::shared_ptr<GdkPixbuf> image;
    int table_rule_line = 0; // One-based display line, absent for tables without data.
};
// Lowercase extension without the leading dot. The caller pins and bounds input.
std::string decode(std::string_view bytes);
Page records(std::string_view ext, std::string_view bytes, unsigned page);
Page table(std::string_view ext, std::string_view bytes, unsigned page);
Page pdf(std::string_view bytes, unsigned page);
enum class OfficeKind { None, Workbook, Publication };
OfficeKind office_kind(std::string_view ext);
Page office(std::string_view ext, std::string_view bytes, unsigned page);
} // namespace temper::local::document

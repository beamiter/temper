#include "document_office.hpp"
#include <stdexcept>

namespace temper::local::document {
OfficeKind office_kind(std::string_view ext) {
    if (ext == "xlsx" || ext == "xlsm" || ext == "xltx" || ext == "xltm" || ext == "ods")
        return OfficeKind::Workbook;
    if (ext == "docx" || ext == "docm" || ext == "dotx" || ext == "dotm" || ext == "odt" || ext == "pptx" ||
        ext == "pptm" || ext == "potx" || ext == "potm" || ext == "ppsx" || ext == "ppsm" || ext == "odp" ||
        ext == "epub")
        return OfficeKind::Publication;
    return OfficeKind::None;
}
Page office(std::string_view ext, std::string_view bytes, unsigned page) {
    switch (office_kind(ext)) {
    case OfficeKind::Workbook:
        return workbook(ext, unpack(bytes), page);
    case OfficeKind::Publication:
        return publication(ext, unpack(bytes), page);
    default:
        break;
    }
    throw std::runtime_error("Unsupported document format.");
}
} // namespace temper::local::document

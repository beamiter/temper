#include "document_office.hpp"
#include <archive.h>
#include <archive_entry.h>
#include <libxml/SAX2.h>
#include <libxml/parser.h>
#include <locale.h>
#include <stdexcept>

namespace temper::local::document {
namespace {
using namespace std;
constexpr size_t mib = 1024 * 1024, part_limit = 8 * mib;

void require(bool ok) {
    if (!ok)
        throw runtime_error("Invalid or unsupported document package.");
}

// libarchive converts names through LC_CTYPE even for ZIP's UTF-8 names.
// Confine this change to the reader thread and restore its previous locale.
struct Utf8Names {
    locale_t utf8 = newlocale(LC_CTYPE_MASK, "C.UTF-8", nullptr);
    locale_t previous = utf8 ? uselocale(utf8) : nullptr;
    ~Utf8Names() {
        if (previous)
            uselocale(previous);
        if (utf8)
            freelocale(utf8);
    }
};

bool wanted(string_view name) {
    auto dot = name.rfind('.');
    if (dot == name.npos || name.size() - dot > 6)
        return false;
    string ext(name.substr(dot));
    for (char &c : ext)
        c = g_ascii_tolower(c);
    return ext == ".xml" || ext == ".rels" || ext == ".opf" || ext == ".xhtml" || ext == ".html" ||
           ext == ".htm";
}

bool local(string_view name) {
    if (name.size() > 4096 || !g_utf8_validate(name.data(), name.size(), nullptr) ||
        name.find_first_of("\\:\r\n\t") != name.npos)
        return false;
    while (!name.empty()) {
        size_t slash = name.find('/');
        auto part = name.substr(0, slash);
        if (part.empty() || part == "." || part == "..")
            return false;
        if (slash == name.npos)
            return true;
        name.remove_prefix(slash + 1);
    }
    return false;
}

string take(xmlChar *raw) {
    unique_ptr<xmlChar, xmlFreeFunc> value(raw, xmlFree);
    return value ? reinterpret_cast<const char *>(value.get()) : "";
}

// Count before creating DOM nodes. A short XML part can contain millions
// of empty elements. The callbacks belong to this parser, never the process.
bool budget(void *user, int nodes, bool opening = false) {
    auto *ctx = static_cast<xmlParserCtxt *>(user);
    auto &left = *static_cast<int *>(ctx->_private);
    if (ctx->nodeNr + opening > 128 || nodes > left) {
        left = -1;
        xmlStopParser(ctx);
        return false;
    }
    left -= nodes;
    return true;
}

void start(void *user, const xmlChar *name, const xmlChar *prefix, const xmlChar *uri, int spaces,
           const xmlChar **namespaces, int attrs, int defaults, const xmlChar **attributes) {
    if (budget(user, 1 + spaces + attrs, true))
        xmlSAX2StartElementNs(user, name, prefix, uri, spaces, namespaces, attrs, defaults, attributes);
}

void check_xml(string_view raw) {
    require(!raw.empty() && raw.size() <= part_limit && g_utf8_validate(raw.data(), raw.size(), nullptr) &&
            raw.find("<!ENTITY") == raw.npos);
    if (raw.starts_with("\xef\xbb\xbf"))
        raw.remove_prefix(3);
    if (!raw.starts_with("<?xml") || raw.size() < 6 || !g_ascii_isspace(raw[5]))
        return;
    auto declaration = raw.substr(0, raw.find("?>"));
    auto pos = declaration.find("encoding");
    if (pos != declaration.npos) {
        auto first = declaration.find_first_of("'\"", pos);
        require(first != declaration.npos);
        auto last = declaration.find(declaration[first], first + 1);
        auto name = declaration.substr(first + 1, last - first - 1);
        require((name.size() == 5 && !g_ascii_strncasecmp(name.data(), "UTF-8", 5)) ||
                (name.size() == 4 && !g_ascii_strncasecmp(name.data(), "UTF8", 4)));
    }
}
} // namespace

Parts unpack(string_view bytes) {
    if (bytes.empty() || bytes.size() > 64 * mib)
        throw runtime_error("Document package must be nonempty and at most 64 MiB.");
    Utf8Names names;
    unique_ptr<archive, decltype(&archive_read_free)> reader(archive_read_new(), archive_read_free);
    auto *zip = reader.get();
    require(zip && archive_read_support_format_zip_seekable(zip) == ARCHIVE_OK &&
            archive_read_open_memory(zip, bytes.data(), bytes.size()) == ARCHIVE_OK);
    Parts parts;
    size_t total = 0, entries = 0;
    archive_entry *entry = nullptr;
    for (;;) {
        int status = archive_read_next_header(zip, &entry);
        if (status == ARCHIVE_EOF)
            break;
        require(status == ARCHIVE_OK && ++entries <= 50000);
        const char *name = archive_entry_pathname_utf8(entry);
        if (!name)
            name = archive_entry_pathname(entry);
        require(name);
        if (archive_entry_filetype(entry) == AE_IFDIR || !wanted(name)) {
            require(archive_read_data_skip(zip) == ARCHIVE_OK);
            continue;
        }
        require(local(name) && archive_entry_filetype(entry) == AE_IFREG && !archive_entry_hardlink(entry) &&
                !archive_entry_is_encrypted(entry) && archive_entry_size_is_set(entry));
        auto size = archive_entry_size(entry);
        if (size < 0 || size > static_cast<la_int64_t>(part_limit) || total + size > 32 * mib)
            throw runtime_error("Document parts exceed 8 MiB each or 32 MiB combined.");
        total += size;
        require(!parts.contains(name));
        auto &part = parts[name];
        part.resize(size);
        for (size_t pos = 0; pos < part.size();) {
            auto n = archive_read_data(zip, part.data() + pos, part.size() - pos);
            require(n > 0);
            pos += n;
        }
        // Verify the actual end of the member, including a deferred CRC failure.
        char extra;
        require(archive_read_data(zip, &extra, 1) == 0);
    }
    return parts;
}

const std::string &Parts::at(std::string_view path) const {
    auto found = files.find(path);
    if (found == files.end())
        throw runtime_error("A required document part is missing.");
    return found->second;
}

Xml xml(const Parts &parts, string_view path) {
    const auto &raw = parts.at(path);
    check_xml(raw);
    unique_ptr<xmlParserCtxt, decltype(&xmlFreeParserCtxt)> ctx(xmlNewParserCtxt(), xmlFreeParserCtxt);
    require(ctx && ctx->sax);
    int left = 500000;
    ctx->_private = &left;
    auto *sax = ctx->sax;
    sax->startElementNs = start;
    sax->characters = [](void *user, const xmlChar *s, int n) {
        if (budget(user, 1))
            xmlSAX2Characters(user, s, n);
    };
    sax->cdataBlock = [](void *user, const xmlChar *s, int n) {
        if (budget(user, 1))
            xmlSAX2CDataBlock(user, s, n);
    };
    sax->comment = nullptr;
    sax->processingInstruction = nullptr;
    // Accept an EPUB's bare <!DOCTYPE html>, never an external DTD.
    sax->internalSubset = [](void *user, const xmlChar *, const xmlChar *id, const xmlChar *system) {
        auto *ctxt = static_cast<xmlParserCtxt *>(user);
        if (id || system || (ctxt->input && ctxt->input->cur && *ctxt->input->cur == '['))
            xmlStopParser(ctxt);
    };
    sax->externalSubset = nullptr;
    sax->resolveEntity = nullptr;
    int options =
        XML_PARSE_NONET | XML_PARSE_NOERROR | XML_PARSE_NOWARNING | XML_PARSE_COMPACT | XML_PARSE_IGNORE_ENC;
#if LIBXML_VERSION >= 21300
    options |= XML_PARSE_NO_XXE;
#endif
    Xml doc(xmlCtxtReadMemory(ctx.get(), raw.data(), raw.size(), nullptr, "UTF-8", options), xmlFreeDoc);
    require(doc && left >= 0 && ctx->wellFormed && ctx->nsWellFormed && xmlDocGetRootElement(doc.get()));
    return doc;
}

string_view tag(const xmlNode *node) {
    if (!node || node->type != XML_ELEMENT_NODE)
        return {};
    return reinterpret_cast<const char *>(node->name);
}

string attr(const xmlNode *node, string_view local_name) {
    if (node && node->type == XML_ELEMENT_NODE)
        for (auto *a = node->properties; a; a = a->next)
            if (local_name == reinterpret_cast<const char *>(a->name))
                return take(xmlNodeListGetString(node->doc, a->children, 1));
    return {};
}

string content(const xmlNode *node) {
    return node ? take(xmlNodeGetContent(node)) : string{};
}
} // namespace temper::local::document

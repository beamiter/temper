#include "document_office.hpp"
#include <algorithm>
#include <cassert>
#include <stdexcept>

using namespace std;
using namespace temper::local::document;

namespace {
Parts excel(string rows) {
    return {{"xl/worksheets/sheet1.xml", "<worksheet><sheetData>" + rows + "</sheetData></worksheet>"}};
}

Parts ods(string sheets) {
    return {{"content.xml",
             R"(<spreadsheet xmlns:t="urn:table" xmlns:o="urn:office">)" + sheets + "</spreadsheet>"}};
}

void reject(const Parts &parts, string_view ext) {
    try {
        (void)workbook(ext, parts, 99);
        assert(false);
    } catch (const runtime_error &e) {
        assert(string_view(e.what()).find("PRIVATE") == string_view::npos);
    }
}

void excel_values() {
    Parts parts{
        {"xl/workbook.xml", R"(<workbook xmlns:r="urn:rel"><sheets>
          <sheet r:id="first" name="港口"/><sheet r:id="other" name="Night's&#10;run"/>
          </sheets></workbook>)"},
        {"xl/_rels/workbook.xml.rels", R"(<Relationships>
          <Relationship Id="other" Target="worksheets/sheet1.xml"/>
          <Relationship Id="first" Target="worksheets/sheet8.xml"/></Relationships>)"},
        {"xl/sharedStrings.xml", R"(<sst><si><r><t>松</t></r><r><t>岛</t></r></si><si><t/></si></sst>)"},
        {"xl/worksheets/sheet8.xml", R"(<worksheet><sheetData>
          <row><c t="inlineStr"><is><r><t>I</t></r><r><t>D</t></r></is></c>
               <c r="C1"><v>Value</v></c><c r="XFD1" s="3"/></row>
          <row r="999"><c r="A999" t="s"><v>0</v></c><c/><c><f>PRIVATE</f><v>42</v></c>
               <c r="XFD999" t="s"><v>1</v></c></row></sheetData></worksheet>)"},
        {"xl/worksheets/sheet1.xml", R"(<worksheet><row><c r="Q1"><f>PRIVATE</f></c></row></worksheet>)"},
        {"xl/vbaProject.bin", "PRIVATE"}};
    auto p = workbook("xlsx", parts, 1);
    assert(p.label == "XLSX · sheet 1/2 · 1–1 / 1" && p.pages == 3 && !p.truncated);
    assert(p.table_rule_line == 4);
    assert(p.text == "'港口'\n\nID   │  │ Value\n─────┼──┼──────\n松岛 │  │ 42");
    for (auto ext : {"xlsx", "xlsm", "xltx", "xltm"}) {
        auto second = workbook(ext, parts, 3);
        assert(second.number == 3 && second.label.ends_with(" · sheet 2/2 · cols 17–17 / 17 + col 1"));
        assert(second.table_rule_line == 0);
        assert(second.text == "\"Night's\\nrun\"\n\n │");
        assert(workbook(ext, parts, 0).text == p.text && workbook(ext, parts, 4).text == p.text);
    }
    assert(workbook("xltm", parts, 2).label.starts_with("XLTM · "));
    assert(workbook("xlsx", excel(""), 1).text.empty());
    auto stored = excel("<row><c><v>A<![CDATA[B]]><ext>PRIVATE</ext></v></c></row>");
    assert(workbook("xlsx", stored, 1).text == "AB");
}

void excel_pages() {
    string rows;
    for (int i = 0; i <= 201; ++i) {
        string id = i ? to_string(i) : "key";
        rows += "<row><c><v>" + id + "</v></c><c r='Q1'><v>q" + id + "</v></c><c r='AF1'><v>af" + id +
                "</v></c></row>";
    }
    auto parts = excel(rows);
    auto p = workbook("xlsm", parts, 2);
    assert(p.pages == 4 && p.label == "XLSM · sheet 1/1 · 1–200 / 201 · cols 17–32 / 32 + col 1");
    assert(p.table_rule_line == 2);
    assert(p.text.starts_with("key │ qkey") && p.text.ends_with("af200"));
    assert(count(p.text.begin(), p.text.end(), '\n') == 201);
    auto last = workbook("xlsm", parts, 4);
    assert(last.text.find("201 │ q201") != string::npos && last.text.ends_with("af201"));
    assert(last.label.ends_with(" · 201–201 / 201 · cols 17–32 / 32 + col 1"));
    auto end = workbook("xlsx", excel("<row><c r='XFD1'><v>end</v></c></row>"), 1024);
    assert(end.pages == 1024 && end.text.ends_with("end"));

    auto many = excel("<row><c t='s'><v>0</v></c></row>");
    many["xl/sharedStrings.xml"] = "<sst><si><t>" + string(500000, 'a') + "</t></si></sst>";
    auto clipped = workbook("xlsx", many, 1);
    assert(clipped.truncated && clipped.text == string(47, 'a') + "…");
}

void ods_values() {
    auto parts = ods(R"(<t:table t:name="Morning">
      <t:table-row><t:table-cell t:number-columns-repeated="6"><p>Column</p></t:table-cell></t:table-row>
      <t:table-row t:number-rows-repeated="2">
        <t:table-cell o:value="PRIVATE"><p>Pine</p><p>Island</p></t:table-cell>
        <t:table-cell o:value="0" t:formula="PRIVATE"><p> </p></t:table-cell>
        <t:table-cell o:date-value="2026-05-01"/>
        <t:table-cell o:boolean-value="false"/>
        <t:table-cell o:time-value="PT20M"/>
        <t:table-cell o:string-value="船&#10;票"/>
        <t:table-cell t:number-columns-repeated="1000000"/>
      </t:table-row>
      <t:table-row t:number-rows-repeated="1048576"><t:table-cell/></t:table-row>
    </t:table><t:table t:name="Empty"/>)");
    auto p = workbook("ods", parts, 1);
    assert(p.pages == 2 && p.label == "ODS · sheet 1/2 · 1–2 / 2");
    assert(p.text.starts_with("'Morning'\n\nColumn") && p.text.find("PRIVATE") == string::npos);
    assert(p.text.ends_with("Pine Island │ 0      │ 2026-05-01 │ false  │ PT20M  │ 船 ↵ 票"));
    assert(workbook("ods", parts, 2).text == "'Empty'\n\n");

    string name;
    for (int i = 0; i < 128; ++i)
        name += "港";
    auto cut = workbook("ods", ods("<table name='" + name + "extra'/>"), 1);
    assert(cut.truncated && cut.text == "'" + name + "'\n\n");
}

void compact_runs() {
    auto parts = ods(R"(<table>
        <table-row number-rows-repeated="200"><table-cell number-columns-repeated="33" value="deck"/></table-row>
        <table-row number-rows-repeated="2"/>
        <table-row><table-cell number-columns-repeated="31"/><table-cell value="last"/></table-row>
        </table>)");
    auto p = workbook("ods", parts, 5);
    assert(p.label == "ODS · sheet 1/1 · 201–202 / 202 · cols 17–32 / 33 + col 1" && p.pages == 6);
    assert(p.text.starts_with("deck │ deck") && p.text.ends_with("last"));
    assert(count(p.text.begin(), p.text.end(), '\n') == 3);
    auto first = workbook("ods", parts, 3);
    assert(first.text.starts_with("deck │ deck") && first.text.ends_with("deck │ deck\n"));
    auto gaps = workbook("ods", ods(R"(<table>
          <table-row number-rows-repeated="2"/>
          <table-row><table-cell value="A"/><table-cell value="B"/></table-row>
          <table-row number-rows-repeated="2"/>
          <table-row><table-cell value="Z"/></table-row></table>)"),
                         1);
    assert(gaps.text == "\n──┼──\n\nA │ B\n\n\nZ │");
    auto gap = workbook("ods", ods(R"(<table>
        <table-row><table-cell value="heading"/></table-row>
        <table-row number-rows-repeated="1048576"/>
        <table-row><table-cell value="end"/></table-row></table>)"),
                        5243);
    assert(gap.pages == 5243 && gap.text.ends_with("end") &&
           count(gap.text.begin(), gap.text.end(), '\n') == 178);
    auto repeated = workbook("ods",
                             ods("<table><table-row number-rows-repeated='201'>"
                                 "<table-cell number-columns-repeated='32'><p>" +
                                 string(500000, 'a') + "</p></table-cell></table-row></table>"),
                             2);
    assert(repeated.truncated && repeated.text.size() <= 176 * 1024);
    assert(count(repeated.text.begin(), repeated.text.end(), '\n') == 201);
}

void invalid() {
    reject({}, "xlsx");
    reject(ods(""), "ods");
    reject(excel(""), "xls");
    for (auto ref : {"XFE1", "A", "A1x", "1", "A-1", "a1", "AAAA1"})
        reject(excel("<row><c r='" + string(ref) + "'/></row>"), "xlsx");
    reject(excel("<row><c r='XFD1'/><c/></row>"), "xlsx");
    for (auto idx : {"0", "-1", "3oops", "PRIVATE", "999999999999999999999"})
        reject(excel("<row><c t='s'><v>" + string(idx) + "</v></c></row>"), "xlsx");
    auto bad = excel("<row><c><v>valid</v></c></row>");
    bad["xl/worksheets/sheet2.xml"] = "<worksheet><row><c r='PRIVATE'/></row></worksheet>";
    reject(bad, "xlsm");
    for (auto repeat : {"", "0", "-1", "1048577", "PRIVATE"})
        reject(ods("<table><table-row t:number-rows-repeated='" + string(repeat) + "'/></table>"), "ods");
    for (auto repeat : {"0", "bad", "160001", "99999999999999"})
        reject(ods("<table><table-row><table-cell t:number-columns-repeated='" + string(repeat) +
                   "' value='PRIVATE'/></table-row></table>"),
               "ods");
    reject(ods("<table><table-row number-rows-repeated='1048576'>"
               "<table-cell number-columns-repeated='17' value='PRIVATE'/></table-row></table>"),
           "ods");
}
} // namespace

int main() {
    excel_values();
    excel_pages();
    ods_values();
    compact_runs();
    invalid();
}

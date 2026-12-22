#include "cueframe/deck/deck_loader.hpp"
#include "cueframe/import/pdf_vision_analyzer.hpp"
#include "cueframe/import/slide_importer.hpp"
#include "test_harness.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#ifndef CUEFRAME_SOURCE_DIR
#define CUEFRAME_SOURCE_DIR "."
#endif

namespace {

void append_le16(std::vector<std::uint8_t>& out, std::uint16_t v) {
  out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
}

void append_le32(std::vector<std::uint8_t>& out, std::uint32_t v) {
  out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((v >> 24U) & 0xFFU));
}

// Builds a minimal valid Stored-method ZIP archive in memory (standard OOXML .pptx layout).
std::vector<std::uint8_t> build_test_zip(
    const std::vector<std::pair<std::string, std::string>>& entries) {
  std::vector<std::uint8_t> zip;
  struct CdRec {
    std::string name;
    std::uint32_t size;
    std::uint32_t offset;
  };
  std::vector<CdRec> cds;

  for (const auto& [name, data] : entries) {
    const auto off = static_cast<std::uint32_t>(zip.size());
    const auto sz = static_cast<std::uint32_t>(data.size());
    append_le32(zip, 0x04034b50U);
    append_le16(zip, 20U);
    append_le16(zip, 0U);
    append_le16(zip, 0U); // Stored
    append_le16(zip, 0U);
    append_le16(zip, 0U);
    append_le32(zip, 0U);
    append_le32(zip, sz);
    append_le32(zip, sz);
    append_le16(zip, static_cast<std::uint16_t>(name.size()));
    append_le16(zip, 0U);
    zip.insert(zip.end(), name.begin(), name.end());
    zip.insert(zip.end(), data.begin(), data.end());
    cds.push_back(CdRec{.name = name, .size = sz, .offset = off});
  }

  const auto cd_start = static_cast<std::uint32_t>(zip.size());
  for (const auto& r : cds) {
    append_le32(zip, 0x02014b50U);
    append_le16(zip, 20U);
    append_le16(zip, 20U);
    append_le16(zip, 0U);
    append_le16(zip, 0U);
    append_le16(zip, 0U);
    append_le16(zip, 0U);
    append_le32(zip, 0U);
    append_le32(zip, r.size);
    append_le32(zip, r.size);
    append_le16(zip, static_cast<std::uint16_t>(r.name.size()));
    append_le16(zip, 0U);
    append_le16(zip, 0U);
    append_le16(zip, 0U);
    append_le16(zip, 0U);
    append_le32(zip, 0U);
    append_le32(zip, r.offset);
    zip.insert(zip.end(), r.name.begin(), r.name.end());
  }
  const auto cd_size = static_cast<std::uint32_t>(zip.size()) - cd_start;

  append_le32(zip, 0x06054b50U);
  append_le16(zip, 0U);
  append_le16(zip, 0U);
  append_le16(zip, static_cast<std::uint16_t>(cds.size()));
  append_le16(zip, static_cast<std::uint16_t>(cds.size()));
  append_le32(zip, cd_size);
  append_le32(zip, cd_start);
  append_le16(zip, 0U);
  return zip;
}

} // namespace

CUEFRAME_TEST(importer_sanitizes_filenames_and_builds_csv_and_code_elements) {
  CF_REQUIRE_EQ(cueframe::import::sanitize_import_filename("../../etc/passwd"),
                std::string("passwd"));
  CF_REQUIRE_EQ(cueframe::import::sanitize_import_filename("My Talk 01.pptx"),
                std::string("My_Talk_01.pptx"));

  const std::string csv = "gpus,ideal_tflops,measured\n1,1.4,1.4\n16,22.4,20.8\n64,89.6,46.8\n";
  const auto csv_res =
      cueframe::import::build_csv_chart_element_json(csv, "imports/bench.csv", "bench");
  CF_REQUIRE(csv_res.ok);
  CF_REQUIRE(csv_res.element_json.find("\"chart_kind\":\"line_scaling\"") != std::string::npos);
  CF_REQUIRE(csv_res.element_json.find("\"ideal_column\":\"ideal_tflops\"") != std::string::npos);
  CF_REQUIRE(csv_res.element_json.find("\"action\":\"trace_segment\"") != std::string::npos);
  CF_REQUIRE(csv_res.element_json.find("\"action\":\"callout_delta\"") != std::string::npos);

  const std::string cpp = "void gemm_kernel() {\n  __syncthreads();\n}\n";
  const auto code_res = cueframe::import::build_code_element_json(cpp, ".cu", "gemm");
  CF_REQUIRE(code_res.ok);
  CF_REQUIRE(code_res.element_json.find("\"lang\":\"cuda\"") != std::string::npos);
  CF_REQUIRE(code_res.element_json.find("__syncthreads") != std::string::npos);
}

CUEFRAME_TEST(importer_extracts_pptx_slides_and_embedded_ooxml_charts_into_live_csv) {
  const std::string slide1_xml = R"(
    <p:sld><p:cSld><p:spTree>
      <p:sp><p:nvSpPr><p:nvPr><p:ph type="title"/></p:nvPr></p:nvSpPr>
        <p:txBody><a:p><a:r><a:t>MPI Scaling Study</a:t></a:r></a:p></p:txBody></p:sp>
      <p:sp><p:txBody><a:p><a:r><a:rPr><a:latin typeface="JetBrains Mono"/></a:rPr>
        <a:t>MPI_Allreduce(buf, out, n, MPI_FLOAT, MPI_SUM, comm);</a:t></a:r></a:p></p:txBody></p:sp>
    </p:spTree></p:cSld></p:sld>
  )";
  const std::string slide1_rels = R"(
    <Relationships>
      <Relationship Id="rId2" Target="../charts/chart1.xml"/>
    </Relationships>
  )";
  const std::string chart1_xml = R"(
    <c:chartSpace><c:chart><c:plotArea><c:lineChart>
      <c:ser>
        <c:tx><c:strRef><c:strCache><c:pt idx="0"><c:v>Blocking Ring</c:v></c:pt></c:strCache></c:strRef></c:tx>
        <c:cat><c:strRef><c:strCache>
          <c:pt idx="0"><c:v>1</c:v></c:pt>
          <c:pt idx="1"><c:v>16</c:v></c:pt>
          <c:pt idx="2"><c:v>64</c:v></c:pt>
        </c:strCache></c:strRef></c:cat>
        <c:val><c:numRef><c:numCache>
          <c:pt idx="0"><c:v>1.4</c:v></c:pt>
          <c:pt idx="1"><c:v>20.8</c:v></c:pt>
          <c:pt idx="2"><c:v>46.8</c:v></c:pt>
        </c:numCache></c:numRef></c:val>
      </c:ser>
    </c:lineChart></c:plotArea></c:chart></c:chartSpace>
  )";

  const auto zip_bytes = build_test_zip({
      {"ppt/slides/slide1.xml", slide1_xml},
      {"ppt/slides/_rels/slide1.xml.rels", slide1_rels},
      {"ppt/charts/chart1.xml", chart1_xml},
  });

  const std::filesystem::path tmp_root =
      std::filesystem::temp_directory_path() / "cueframe_pptx_test";
  const std::filesystem::path imports_dir = tmp_root / "imports";
  std::filesystem::create_directories(imports_dir);

  const auto res = cueframe::import::import_pptx_bytes(zip_bytes, imports_dir, "imports", "talk");
  CF_REQUIRE(res.ok);
  CF_REQUIRE_EQ(res.extracted_slides, 1U);
  CF_REQUIRE_EQ(res.extracted_charts, 1U);

  // Wrap extracted slides into a Deck JSON and validate with strict C++20 simdjson DeckLoader!
  const std::string full_deck =
      "{\"schema_version\":\"1.0\",\"id\":\"pptx-test\",\"title\":\"PPTX Test\","
      "\"theme\":\"studio-dark\",\"language\":\"en\",\"slides\":" +
      res.slides_json + "}";
  const auto loaded = cueframe::deck::load_deck_from_string(full_deck, tmp_root, true);
  CF_REQUIRE(loaded.ok());
  CF_REQUIRE_EQ(loaded.deck->slides.size(), 1U);
  CF_REQUIRE_EQ(loaded.deck->slides[0].elements.size(), 2U); // Code + extracted dynamic CSV chart!
  CF_REQUIRE(loaded.deck->slides[0].elements[1].chart_kind == cueframe::deck::ChartKind::kLineScaling);

  std::error_code ec;
  std::filesystem::remove_all(tmp_root, ec);
}

CUEFRAME_TEST(importer_extracts_pptx_charts_with_absolute_opc_paths) {
  const std::string slide1_xml = R"(
    <p:sld><p:cSld><p:spTree>
      <p:graphicFrame>
        <p:xfrm><a:off x="723900" y="2190750"/><a:ext cx="6724650" cy="2752725"/></p:xfrm>
        <a:graphic><a:graphicData uri="http://schemas.openxmlformats.org/drawingml/2006/chart">
          <c:chart r:id="R0a93aeca5d084662"/>
        </a:graphicData></a:graphic>
      </p:graphicFrame>
    </p:spTree></p:cSld></p:sld>
  )";
  const std::string slide1_rels = R"(
    <Relationships>
      <Relationship Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/chart" Target="/ppt/slides/charts/chart1.xml" Id="R0a93aeca5d084662" />
    </Relationships>
  )";
  const std::string chart1_xml = R"(
    <c:chartSpace><c:chart><c:plotArea><c:barChart>
      <c:ser>
        <c:tx><c:strRef><c:strCache><c:pt idx="0"><c:v>Throughput</c:v></c:pt></c:strCache></c:strRef></c:tx>
        <c:cat><c:numRef><c:numCache>
          <c:pt idx="0"><c:v>1</c:v></c:pt>
          <c:pt idx="1"><c:v>4</c:v></c:pt>
          <c:pt idx="2"><c:v>8</c:v></c:pt>
        </c:numCache></c:numRef></c:cat>
        <c:val><c:numRef><c:numCache>
          <c:pt idx="0"><c:v>265.6</c:v></c:pt>
          <c:pt idx="1"><c:v>1097.5</c:v></c:pt>
          <c:pt idx="2"><c:v>2000.0</c:v></c:pt>
        </c:numCache></c:numRef></c:val>
      </c:ser>
    </c:barChart></c:plotArea></c:chart></c:chartSpace>
  )";

  const auto zip_bytes = build_test_zip({
      {"ppt/slides/slide1.xml", slide1_xml},
      {"ppt/slides/_rels/slide1.xml.rels", slide1_rels},
      {"ppt/slides/charts/chart1.xml", chart1_xml},
  });

  const std::filesystem::path tmp_root =
      std::filesystem::temp_directory_path() / "cueframe_pptx_abs_chart_test";
  const std::filesystem::path imports_dir = tmp_root / "imports";
  std::filesystem::create_directories(imports_dir);

  const auto charts =
      cueframe::import::extract_pptx_slide_charts(zip_bytes, imports_dir, "imports", "mosaico");
  CF_REQUIRE_EQ(charts.size(), 1U);
  CF_REQUIRE_EQ(charts[0].slide_number, 1);
  CF_REQUIRE_EQ(charts[0].points_count, 3U);
  CF_REQUIRE(charts[0].inline_chart_json.find("\"kind\":\"bar_col\"") != std::string::npos);

  const auto res = cueframe::import::import_pptx_bytes(zip_bytes, imports_dir, "imports", "mosaico");
  CF_REQUIRE(res.ok);
  CF_REQUIRE_EQ(res.extracted_charts, 1U);

  std::error_code ec;
  std::filesystem::remove_all(tmp_root, ec);
}

#ifdef __APPLE__
CUEFRAME_TEST(pdf_vision_analyzer_detects_regions_and_ocr_on_real_canva_pdf) {
  const std::filesystem::path pdf_path =
      std::filesystem::path(CUEFRAME_SOURCE_DIR) / "examples" / "slides" / "canva_system_arch.pdf";
  CF_REQUIRE_EQ(cueframe::import::get_pdf_page_count(pdf_path), 1);

  const auto vis = cueframe::import::analyze_pdf_page_vision(pdf_path, 1);
  CF_REQUIRE(vis.ok);
  CF_REQUIRE_EQ(vis.page_count, 1);
  CF_REQUIRE(!vis.regions.empty());
}
#endif

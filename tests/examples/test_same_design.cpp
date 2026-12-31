// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org
//
// One design written twice: with imports, defs, params, loops, scripts
// and mates, and as the boxes it comes to. Both must have the same volume
// and bounds, and the compiled text must draw the same again.

#include "example_metrics.hpp"

#include <cadml/compile/bundler.hpp>
#include <cadml/engine/flat_analysis.hpp>
#include <cadml/engine/flat_evaluator.hpp>

#include <gtest/gtest.h>

#include <array>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace {

using cadml::compile::InMemoryFile;

struct Box { double x, y, z, w, d, h; };

struct Design {
    const char* name;
    std::vector<InMemoryFile> files;                           // entry: main.cadml
    std::vector<std::pair<std::string, std::string>> params;   // given to the tool
    std::vector<Box> boxes;
};

const std::vector<Design>& designs() {
    static const std::vector<Design> all = {
    { "a value reaches a loop bound and a derived param of an import",
      { { "leaf.cadml",
          "version 0.4\n"
          "units mm\n"
          "param n = 2\n"
          "param w = 10\n"
          "param pitch = {w * 2}\n"
          "<part name=\"leaf\">\n"
          "  <for var=\"i\" from=\"0\" to=\"{n - 1}\" steps=\"{n}\">\n"
          "    <group transform=\"translate({i * pitch}, 0, 0)\"><extrude height=\"1\"><rect width=\"{w}\" height=\"{w}\"/></extrude></group>\n"
          "  </for>\n"
          "</part>\n" },
        { "main.cadml",
          "version 0.4\n"
          "units mm\n"
          "import \"leaf.cadml\"\n"
          "<part name=\"top\"><leaf n=\"3\" w=\"4\"/></part>\n" } },
      {  },
      { { 0, 0, 0, 4, 4, 1 }, { 8, 0, 0, 4, 4, 1 }, { 16, 0, 0, 4, 4, 1 } } },
    { "a value reaches a helper def of the imported file",
      { { "lib.cadml",
          "version 0.4\n"
          "units mm\n"
          "param w = 10\n"
          "param n = 2\n"
          "<def name=\"row\">\n"
          "  <for var=\"i\" from=\"0\" to=\"{n - 1}\" steps=\"{n}\">\n"
          "    <group transform=\"translate({i * w * 2}, 0, 0)\"><extrude height=\"1\"><rect width=\"{w}\" height=\"{w}\"/></extrude></group>\n"
          "  </for>\n"
          "</def>\n"
          "<part name=\"lib\"><row/><group transform=\"translate(0, {w * 2}, 0)\"><row/></group></part>\n" },
        { "main.cadml",
          "version 0.4\n"
          "units mm\n"
          "import \"lib.cadml\"\n"
          "<part name=\"top\"><lib w=\"3\" n=\"4\"/></part>\n" } },
      {  },
      { { 0, 0, 0, 3, 3, 1 }, { 6, 0, 0, 3, 3, 1 }, { 12, 0, 0, 3, 3, 1 }, { 18, 0, 0, 3, 3, 1 }, { 0, 6, 0, 3, 3, 1 }, { 6, 6, 0, 3, 3, 1 }, { 12, 6, 0, 3, 3, 1 }, { 18, 6, 0, 3, 3, 1 } } },
    { "a def's own param hides the file's",
      { { "main.cadml",
          "version 0.4\n"
          "units mm\n"
          "param len = 30\n"
          "<def name=\"bar\"><param name=\"len\" value=\"5\"/><extrude height=\"1\"><rect width=\"{len}\" height=\"2\"/></extrude></def>\n"
          "<part name=\"top\">\n"
          "  <bar/>\n"
          "  <group transform=\"translate(0, 10, 0)\"><bar len=\"7\"/></group>\n"
          "  <group transform=\"translate(0, 20, 0)\"><extrude height=\"1\"><rect width=\"{len}\" height=\"2\"/></extrude></group>\n"
          "</part>\n" } },
      {  },
      { { 0, 0, 0, 5, 2, 1 }, { 0, 10, 0, 7, 2, 1 }, { 0, 20, 0, 30, 2, 1 } } },
    { "a part in other units is scaled",
      { { "leaf.cadml",
          "version 0.4\n"
          "units cm\n"
          "param w = 2\n"
          "<part name=\"leaf\"><extrude height=\"1\"><rect width=\"{w}\" height=\"1\"/></extrude></part>\n" },
        { "main.cadml",
          "version 0.4\n"
          "units mm\n"
          "import \"leaf.cadml\"\n"
          "<part name=\"top\"><leaf/><group transform=\"translate(0, 30, 0)\"><leaf w=\"3\"/></group></part>\n" } },
      {  },
      { { 0, 0, 0, 20, 10, 10 }, { 0, 30, 0, 30, 10, 10 } } },
    { "a count from a script follows the value passed",
      { { "row.cadml",
          "version 0.4\n"
          "units mm\n"
          "param k = 3\n"
          "param n = {cnt(k)}\n"
          "<script lang=\"lua\">function cnt(k) return k + 1 end</script>\n"
          "<part name=\"row\">\n"
          "  <for var=\"i\" from=\"0\" to=\"{n - 1}\" steps=\"{n}\">\n"
          "    <group transform=\"translate({i * 2}, 0, 0)\"><extrude height=\"1\"><rect width=\"1\" height=\"1\"/></extrude></group>\n"
          "  </for>\n"
          "</part>\n" },
        { "main.cadml",
          "version 0.4\n"
          "units mm\n"
          "import \"row.cadml\"\n"
          "<part name=\"top\"><row k=\"1\"/><group transform=\"translate(0, 5, 0)\"><row/></group></part>\n" } },
      {  },
      { { 0, 0, 0, 1, 1, 1 }, { 2, 0, 0, 1, 1, 1 }, { 0, 5, 0, 1, 1, 1 }, { 2, 5, 0, 1, 1, 1 }, { 4, 5, 0, 1, 1, 1 }, { 6, 5, 0, 1, 1, 1 } } },
    { "instances in a loop of an assembly mate",
      { { "plate.cadml",
          "version 0.4\n"
          "units mm\n"
          "<part name=\"plate\">\n"
          "  <port name=\"h0\" position=\"0 0 2\" normal=\"+z\"/>\n"
          "  <port name=\"h1\" position=\"10 0 2\" normal=\"+z\"/>\n"
          "  <port name=\"h2\" position=\"20 0 2\" normal=\"+z\"/>\n"
          "  <extrude height=\"2\"><rect width=\"30\" height=\"6\"/></extrude>\n"
          "</part>\n" },
        { "peg.cadml",
          "version 0.4\n"
          "units mm\n"
          "param len = 4\n"
          "<part name=\"peg\">\n"
          "  <port name=\"base\" position=\"0 0 0\" normal=\"-z\"/>\n"
          "  <extrude height=\"{len}\"><rect width=\"2\" height=\"2\"/></extrude>\n"
          "</part>\n" },
        { "main.cadml",
          "version 0.4\n"
          "units mm\n"
          "import \"plate.cadml\"\n"
          "import \"peg.cadml\"\n"
          "<assembly name=\"top\">\n"
          "  <plate>\n"
          "    <for var=\"i\" values=\"0 1 2\"><peg at=\"h{i}\" port=\"base\" len=\"{i + 1}\"/></for>\n"
          "  </plate>\n"
          "</assembly>\n" } },
      {  },
      { { 0, 0, 0, 30, 6, 2 }, { 0, 0, 2, 2, 2, 1 }, { 10, 0, 2, 2, 2, 2 }, { 20, 0, 2, 2, 2, 3 } } },
    { "a value given to the tool reaches a pattern in a def",
      { { "main.cadml",
          "version 0.4\n"
          "units mm\n"
          "param n = 2\n"
          "param gap = 5\n"
          "<def name=\"cell\"><param name=\"s\" value=\"1\"/><extrude height=\"1\"><rect width=\"{s}\" height=\"{s}\"/></extrude></def>\n"
          "<def name=\"line\"><param name=\"c\" value=\"1\"/>\n"
          "  <pattern type=\"linear\" count=\"{c}\" axis=\"x\" spacing=\"{gap}\"><cell s=\"2\"/></pattern>\n"
          "</def>\n"
          "<part name=\"top\"><line c=\"{n}\"/></part>\n" } },
      { { "n", "4" }, { "gap", "3" } },
      { { 0, 0, 0, 2, 2, 1 }, { 3, 0, 0, 2, 2, 1 }, { 6, 0, 0, 2, 2, 1 }, { 9, 0, 0, 2, 2, 1 } } },
    };
    return all;
}

std::string as_boxes(const std::vector<Box>& boxes) {
    std::string text = "version 0.4\nunits mm\n<part name=\"top\">\n";
    for (const auto& b : boxes) {
        char line[256];
        std::snprintf(line, sizeof line,
            "<group transform=\"translate(%g, %g, %g)\"><extrude height=\"%g\">"
            "<rect width=\"%g\" height=\"%g\"/></extrude></group>\n",
            b.x, b.y, b.z, b.h, b.w, b.d);
        text += line;
    }
    return text + "</part>\n";
}

struct Measured {
    double volume = 0;
    std::array<double, 3> low{}, high{};
};

Measured measure(const cadml::Document& doc) {
    const auto evaluated = cadml::engine::evaluate_flat(doc);
    EXPECT_TRUE(evaluated.ok());
    EXPECT_EQ(evaluated.parts.size(), 1u);
    Measured m;
    if (evaluated.parts.empty()) return m;
    const auto& mesh = evaluated.parts[0].mesh;
    m.volume = cadml::engine::flat_mass_properties(mesh, 0.0, 1.0).volume_mm3;
    const auto bounds = cadml::engine::flat_bounds(mesh);
    m.low = bounds.aabb_min;
    m.high = bounds.aabb_max;
    return m;
}

void expect_same(const Measured& got, const Measured& want, const char* what) {
    using cadml::examples::within_tol;
    EXPECT_TRUE(within_tol(got.volume, want.volume))
        << what << ": volume " << got.volume << ", want " << want.volume;
    for (int i = 0; i < 3; ++i) {
        EXPECT_TRUE(within_tol(got.low[i], want.low[i]) &&
                    within_tol(got.high[i], want.high[i]))
            << what << ": axis " << i << " runs " << got.low[i] << " to "
            << got.high[i] << ", want " << want.low[i] << " to " << want.high[i];
    }
}

}  // namespace

TEST(SameDesign, WrittenWithEveryFeatureAndAsPlainBoxes) {
    for (const auto& design : designs()) {
        SCOPED_TRACE(design.name);
        cadml::compile::CompileOptions opts;
        opts.params = design.params;
        const auto fancy =
            cadml::compile::compile_in_memory(design.files, "main.cadml", opts);
        ASSERT_TRUE(fancy.ok()) << fancy.errors[0].message;
        EXPECT_TRUE(fancy.warnings.empty())
            << fancy.warnings[0].message;
        const auto plain = cadml::compile::compile_string(as_boxes(design.boxes));
        ASSERT_TRUE(plain.ok()) << plain.errors[0].message;

        const auto want = measure(plain.document);
        expect_same(measure(fancy.document), want, "as written");

        // Compiled text is input too: it draws the same and compiles to
        // itself.
        const auto again = cadml::compile::compile_string(fancy.flat_text);
        ASSERT_TRUE(again.ok()) << again.errors[0].message;
        expect_same(measure(again.document), want, "compiled twice");
        EXPECT_EQ(again.flat_text, fancy.flat_text);
    }
}

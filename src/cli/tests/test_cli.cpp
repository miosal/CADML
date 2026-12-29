// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

// Runs the built tools the way a user does and reads what they print.

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

#ifndef _WIN32
#include <sys/wait.h>
#endif

namespace fs = std::filesystem;

namespace {

const char* const kTools[] = {
    "cadmlc", "cadmlstl", "cadml3mf", "cadmlcheck", "cadmlbuild", "cadmlmass",
    "cadmlbounds", "cadmltopo", "cadmldiff", "cadmlmeasure", "cadmlholes",
    "cadmlwalls", "cadmlsection",
};

class Cli : public ::testing::Test {
protected:
    fs::path dir;

    void SetUp() override {
        // One for each build, so that two of them can run at once.
        dir = fs::temp_directory_path() /
              ("cadml_cli_" +
               std::to_string(std::hash<std::string>{}(CADML_TOOL_DIR)) + "_" +
               ::testing::UnitTest::GetInstance()->current_test_info()->name());
        fs::remove_all(dir);
        fs::create_directories(dir);
    }
    void TearDown() override {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }

    std::string file(const std::string& name, const std::string& text) {
        std::ofstream(dir / name, std::ios::binary) << text;
        return "\"" + (dir / name).generic_string() + "\"";
    }

    struct Result {
        int code;
        std::string out;
        bool has(const std::string& s) const {
            return out.find(s) != std::string::npos;
        }
    };

    Result run(const std::string& tool, const std::string& args) {
        const auto log = dir / "output.txt";
        std::string cmd = std::string("\"") + CADML_TOOL_DIR + "/" + tool +
                          "\" " + args + " > \"" + log.generic_string() +
                          "\" 2>&1";
#ifdef _WIN32
        cmd = "\"" + cmd + "\"";
        const int code = std::system(cmd.c_str());
#else
        const int status = std::system(cmd.c_str());
        const int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
        std::ostringstream text;
        text << std::ifstream(log).rdbuf();
        return { code, text.str() };
    }

    // What each tool needs besides the input file to do its job.
    static std::string extra(const std::string& tool, const fs::path& dir) {
        const std::string out = "\"" + (dir / "out.bin").generic_string() + "\"";
        if (tool == "cadmlstl" || tool == "cadml3mf") return " -o " + out;
        if (tool == "cadmlmeasure") return " --bbox 1";
        if (tool == "cadmlsection") return " --plane xy --at 1";
        return "";
    }

    std::string plate() {
        return file("plate.cadml",
            "version 0.3\n"
            "param w = 10 (min=1, max=50)\n"
            "<part name=\"plate\"><extrude height=\"2\">"
            "<rect x=\"0\" y=\"0\" width=\"{w}\" height=\"10\"/></extrude></part>\n");
    }
};

}  // namespace

TEST_F(Cli, ExitCodesAreTheSameInEveryTool) {
    const auto good = plate();
    const auto bad = file("bad.cadml",
        "version 0.4\n<part name=\"p\"><extrude height=\"2\">"
        "<rect x=\"0\" y=\"0\" width=\"{nope}\" height=\"10\"/></extrude></part>\n");
    const auto missing = "\"" + (dir / "nowhere.cadml").generic_string() + "\"";
    for (const std::string tool : kTools) {
        const auto x = extra(tool, dir);
        const bool two = tool == "cadmldiff";
        EXPECT_EQ(run(tool, good + (two ? " " + good : "") + x).code, 0) << tool;
        EXPECT_EQ(run(tool, bad + (two ? " " + bad : "") + x).code, 1) << tool;
        EXPECT_EQ(run(tool, missing + (two ? " " + good : "") + x).code, 2) << tool;
        EXPECT_EQ(run(tool, good + " --no-such-option").code, 2) << tool;
        EXPECT_EQ(run(tool, "").code, 2) << tool;
        const auto help = run(tool, "--help");
        EXPECT_EQ(help.code, 0) << tool;
        EXPECT_TRUE(help.has("--param NAME=VALUE")) << tool;
        EXPECT_TRUE(help.has("Exit: 0 fine, 1 the design has errors")) << tool;
    }
}

TEST_F(Cli, DiagnosticsNameTheFileLineAndColumnEvenInAnImport) {
    file("inner.cadml",
        "version 0.4\n"
        "<part name=\"inner\">\n"
        "  <extrude height=\"2\"><rect x=\"0\" y=\"0\" width=\"{nope}\" height=\"1\"/></extrude>\n"
        "</part>\n");
    const auto outer = file("outer.cadml",
        "version 0.4\nimport \"inner.cadml\"\n"
        "<part name=\"outer\"><inner/></part>\n");
    const std::string where = (dir / "inner.cadml").generic_string() + ":3:";
    for (const std::string tool : kTools) {
        const auto r = run(tool, outer + (tool == "cadmldiff" ? " " + outer : "") +
                                     extra(tool, dir));
        EXPECT_EQ(r.code, 1) << tool;
        EXPECT_TRUE(r.has(where)) << tool << "\n" << r.out;
        EXPECT_TRUE(r.has(": error[")) << tool << "\n" << r.out;
    }
}

TEST_F(Cli, ParamSetsAFrontmatterParamInEveryTool) {
    const auto good = plate();
    EXPECT_TRUE(run("cadmlmass", good).has("volume         200.00 mm^3"));
    EXPECT_TRUE(run("cadmlmass", good + " --param w=20")
                    .has("volume         400.00 mm^3"));
    for (const std::string tool : kTools) {
        const auto args = good + (tool == "cadmldiff" ? " " + good : "") +
                          extra(tool, dir);
        // cadmldiff sets the param in the second file only, so they differ.
        EXPECT_EQ(run(tool, args + " --param w=20").code,
                  tool == "cadmldiff" ? 1 : 0) << tool;
        const auto unknown = run(tool, args + " --param width=20");
        EXPECT_EQ(unknown.code, 1) << tool;
        EXPECT_TRUE(unknown.has("`width` is not a param")) << tool;
        const auto range = run(tool, args + " --param w=99");
        EXPECT_EQ(range.code, 1) << tool;
        EXPECT_TRUE(range.has("plate.cadml:2:")) << tool << "\n" << range.out;
        EXPECT_EQ(run(tool, args + " --param w").code, 2) << tool;
        EXPECT_EQ(run(tool, args + " --param w=").code, 2) << tool;
        EXPECT_EQ(run(tool, args + " --param").code, 2) << tool;
    }
}

TEST_F(Cli, DiffWithAParamShowsWhatItChanges) {
    const auto good = plate();
    EXPECT_EQ(run("cadmldiff", good + " " + good).code, 0);
    const auto r = run("cadmldiff", good + " " + good + " --param w=20");
    EXPECT_EQ(r.code, 1);
    EXPECT_TRUE(r.has("CHANGED")) << r.out;
    EXPECT_TRUE(r.has("200.00")) << r.out;
    EXPECT_TRUE(r.has("400.00")) << r.out;
}

TEST_F(Cli, DiffSeesAPartOfTheSameVolumeThatIsNotTheSame) {
    auto block = [&](const std::string& name, const std::string& units,
                     const std::string& w, const std::string& h) {
        return file(name, "version 0.4\nunits " + units + "\n"
            "<part name=\"p\"><extrude height=\"" + (units == "m" ? "0.01" : "10") +
            "\"><rect width=\"" + w + "\" height=\"" + h + "\"/></extrude></part>\n");
    };
    const auto a = block("a.cadml", "mm", "40", "30");
    const auto turned = run("cadmldiff", a + " " + block("b.cadml", "mm", "30", "40"));
    EXPECT_EQ(turned.code, 1);
    EXPECT_TRUE(turned.has("CHANGED")) << turned.out;
    EXPECT_TRUE(turned.has("6000.00")) << turned.out;

    // Half a percent more volume is a change.
    EXPECT_EQ(run("cadmldiff", a + " " + block("c.cadml", "mm", "40.2", "30")).code, 1);

    // The same part written in metres is the same part.
    const auto metres = run("cadmldiff", a + " " + block("d.cadml", "m", "0.04", "0.03"));
    EXPECT_EQ(metres.code, 0) << metres.out;
}

TEST_F(Cli, DiffPrintsNamesOnOneLine) {
    const auto f = file("old.cadml",
        "version 0.3\n<part name=\"a&#10;error: fake\"><extrude height=\"1\">"
        "<rect width=\"1\" height=\"1\"/></extrude></part>\n");
    const auto r = run("cadmldiff", f + " " + f);
    EXPECT_FALSE(r.has("\nerror: fake")) << r.out;
    EXPECT_TRUE(r.has("a\\nerror: fake")) << r.out;
}

TEST_F(Cli, CheckFindsAClashInsideAnAssemblyAndSaysWhere) {
    file("block.cadml",
        "version 0.3\nparam x = 0\n<part name=\"block\">"
        "<extrude height=\"5\"><rect x=\"{x}\" y=\"0\" width=\"5\" height=\"5\"/></extrude>"
        "</part>\n");
    file("peg.cadml",
        "version 0.3\n<part name=\"peg\">"
        "<extrude height=\"5\"><rect x=\"3\" y=\"0\" width=\"5\" height=\"5\"/></extrude>"
        "</part>\n");
    const auto rig = file("rig.cadml",
        "version 0.3\nimport \"block.cadml\"\nimport \"peg.cadml\"\n"
        "<assembly name=\"rig\"><block id=\"b\"/><peg id=\"p\"/></assembly>\n");
    const auto r = run("cadmlcheck", rig);
    EXPECT_EQ(r.code, 1);
    EXPECT_TRUE(r.has("error[interference]: `b` overlaps `p` by 50 mm^3,"
                      " within x 3 to 5, y 0 to 5, z 0 to 5")) << r.out;
    EXPECT_TRUE(r.has("1 interference report(s)")) << r.out;
    // cadmlbuild runs the same check and writes nothing.
    EXPECT_EQ(run("cadmlbuild", rig).code, 1);
}

TEST_F(Cli, CheckReportsLoosePiecesAndTightGaps) {
    const auto two = file("two.cadml",
        "version 0.3\nparam gap = 0.05\n"
        "<part name=\"pair\"><union>"
        "<extrude height=\"5\"><rect x=\"0\" y=\"0\" width=\"5\" height=\"5\"/></extrude>"
        "<extrude height=\"5\"><rect x=\"9\" y=\"0\" width=\"5\" height=\"5\"/></extrude>"
        "</union></part>\n"
        "<part name=\"near\"><extrude height=\"5\">"
        "<rect x=\"{-5 - gap}\" y=\"0\" width=\"5\" height=\"5\"/></extrude></part>\n");
    auto r = run("cadmlcheck", two);
    EXPECT_EQ(r.code, 0) << r.out;
    EXPECT_TRUE(r.has("warning[solid]: part `pair` is in 2 loose pieces")) << r.out;
    EXPECT_EQ(run("cadmlcheck", two + " --strict").code, 1);

    r = run("cadmlcheck", two + " --min-gap 0.2");
    EXPECT_EQ(r.code, 1);
    EXPECT_TRUE(r.has("error[gap]: `pair` is 0.05 mm from `near` at (-0.025,"))
        << r.out;
    EXPECT_TRUE(r.has("1 gap report(s)")) << r.out;

    r = run("cadmlcheck", two + " --min-gap 0.2 --param gap=0.3");
    EXPECT_EQ(r.code, 0) << r.out;
    r = run("cadmlcheck", two + " --min-gap 0.2 --param gap=0");
    EXPECT_EQ(r.code, 1) << r.out;
    EXPECT_TRUE(r.has("error[gap]: `pair` touches `near`")) << r.out;
    EXPECT_TRUE(r.has("ISSUES")) << r.out;
    EXPECT_TRUE(r.has("0 gap report(s), 1 not measured")) << r.out;
    EXPECT_EQ(run("cadmlcheck", two + " --param gap=0").code, 0);
    EXPECT_EQ(run("cadmlcheck", two + " --min-gap 0").code, 2);
    EXPECT_EQ(run("cadmlcheck", two + " --min-gap wide").code, 2);
}

TEST_F(Cli, ADesignWithNothingToBuildIsOneError) {
    const auto r = run("cadmlcheck", file("def.cadml",
        "version 0.4\n<def name=\"d\"><extrude height=\"4\"><circle r=\"3\"/>"
        "</extrude></def>\n"));
    EXPECT_EQ(r.code, 1);
    EXPECT_TRUE(r.has("FAILED - 1 error(s)")) << r.out;
}

TEST_F(Cli, ACompiledFileNamesTheFilesItWasMadeFrom) {
    file("b.cadml",
        "version 0.4\n<part name=\"b\">\n<extrude height=\"1\">"
        "<path d=\"M 0,0 L 0,9 9,9 Z\"/></extrude></part>\n");
    const auto a = file("a.cadml",
        "version 0.4\nimport \"b.cadml\"\n<part name=\"a\"><b/>\n"
        "<extrude height=\"1\"><path d=\"M 20,0 L 20,9 29,9 Z\"/></extrude></part>\n");
    const auto flat = (dir / "out.fcadml").generic_string();
    ASSERT_EQ(run("cadmlc", a + " -o \"" + flat + "\"").code, 0);
    const auto r = run("cadmlmass", "\"" + flat + "\"");
    EXPECT_TRUE(r.has((dir / "a.cadml").generic_string() + ":4:2: warning")) << r.out;
    EXPECT_TRUE(r.has((dir / "b.cadml").generic_string() + ":3:2: warning")) << r.out;
    EXPECT_FALSE(r.has("out.fcadml:")) << r.out;
}

TEST_F(Cli, HolesListsEveryInstanceWithItsDepth) {
    const auto f = file("holes.cadml",
        "version 0.3\n"
        "<def name=\"hole\"><group transform=\"translate(0,0,-1)\">"
        "<extrude height=\"7\"><circle r=\"1\"/></extrude></group></def>\n"
        "<part name=\"plate\"><difference>"
        "<extrude height=\"5\"><rect x=\"0\" y=\"0\" width=\"30\" height=\"10\"/></extrude>"
        "<group transform=\"translate(5,5,0)\"><hole/></group>"
        "<group transform=\"translate(15,5,0)\"><hole/></group>"
        "<group transform=\"translate(25,5,3)\"><extrude height=\"5\">"
        "<circle r=\"2\"/></extrude></group>"
        "</difference></part>\n");
    const auto r = run("cadmlholes", f);
    EXPECT_EQ(r.code, 0);
    EXPECT_TRUE(r.has("2.000       5.000  through  z      5.000, 5.000, 5.000")) << r.out;
    EXPECT_TRUE(r.has("2.000       5.000  through  z      15.000, 5.000, 5.000")) << r.out;
    EXPECT_TRUE(r.has("4.000       2.000  blind    z      25.000, 5.000, 5.000")) << r.out;
    EXPECT_TRUE(r.has("2.000 mm  x 2")) << r.out;
    const auto csv = run("cadmlholes", f + " --csv");
    EXPECT_TRUE(csv.has("plate,4.000,2.000,blind,z,25.000,5.000,5.000,")) << csv.out;
}

TEST_F(Cli, SectionWritesAnSvgOrAList) {
    const auto f = file("ring.cadml",
        "version 0.3\n<part name=\"ring\"><difference>"
        "<extrude height=\"4\"><rect x=\"0\" y=\"0\" width=\"20\" height=\"10\"/></extrude>"
        "<group transform=\"translate(5,5,-1)\"><extrude height=\"6\">"
        "<rect x=\"-1\" y=\"-1\" width=\"2\" height=\"2\"/></extrude></group>"
        "</difference></part>\n");
    auto r = run("cadmlsection", f + " --plane xy --at 2 --text");
    EXPECT_EQ(r.code, 0);
    EXPECT_TRUE(r.has("part `ring` at z = 2: 2 outline(s), area 196.000 mm^2")) << r.out;
    EXPECT_TRUE(r.has("outer  x 0.000 to 20.000  y 0.000 to 10.000  area 200.000")) << r.out;
    EXPECT_TRUE(r.has("hole   x 4.000 to 6.000  y 4.000 to 6.000  area 4.000")) << r.out;

    r = run("cadmlsection", f + " --plane xz --at 8");
    EXPECT_EQ(r.code, 0);
    EXPECT_TRUE(r.has("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"22mm\""
                      " height=\"6mm\" viewBox=\"-1 -5 22 6\"")) << r.out;
    EXPECT_TRUE(r.has("<path fill-rule=\"evenodd\" d=\"M")) << r.out;

    const auto svg = dir / "cut.svg";
    r = run("cadmlsection", f + " --plane yz --at 15 -o \"" +
                                svg.generic_string() + "\"");
    EXPECT_EQ(r.code, 0);
    EXPECT_TRUE(fs::file_size(svg) > 100);

    EXPECT_EQ(run("cadmlsection", f + " --plane xy").code, 2);
    EXPECT_EQ(run("cadmlsection", f + " --at 2").code, 2);
    EXPECT_EQ(run("cadmlsection", f + " --plane zz --at 2").code, 2);
    EXPECT_EQ(run("cadmlsection", f + " --plane xy --at 2 -p nope").code, 2);
}

TEST_F(Cli, NumbersShowAMicrometreInEveryUnit) {
    // A 1 mm hole in a plate of 20 x 10 x 5 mm.
    const auto plate = [&](const std::string& units, const std::string& k) {
        return file(units + ".cadml",
            "version 0.4\nunits " + units + "\n<part name=\"p\"><difference>"
            "<extrude height=\"{5 / " + k + "}\"><rect width=\"{20 / " + k +
            "}\" height=\"{10 / " + k + "}\"/></extrude><extrude height=\"{5 / " +
            k + "}\"><circle cx=\"{5 / " + k + "}\" cy=\"{5 / " + k + "}\" r=\"{0.5 / " +
            k + "}\"/></extrude></difference></part>\n");
    };
    const auto mm = plate("mm", "1"), in = plate("in", "25.4"),
               m = plate("m", "1000");
    EXPECT_TRUE(run("cadmlbounds", mm).has("size 20.000 x 10.000 x 5.000 mm"
                                           "  (volume 1000.00 mm^3)"));
    const auto bounds = run("cadmlbounds", in);
    EXPECT_TRUE(bounds.has("size 0.78740 x 0.39370 x 0.19685 in"
                           "  (volume 0.0610237 in^3)")) << bounds.out;
    EXPECT_TRUE(run("cadmltopo", in).has("0.78740 x 0.39370 x 0.19685 in"));
    const auto holes = run("cadmlholes", in);
    EXPECT_TRUE(holes.has("   0.03937     0.19685  through")) << holes.out;
    EXPECT_TRUE(holes.has("0.03937 in  x 1")) << holes.out;
    EXPECT_TRUE(run("cadmlholes", m + " --csv").has("p,0.001000,0.005000,through"));
    const auto cut = run("cadmlsection", in + " --plane xy --at 0.1 --text");
    EXPECT_TRUE(cut.has("x 0.17717 to 0.21654")) << cut.out;
    EXPECT_TRUE(run("cadmlwalls", in).has("0.19685")) << cut.out;
    EXPECT_EQ(run("cadmldiff", in + " " + mm).code, 0);
}

TEST_F(Cli, MeasureJoinsElementsOfTwoParts) {
    const auto f = file("two.cadml",
        "version 0.3\n"
        "<part name=\"a\"><extrude height=\"5\">"
        "<rect x=\"0\" y=\"0\" width=\"10\" height=\"10\"/></extrude></part>\n"
        "<part name=\"b\"><extrude height=\"5\">"
        "<rect x=\"10.5\" y=\"2\" width=\"2\" height=\"2\"/></extrude></part>\n");
    const auto topo = run("cadmltopo", f);
    EXPECT_EQ(topo.code, 0);
    // The two extrudes are the only elements; read their ids off cadmltopo.
    std::vector<std::string> ids;
    std::istringstream lines(topo.out);
    for (std::string line; std::getline(lines, line);) {
        std::istringstream words(line);
        std::string id, tag;
        if (words >> id >> tag && tag == "extrude") ids.push_back(id);
    }
    ASSERT_EQ(ids.size(), 2u) << topo.out;
    // Each element is listed with the place it was written.
    EXPECT_TRUE(topo.has((dir / "two.cadml").generic_string() + ":2:17")) << topo.out;
    EXPECT_TRUE(topo.has((dir / "two.cadml").generic_string() + ":3:17")) << topo.out;
    const auto r = run("cadmlmeasure",
                       f + " --min-distance " + ids[0] + ":" + ids[1]);
    EXPECT_EQ(r.code, 0) << r.out;
    EXPECT_TRUE(r.has("distance 0.500 mm")) << r.out;
    EXPECT_EQ(run("cadmlmeasure", f + " --min-distance 1").code, 2);
    EXPECT_EQ(run("cadmlmeasure", f + " --bbox 99999").code, 1);
}

TEST_F(Cli, CheckJudgesEachInstanceOfAnAssembly) {
    file("two.cadml",
        "version 0.4\n<part name=\"two\">"
        "<extrude height=\"1\"><rect width=\"1\" height=\"1\"/></extrude>"
        "<extrude height=\"1\"><rect x=\"5\" width=\"1\" height=\"1\"/></extrude>"
        "</part>\n");
    const auto rig = file("rig.cadml",
        "version 0.4\nimport \"two.cadml\"\n"
        "<assembly name=\"rig\"><two id=\"t\"/></assembly>\n");
    const auto r = run("cadmlcheck", rig);
    EXPECT_EQ(r.code, 0) << r.out;
    EXPECT_TRUE(r.has("`t` is in 2 loose pieces")) << r.out;
}

TEST_F(Cli, CheckStopsAtTheReportLimitInsteadOfComparingEveryPair) {
    std::string text = "version 0.4\n";
    for (int i = 0; i < 300; ++i) {
        text += "<part name=\"p" + std::to_string(i) + "\"><extrude height=\"1\">"
                "<rect width=\"1\" height=\"1\"/></extrude></part>\n";
    }
    const auto r = run("cadmlcheck", file("many.cadml", text));
    EXPECT_EQ(r.code, 1);
    EXPECT_TRUE(r.has("200 interference report(s)")) << r.out;
    EXPECT_TRUE(r.has("were not compared")) << r.out;
}

TEST_F(Cli, StlHeaderMayNotLookLikeATextStl) {
    const auto good = plate();
    const auto out = " -o \"" + (dir / "o.stl").generic_string() + "\"";
    EXPECT_EQ(run("cadmlstl", good + out + " --header \"made by me\"").code, 0);
    for (const std::string h : { "solid x", " Solid", "SOLID" }) {
        const auto r = run("cadmlstl", good + out + " --header \"" + h + "\"");
        EXPECT_EQ(r.code, 2) << h;
        EXPECT_TRUE(r.has("text STL")) << r.out;
    }
}

TEST_F(Cli, TopoListsFacesAndNoVolumePerElement) {
    const auto r = run("cadmltopo", plate());
    EXPECT_EQ(r.code, 0);
    EXPECT_TRUE(r.has("surface (mm^2)")) << r.out;
    EXPECT_FALSE(r.has("cutter")) << r.out;
}

TEST_F(Cli, WallsFindsAThinWebAndSaysWhere) {
    const auto web = file("web.cadml",
        "version 0.4\n<part name=\"p\"><difference>"
        "<extrude height=\"10\"><rect width=\"40\" height=\"30\"/></extrude>"
        "<group transform=\"translate(5,5,-1)\"><extrude height=\"12\">"
        "<rect width=\"10\" height=\"20\"/></extrude></group>"
        "<group transform=\"translate(15.3,5,-1)\"><extrude height=\"12\">"
        "<rect width=\"10\" height=\"20\"/></extrude></group>"
        "</difference></part>\n");
    const auto r = run("cadmlwalls", web);
    EXPECT_EQ(r.code, 0);
    EXPECT_TRUE(r.has("     0.300 ")) << r.out;
    EXPECT_TRUE(r.has("  15.")) << r.out;
    const auto few = run("cadmlwalls", web + " --max-samples 5");
    EXPECT_TRUE(few.has("can have been missed")) << few.out;
    EXPECT_EQ(run("cadmlwalls", web + " --max-samples 1.5").code, 2);
}

// ── Language server ──────────────────────────────────────────────────

namespace {

std::string framed(const std::string& json) {
    return "Content-Length: " + std::to_string(json.size()) + "\r\n\r\n" + json;
}

// `text` as a JSON string.
std::string quoted(const std::string& text) {
    std::string out = "\"";
    for (const char c : text) {
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if (c == '\n') out += "\\n";
        else if (c == '\0') out += "\\u0000";
        else out += c;
    }
    return out + "\"";
}

std::string did(const std::string& what, const std::string& uri,
                const std::string& text) {
    const std::string doc = "\"textDocument\":{\"uri\":" + quoted(uri);
    if (what == "didChange") {
        return framed("{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didChange\","
                      "\"params\":{" + doc + "},\"contentChanges\":[{\"text\":" +
                      quoted(text) + "}]}}");
    }
    return framed("{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\","
                  "\"params\":{" + doc + ",\"text\":" + quoted(text) + "}}}");
}

const char* const kGoodbye =
    "{\"jsonrpc\":\"2.0\",\"id\":9,\"method\":\"shutdown\"}";

std::size_t count(const std::string& text, const std::string& word) {
    std::size_t n = 0;
    for (auto at = text.find(word); at != std::string::npos;
         at = text.find(word, at + 1)) {
        ++n;
    }
    return n;
}

}  // namespace

class Lsp : public Cli {
protected:
    // Sends the messages and a clean shutdown; returns what came back.
    Result talk(const std::string& messages) {
        std::ofstream(dir / "in.bin", std::ios::binary)
            << messages << framed(kGoodbye)
            << framed("{\"jsonrpc\":\"2.0\",\"method\":\"exit\"}");
        return run("cadmllsp", "< \"" + (dir / "in.bin").generic_string() + "\"");
    }
    std::string uri(const std::string& name) {
        return "file://" + (dir / name).generic_string();
    }
};

TEST_F(Lsp, PublishesWhatTheCompilerReports) {
    const auto r = talk(did("didOpen", uri("a.cadml"),
        "version 0.4\n<part name=\"p\"><extrude height=\"2\">"
        "<rect width=\"{nope}\" height=\"10\"/></extrude></part>\n"));
    EXPECT_EQ(r.code, 0);
    EXPECT_TRUE(r.has("\"severity\":1")) << r.out;
    EXPECT_TRUE(r.has("nope")) << r.out;
    EXPECT_TRUE(r.has("\"start\":{\"line\":1,")) << r.out;
}

TEST_F(Lsp, PublishesWhatTheEngineReportsOnOpenAndNotWhileTyping) {
    const std::string text =
        "version 0.4\n<part name=\"p\"><extrude height=\"-2\">"
        "<rect width=\"10\" height=\"10\"/></extrude></part>\n";
    const auto opened = talk(did("didOpen", uri("a.cadml"), text));
    EXPECT_TRUE(opened.has("engine: ")) << opened.out;

    const auto typed = talk(did("didChange", uri("a.cadml"), text));
    EXPECT_TRUE(typed.has("\"diagnostics\":[]")) << typed.out;
}

TEST_F(Lsp, FollowsImportsBesideTheDocument) {
    file("inner.cadml",
        "version 0.4\n<part name=\"inner\"><extrude height=\"-1\">"
        "<rect width=\"1\" height=\"1\"/></extrude></part>\n");
    const auto r = talk(did("didOpen", uri("outer.cadml"),
        "version 0.4\nimport \"inner.cadml\"\n"
        "<part name=\"outer\"><inner/></part>\n"));
    EXPECT_TRUE(r.has("in inner.cadml:2:")) << r.out;
}

TEST_F(Lsp, SaysTheCategoryOnce) {
    const auto r = talk(did("didOpen", uri("a.cadml"),
        "version 0.4\nimport \"../b.cadml\"\n"
        "<part name=\"p\"><b/></part>\n"));
    EXPECT_TRUE(r.has("import: `../b.cadml` resolves outside")) << r.out;
    EXPECT_FALSE(r.has("import: import:")) << r.out;
}

TEST_F(Lsp, ADocumentWithANulIsReadToItsEnd) {
    const auto r = talk(did("didOpen", uri("a.cadml"),
        std::string("version 0.4\n<part name=\"p\">") + '\0' + "<nonsense/></part>\n"));
    EXPECT_FALSE(r.has("\"diagnostics\":[]")) << r.out;
}

TEST_F(Lsp, StopsAtTheDiagnosticLimit) {
    std::string text = "version 0.4\n<part name=\"p\">\n";
    for (int i = 0; i < 500; ++i) text += "<extrude height=\"1\"><bogus/></extrude>\n";
    const auto r = talk(did("didOpen", uri("a.cadml"), text + "</part>\n"));
    EXPECT_LE(count(r.out, "\"severity\":"), 201u);
    EXPECT_TRUE(r.has(" more\"")) << r.out;
}

TEST_F(Lsp, HelpSaysWhatItIs) {
    const auto r = run("cadmllsp", "--help");
    EXPECT_EQ(r.code, 0);
    EXPECT_TRUE(r.has("language server"));
}

TEST_F(Lsp, HostileFramingEndsTheServerWithoutACrash) {
    std::ofstream(dir / "in.bin", std::ios::binary)
        << "Content-Length: 99999999999999\r\n\r\n{}";
    EXPECT_EQ(run("cadmllsp", "< \"" + (dir / "in.bin").generic_string() + "\"").code, 1);

    // Deep nesting is skipped and the next message answered.
    const auto r = talk(framed(std::string(200000, '[')));
    EXPECT_EQ(r.code, 0) << r.out;
    EXPECT_TRUE(r.has("\"id\":9")) << r.out;
}

TEST_F(Lsp, AnIdThatIsNotOneIsAnsweredWithNull) {
    const std::string deep = std::string(200000, '[') + std::string(200000, ']');
    const auto r = talk(framed(
        "{\"jsonrpc\":\"2.0\",\"id\":" + deep + ",\"method\":\"shutdown\"}"));
    EXPECT_EQ(r.code, 0);
    EXPECT_TRUE(r.has("\"id\":null")) << r.out;
}

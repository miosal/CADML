// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include <cadml/compile/bundler.hpp>

#include "source_provider.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;
using namespace cadml::compile;

namespace {

// Scratch-directory helper: writes files, cleans up on destruction.
struct TempProject {
    fs::path root;

    TempProject() {
        const auto base = fs::temp_directory_path() / "cadml_compile_test_";
        for (int i = 0; i < 100; ++i) {
            const auto candidate = base.string() + std::to_string(i);
            std::error_code ec;
            if (fs::create_directory(candidate, ec)) {
                root = candidate;
                return;
            }
        }
        throw std::runtime_error("could not create temp dir");
    }

    ~TempProject() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }

    void write(const fs::path& rel, std::string_view contents) {
        const auto full = root / rel;
        fs::create_directories(full.parent_path());
        std::ofstream f(full, std::ios::binary);
        f << contents;
    }
};

}  // namespace

// ─── Single-file via compile_file ───────────────────────────────────

TEST(Imports, CompileFileNoImports) {
    TempProject p;
    p.write("entry.cadml",
        "version 0.1\n"
        "<part name=\"x\"><circle r=\"5\"/></part>");
    auto r = compile_file(p.root / "entry.cadml");
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    EXPECT_NE(r.flat_text.find("entry.cadml"), std::string::npos);
}

TEST(Imports, CompileFileMissingPathErrors) {
    auto r = compile_file("nonexistent-cadml-file.cadml");
    EXPECT_FALSE(r.ok());
    EXPECT_EQ(r.errors[0].category, CompileError::Parse);
}

// ─── Single-level import ────────────────────────────────────────────

TEST(Imports, ImportProducesDef) {
    TempProject p;
    p.write("bolt.cadml",
        "version 0.1\n"
        "param length = 30\n"
        "<part><extrude height=\"{length}\"><circle r=\"5\"/></extrude></part>");
    p.write("entry.cadml",
        "version 0.1\n"
        "import \"bolt.cadml\"\n"
        "<part>\n"
        "  <bolt/>\n"
        "</part>");

    auto r = compile_file(p.root / "entry.cadml");
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);

    // Imported bolt should appear as a <def name="bolt"> in flat output.
    EXPECT_NE(r.flat_text.find("<def name=\"bolt\""), std::string::npos);
    // The import directive itself does NOT appear in flat output.
    EXPECT_EQ(r.flat_text.find("import \""), std::string::npos);
    // Imported file's params hoisted into the def.
    EXPECT_NE(r.flat_text.find("<param name=\"length\""), std::string::npos);
}

TEST(Imports, OversizedImportYieldsImportErrorWithPath) {
    // Files larger than cadml::kMaxSourceBytes (64 MiB) must be
    // rejected before the read so a hostile import can't OOM the
    // bundler. Synthesise a 65 MiB CADML file (just a long XML
    // comment — the byte count is what matters, not the shape).
    TempProject p;
    {
        const auto path = p.root / "huge.cadml";
        std::ofstream f(path, std::ios::binary);
        f << "version 0.1\n<!-- ";
        const std::string chunk(64ull * 1024, 'x');
        constexpr std::size_t cap = 64ull * 1024 * 1024;
        std::size_t written = 0;
        while (written < cap + 1024) {
            f.write(chunk.data(), chunk.size());
            written += chunk.size();
        }
        f << " -->\n<part><circle r=\"1\"/></part>\n";
    }
    p.write("entry.cadml",
        "version 0.1\n"
        "import \"huge.cadml\"\n"
        "<part><huge/></part>");

    auto r = compile_file(p.root / "entry.cadml");
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.errors[0].category, CompileError::Import);
    EXPECT_NE(r.errors[0].message.find("huge.cadml"), std::string::npos);
    EXPECT_NE(r.errors[0].message.find("source-size limit"),
              std::string::npos);
}

TEST(Imports, ImportedPartColorPreservedOnDef) {
    // Regression: bundler used to discard `<part color>` when converting
    // an imported `<part>` into a `<def>`. The colour should survive
    // onto the synthesised DefAttrs so consumers see the original.
    TempProject p;
    p.write("widget.cadml",
        "version 0.1\n"
        "<part color=\"#abcdef\">"
        "<extrude height=\"5\"><circle r=\"3\"/></extrude>"
        "</part>");
    p.write("entry.cadml",
        "version 0.1\n"
        "import \"widget.cadml\"\n"
        "<part><widget/></part>");

    auto r = compile_file(p.root / "entry.cadml");
    ASSERT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    // The colour must appear on the synthesised <def>.
    EXPECT_NE(r.flat_text.find("<def name=\"widget\""), std::string::npos);
    EXPECT_NE(r.flat_text.find("color=\"#abcdef\""), std::string::npos);
}

TEST(Imports, ImportedDerivedParamsPreserveDeclarationOrder) {
    // Regression: merge_imported_doc used to splice each new param as
    // the first child of the def, which reversed declaration order and
    // broke subfile derived params (`param y = {x / 2}` would evaluate
    // before x was bound). The imported-file hoist now mirrors the
    // entry-file hoist and chains nodes in order.
    TempProject p;
    p.write("widget.cadml",
        "version 0.1\n"
        "param base = 10\n"
        "param double = {base * 2}\n"
        "param quad = {double * 2}\n"
        "<part>\n"
        "  <extrude height=\"{quad}\">\n"
        "    <circle r=\"{double}\"/>\n"
        "  </extrude>\n"
        "</part>");
    p.write("entry.cadml",
        "version 0.1\n"
        "import \"widget.cadml\"\n"
        "<part><widget/></part>");

    auto r = compile_file(p.root / "entry.cadml");
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);

    // Hoisted params should appear in declaration order: base, double, quad.
    const auto base_pos   = r.flat_text.find("name=\"base\"");
    const auto double_pos = r.flat_text.find("name=\"double\"");
    const auto quad_pos   = r.flat_text.find("name=\"quad\"");
    ASSERT_NE(base_pos,   std::string::npos);
    ASSERT_NE(double_pos, std::string::npos);
    ASSERT_NE(quad_pos,   std::string::npos);
    EXPECT_LT(base_pos,   double_pos);
    EXPECT_LT(double_pos, quad_pos);
}

TEST(Imports, ExplicitAliasUsedInFlatOutput) {
    TempProject p;
    p.write("bolt.cadml",
        "version 0.1\n"
        "<part><circle r=\"5\"/></part>");
    p.write("entry.cadml",
        "version 0.1\n"
        "import \"bolt.cadml\" as small-bolt\n"
        "<part><small-bolt/></part>");

    auto r = compile_file(p.root / "entry.cadml");
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    EXPECT_NE(r.flat_text.find("<def name=\"small-bolt\""), std::string::npos);
}

// ─── Multiple imports ───────────────────────────────────────────────

TEST(Imports, MultipleImports) {
    TempProject p;
    p.write("bolt.cadml",
        "version 0.1\n<part><circle r=\"5\"/></part>");
    p.write("plate.cadml",
        "version 0.1\n<part><rect width=\"40\" height=\"40\"/></part>");
    p.write("entry.cadml",
        "version 0.1\n"
        "import \"bolt.cadml\"\n"
        "import \"plate.cadml\"\n"
        "<part><bolt/><plate/></part>");

    auto r = compile_file(p.root / "entry.cadml");
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    EXPECT_NE(r.flat_text.find("<def name=\"bolt\""), std::string::npos);
    EXPECT_NE(r.flat_text.find("<def name=\"plate\""), std::string::npos);
}

// ─── Catalogue (ctl/) prefix ───────────────────────────────────────

TEST(Imports, CtlPrefixResolvesUnderEntryDir) {
    TempProject p;
    p.write("ctl/fasteners/hex-bolt.cadml",
        "version 0.1\n"
        "<part><circle r=\"5\"/></part>");
    p.write("entry.cadml",
        "version 0.1\n"
        "import \"ctl/fasteners/hex-bolt.cadml\"\n"
        "<part><hex-bolt/></part>");

    auto r = compile_file(p.root / "entry.cadml");
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    EXPECT_NE(r.flat_text.find("<def name=\"hex-bolt\""), std::string::npos);
}

// ─── Cycle detection ───────────────────────────────────────────────

TEST(Imports, DirectCycleDetected) {
    TempProject p;
    p.write("a.cadml",
        "version 0.1\n"
        "import \"b.cadml\"\n"
        "<part><circle r=\"1\"/></part>");
    p.write("b.cadml",
        "version 0.1\n"
        "import \"a.cadml\"\n"
        "<part><circle r=\"2\"/></part>");

    auto r = compile_file(p.root / "a.cadml");
    EXPECT_FALSE(r.ok());
    bool found_circular = false;
    for (const auto& e : r.errors) {
        if (e.category == CompileError::Import &&
            e.message.find("circular") != std::string::npos) {
            found_circular = true;
        }
    }
    EXPECT_TRUE(found_circular);
}

// ─── Missing import ────────────────────────────────────────────────

TEST(Imports, MissingImportFileErrors) {
    TempProject p;
    p.write("entry.cadml",
        "version 0.1\n"
        "import \"does-not-exist.cadml\"\n"
        "<part/>");
    auto r = compile_file(p.root / "entry.cadml");
    EXPECT_FALSE(r.ok());
    EXPECT_EQ(r.errors[0].category, CompileError::Import);
}

// ─── Source files table ────────────────────────────────────────────

TEST(Imports, SourcesTableLogsAllFiles) {
    TempProject p;
    p.write("a.cadml",
        "version 0.1\n<part><circle r=\"1\"/></part>");
    p.write("b.cadml",
        "version 0.1\n<part><circle r=\"2\"/></part>");
    p.write("entry.cadml",
        "version 0.1\n"
        "import \"a.cadml\"\n"
        "import \"b.cadml\"\n"
        "<part><a/><b/></part>");

    auto r = compile_file(p.root / "entry.cadml");
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    EXPECT_NE(r.flat_text.find("path=\"entry.cadml\""), std::string::npos);
    EXPECT_NE(r.flat_text.find("path=\"a.cadml\""),     std::string::npos);
    EXPECT_NE(r.flat_text.find("path=\"b.cadml\""),     std::string::npos);
}

// ─── Imported file errors propagate ─────────────────────────────────

TEST(Imports, ImportedFileWithErrorsPropagates) {
    TempProject p;
    p.write("broken.cadml",
        "version 0.1\n"
        "<part><circle></part>");   // malformed
    p.write("entry.cadml",
        "version 0.1\n"
        "import \"broken.cadml\"\n"
        "<part/>");

    auto r = compile_file(p.root / "entry.cadml");
    EXPECT_FALSE(r.ok());
}

// ─── Links ──────────────────────────────────────────────────────────

TEST(Imports, LinksToOtherKindsOfFilesAreRefused) {
    TempProject p;
    p.write(".env", "TOKEN=hunter2\n");
    p.write("real.cadml",
        "version 0.3\n<part name=\"a\"><circle r=\"2\"/></part>");
    std::error_code ec;
    for (const char* name : { "l.cadml", "l.lua", "l.stl", "l.png" }) {
        fs::create_symlink(".env", p.root / name, ec);
        if (ec) GTEST_SKIP() << "links can't be made here: " << ec.message();
    }
    fs::create_symlink("real.cadml", p.root / "alias.cadml", ec);

    const std::string part = "<part name=\"p\"><circle r=\"1\"/></part>";
    for (const std::string& body : {
             "import \"l.cadml\" as e\n" + part,
             "import \"l.lua\" as e\n" + part,
             std::string("<part name=\"p\"><stl src=\"l.stl\"/></part>"),
             std::string("<part name=\"p\" texture=\"l.png\">"
                         "<circle r=\"1\"/></part>") }) {
        p.write("entry.cadml", "version 0.3\n" + body);
        const auto r = compile_file(p.root / "entry.cadml");
        EXPECT_FALSE(r.ok()) << body;
        EXPECT_EQ(r.flat_text.find("hunter2"), std::string::npos);
        for (const auto& e : r.errors) {
            EXPECT_EQ(e.message.find("hunter2"), std::string::npos);
        }
    }

    const auto linked = compile_file(p.root / "l.cadml");
    ASSERT_FALSE(linked.ok());
    EXPECT_EQ(linked.errors[0].message.find("hunter2"), std::string::npos);

    p.write("entry.cadml", "version 0.3\nimport \"alias.cadml\"\n" + part);
    EXPECT_TRUE(compile_file(p.root / "entry.cadml").ok());
}

// Used where the system can't resolve a path to its real one.
TEST(Imports, AFolderThatLinksToItsParentDoesNotImportWithoutEnd) {
    TempProject p;
    p.write("a.cadml",
        "version 0.4\nunits mm\n"
        "import \"d/a.cadml\" as x\nimport \"e/a.cadml\" as y\n"
        "<part name=\"p\"><extrude height=\"1\"><circle r=\"1\"/></extrude>"
        "</part>");
    std::error_code ec;
    fs::create_directory_symlink(".", p.root / "d", ec);
    fs::create_directory_symlink(".", p.root / "e", ec);
    if (ec) return;                 // no links on this file system
    const auto r = compile_file(p.root / "a.cadml");
    // The entry file's own name is not known to the import chain, so the
    // cycle shows one step in: at each import of each of the two copies.
    ASSERT_EQ(r.errors.size(), 4u);
    EXPECT_EQ(r.errors[0].message, "circular import: `d/a.cadml` is `a.cadml`,"
                                   " which is already in the import chain");
}

TEST(Imports, AThousandImportedFilesAreTheMost) {
    TempProject p;
    const auto entry = [&](int files) {
        std::string text = "version 0.4\nunits mm\n";
        for (int i = 0; i < files; ++i) {
            const std::string name = "f" + std::to_string(i);
            p.write(name + ".cadml", "version 0.4\nunits mm\n"
                "<part name=\"" + name + "\"><extrude height=\"1\">"
                "<circle r=\"1\"/></extrude></part>");
            text += "import \"" + name + ".cadml\"\n";
        }
        p.write("entry.cadml", text + "<part name=\"p\"><extrude height=\"1\">"
                               "<circle r=\"1\"/></extrude></part>");
        return compile_file(p.root / "entry.cadml");
    };
    EXPECT_TRUE(entry(1000).ok());
    const auto r = entry(1001);
    ASSERT_EQ(r.errors.size(), 1u);
    EXPECT_NE(r.errors[0].message.find("f1000.cadml"), std::string::npos);
}

TEST(Imports, FreeOfLinksSeesLinksAtEveryStep) {
    TempProject p;
    p.write("real.cadml", "version 0.3\n");
    fs::create_directory(p.root / "sub");
    p.write("sub/part.cadml", "version 0.3\n");
    EXPECT_TRUE(free_of_links(p.root, "real.cadml"));
    EXPECT_TRUE(free_of_links(p.root, "sub/../sub/part.cadml"));
    EXPECT_FALSE(free_of_links(p.root, "missing.cadml"));

    std::error_code ec;
    fs::create_symlink("real.cadml", p.root / "link.cadml", ec);
    if (ec) GTEST_SKIP() << "links can't be made here: " << ec.message();
    fs::create_directory_symlink("sub", p.root / "dir", ec);
    EXPECT_FALSE(free_of_links(p.root, "link.cadml"));
    EXPECT_FALSE(free_of_links(p.root, "dir/part.cadml"));
}

// ─── Compiled output as input ───────────────────────────────────────

// A script that reads a param while it loads used to fail on the compiled
// file, where params are no longer in the frontmatter. Compiled output
// keeps its scripts for the record and does not run them.
TEST(CompiledInput, ScriptsAreKeptAndNotRunAgain) {
    TempProject proj;
    proj.write("m.lua", "local half = cadml.param('w') / 2\n"
                        "function h() return half end\n");
    proj.write("a.cadml",
        "version 0.4\nimport \"m.lua\" as m\nparam w = 8\n"
        "<script>local third = w / 3\nfunction t() return third end</script>\n"
        "<part name=\"p\"><extrude height=\"{m.h()}\">"
        "<circle r=\"{t()}\"/></extrude></part>\n");
    const auto first = compile_file(proj.root / "a.cadml");
    ASSERT_TRUE(first.ok()) << first.errors[0].message;
    EXPECT_NE(first.flat_text.find("version 0.4.0\ncompiled\n"), std::string::npos);
    EXPECT_NE(first.flat_text.find("local third"), std::string::npos);

    proj.write("a.fcadml", first.flat_text);
    const auto second = compile_file(proj.root / "a.fcadml");
    ASSERT_TRUE(second.ok()) << second.errors[0].message;
    EXPECT_EQ(second.flat_text, first.flat_text);
}

// The table of a compiled file still describes the files it was made
// from: the first entry must not be renamed to the compiled file while
// keeping the hash of the original.
TEST(CompiledInput, TheSourcesTableIsCarriedThrough) {
    TempProject proj;
    proj.write("a.cadml",
        "version 0.4\n<part name=\"p\">"
        "<for var=\"i\" from=\"0\" to=\"1\" steps=\"2\">"
        "<group transform=\"translate({i}, 0, 0)\">"
        "<extrude height=\"1\"><circle r=\"1\"/></extrude></group></for></part>\n");
    const auto first = compile_file(proj.root / "a.cadml");
    ASSERT_TRUE(first.ok()) << first.errors[0].message;
    EXPECT_NE(first.flat_text.find("iteration=\"1\""), std::string::npos);

    proj.write("b.fcadml", first.flat_text);
    const auto second = compile_file(proj.root / "b.fcadml");
    ASSERT_TRUE(second.ok()) << second.errors[0].message;
    EXPECT_NE(second.flat_text.find("path=\"a.cadml\""), std::string::npos);
    EXPECT_EQ(second.flat_text.find("b.fcadml"), std::string::npos);
    EXPECT_EQ(second.flat_text, first.flat_text);
}

// What the parser only warns about in an older file must still reach
// whoever compiles it, for the entry and for what it imports.
TEST(CompiledInput, ParserWarningsReachTheResult) {
    TempProject proj;
    proj.write("leg.cadml",
        "version 0.3\n<part name=\"leg\">"
        "<extrude height=\"1\" symetric=\"true\"><circle r=\"1\"/></extrude></part>\n");
    proj.write("a.cadml",
        "version 0.3\nimport \"leg.cadml\"\nparam w = 1\nparam w = 2\n"
        "<part name=\"p\"><leg/></part>\n");
    const auto older = compile_file(proj.root / "a.cadml");
    ASSERT_TRUE(older.ok()) << older.errors[0].message;
    const auto warned = [&](std::string_view part) {
        for (const auto& w : older.warnings) {
            if (w.message.find(part) != std::string::npos) return true;
        }
        return false;
    };
    EXPECT_TRUE(warned("param `w`: already declared on line 3"));
    EXPECT_TRUE(warned("did you mean `symmetric`?"));

    proj.write("b.cadml",
        "version 0.4\nparam w = 1\nparam w = 2\n<part name=\"p\"/>\n");
    const auto now = compile_file(proj.root / "b.cadml");
    ASSERT_FALSE(now.ok());
    EXPECT_NE(now.errors[0].message.find("already declared"), std::string::npos);
}

// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include <cadml/compile/bundler.hpp>
#include <cadml/base64.hpp>
#include <cadml/constants.hpp>          // kMaxSourceBytes, kMaxTextureBytes

#include <gtest/gtest.h>

#include <string>
#include <vector>

using namespace cadml::compile;

namespace {

std::vector<InMemoryFile> files(std::initializer_list<InMemoryFile> fs) {
    return std::vector<InMemoryFile>(fs);
}

}  // namespace

// ─── Single file ────────────────────────────────────────────────────

TEST(InMemory, SingleFileNoImports) {
    auto r = compile_in_memory(
        files({ { "main.cadml",
                  "version 0.1\n<part name=\"x\"><circle r=\"5\"/></part>" } }),
        "main.cadml");
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    EXPECT_NE(r.flat_text.find("<part"), std::string::npos);
    EXPECT_NE(r.flat_text.find("circle"), std::string::npos);
    // The entry's <source path="..."> is the supplied key, not "<entry>".
    EXPECT_NE(r.flat_text.find("path=\"main.cadml\""), std::string::npos);
}

TEST(InMemory, MissingEntryErrors) {
    auto r = compile_in_memory(
        files({ { "main.cadml", "version 0.1\n<part name=\"x\"/>" } }),
        "not-there.cadml");
    EXPECT_FALSE(r.ok());
    EXPECT_EQ(r.errors[0].category, CompileError::Import);
}

// ─── Multi-file imports by map key ──────────────────────────────────

TEST(InMemory, ImportProducesDef) {
    auto r = compile_in_memory(
        files({
            { "bolt.cadml",
              "version 0.1\nparam length = 30\n"
              "<part><extrude height=\"{length}\"><circle r=\"5\"/></extrude></part>" },
            { "main.cadml",
              "version 0.1\nimport \"bolt.cadml\"\n<part><bolt/></part>" },
        }),
        "main.cadml");
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    EXPECT_NE(r.flat_text.find("<def name=\"bolt\""), std::string::npos);
    EXPECT_EQ(r.flat_text.find("import \""), std::string::npos);
    EXPECT_NE(r.flat_text.find("<param name=\"length\""), std::string::npos);
}

TEST(InMemory, SubdirRelativeImportResolves) {
    // An entry in a subdir importing a sibling, plus a parent-relative
    // import that normalizes back to the root — both must resolve to the
    // right map keys.
    auto r = compile_in_memory(
        files({
            { "lib/helper.cadml",
              "version 0.1\n<part><circle r=\"2\"/></part>" },
            { "root.cadml",
              "version 0.1\n<part><circle r=\"9\"/></part>" },
            { "sub/main.cadml",
              "version 0.1\n"
              "import \"helper.cadml\" as h\n"          // sub/helper? no — see below
              "<part><h/></part>" },
        }),
        "sub/main.cadml");
    // sub/main imports "helper.cadml" → key "sub/helper.cadml", which is
    // NOT in the map → expect a clean import error (proves keys are
    // resolved relative to the importing file's dir).
    EXPECT_FALSE(r.ok());
    bool found = false;
    for (const auto& e : r.errors)
        if (e.message.find("cannot find imported file: sub/helper.cadml")
            != std::string::npos) found = true;
    EXPECT_TRUE(found) << "expected sub/-relative key in the not-found error";
}

TEST(InMemory, ParentRelativeImportResolvesToRoot) {
    auto r = compile_in_memory(
        files({
            { "shared/box.cadml",
              "version 0.1\n<part><rect width=\"4\" height=\"4\"/></part>" },
            { "sub/main.cadml",
              "version 0.1\n"
              "import \"../shared/box.cadml\" as box\n"   // → key "shared/box.cadml"
              "<part><box/></part>" },
        }),
        "sub/main.cadml");
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    EXPECT_NE(r.flat_text.find("<def name=\"box\""), std::string::npos);
    // The shared file is recorded under its normalized root-relative key.
    EXPECT_NE(r.flat_text.find("path=\"shared/box.cadml\""), std::string::npos);
}

TEST(InMemory, TheEntrysFolderIsTheRoot) {
    const std::string solid = "<extrude height=\"1\"><circle r=\"1\"/></extrude>";
    const auto with = [&](const std::string& version, const std::string& import) {
        return compile_in_memory(files({
            { "b.cadml", "version 0.3\n<part>" + solid + "</part>" },
            { "a/lib/b.cadml", "version 0.3\n<part>" + solid + "</part>" },
            { "a/main.cadml", "version " + version + "\nimport \"" + import +
                              "\" as b\n<part><b/></part>" } }), "a/main.cadml");
    };
    EXPECT_TRUE(with("0.4", "lib/b.cadml").ok());
    EXPECT_TRUE(with("0.4", "../a/lib/b.cadml").ok());
    const auto now = with("0.4", "../b.cadml");
    ASSERT_FALSE(now.ok());
    EXPECT_NE(now.errors[0].message.find("resolves outside the project root"),
              std::string::npos);
    const auto older = with("0.3", "../b.cadml");
    EXPECT_TRUE(older.ok());
    ASSERT_EQ(older.warnings.size(), 1u);
    EXPECT_NE(older.warnings[0].message.find("error from version 0.4"),
              std::string::npos);

    const auto mesh = compile_in_memory(files({ { "m.stl", "solid x" },
        { "a/main.cadml", "version 0.4\n<part><stl src=\"../m.stl\"/></part>" } }),
        "a/main.cadml");
    ASSERT_FALSE(mesh.ok());
    EXPECT_NE(mesh.errors[0].message.find("outside the project"), std::string::npos);
}

TEST(InMemory, StrippingTheSourcesOfMixedVersionsIsToldAbout) {
    const std::string solid = "<extrude height=\"1\"><circle r=\"1\"/></extrude>";
    const auto with = [&](const std::string& other, bool sources) {
        CompileOptions options;
        options.include_source_map = sources;
        return compile_in_memory(files({
            { "b.cadml", "version " + other + "\n<part>" + solid + "</part>" },
            { "main.cadml", "version 0.4\nimport \"b.cadml\" as b\n<part><b/></part>" } }),
            "main.cadml", options);
    };
    const auto r = with("0.3", false);
    EXPECT_TRUE(r.ok());
    ASSERT_EQ(r.warnings.size(), 1u);
    EXPECT_NE(r.warnings[0].message.find("`b.cadml` is version 0.3"), std::string::npos);
    EXPECT_TRUE(with("0.3", true).warnings.empty());
    EXPECT_TRUE(with("0.4", false).warnings.empty());
}

TEST(InMemory, LuaModuleImport) {
    auto r = compile_in_memory(
        files({
            { "helpers.lua",
              "function dbl(x) return x * 2 end\n" },
            { "main.cadml",
              "version 0.1\nimport \"helpers.lua\"\n"
              "<part><extrude height=\"{helpers.dbl(5)}\">"
              "<rect width=\"1\" height=\"1\"/></extrude></part>" },
        }),
        "main.cadml");
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    // The Lua call is evaluated eagerly at bundle time → 10 lands literal.
    EXPECT_NE(r.flat_text.find("height=\"10\""), std::string::npos);
}

// ─── Security: traversal is structurally rejected ───────────────────

TEST(InMemory, ParentEscapeRejected) {
    auto r = compile_in_memory(
        files({
            { "main.cadml",
              "version 0.1\nimport \"../../etc/passwd\"\n<part/>" },
        }),
        "main.cadml");
    EXPECT_FALSE(r.ok());
    bool found = false;
    for (const auto& e : r.errors)
        if (e.message.find("outside the project root") != std::string::npos)
            found = true;
    EXPECT_TRUE(found) << "../ escape must be refused";
}

TEST(InMemory, RootAnchoredImportRejected) {
    auto r = compile_in_memory(
        files({
            { "main.cadml",
              "version 0.1\nimport \"/etc/passwd\"\n<part/>" },
        }),
        "main.cadml");
    EXPECT_FALSE(r.ok());
}

// ─── Security: <stl src> reuses the import containment guards ───────
// Regression pins for resolve_stl_imports — these all work by reusing
// resolve_import_key / key_escapes_root and the provider size cap, and
// must keep failing closed if that plumbing is ever refactored.

TEST(InMemory, StlAbsolutePathRejected) {
    auto r = compile_in_memory(
        files({
            { "main.cadml",
              "version 0.2\n<part><stl src=\"/etc/passwd\"/></part>" },
        }),
        "main.cadml");
    EXPECT_FALSE(r.ok());
    bool found = false;
    for (const auto& e : r.errors)
        if (e.category == CompileError::Import &&
            e.message.find("absolute paths are not permitted")
                != std::string::npos) found = true;
    EXPECT_TRUE(found) << "absolute <stl src> must be refused before any read";
}

TEST(InMemory, StlParentEscapeRejected) {
    auto r = compile_in_memory(
        files({
            { "main.cadml",
              "version 0.2\n<part><stl src=\"../../escape.stl\"/></part>" },
        }),
        "main.cadml");
    EXPECT_FALSE(r.ok());
    bool found = false;
    for (const auto& e : r.errors)
        if (e.category == CompileError::Import &&
            e.message.find("outside the project root") != std::string::npos)
            found = true;
    EXPECT_TRUE(found) << "../ escape in <stl src> must be refused";
}

TEST(InMemory, StlOversizeSourceRejected) {
    // One byte over kMaxSourceBytes: the provider reports too_large and
    // the bundler surfaces the size limit instead of embedding 64 MiB.
    auto r = compile_in_memory(
        files({
            { "big.stl", std::string(cadml::kMaxSourceBytes + 1, 's') },
            { "main.cadml",
              "version 0.2\n<part><stl src=\"big.stl\"/></part>" },
        }),
        "main.cadml");
    EXPECT_FALSE(r.ok());
    bool found = false;
    for (const auto& e : r.errors)
        if (e.category == CompileError::Import &&
            e.message.find("size limit") != std::string::npos) found = true;
    EXPECT_TRUE(found) << "oversize <stl src> must be refused, not embedded";
}

TEST(InMemory, StlFlatOutputRecompilesClean) {
    // The bundler emits <stl data=… src="file:line:col"> where `src` is
    // the source-map back-reference every flat element carries — the
    // mesh source was already lowered into `data`. Re-compiling the flat
    // output must not read the back-reference as a second mesh source
    // (spec §10.7 idempotence; the parser strips back-reference-shaped
    // values from StlAttrs.src).
    auto r = compile_in_memory(
        files({
            { "cube.stl", "facet vertex 0 0 0; resolution just embeds it" },
            { "main.cadml",
              "version 0.2\n<part><stl src=\"cube.stl\"/></part>" },
        }),
        "main.cadml");
    ASSERT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    auto r2 = compile_string(r.flat_text);
    EXPECT_TRUE(r2.ok()) << (r2.errors.empty() ? "" : r2.errors[0].message);
}

// ─── Spec versions across imports (§15.3) ───────────────────────────

TEST(InMemory, ImportRequiringNewerSpecRejected) {
    // A 0.1 entry importing a 0.2 file: the flat output would declare
    // 0.1 yet contain 0.2 vocabulary, so it must be refused at the
    // import site with a pointer at the fix.
    auto r = compile_in_memory(
        files({
            { "mesh.cadml",
              "version 0.2\n<part name=\"m\"><stl data=\"AAAA\"/></part>" },
            { "main.cadml",
              "version 0.1\nimport \"mesh.cadml\"\n"
              "<part name=\"p\"><mesh/></part>" },
        }),
        "main.cadml");
    ASSERT_FALSE(r.ok());
    bool found = false;
    for (const auto& e : r.errors)
        if (e.message.find("newer spec") != std::string::npos) found = true;
    EXPECT_TRUE(found) << "0.1 entry must not import a 0.2 file";
}

TEST(InMemory, ImportOfOlderSpecFileAccepted) {
    // A 0.2 entry importing a 0.1 library is fine — 0.1 vocabulary is a
    // strict subset of 0.2's.
    auto r = compile_in_memory(
        files({
            { "lib.cadml",
              "version 0.1\n<part name=\"l\"><circle r=\"2\"/></part>" },
            { "main.cadml",
              "version 0.2\nimport \"lib.cadml\" as lib\n"
              "<part name=\"p\"><lib/></part>" },
        }),
        "main.cadml");
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
}

TEST(InMemory, OlderImportUsingNewerReservedDefNameRejected) {
    // The flat output declares the ENTRY's version. A 0.1 library may
    // legally name a def `stl` (§15.2), but merged under a 0.2 entry
    // that def would serialize as `<def name="stl">` in a file declaring
    // 0.2 — where the name re-parses as the built-in, so the compile
    // must fail rather than emit an artifact that cannot re-parse.
    auto r = compile_in_memory(
        files({
            { "lib.cadml",
              "version 0.1\n"
              "<def name=\"stl\"><extrude height=\"1\">"
              "<circle r=\"1\"/></extrude></def>\n"
              "<part name=\"l\"><stl/></part>" },
            { "main.cadml",
              "version 0.2\nimport \"lib.cadml\" as lib\n"
              "<part name=\"p\"><lib/></part>" },
        }),
        "main.cadml");
    ASSERT_FALSE(r.ok());
    bool found = false;
    for (const auto& e : r.errors)
        if (e.message.find("collides with a built-in element name of the"
                           " entry document's spec version 0.2")
                != std::string::npos)
            found = true;
    EXPECT_TRUE(found)
        << "0.1 import's `stl` namespace must be rejected under a 0.2 entry";
}

TEST(InMemory, OlderImportUsingNewerReservedAliasRejected) {
    // Same rule via an import alias: a 0.1 file may alias an import as
    // `stl` (§15.2); under a 0.2 entry that alias becomes a def named
    // `stl` in the merged document and must be rejected.
    auto r = compile_in_memory(
        files({
            { "thing.cadml",
              "version 0.1\n<part name=\"t\"><circle r=\"1\"/></part>" },
            { "lib.cadml",
              "version 0.1\nimport \"thing.cadml\" as stl\n"
              "<part name=\"l\"><stl/></part>" },
            { "main.cadml",
              "version 0.2\nimport \"lib.cadml\" as lib\n"
              "<part name=\"p\"><lib/></part>" },
        }),
        "main.cadml");
    ASSERT_FALSE(r.ok());
    bool found = false;
    for (const auto& e : r.errors)
        if (e.message.find("collides with a built-in") != std::string::npos)
            found = true;
    EXPECT_TRUE(found);
}

TEST(InMemory, OlderImportWithUnreservedNamesStillAcceptedUnderNewerEntry) {
    // Control for the two tests above: a 0.1 import whose namespace
    // avoids newer-reserved names composes cleanly into a 0.2 entry,
    // and the flat output re-parses (compiles) clean.
    auto r = compile_in_memory(
        files({
            { "lib.cadml",
              "version 0.1\n"
              "<def name=\"widget\"><extrude height=\"1\">"
              "<circle r=\"1\"/></extrude></def>\n"
              "<part name=\"l\"><widget/></part>" },
            { "main.cadml",
              "version 0.2\nimport \"lib.cadml\" as lib\n"
              "<part name=\"p\"><lib/></part>" },
        }),
        "main.cadml");
    ASSERT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    auto r2 = compile_string(r.flat_text);
    EXPECT_TRUE(r2.ok()) << (r2.errors.empty() ? "" : r2.errors[0].message);
}

// ─── Cycle detection works through the in-memory provider ───────────

TEST(InMemory, CircularImportDetected) {
    auto r = compile_in_memory(
        files({
            { "a.cadml", "version 0.1\nimport \"b.cadml\"\n<part><b/></part>" },
            { "b.cadml", "version 0.1\nimport \"a.cadml\"\n<part><a/></part>" },
        }),
        "a.cadml");
    EXPECT_FALSE(r.ok());
    bool found = false;
    for (const auto& e : r.errors)
        if (e.message.find("circular import") != std::string::npos) found = true;
    EXPECT_TRUE(found);
}

// ─── Parity with compile_string on the single-file case ─────────────

TEST(InMemory, ParityWithCompileStringSingleFile) {
    const std::string src =
        "version 0.1\n"
        "param r = 4\n"
        "<part name=\"p\"><extrude height=\"10\"><circle r=\"{r}\"/></extrude></part>";

    // compile_string (no base_dir) and compile_in_memory should produce
    // identical geometry. The <sources> path differs ("<entry>" vs the
    // map key), so compare the body after the sources block.
    auto a = compile_string(src);
    auto b = compile_in_memory(files({ { "p.cadml", src } }), "p.cadml");
    ASSERT_TRUE(a.ok()) << (a.errors.empty() ? "" : a.errors[0].message);
    ASSERT_TRUE(b.ok()) << (b.errors.empty() ? "" : b.errors[0].message);

    auto body = [](const std::string& s) {
        const auto pos = s.find("<part");
        return pos == std::string::npos ? s : s.substr(pos);
    };
    EXPECT_EQ(body(a.flat_text), body(b.flat_text));
}

// ─── texture="…" inlining (spec 0.3 §5.1) ────────────────────────────

namespace {
const std::string kPngBytes = std::string("\x89PNG\r\n\x1a\n", 8) + "fake";
}

TEST(InMemory, TexturePathInlinedAsDataAndType) {
    auto r = compile_in_memory(
        files({
            { "textures/grass.PNG", kPngBytes },
            { "main.cadml",
              "version 0.3\n"
              "<part name=\"lawn\" texture=\"textures/grass.PNG\""
              " texture-scale=\"200\"><circle r=\"1\"/></part>" },
        }),
        "main.cadml");
    ASSERT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    // Lowered: src cleared, bytes embedded, MIME derived from the
    // (case-insensitive) extension, scale carried through.
    const auto& pa = std::get<cadml::PartAttrs>(r.document.nodes[0].attrs);
    EXPECT_TRUE(pa.texture.src.empty());
    EXPECT_EQ(pa.texture.type, "image/png");
    EXPECT_EQ(pa.texture.scale_expr, "200");
    EXPECT_EQ(cadml::base64_decode(pa.texture.data), kPngBytes);
    EXPECT_EQ(r.flat_text.find("texture=\""), std::string::npos)
        << "flat output must not reference the external file";
    EXPECT_NE(r.flat_text.find("texture-type=\"image/png\""),
              std::string::npos);
    // Flat output is self-contained: recompiling it needs no files.
    auto r2 = compile_string(r.flat_text);
    EXPECT_TRUE(r2.ok()) << (r2.errors.empty() ? "" : r2.errors[0].message);
}

TEST(InMemory, TextureJpegExtensionMapsToJpegMime) {
    auto r = compile_in_memory(
        files({
            { "oak.jpeg", "\xff\xd8\xff" "jpeg bytes" },
            { "main.cadml",
              "version 0.3\n<part texture=\"oak.jpeg\"/>" },
        }),
        "main.cadml");
    ASSERT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    const auto& pa = std::get<cadml::PartAttrs>(r.document.nodes[0].attrs);
    EXPECT_EQ(pa.texture.type, "image/jpeg");
}

TEST(InMemory, TextureMustBeTheImageItsNameSays) {
    auto compile = [](const char* name, const std::string& bytes) {
        return compile_in_memory(
            files({
                { name, bytes },
                { "main.cadml", std::string("version 0.3\n<part texture=\"") +
                                    name + "\"/>" },
            }),
            "main.cadml");
    };
    for (const auto& r : { compile("notes.png", "version 0.4\nsecret"),
                           compile("oak.jpg", kPngBytes),
                           compile("empty.png", "") }) {
        ASSERT_EQ(r.errors.size(), 1u);
        EXPECT_NE(r.errors[0].message.find("is not a "), std::string::npos);
        EXPECT_TRUE(r.flat_text.empty());
    }
}

TEST(InMemory, TextureResolvesRelativeToAuthoringFile) {
    // Like imports and <stl src>, the path is relative to the file that
    // authored the element, not the entry file.
    auto r = compile_in_memory(
        files({
            { "lib/plank.cadml",
              "version 0.3\n<part name=\"plank\" texture=\"wood.png\">"
              "<extrude height=\"1\"><circle r=\"1\"/></extrude></part>" },
            { "lib/wood.png", kPngBytes },
            { "main.cadml",
              "version 0.3\nimport \"lib/plank.cadml\"\n"
              "<part name=\"deck\"><plank/></part>" },
        }),
        "main.cadml");
    ASSERT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    // The imported part became a <def>; its texture rides along as the
    // carrier the engine reads when the host part has none.
    bool def_has_texture = false;
    for (const auto& n : r.document.nodes) {
        if (n.dead || n.type != cadml::NodeType::Def) continue;
        const auto& da = std::get<cadml::DefAttrs>(n.attrs);
        if (da.name == "plank" && !da.texture.data.empty() &&
            da.texture.type == "image/png") def_has_texture = true;
    }
    EXPECT_TRUE(def_has_texture);
}

TEST(InMemory, TextureAbsolutePathRejected) {
    auto r = compile_in_memory(
        files({ { "main.cadml",
                  "version 0.3\n<part texture=\"/etc/passwd.png\"/>" } }),
        "main.cadml");
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.errors[0].category, CompileError::Import);
    EXPECT_NE(r.errors[0].message.find("absolute paths"), std::string::npos);
}

TEST(InMemory, TextureEscapePathRejected) {
    auto r = compile_in_memory(
        files({ { "main.cadml",
                  "version 0.3\n<part texture=\"../../escape.png\"/>" } }),
        "main.cadml");
    ASSERT_FALSE(r.ok());
    EXPECT_NE(r.errors[0].message.find("outside the project root"),
              std::string::npos);
}

TEST(InMemory, TextureUnsupportedExtensionRejected) {
    auto r = compile_in_memory(
        files({
            { "grass.gif", "gif bytes" },
            { "main.cadml", "version 0.3\n<part texture=\"grass.gif\"/>" },
        }),
        "main.cadml");
    ASSERT_FALSE(r.ok());
    EXPECT_NE(r.errors[0].message.find("not a supported image format"),
              std::string::npos);
}

TEST(InMemory, TextureMissingFileRejected) {
    auto r = compile_in_memory(
        files({ { "main.cadml", "version 0.3\n<part texture=\"nope.png\"/>" } }),
        "main.cadml");
    ASSERT_FALSE(r.ok());
    EXPECT_NE(r.errors[0].message.find("cannot find referenced file"),
              std::string::npos);
}

TEST(InMemory, TextureOversizeRejected) {
    // Images have their own (smaller) cap than sources: kMaxTextureBytes.
    auto r = compile_in_memory(
        files({
            { "big.png", std::string(cadml::kMaxTextureBytes + 1, 'p') },
            { "main.cadml", "version 0.3\n<part texture=\"big.png\"/>" },
        }),
        "main.cadml");
    ASSERT_FALSE(r.ok());
    EXPECT_NE(r.errors[0].message.find("size limit"), std::string::npos);
    EXPECT_EQ(r.flat_text.find("texture-data"), std::string::npos)
        << "oversize image must be refused, not embedded";
}

TEST(InMemory, ATextureFileMustBeTheImageItsNameSays) {
    const auto with = [](const std::string& name, const std::string& bytes) {
        return compile_in_memory(
            files({
                { name, bytes },
                { "main.cadml",
                  "version 0.3\n<part name=\"p\" texture=\"" + name + "\">"
                  "<extrude height=\"1\"><circle r=\"1\"/></extrude></part>" },
            }),
            "main.cadml");
    };
    for (const auto& [name, bytes] :
         std::vector<std::pair<std::string, std::string>>{
             { "notes.png", "secret text" },
             { "photo.jpg", kPngBytes },
             { "empty.png", "" } }) {
        const auto r = with(name, bytes);
        ASSERT_EQ(r.errors.size(), 1u) << name;
        EXPECT_NE(r.errors[0].message.find("is not a "), std::string::npos);
        EXPECT_EQ(r.flat_text.find("texture-data"), std::string::npos);
    }
    EXPECT_TRUE(with("photo.jpeg",
                     std::string("\xff\xd8\xff\xe0", 4) + "fake").ok());
}

TEST(InMemory, TextureInSpec02ImportIsVocabularyError) {
    // A 0.2 library carrying `texture` is a stale declaration in the
    // library, reported as such rather than resolved.
    auto r = compile_in_memory(
        files({
            { "grass.png", kPngBytes },
            { "main.cadml",
              "version 0.2\n<part texture=\"grass.png\"><circle r=\"1\"/></part>" },
        }),
        "main.cadml");
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.errors[0].category, CompileError::Vocabulary);
    EXPECT_NE(r.errors[0].message.find("since spec version 0.3"),
              std::string::npos);
}

// ─── Only CADML, Lua and STL files may be read ──────────────────────

TEST(InMemory, FilesThatAreNotStlAreNeverEmbedded) {
    const std::string secret = "TOKEN=hunter2";
    for (const std::string name : { ".env", "id_rsa", "notes.stl.txt",
                                    ".stl", "fake.stl" }) {
        auto r = compile_in_memory(
            files({
                { name, secret },
                { "main.cadml",
                  "version 0.3\n<part><stl src=\"" + name + "\"/></part>" },
            }),
            "main.cadml");
        ASSERT_FALSE(r.ok()) << name;
        EXPECT_EQ(r.errors[0].category, CompileError::Import);
        EXPECT_EQ(r.errors[0].message.find("hunter2"), std::string::npos);
        EXPECT_EQ(r.flat_text.find("data="), std::string::npos) << name;
    }
}

TEST(InMemory, BinaryStlWithUpperCaseExtensionIsEmbedded) {
    std::string stl(84 + 50, '\0');
    stl[80] = 1;
    auto r = compile_in_memory(
        files({
            { "CUBE.STL", stl },
            { "main.cadml", "version 0.3\n<part><stl src=\"CUBE.STL\"/></part>" },
        }),
        "main.cadml");
    ASSERT_TRUE(r.ok()) << r.errors[0].message;
    EXPECT_NE(r.flat_text.find("data="), std::string::npos);
}

TEST(InMemory, ImportOfOtherFilesDoesNotQuoteThem) {
    for (const std::string name : { ".env", "id_rsa", "secrets.txt" }) {
        auto r = compile_in_memory(
            files({
                { name, "TOKEN=hunter2" },
                { "main.cadml", "version 0.3\nimport \"" + name +
                                    "\" as e\n<part name=\"p\"/>" },
            }),
            "main.cadml");
        ASSERT_FALSE(r.ok()) << name;
        for (const auto& e : r.errors) {
            EXPECT_EQ(e.message.find("hunter2"), std::string::npos);
        }
        EXPECT_NE(r.errors[0].message.find("is not a .cadml or .lua file"),
                  std::string::npos);
    }
}

TEST(InMemory, WindowsLineEndsCompileToTheSameText) {
    const std::string lua  = "-- a\nfunction w()\n  return 2\nend\n";
    const std::string main = "version 0.4\ndescription \"d\"\nimport \"m.lua\" as m\n\n"
                             "<script lang=\"lua\"><![CDATA[\nfunction h()\n"
                             "  return 3\nend\n]]></script>\n"
                             "<part name=\"p\">\n  <extrude height=\"{h()}\">\n"
                             "    <circle r=\"{m.w()}\"/>\n  </extrude>\n</part>\n";
    const auto windows = [](const std::string& text) {
        std::string out;
        for (const char c : text) {
            if (c == '\n') out += '\r';
            out += c;
        }
        return out;
    };
    CompileOptions opts;
    opts.include_source_map = false;   // it holds a hash of each file
    const auto unix_text = compile_in_memory(
        files({ { "m.lua", lua }, { "main.cadml", main } }), "main.cadml", opts);
    const auto windows_text = compile_in_memory(
        files({ { "m.lua", windows(lua) }, { "main.cadml", windows(main) } }),
        "main.cadml", opts);
    ASSERT_TRUE(unix_text.ok()) << unix_text.errors[0].message;
    ASSERT_TRUE(windows_text.ok()) << windows_text.errors[0].message;
    EXPECT_EQ(windows_text.flat_text, unix_text.flat_text);
    EXPECT_EQ(windows_text.flat_text.find('\r'), std::string::npos);
}

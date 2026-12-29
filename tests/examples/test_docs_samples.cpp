// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

// Every whole file printed in the documentation must compile as printed.
//
// A fenced block of a .md file is a whole file when its first line is
// `version ...`, or names the file: `# file: bolt.cadml` (`-- file: x.lua`
// in Lua). Named files of one page are written side by side, so that they
// can import each other. A sample that is there to show a mistake has the
// line `# wrong` next, and must then not compile clean. Every other block
// is a fragment and is not looked at.

#include <cadml/compile/bundler.hpp>
#include <cadml/engine/flat_evaluator.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

struct Sample {
    std::string name;        // file name it is written as
    int         line = 0;    // of the first line of the block
    bool        wrong = false;
    std::string text;
};

std::string trimmed(const std::string& s) {
    std::size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

bool starts_with(const std::string& s, const char* prefix) {
    return s.rfind(prefix, 0) == 0;
}

// The whole files among the fenced blocks of one page.
std::vector<Sample> samples_of(const fs::path& page) {
    std::vector<Sample> out;
    std::ifstream in(page);
    std::string raw;
    std::vector<std::string> block;
    bool inside = false;
    int line_no = 0, first = 0;

    const auto finish = [&] {
        std::size_t i = 0;
        while (i < block.size() && trimmed(block[i]).empty()) ++i;
        if (i == block.size()) return;
        Sample s;
        s.line = first + static_cast<int>(i);
        std::string head = trimmed(block[i]);
        for (const char* mark : { "# file: ", "-- file: " }) {
            if (starts_with(head, mark)) s.name = head.substr(std::string(mark).size());
        }
        std::size_t next = i + (s.name.empty() ? 0 : 1);
        while (next < block.size() && trimmed(block[next]).empty()) ++next;
        if (next < block.size() && starts_with(trimmed(block[next]), "# wrong")) {
            s.wrong = true;
            ++next;
            while (next < block.size() && trimmed(block[next]).empty()) ++next;
        }
        const bool whole = next < block.size() &&
                           starts_with(trimmed(block[next]), "version ");
        if (s.name.empty() && !whole) return;
        if (s.name.empty()) s.name = "line-" + std::to_string(s.line) + ".cadml";
        for (; i < block.size(); ++i) s.text += block[i] + "\n";
        out.push_back(std::move(s));
    };

    while (std::getline(in, raw)) {
        ++line_no;
        if (!raw.empty() && raw.back() == '\r') raw.pop_back();
        const bool fence = starts_with(trimmed(raw), "```");
        if (!inside && fence) {
            inside = true;
            first = line_no + 1;
            block.clear();
        } else if (inside && fence) {
            inside = false;
            finish();
        } else if (inside) {
            block.push_back(raw);
        }
    }
    return out;
}

std::vector<fs::path> pages() {
    std::vector<fs::path> out;
    const fs::path root{ CADML_SOURCE_DIR };
    std::error_code ec;
    for (const char* dir : { "docs", "docs/spec" }) {
        for (const auto& entry : fs::directory_iterator(root / dir, ec)) {
            if (entry.path().extension() == ".md") out.push_back(entry.path());
        }
    }
    for (const char* page : { "README.md", "examples/README.md",
                              "src/wasm/README.md", "web/README.md" }) {
        if (fs::is_regular_file(root / page, ec)) out.push_back(root / page);
    }
    std::sort(out.begin(), out.end());
    return out;
}

// What compiling and building `file` reports, one finding per line.
std::string findings(const fs::path& file) {
    std::ostringstream out;
    const auto compiled = cadml::compile::compile_file(file);
    for (const auto& e : compiled.errors)   out << "error: " << e.message << "\n";
    for (const auto& w : compiled.warnings) out << "warning: " << w.message << "\n";
    if (!compiled.ok()) return out.str();
    const auto built = cadml::engine::evaluate_flat(compiled.document);
    for (const auto& e : built.errors)   out << "error: " << e.message << "\n";
    for (const auto& w : built.warnings) out << "warning: " << w.message << "\n";
    if (built.ok() && built.parts.empty()) out << "error: no part\n";
    return out.str();
}

class DocSamples : public testing::TestWithParam<fs::path> {};

TEST_P(DocSamples, WholeFilesCompileAsPrinted) {
    const fs::path page = GetParam();
    const auto samples = samples_of(page);

    const fs::path dir = fs::temp_directory_path() / "cadml-doc-samples" /
                         page.stem();
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    for (const auto& s : samples) {
        fs::create_directories((dir / s.name).parent_path(), ec);
        std::ofstream(dir / s.name, std::ios::binary) << s.text;
    }

    for (const auto& s : samples) {
        if (fs::path(s.name).extension() != ".cadml") continue;
        const std::string found = findings(dir / s.name);
        const std::string where = page.filename().string() + ":" +
                                  std::to_string(s.line) + " (" + s.name + ")";
        if (s.wrong) {
            EXPECT_FALSE(found.empty())
                << where << " is marked `# wrong` and compiles clean";
        } else {
            EXPECT_TRUE(found.empty()) << where << "\n" << found;
        }
    }
    fs::remove_all(dir, ec);
}

// The pages that teach by whole files must keep some.
TEST(DocSamplesFound, ThePagesThatTeachHaveWholeFiles) {
    const fs::path docs = fs::path{ CADML_SOURCE_DIR } / "docs";
    EXPECT_GE(samples_of(docs / "cookbook.md").size(), 5u);
    EXPECT_GE(samples_of(docs / "writing-cadml.md").size(), 1u);
    EXPECT_GE(samples_of(docs / "upgrading-to-0.4.md").size(), 1u);
}

struct PageNamer {
    template <class ParamInfo>
    std::string operator()(const ParamInfo& info) const {
        auto name = info.param.parent_path().filename().string() + "_" +
                    info.param.stem().string();
        for (char& c : name) if (!std::isalnum(static_cast<unsigned char>(c))) c = '_';
        return name;
    }
};

INSTANTIATE_TEST_SUITE_P(Docs, DocSamples, testing::ValuesIn(pages()),
                         PageNamer{});

}  // namespace

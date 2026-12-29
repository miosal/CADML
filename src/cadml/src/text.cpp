// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include <cadml/text.hpp>

#include <algorithm>
#include <array>
#include <cstddef>

namespace cadml {

namespace {

// Bytes of the UTF-8 sequence that starts at `i`, or 0 if none does:
// overlong forms, surrogates and values past U+10FFFF are not UTF-8.
std::size_t sequence_at(std::string_view text, std::size_t i) {
    const auto byte = [&](std::size_t k) {
        return k < text.size() ? static_cast<unsigned char>(text[k]) : 0u;
    };
    const auto tail = [&](std::size_t k) { return (byte(k) & 0xC0) == 0x80; };
    const unsigned c = byte(i);
    if (c < 0x80) return 1;
    if (c >= 0xC2 && c <= 0xDF) return tail(i + 1) ? 2 : 0;
    if (c >= 0xE0 && c <= 0xEF) {
        const unsigned low = c == 0xE0 ? 0xA0 : 0x80;
        const unsigned high = c == 0xED ? 0x9F : 0xBF;
        const bool ok = byte(i + 1) >= low && byte(i + 1) <= high && tail(i + 2);
        return ok ? 3 : 0;
    }
    if (c >= 0xF0 && c <= 0xF4) {
        const unsigned low = c == 0xF0 ? 0x90 : 0x80;
        const unsigned high = c == 0xF4 ? 0x8F : 0xBF;
        const bool ok = byte(i + 1) >= low && byte(i + 1) <= high &&
                        tail(i + 2) && tail(i + 3);
        return ok ? 4 : 0;
    }
    return 0;
}

// Length in bytes of what stands at `i` if no CADML file needs it, or 0:
// a control character, a byte that is not UTF-8, or one of the code points
// XML does not allow (U+FFFE, U+FFFF).
std::size_t control_at(std::string_view text, std::size_t i) {
    const auto c = static_cast<unsigned char>(text[i]);
    if (c == '\t' || c == '\n' || c == '\r') return 0;
    if (c < 0x20 || c == 0x7F) return 1;
    if (c < 0x80) return 0;
    const std::size_t length = sequence_at(text, i);
    if (length == 0) return 1;
    const auto next = static_cast<unsigned char>(text[i + 1]);
    if (c == 0xC2 && next <= 0x9F) return 2;
    if (c == 0xEF && next == 0xBF &&
        static_cast<unsigned char>(text[i + 2]) >= 0xBE) {
        return 3;
    }
    return 0;
}

void append_hex(std::string& out, unsigned value) {
    static constexpr char kDigits[] = "0123456789abcdef";
    out += kDigits[(value >> 4) & 0xF];
    out += kDigits[value & 0xF];
}

bool is_hex_digit(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
           (c >= 'A' && c <= 'F');
}

char lower(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

// The names the engine's colour table knows, each between two spaces.
constexpr std::string_view kColorNames =
    " aqua black blue cyan fuchsia gray green grey lime magenta maroon"
    " navy olive orange purple red silver teal white yellow ";

// Edits (insert, delete, replace) that turn `a` into `b`. Both are short.
std::size_t edit_distance(std::string_view a, std::string_view b) {
    std::array<std::size_t, 33> row{};
    for (std::size_t j = 0; j <= b.size(); ++j) row[j] = j;
    for (std::size_t i = 1; i <= a.size(); ++i) {
        std::size_t diagonal = row[0];
        row[0] = i;
        for (std::size_t j = 1; j <= b.size(); ++j) {
            const std::size_t above = row[j];
            row[j] = std::min({ above + 1, row[j - 1] + 1,
                                diagonal + (a[i - 1] == b[j - 1] ? 0 : 1) });
            diagonal = above;
        }
    }
    return row[b.size()];
}

}  // namespace

std::string printable(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\n') { out += "\\n"; continue; }
        if (c == '\r') { out += "\\r"; continue; }
        if (c == '\t') { out += "\\t"; continue; }
        const std::size_t length = control_at(text, i);
        if (length == 0) {
            const std::size_t whole = sequence_at(text, i);
            out.append(text.substr(i, whole));
            i += whole - 1;
            continue;
        }
        // U+0080 to U+009F are shown by their number, other bytes as bytes.
        const bool c1 = length == 2;
        for (std::size_t k = c1 ? 1 : 0; k < length; ++k) {
            out += "\\x";
            append_hex(out, static_cast<unsigned char>(text[i + k]));
        }
        i += length - 1;
    }
    return out;
}

bool has_control_characters(std::string_view text) {
    for (std::size_t i = 0; i < text.size(); i += std::max<std::size_t>(
                                                 1, sequence_at(text, i))) {
        if (control_at(text, i) != 0) return true;
    }
    return false;
}

std::string without_control_characters(std::string_view text) {
    std::string out(text);
    for (std::size_t i = 0; i < out.size();) {
        const std::size_t bad = control_at(out, i);
        for (std::size_t n = 0; n < bad; ++n) out[i + n] = ' ';
        i += bad ? bad : sequence_at(out, i);
    }
    return out;
}

bool is_name(std::string_view text) {
    if (text.empty() || text[0] < 'a' || text[0] > 'z') return false;
    for (const char c : text) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                        c == '-';
        if (!ok) return false;
    }
    return true;
}

bool is_color(std::string_view text) {
    if (text.empty()) return false;
    if (text[0] == '#') {
        if (text.size() != 4 && text.size() != 7) return false;
        for (const char c : text.substr(1)) {
            if (!is_hex_digit(c)) return false;
        }
        return true;
    }
    std::string name = " ";
    for (const char c : text) {
        if (c == ' ') return false;
        name += lower(c);
    }
    name += ' ';
    return kColorNames.find(name) != std::string_view::npos;
}

std::string_view color_names() {
    return kColorNames.substr(1, kColorNames.size() - 2);
}

std::string_view nearest_name(std::string_view name,
                              std::span<const std::string_view> candidates) {
    if (name.empty() || name.size() > 32) return {};
    std::string_view best;
    std::size_t best_distance = 3;      // two edits at most
    for (const auto candidate : candidates) {
        if (candidate.size() > 32) continue;
        const bool shortened = candidate.starts_with(name) ||
                               name.starts_with(candidate);
        const std::size_t distance =
            shortened ? 1 : edit_distance(name, candidate);
        // Half a short name changed is another name.
        if (distance < best_distance &&
            (shortened || distance * 2 <= std::min(name.size(), candidate.size()))) {
            best = candidate;
            best_distance = distance;
        }
    }
    return best;
}

}  // namespace cadml

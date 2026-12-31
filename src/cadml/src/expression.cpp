// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include <cadml/expression.hpp>

#include <cadml/constants.hpp>
#include <cadml/text.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace cadml {

namespace {

constexpr double kDegToRad = kPi / 180.0;
constexpr double kRadToDeg = 180.0 / kPi;

using Kind = ExpressionError::Kind;

struct Failure : std::runtime_error {
    Kind kind;
    explicit Failure(const std::string& message, Kind k = Kind::Other)
        : std::runtime_error(message), kind(k) {}
};

enum class TokenType {
    Number, Identifier,
    Plus, Minus, Star, Slash, Percent,
    LParen, RParen, Comma, Dot,
    End
};

struct Token {
    TokenType type = TokenType::End;
    double number = 0;
    std::string ident;     // owned (we may join dotted segments)
    std::size_t begin = 0; // where it is in the source
    std::size_t end = 0;
};

// Thrown across the parser stack when a function returns a string. The
// numeric parser propagates it up so that evaluate() can return it.
struct StringResult : std::exception {
    std::string function;
    std::string value;
    StringResult(std::string f, std::string v)
        : function(std::move(f)), value(std::move(v)) {}
    const char* what() const noexcept override { return "string result"; }
};

// Characters people reach for from other languages get told what CADML
// has instead.
std::string unexpected_character(char ch) {
    switch (ch) {
        case '^':
            return "`^` is not an operator; write pow(a, b)";
        case '<': case '>': case '=': case '!': case '?': case ':':
        case '&': case '|':
            return std::string("`") + ch + "` is not an operator:"
                   " expressions have no comparisons or conditions; use"
                   " min(), max() or a script function";
        default:
            return std::string("unexpected character '") + ch +
                   "' in expression";
    }
}

class Tokenizer {
public:
    explicit Tokenizer(std::string_view s) : src_(s) {}

    Token next() {
        skip_whitespace();
        Token t;
        t.begin = pos_;
        if (pos_ < src_.size()) read(t);
        t.end = pos_;
        return t;
    }

    std::string_view text(std::size_t begin, std::size_t end) const {
        return src_.substr(begin, end - begin);
    }

    // Step over a character that next() refused.
    void skip() { ++pos_; }

    std::size_t size() const { return src_.size(); }

private:
    std::string_view src_;
    std::size_t      pos_ = 0;

    void read(Token& t) {
        const char ch = src_[pos_];
        switch (ch) {
            case '+': ++pos_; t.type = TokenType::Plus;    return;
            case '-': ++pos_; t.type = TokenType::Minus;   return;
            case '*': ++pos_; t.type = TokenType::Star;    return;
            case '/': ++pos_; t.type = TokenType::Slash;   return;
            case '%': ++pos_; t.type = TokenType::Percent; return;
            case '(': ++pos_; t.type = TokenType::LParen;  return;
            case ')': ++pos_; t.type = TokenType::RParen;  return;
            case ',': ++pos_; t.type = TokenType::Comma;   return;
            case '.':
                // A standalone `.` is the dot operator; `.5` starts a
                // number. Distinguish by lookahead.
                if (pos_ + 1 < src_.size() &&
                    std::isdigit(static_cast<unsigned char>(src_[pos_ + 1]))) {
                    read_number(t);
                    return;
                }
                ++pos_; t.type = TokenType::Dot; return;
            default: break;
        }

        if (std::isdigit(static_cast<unsigned char>(ch))) {
            read_number(t);
        } else if (std::isalpha(static_cast<unsigned char>(ch)) || ch == '_') {
            read_identifier(t);
        } else {
            throw Failure(unexpected_character(ch));
        }
    }

    void skip_whitespace() {
        while (pos_ < src_.size() &&
               std::isspace(static_cast<unsigned char>(src_[pos_]))) {
            ++pos_;
        }
    }

    void read_number(Token& t) {
        const std::size_t start = pos_;
        while (pos_ < src_.size() &&
               (std::isdigit(static_cast<unsigned char>(src_[pos_])) ||
                src_[pos_] == '.')) {
            ++pos_;
        }
        if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) {
                ++pos_;
            }
            while (pos_ < src_.size() &&
                   std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
                ++pos_;
            }
        }
        // parse_double_strict keeps the host's LC_NUMERIC (e.g. de_DE
        // comma-decimal) from silently truncating `0.5` to `0`.
        const auto text = src_.substr(start, pos_ - start);
        const auto v = cadml::parse_double_strict(text);
        t.type = TokenType::Number;
        if (v) {
            t.number = *v;
        } else if (std::count(text.begin(), text.end(), '.') > 1) {
            throw Failure("`" + std::string(text) + "` is not a number");
        } else if (text.find("e-") == std::string_view::npos &&
                   text.find("E-") == std::string_view::npos) {
            throw Failure("`" + std::string(text) + "` is too large for a"
                          " number");
        }   // else too small to tell from zero
    }

    void read_identifier(Token& t) {
        const std::size_t start = pos_;
        while (pos_ < src_.size()) {
            const char c = src_[pos_];
            if (std::isalnum(static_cast<unsigned char>(c)) || c == '_') {
                ++pos_;
                continue;
            }
            // Hyphen joins identifier components only when followed by
            // alphanumeric — distinguishes "max-thickness" (one identifier)
            // from "a - b" (two identifiers + minus).
            if (c == '-' && pos_ + 1 < src_.size() &&
                std::isalnum(static_cast<unsigned char>(src_[pos_ + 1]))) {
                ++pos_;
                continue;
            }
            break;
        }
        t.type = TokenType::Identifier;
        t.ident = std::string(src_.substr(start, pos_ - start));
    }
};

// Built-in math (degrees for trig).
struct Builtin {
    std::string_view name;
    std::size_t      arity;
    double (*call)(const double* args);
};

constexpr Builtin kBuiltins[] = {
    { "sin",   1, [](const double* a) { return std::sin(a[0] * kDegToRad); } },
    { "cos",   1, [](const double* a) { return std::cos(a[0] * kDegToRad); } },
    { "tan",   1, [](const double* a) { return std::tan(a[0] * kDegToRad); } },
    { "asin",  1, [](const double* a) { return std::asin(a[0]) * kRadToDeg; } },
    { "acos",  1, [](const double* a) { return std::acos(a[0]) * kRadToDeg; } },
    { "atan2", 2, [](const double* a) { return std::atan2(a[0], a[1]) * kRadToDeg; } },
    { "sqrt",  1, [](const double* a) { return std::sqrt(a[0]); } },
    { "abs",   1, [](const double* a) { return std::abs(a[0]); } },
    { "min",   2, [](const double* a) { return std::min(a[0], a[1]); } },
    { "max",   2, [](const double* a) { return std::max(a[0], a[1]); } },
    { "pow",   2, [](const double* a) { return std::pow(a[0], a[1]); } },
    { "floor", 1, [](const double* a) { return std::floor(a[0]); } },
    { "ceil",  1, [](const double* a) { return std::ceil(a[0]); } },
    { "round", 1, [](const double* a) { return std::round(a[0]); } },
};

// `sqrt(-1)`, as the author would write it.
std::string call_text(const std::string& name, const std::vector<double>& args) {
    std::string out = name + "(";
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (i) out += ", ";
        out += cadml::format_double_canonical(args[i], 6);
    }
    return out + ")";
}

// A value no part can be built from is an error where it arises, not a
// `nan` that later reads as a name.
double finite(double value, const std::string& what) {
    if (std::isnan(value)) {
        throw Failure("`" + what + "` has no real value");
    }
    if (std::isinf(value)) {
        throw Failure("`" + what + "` is too large for a number");
    }
    return value;
}

// How to read names. Evaluation looks them up; a syntax check accepts any
// name and calls nothing.
struct Names {
    const std::unordered_map<std::string, double>* params = nullptr;
    const ExternalFunctionCall* ext_func = nullptr;
    // Syntax check only: whether a name is declared in the file.
    const std::function<bool(std::string_view)>* declared = nullptr;

    bool check_only() const { return params == nullptr; }
};

class Parser {
public:
    Parser(std::string_view src, const Names& names)
        : tok_(src), names_(names) { advance(); }

    double parse_expression() {
        double result = parse_term();
        while (cur_.type == TokenType::Plus || cur_.type == TokenType::Minus) {
            const bool is_plus = cur_.type == TokenType::Plus;
            advance();
            const double rhs = parse_term();
            result = is_plus ? result + rhs : result - rhs;
        }
        return result;
    }

    // Where reading stopped: the end of the text, or what follows the
    // expression.
    std::size_t stopped_at() const {
        return cur_.type == TokenType::End ? tok_.size() : cur_.begin;
    }

    // Say what follows the expression, if anything does.
    void expect_end() const {
        if (cur_.type == TokenType::End) return;
        const auto here = std::string(tok_.text(cur_.begin, cur_.end));
        if (prev_.type == TokenType::Number &&
            cur_.type == TokenType::Identifier && prev_.end == cur_.begin) {
            throw Failure(
                "`" + std::string(tok_.text(prev_.begin, cur_.end)) + "`: a"
                " number cannot be followed by letters. There are no unit"
                " suffixes (lengths are in the file's `units`) and no"
                " hexadecimal numbers");
        }
        if (cur_.type == TokenType::Comma) {
            throw Failure("`,` cannot be used here; write a decimal with a"
                          " point, as in 1.5");
        }
        if (cur_.type == TokenType::RParen) {
            throw Failure("`)` has no matching `(`");
        }
        throw Failure(
            "`" + here + "` cannot follow `" +
            std::string(tok_.text(prev_.begin, prev_.end)) +
            "`; an operator is missing between them");
    }

private:
    Tokenizer tok_;
    Token     cur_{};
    Token     prev_{};
    const Names& names_;

    // SECURITY: brackets, calls and signs inside each other recurse, so
    // thousands of `(` would overflow the stack.
    int depth_ = 0;

    struct DepthGuard {
        int& d;
        explicit DepthGuard(int& depth) : d(depth) {
            if (++d > kMaxExpressionDepth) {
                throw Failure("brackets, calls or signs are more than " +
                              std::to_string(kMaxExpressionDepth) +
                              " deep; split the expression into params",
                              Kind::TooDeep);
            }
        }
        ~DepthGuard() { --d; }
    };

    void advance() {
        prev_ = std::move(cur_);
        cur_ = tok_.next();
    }

    double parse_term() {
        double result = parse_unary();
        while (cur_.type == TokenType::Star ||
               cur_.type == TokenType::Slash ||
               cur_.type == TokenType::Percent) {
            const auto op = cur_.type;
            advance();
            const double rhs = parse_unary();
            // A syntax check has no real values to divide by.
            const bool by_zero = rhs == 0.0 && !names_.check_only();
            switch (op) {
                case TokenType::Star:    result *= rhs; break;
                case TokenType::Slash:
                    if (by_zero) {
                        throw std::runtime_error(
                            "division by zero in expression");
                    }
                    result /= rhs;
                    break;
                case TokenType::Percent:
                    if (by_zero) {
                        throw std::runtime_error(
                            "modulo by zero in expression");
                    }
                    result = std::fmod(result, rhs);
                    break;
                default: break;
            }
        }
        return result;
    }

    double parse_unary() {
        if (cur_.type == TokenType::Minus) {
            DepthGuard g(depth_);
            advance();
            return -parse_unary();
        }
        if (cur_.type == TokenType::Plus) {
            DepthGuard g(depth_);
            advance();
            return parse_unary();
        }
        return parse_atom();
    }

    double parse_atom() {
        if (cur_.type == TokenType::Number) {
            const double v = cur_.number;
            advance();
            return v;
        }

        if (cur_.type == TokenType::Identifier) {
            std::string name = cur_.ident;
            advance();

            // Dotted path: identifier.identifier(...). For Lua module
            // references like `airfoils.naca(c, t, n)`. Join with `.`.
            while (cur_.type == TokenType::Dot) {
                advance();
                if (cur_.type != TokenType::Identifier) {
                    throw std::runtime_error(
                        "expected identifier after `.` in expression");
                }
                name += '.';
                name += cur_.ident;
                advance();
            }

            if (cur_.type == TokenType::LParen) {
                DepthGuard g(depth_);
                advance();
                std::vector<double> args;
                if (cur_.type != TokenType::RParen) {
                    args.push_back(parse_expression());
                    while (cur_.type == TokenType::Comma) {
                        advance();
                        args.push_back(parse_expression());
                    }
                }
                if (cur_.type != TokenType::RParen) {
                    throw Failure("`(` after `" + name + "` is never closed"
                                  " with `)`");
                }
                advance();
                return call_function(name, args);
            }
            return value_of(name);
        }

        if (cur_.type == TokenType::LParen) {
            DepthGuard g(depth_);
            advance();
            const double v = parse_expression();
            if (cur_.type != TokenType::RParen) {
                throw Failure("`(` is never closed with `)`");
            }
            advance();
            return v;
        }

        if (cur_.type == TokenType::End) {
            throw Failure(prev_.end == 0
                ? "empty expression"
                : "the expression stops after `" +
                  std::string(tok_.text(prev_.begin, prev_.end)) +
                  "`, where a value is expected");
        }
        throw Failure("`" + std::string(tok_.text(cur_.begin, cur_.end)) +
                      "` is where a value is expected");
    }

    double value_of(const std::string& name) {
        if (names_.check_only()) {
            check_hyphens(name);
            return 1;
        }
        const auto it = names_.params->find(name);
        if (it != names_.params->end()) return it->second;
        throw Failure("undefined identifier: " + name, Kind::UndefinedName);
    }

    // `w-2` is one name. When there is no such name but there is a `w`,
    // the author meant to subtract.
    void check_hyphens(const std::string& name) const {
        if (!names_.declared || !*names_.declared || (*names_.declared)(name)) {
            return;
        }
        for (auto at = name.find('-'); at != std::string::npos;
             at = name.find('-', at + 1)) {
            if (!(*names_.declared)(name.substr(0, at))) continue;
            throw Failure(
                "`" + name + "` is read as one name, and no such name is"
                " declared. To subtract, put spaces around the minus: `" +
                name.substr(0, at) + " - " + name.substr(at + 1) + "`");
        }
    }

    double call_function(const std::string& name,
                          const std::vector<double>& args) {
        if (names_.check_only()) return 1;

        const auto* builtin = std::find_if(
            std::begin(kBuiltins), std::end(kBuiltins),
            [&](const Builtin& b) { return b.name == name; });
        const bool is_builtin = builtin != std::end(kBuiltins);
        if (is_builtin && builtin->arity == args.size()) {
            return finite(builtin->call(args.data()), call_text(name, args));
        }

        // External function (Lua bridge). Returns optional ExpressionValue.
        if (*names_.ext_func) {
            std::vector<ExpressionValue> ext_args;
            ext_args.reserve(args.size());
            for (double a : args) {
                ext_args.push_back(ExpressionValue::from_number(a));
            }
            auto result = (*names_.ext_func)(name, ext_args);
            if (result) {
                if (result->kind == ExpressionValue::Number) return result->number;
                if (result->kind == ExpressionValue::String) {
                    throw StringResult(name, std::move(result->str));
                }
                if (result->kind == ExpressionValue::Vector) {
                    // Vectors don't implicitly become numbers; reject.
                    throw std::runtime_error(
                        "function `" + name + "` returned a vector in numeric context");
                }
            }
        }

        if (is_builtin) {
            throw Failure(
                "`" + name + "` takes " + std::to_string(builtin->arity) +
                (builtin->arity == 1 ? " argument" : " arguments") +
                ", not " + std::to_string(args.size()),
                Kind::WrongArguments);
        }
        throw Failure("unknown function: " + name, Kind::UnknownFunction);
    }
};

std::string_view trimmed(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) {
        s.remove_prefix(1);
    }
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) {
        s.remove_suffix(1);
    }
    return s;
}

// One expression without braces, read to its end: `5mm` is not 5.
double parse_whole(std::string_view expr, const Names& names) {
    Parser p(expr, names);
    const double value = p.parse_expression();
    p.expect_end();
    return names.check_only() ? value
                              : finite(value, std::string(trimmed(expr)));
}

// How much of `expr` is an expression: all of it, or up to the first
// thing that cannot follow one. All of it too when it is no expression.
std::size_t leading_length(std::string_view expr) {
    try {
        const Names names;
        Parser p(expr, names);
        (void)p.parse_expression();
        return p.stopped_at();
    } catch (const std::exception&) {
        return expr.size();
    }
}

// Evaluate a string that may contain `{...}` placeholders mixed with
// literal text. Returns the fully numeric resolution. Throws on error.
double eval_with_placeholders(std::string_view expr, const Names& names) {
    expr = trimmed(expr);
    if (expr.empty()) throw std::runtime_error("empty expression");

    // Mixed-form: literal numbers or text with `{...}` blocks. We resolve
    // each block against the same param context, splice numeric results
    // into the string, then re-parse the result.
    if (expr.find('{') != std::string_view::npos) {
        std::string resolved;
        resolved.reserve(expr.size());
        std::size_t i = 0;
        while (i < expr.size()) {
            if (expr[i] == '{') {
                const std::size_t end = expr.find('}', i);
                if (end == std::string_view::npos) {
                    throw std::runtime_error("unclosed `{` in expression");
                }
                const double val =
                    parse_whole(expr.substr(i + 1, end - i - 1), names);
                // Locale-pinned formatter — `{0.1 + 0.2}` must always
                // re-emit as `0.3...`, never as `0,3...` even when the
                // host runs a comma-decimal locale.
                resolved += cadml::format_double_canonical(val, 15);
                i = end + 1;
                continue;
            }
            resolved += expr[i++];
        }
        return parse_whole(resolved, names);
    }

    return parse_whole(expr, names);
}

// Turn the exception being handled into an ExpressionError.
void record_failure(std::vector<ExpressionError>& errors_out,
                    SourceRange source, const std::string& prefix = {}) {
    try {
        throw;
    } catch (const StringResult& s) {
        errors_out.push_back({
            prefix + "`" + s.function + "` returned text where a number is"
            " needed", source });
    } catch (const Failure& f) {
        errors_out.push_back({ prefix + f.what(), source, f.kind });
    } catch (const std::exception& e) {
        errors_out.push_back({ prefix + e.what(), source });
    }
}

}  // namespace

// ─── Pimpl ───────────────────────────────────────────────────────────

struct ExpressionEvaluator::Impl {
    std::unordered_map<std::string, double> params;
    ExternalFunctionCall                    external;

    Impl() {
        params["pi"]  = kPi;
        params["tau"] = kTau;
    }

    Names names() const {
        Names n;
        n.params   = &params;
        n.ext_func = &external;
        return n;
    }
};

ExpressionEvaluator::ExpressionEvaluator()
    : impl_(std::make_unique<Impl>()) {}

ExpressionEvaluator::~ExpressionEvaluator() = default;

ExpressionEvaluator::ExpressionEvaluator(ExpressionEvaluator&&) noexcept = default;
ExpressionEvaluator& ExpressionEvaluator::operator=(ExpressionEvaluator&&) noexcept = default;

void ExpressionEvaluator::set_param(std::string name, double value) {
    impl_->params[std::move(name)] = value;
}

void ExpressionEvaluator::set_params(
    const std::unordered_map<std::string, double>& params)
{
    for (const auto& [k, v] : params) impl_->params[k] = v;
}

void ExpressionEvaluator::set_external_func(ExternalFunctionCall fn) {
    impl_->external = std::move(fn);
}

std::optional<double> ExpressionEvaluator::evaluate_number(
    std::string_view expr,
    SourceRange source,
    std::vector<ExpressionError>& errors_out)
{
    try {
        return eval_with_placeholders(expr, impl_->names());
    } catch (const std::exception&) {
        record_failure(errors_out, source);
    }
    return std::nullopt;
}

std::optional<Vec3> ExpressionEvaluator::evaluate_vector(
    std::string_view expr,
    SourceRange source,
    std::vector<ExpressionError>& errors_out)
{
    // Try axis-alias first (parse-time resolution sugar).
    if (auto v = parse_axis_alias(expr)) return *v;

    // Trim.
    while (!expr.empty() && std::isspace(static_cast<unsigned char>(expr.front()))) {
        expr.remove_prefix(1);
    }
    while (!expr.empty() && std::isspace(static_cast<unsigned char>(expr.back()))) {
        expr.remove_suffix(1);
    }
    if (expr.empty()) {
        errors_out.push_back({ "empty vector expression", source });
        return std::nullopt;
    }

    // "x y z" (with each component possibly a `{expr}` or literal).
    // Split on top-level whitespace; for components with embedded braces,
    // skip whitespace inside the braces.
    std::vector<std::string> components;
    {
        std::string cur;
        int depth = 0;
        for (char ch : expr) {
            if (ch == '{') ++depth;
            else if (ch == '}') --depth;
            if (depth == 0 && std::isspace(static_cast<unsigned char>(ch))) {
                if (!cur.empty()) {
                    components.push_back(std::move(cur));
                    cur.clear();
                }
                continue;
            }
            cur.push_back(ch);
        }
        if (!cur.empty()) components.push_back(std::move(cur));
    }

    if (components.size() != 3) {
        errors_out.push_back({
            "vector expression must have 3 components (got " +
            std::to_string(components.size()) + ")", source });
        return std::nullopt;
    }

    Vec3 out;
    double* fields[3] = { &out.x, &out.y, &out.z };
    for (std::size_t i = 0; i < 3; ++i) {
        try {
            *fields[i] = eval_with_placeholders(components[i], impl_->names());
        } catch (const std::exception&) {
            record_failure(errors_out, source,
                           "vector component " + std::to_string(i) + ": ");
            return std::nullopt;
        }
    }
    return out;
}

std::optional<ExpressionValue> ExpressionEvaluator::evaluate(
    std::string_view expr,
    SourceRange source,
    std::vector<ExpressionError>& errors_out)
{
    if (expr.find('{') == std::string_view::npos) {
        return ExpressionValue::from_string(std::string(expr));
    }
    try {
        return ExpressionValue::from_number(
            eval_with_placeholders(expr, impl_->names()));
    } catch (const StringResult& sr) {
        return ExpressionValue::from_string(sr.value);
    } catch (const std::exception&) {
        record_failure(errors_out, source);
    }
    return std::nullopt;
}

std::optional<std::string> ExpressionEvaluator::evaluate_string(
    std::string_view expr,
    SourceRange source,
    std::vector<ExpressionError>& errors_out)
{
    const auto value = evaluate(expr, source, errors_out);
    if (!value) return std::nullopt;
    if (value->kind == ExpressionValue::String) return value->str;
    // The same locale-pinned formatter as the inline-placeholder path, so
    // both give byte-identical text regardless of host LC_NUMERIC.
    return cadml::format_double_canonical(value->number, 15);
}

namespace {

// A `{...}` block that touches another one, or a character that would run
// into its digits: `{w}{w}` is the digits of `w` twice, not a product.
std::optional<ExpressionError> check_blocks_apart(std::string_view text) {
    const auto joins = [&](std::size_t at) {
        const char c = at < text.size() ? text[at] : ' ';
        return std::isalnum(static_cast<unsigned char>(c)) || c == '.' ||
               c == '{' || c == '}';
    };
    for (auto open = text.find('{'); open != std::string_view::npos;
         open = text.find('{', open + 1)) {
        const auto close = text.find('}', open);
        if (close == std::string_view::npos) break;
        if (!joins(close + 1) && !(open > 0 && joins(open - 1))) continue;
        // Quote what stands together, up to the spaces and commas around it.
        const auto edge = [&](std::size_t at) {
            return std::string_view(" \t\r\n,()").find(text[at]) !=
                   std::string_view::npos;
        };
        auto from = open, to = close + 1;
        while (from > 0 && !edge(from - 1)) --from;
        while (to < text.size() && !edge(to)) {
            to = text[to] == '{' ? std::min(text.find('}', to), text.size() - 1) + 1
                                 : to + 1;
        }
        constexpr std::size_t kMost = 40;
        auto quoted = printable(text.substr(from, std::min(to - from, kMost)));
        if (to - from > kMost) quoted += "...";
        return ExpressionError{
            "`" + quoted + "`: nothing but an operator can touch a `{...}`"
            " block. Write one expression, as in `{2 * w}`; there are no unit"
            " suffixes", {} };
    }
    return std::nullopt;
}

// What `check` throws, as an ExpressionError.
template <typename Check>
std::optional<ExpressionError> problem_of(Check&& check) {
    try {
        check();
    } catch (const std::exception&) {
        std::vector<ExpressionError> errors;
        record_failure(errors, {});
        return errors.front();
    }
    return std::nullopt;
}

}  // namespace

std::optional<ExpressionError> check_expression(
    std::string_view expr,
    const std::function<bool(std::string_view)>& declared)
{
    Names names;
    names.declared = &declared;
    // A mistake inside a block comes first: it has the better message.
    if (auto inside = check_expression_blocks(expr, declared)) return inside;
    if (auto glued = check_blocks_apart(expr)) return glued;
    return problem_of([&] { (void)eval_with_placeholders(expr, names); });
}

std::string leading_expression(std::string_view text, bool whole) {
    // Each block cut to what is read of it. `outer` is the text with a
    // number in place of each block, and `origin` maps it back to `out`.
    std::string out, outer;
    std::vector<std::size_t> origin;
    for (std::size_t i = 0; i < text.size();) {
        const auto close = text[i] == '{' ? text.find('}', i)
                                          : std::string_view::npos;
        origin.push_back(out.size());
        if (close == std::string_view::npos) {
            outer += text[i];
            out += text[i++];
            continue;
        }
        const auto inner = text.substr(i + 1, close - i - 1);
        out += '{';
        out += inner.substr(0, leading_length(inner));
        out += '}';
        outer += '1';
        i = close + 1;
    }
    if (whole) {
        const auto read = leading_length(outer);
        if (read < outer.size()) {
            out.resize(origin[read]);
            while (!out.empty() && out.back() == ' ') out.pop_back();
        }
    }
    return out;
}

bool expression_names(std::string_view text, std::string_view name) {
    Tokenizer tokens(text);
    for (;;) {
        try {
            const Token t = tokens.next();
            if (t.type == TokenType::End) return false;
            if (t.type == TokenType::Identifier && t.ident == name) return true;
        } catch (const Failure&) {
            tokens.skip();      // a brace, or what the parser reports
        }
    }
}

std::optional<ExpressionError> check_expression_blocks(
    std::string_view text,
    const std::function<bool(std::string_view)>& declared)
{
    Names names;
    names.declared = &declared;
    for (auto open = text.find('{'); open != std::string_view::npos;
         open = text.find('{', open + 1)) {
        const auto close = text.find('}', open);
        if (close == std::string_view::npos) {
            return ExpressionError{ "`{` is never closed with `}`", {} };
        }
        auto problem = problem_of([&] {
            (void)parse_whole(text.substr(open + 1, close - open - 1), names);
        });
        if (problem) return problem;
        open = close;
    }
    return std::nullopt;
}

std::optional<ExpressionError> check_numbers(
    std::string_view text,
    const std::function<bool(std::string_view)>& declared)
{
    if (auto inside = check_expression_blocks(text, declared)) return inside;
    return check_blocks_apart(text);
}

}  // namespace cadml

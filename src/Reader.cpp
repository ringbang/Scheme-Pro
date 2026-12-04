#include "Reader.h"
#include "Exception.h"
#include "Datum.h"

#include <stdexcept>
#include <cstdint>
#include <limits>
#include <numeric>
#include <string_view>
#include <optional>
#include <variant>
#include <vector>

// Anonymous namespace that contains helper functions for validNumber and read_datum.
namespace {
    // Calculate the value corresponding to a char digit.
    // It is ensured that ch is a valid digit.
    int digit_value(char ch) {
        if (ch >= '0' && ch <= '9') {
            return static_cast<int>(ch - '0');
        }
        if (ch >= 'a' && ch <= 'f') {
            return static_cast<int>(ch - 'a' + 10);
        }
        if (ch >= 'A' && ch <= 'F') {
            return static_cast<int>(ch - 'A' + 10);
        }
        return -1;
    }

    // Parse a certain string as int.
    std::optional<uint64_t> parse_uint(std::string_view sv, size_t radix, uint64_t max_limit) {
        // 1. Empty string is illegal.
        if (sv.empty()) {
            return std::nullopt;
        }

        // 2. Compute the value corresponding to the string, under the precondition that no overflow occurs.
        uint64_t value = 0;
        for (char c : sv) {
            if (!Lexer::digit_check(radix, c)) {
                return std::nullopt;
            }
            value = value * radix + static_cast<uint64_t>(digit_value(c));
            if (value > max_limit) {
                return std::nullopt;
            }
        }
        return value;
    }
}

namespace Lexer {
    bool validSymbol(const std::string& symbol) {
        // 1. Empty symbol is illegal.
        if (symbol.empty()) {
            return false;
        }

        // 2. Peculiar identifiers: "+", "-", "...".
        const size_t len = symbol.size();
        if (len == 1 && CharSets::is_peculiar_identifier(symbol[0])) {
            return true;
        }
        if (symbol == "...") {
            return true;
        }

        // 3. Ordinary identifiers: initial followed by zero or more subsequents.
        if (!CharSets::is_initial(symbol[0])) {
            return false;
        }
        for (size_t i = 1; i < len; ++i) {
            const char ch = symbol[i];
            if (!CharSets::is_initial(ch) &&
                !CharSets::is_digit(ch) &&
                !CharSets::is_special_subsequent(ch)) {
                return false;
            }
        }
        return true;
    }

    bool CharSets::is_digit(char ch) {
        // ASCII decimal digits: '0' - '9'.
        return (ch >= '0' && ch <= '9');
    }

    bool CharSets::is_hex_digit(char ch) {
        // ASCII hexadecimal digits: '0' - '9', 'a' - 'f', 'A' - 'F'.
        return ((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F'));
    }

    bool CharSets::is_initial(char ch) {
        // Characters that may begin an identifier:
        // ASCII letters and R5RS special initials (!, $, %, &, *, /, :, <, =, >, ?, ^, _, ~).
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')) {
            return true;
        }
        switch (ch) {
            case '!':
            case '$':
            case '%':
            case '&':
            case '*':
            case '/':
            case ':':
            case '<':
            case '=':
            case '>':
            case '?':
            case '^':
            case '_':
            case '~':
                return true;
        }
        return false;
    }

    bool CharSets::is_special_subsequent(char ch) {
        // Punctuations that may follow an identifier's first character: +, -, ., @.
        switch (ch) {
            case '+':
            case '-':
            case '.':
            case '@':
                return true;
        }
        return false;
    }

    bool CharSets::is_peculiar_identifier(char ch) {
        // Single special characters that are identifiers: +, -.
        return (ch == '+' || ch == '-');
    }

    bool CharSets::is_delimiter(char ch) {
        // Whitespaces: ' ', '\t', '\n', '\r', '\v', '\f'.
        // Punctuation characters: '(', ')', '"', ';'.
        switch (ch) {
            case ' ':
            case '\t':
            case '\n':
            case '\r':
            case '\v':
            case '\f':
            case '(':
            case ')':
            case '"':
            case ';':
                return true;
        }
        return false;
    }

    bool digit_check(size_t radix, char ch) {
        // radix = 2: '0', '1'.
        // radix = 8: '0' - '7'.
        // radix = 10: is_digit.
        // radix = 16: is_hex_digit.
        switch (radix) {
            case 2:
                return (ch == '0' || ch == '1');
            case 8:
                return (ch >= '0' && ch <= '7');
            case 10:
                return CharSets::is_digit(ch);
            case 16:
                return CharSets::is_hex_digit(ch);
        }
        // Invalid radix
        return false;
    }

    std::optional<std::variant<int, std::pair<int, int>>>
    validNumber(const std::string& number) {
        std::string_view sv(number);
        if (sv.empty()) {
            return std::nullopt;
        }

        // 1. Parse optional radix prefix (#b, #o, #d, #x).
        size_t radix = 10;
        if (sv[0] == '#') {
            if (sv.size() < 2) {
                return std::nullopt;
            }
            switch (sv[1]) {
                case 'b': case 'B': radix = 2; break;
                case 'o': case 'O': radix = 8; break;
                case 'd': case 'D': radix = 10; break;
                case 'x': case 'X': radix = 16; break;
                default: return std::nullopt;
            }
            sv.remove_prefix(2);
            if (sv.empty()) {
                return std::nullopt;
            }
        }

        // 2. Parse optional sign.
        bool is_negative = false;
        if (sv[0] == '-' || sv[0] == '+') {
            is_negative = (sv[0] == '-');
            sv.remove_prefix(1);
        }

        // 3. Split into numerator and optional unsigned denominator.
        const uint64_t pos_limit = static_cast<uint64_t>(std::numeric_limits<int>::max());
        const uint64_t numer_limit = pos_limit + (is_negative ? 1ULL : 0ULL);

        const size_t slash_pos = sv.find('/');
        std::string_view numer_sv = (slash_pos == std::string_view::npos)
                                        ? sv
                                        : sv.substr(0, slash_pos);
        auto numer_opt = parse_uint(numer_sv, radix, numer_limit);
        if (!numer_opt) {
            return std::nullopt;
        }

        uint64_t numer = *numer_opt;
        uint64_t denom = 1;

        if (slash_pos != std::string_view::npos) {
            std::string_view denom_sv = sv.substr(slash_pos + 1);
            auto denom_opt = parse_uint(denom_sv, radix, pos_limit);
            if (!denom_opt || *denom_opt == 0) {
                return std::nullopt;
            }
            denom = *denom_opt;
        }

        // 4. Reduce fraction and convert back to 32-bit signed int safely.
        const uint64_t g = std::gcd(numer, denom);
        numer /= g;
        denom /= g;

        const int64_t signed_numer = is_negative
                                         ? -static_cast<int64_t>(numer)
                                         : static_cast<int64_t>(numer);
        const int final_numer = static_cast<int>(signed_numer);

        using NumberVariant = std::variant<int, std::pair<int, int>>;
        if (denom == 1) {
            return NumberVariant(final_numer);
        }
        return NumberVariant(std::pair<int, int>{final_numer, static_cast<int>(denom)});
    }
}

namespace Reader {
    CharStream::CharStream(std::istream& input) : in_(input) {}

    int CharStream::peek() const
    {
        return in_.peek();
    }

    int CharStream::get()
    {
        const int character = in_.get();
        if (character == '\n') ++line_;
        return character;
    }

    // Internal helpers: visible only in Reader.cpp,
    // and inherit `using namespace Datum_Utility;` from Reader.h.
    namespace {
        // Check whether an int from CharStream is ASCII whitespace.
        bool is_whitespace(int ch) {
            return (ch == ' ' || ch == '\t' || ch == '\n' ||
                    ch == '\r' || ch == '\v' || ch == '\f');
        }

        // Advance stream past any sequence of whitespace and ';' line comments.
        void skip_trivia(Reader::CharStream& stream) {
            while (true) {
                const int ch = stream.peek();
                if (ch == -1) {
                    return;
                }
                if (is_whitespace(ch)) {
                    stream.get();
                } else if (ch == ';') {
                    // Consume everything up to and including '\n' (or until EOF).
                    while (stream.peek() != -1 && stream.get() != '\n') {}
                } else {
                    // Stop right before the first meaningful character without consuming it.
                    return;
                }
            }
        }

        // Read characters until EOF or a delimiter (without consuming the delimiter).
        std::string read_token(Reader::CharStream& stream) {
            std::string token;
            while (true) {
                const int ch = stream.peek();
                if (ch == -1 || Lexer::CharSets::is_delimiter(static_cast<char>(ch))) {
                    break;
                }
                token.push_back(static_cast<char>(stream.get()));
            }
            return token;
        }

        // Read a double-quoted string literal; assumes stream.peek() == '"'.
        Datum read_string(Reader::CharStream& stream) {
            stream.get(); // Consume opening '"'
            std::string content;

            while (true) {
                const int ch = stream.get();
                if (ch == -1) {
                    throw SchemeException::Reading_Error(
                        "Unterminated string literal",
                        SchemeException::Position::Reader);
                }
                if (ch == '"') {
                    return Datum(std::make_shared<StringDatum>(std::move(content)));
                }
                if (ch == '\\') {
                    const int esc = stream.get();
                    if (esc == -1) {
                        throw SchemeException::Reading_Error(
                            "Unterminated escape sequence in string literal",
                            SchemeException::Position::Reader);
                    }
                    switch (esc) {
                        case 'n':  content.push_back('\n'); break;
                        case 't':  content.push_back('\t'); break;
                        case '\\': content.push_back('\\'); break;
                        case '"':  content.push_back('"');  break;
                        default:
                            throw SchemeException::Invalid_Token(
                                std::string("Invalid escape sequence: \\") + static_cast<char>(esc),
                                SchemeException::Position::Reader);
                    }
                } else {
                    content.push_back(static_cast<char>(ch));
                }
            }
        }

        // Read a '#' prefixed datum: character (#\x), boolean (#t/#f), or radix number.
        // Assumes stream.peek() == '#'.
        Datum read_hash(Reader::CharStream& stream) {
            stream.get(); // Consume '#'
            const int next = stream.peek();
            if (next == -1) {
                throw SchemeException::Invalid_Token(
                    "Unexpected end of input after '#'",
                    SchemeException::Position::Reader);
            }

            // Branch 1: Character literal (#\<single ASCII char>)
            if (next == '\\') {
                stream.get(); // Consume '\'
                const int ch = stream.get();
                if (ch == -1) {
                    throw SchemeException::Reading_Error(
                        "Missing character after '#\\'",
                        SchemeException::Position::Reader);
                }
                if (ch < 0 || ch > 127) {
                    throw SchemeException::Invalid_Token(
                        "Non-ASCII character literal is not supported",
                        SchemeException::Position::Reader);
                }
                const int after = stream.peek();
                if (after != -1 && !Lexer::CharSets::is_delimiter(static_cast<char>(after))) {
                    throw SchemeException::Invalid_Token(
                        "Character literal must be followed by a delimiter",
                        SchemeException::Position::Reader);
                }
                return Datum(std::make_shared<CharacterDatum>(static_cast<char>(ch)));
            }

            // Branch 2: Boolean (#t/#f) or radix number (#b/#o/#d/#x)
            const std::string token = "#" + read_token(stream);
            if (token == "#t" || token == "#T") {
                return Datum(std::make_shared<BooleanDatum>(true));
            }
            if (token == "#f" || token == "#F") {
                return Datum(std::make_shared<BooleanDatum>(false));
            }

            if (auto num = Lexer::validNumber(token)) {
                if (const int* iv = std::get_if<int>(&(*num))) {
                    return Datum(std::make_shared<IntegerDatum>(*iv));
                }
                const auto* rv = std::get_if<std::pair<int, int>>(&(*num));
                return Datum(std::make_shared<RationalNumberDatum>(*rv));
            }

            throw SchemeException::Invalid_Token(
                "Invalid '#' token: " + token,
                SchemeException::Position::Reader);
        }

        Datum parse_atom_token(const std::string& token) {
            if (auto num = Lexer::validNumber(token)) {
                if (const int* iv = std::get_if<int>(&(*num))) {
                    return Datum(std::make_shared<IntegerDatum>(*iv));
                }
                const auto* rv = std::get_if<std::pair<int, int>>(&(*num));
                return Datum(std::make_shared<RationalNumberDatum>(*rv));
            }
            if (Lexer::validSymbol(token)) {
                return Datum(std::make_shared<SymbolDatum>(token));
            }
            throw SchemeException::Invalid_Token(
                "Invalid token: " + token,
                SchemeException::Position::Reader);
        }

        Datum make_abbreviation(const std::string& keyword, Datum inner) {
            Datum tail = Datum(std::make_shared<PairDatum>(
                std::pair<Datum, Datum>{std::move(inner), NilAccessor::nil_datum()}));
            Datum head = Datum(std::make_shared<SymbolDatum>(keyword));
            return Datum(std::make_shared<PairDatum>(
                std::pair<Datum, Datum>{std::move(head), std::move(tail)}));
        }

        // Read a quote-like abbreviation; assumes stream.peek() is '\'', '`' or ','.
        Datum read_abbreviation(CharStream& stream) {
            const char mark = static_cast<char>(stream.get());
            std::string keyword;
            switch (mark) {
                case '\'':
                    keyword = "quote";
                    break;
                case '`':
                    keyword = "quasiquote";
                    break;
                case ',':
                    if (stream.peek() == '@') {
                        stream.get();
                        keyword = "unquote-splicing";
                    } else {
                        keyword = "unquote";
                    }
                    break;
                default:
                    throw SchemeException::Fatal_Error(
                        std::string("Unexpected abbreviation prefix: ") + mark,
                        SchemeException::Position::Reader);
            }

            Datum inner = read_datum(stream);
            return make_abbreviation(keyword, std::move(inner));
        }

        Datum build_list(const std::vector<Datum>& elements, Datum tail) {
            Datum result = std::move(tail);
            for (size_t i = elements.size(); i > 0; --i) {
                result = Datum(std::make_shared<PairDatum>(
                    std::pair<Datum, Datum>{elements[i - 1], std::move(result)}));
            }
            return result;
        }

        // Read a proper list or dotted list; assumes stream.peek() == '('.
        Datum read_list(CharStream& stream) {
            stream.get();  // Consume '('.
            std::vector<Datum> elements;

            while (true) {
                skip_trivia(stream);
                const int next = stream.peek();

                if (next == -1) {
                    throw SchemeException::Reading_Error(
                        "Unterminated list: expected ')'",
                        SchemeException::Position::Reader);
                }

                // Proper list (including empty list "()") ends here.
                if (next == ')') {
                    stream.get();
                    return build_list(elements, NilAccessor::nil_datum());
                }

                // A token starting with '.' can be a dotted-tail separator (".")
                // or a symbol such as "...".
                if (next == '.') {
                    const std::string token = read_token(stream);
                    if (token == ".") {
                        if (elements.empty()) {
                            throw SchemeException::Unexpected_Token(
                                "Unexpected '.' at start of list",
                                SchemeException::Position::Reader);
                        }
                        Datum tail = read_datum(stream);
                        skip_trivia(stream);
                        const int rest = stream.peek();
                        if (rest == -1) {
                            throw SchemeException::Reading_Error(
                                "Unterminated dotted list: expected ')'",
                                SchemeException::Position::Reader);
                        }
                        if (rest != ')') {
                            throw SchemeException::Unexpected_Token(
                                "Expected ')' after dotted list tail",
                                SchemeException::Position::Reader);
                        }
                        stream.get();  // Consume closing ')'.
                        return build_list(elements, std::move(tail));
                    }

                    // Not a standalone '.': parse as a normal atom (e.g. "..." or invalid ".alpha").
                    elements.push_back(parse_atom_token(token));
                    continue;
                }

                elements.push_back(read_datum(stream));
            }
        }
    }
    
    Datum read_datum(CharStream& stream) {
        skip_trivia(stream);
        const int next = stream.peek();
        if (next == -1) {
            throw SchemeException::Reading_Error(
                "Unexpected end of input while reading datum",
                SchemeException::Position::Reader);
        }

        const char ch = static_cast<char>(next);
        if (ch == ')') {
            stream.get();
            throw SchemeException::Unexpected_Token(
                "Unexpected ')'",
                SchemeException::Position::Reader);
        }
        if (ch == '"') {
            return read_string(stream);
        }
        if (ch == '#') {
            return read_hash(stream);
        }
        if (ch == '(' || ch == '\'' || ch == '`' || ch == ',') {
            // Handle lists, pairs, and quote abbreviations.
            if (ch == '(') {
                return read_list(stream);
            }
            else {
                return read_abbreviation(stream);
            }
        }

        // General atom token: try number first, then symbol.
        const std::string token = read_token(stream);
        return parse_atom_token(token);
    }
}

#include "Analyzer.h"
#include "Datum.h"
#include "Evaluator.h"
#include "Exception.h"
#include "Expander.h"
#include "Frame.h"
#include "Reader.h"

#include <cstdio>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace {
    enum class InputStatus {
        Empty,       // Only whitespace and comments; discard and re-prompt.
        Incomplete,  // Unclosed '(', unclosed '"', or trailing quote prefix; wait for more lines.
        Complete     // Ready to send to eval_stream (including syntax errors like extra ')').
    };

    // Detect whether standard input is attached to an interactive terminal.
    bool is_interactive_stdin() {
#ifdef _WIN32
        return _isatty(_fileno(stdin)) != 0;
#else
        return isatty(STDIN_FILENO) != 0;
#endif
    }

    // Check whether an int from CharStream or a byte from buffer is ASCII whitespace.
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

    // Read, analyze, and evaluate all top-level forms from an input stream.
    void eval_stream(std::istream& input,
                     Frame::CompileEnv& compile_env,
                     Frame::Env& global_env,
                     Expander::Expander& expander) {
        Reader::CharStream stream(input);

        while (true) {
            skip_trivia(stream);
            if (stream.peek() == -1) {
                break;  // Clean EOF: no more datums in this stream.
            }

            try {
                // 1. Read one datum from the stream.
                Datum_Utility::Datum datum = Reader::read_datum(stream);

                // 2. Expand macros and derived forms; macro definitions return std::nullopt.
                auto expanded = expander.expand_top_level(datum);
                if (!expanded.has_value()) {
                    continue;
                }
                expander.register_aliases(compile_env);

                // 3. Analyze and evaluate the expanded core expression.
                AST::ASTNode ast = Analyzer::analyze(*expanded, compile_env);
                Datum_Utility::Datum result = Evaluator::evaluate(*ast, global_env, false);

                // 4. Print non-void results.
                if (result.getType() != Datum_Utility::Datum_Type::D_Void) {
                    result.base->write(std::cout);
                    std::cout << '\n';
                }
            } catch (const SchemeException::Reader_Error& e) {
                std::cerr << "[Reader Error] " << e.what() << '\n';
                return;  // Discard remaining garbage in this buffer/line.
            } catch (const SchemeException::Expander_Error& e) {
                std::cerr << "[Expander Error] " << e.what() << '\n';
            } catch (const SchemeException::Analyzer_Error& e) {
                std::cerr << "[Analyzer Error] " << e.what() << '\n';
            } catch (const SchemeException::Evaluator_Error& e) {
                std::cerr << "[Evaluator Error] " << e.what() << '\n';
            } catch (const SchemeException::Infinite_Loop& e) {
                std::cerr << "[Infinite Loop] " << e.what() << '\n';
            } catch (const SchemeException::Fatal_Error& e) {
                std::cerr << "[Fatal Error] " << e.what() << '\n';
            } catch (const std::exception& e) {
                std::cerr << "[Error] " << e.what() << '\n';
            }
        }
    }

    // Lightweight lexical scanner to determine whether accumulated lines form complete input.
    InputStatus check_input_status(const std::string& buffer) {
        bool in_string = false;
        bool has_content = false;
        bool trailing_prefix = false;
        bool just_saw_comma = false;
        int paren_depth = 0;

        const size_t len = buffer.size();
        for (size_t i = 0; i < len;) {
            const char ch = buffer[i];

            // Inside string literal: handle escapes and closing quote.
            if (in_string) {
                if (ch == '\\') {
                    i += (i + 1 < len) ? 2 : 1;
                    continue;
                }
                if (ch == '"') {
                    in_string = false;
                }
                ++i;
                continue;
            }

            // Outside string: skip whitespace (breaks ",@" adjacency).
            if (is_whitespace(static_cast<unsigned char>(ch))) {
                just_saw_comma = false;
                ++i;
                continue;
            }

            // Outside string: skip ';' line comments.
            if (ch == ';') {
                just_saw_comma = false;
                while (i < len && buffer[i] != '\n') {
                    ++i;
                }
                continue;
            }

            // Meaningful syntax character encountered.
            has_content = true;

            // Opening string literal.
            if (ch == '"') {
                in_string = true;
                trailing_prefix = false;
                just_saw_comma = false;
                ++i;
                continue;
            }

            // Single-character literal (#\x, including #\(, #\), #\", #\;, #\ ).
            if (ch == '#' && i + 2 < len &&
                buffer[i + 1] == '\\' && buffer[i + 2] != '\n') {
                trailing_prefix = false;
                just_saw_comma = false;
                i += 3;
                continue;
            }

            // Opening parenthesis.
            if (ch == '(') {
                ++paren_depth;
                trailing_prefix = false;
                just_saw_comma = false;
                ++i;
                continue;
            }

            // Closing parenthesis: if unbalanced, hand off immediately to Reader to report error.
            if (ch == ')') {
                --paren_depth;
                trailing_prefix = false;
                just_saw_comma = false;
                ++i;
                if (paren_depth < 0) {
                    return InputStatus::Complete;
                }
                continue;
            }

            // Quote-like prefixes that expect a following datum.
            if (ch == '\'' || ch == '`') {
                trailing_prefix = true;
                just_saw_comma = false;
                ++i;
                continue;
            }
            if (ch == ',') {
                trailing_prefix = true;
                just_saw_comma = true;
                ++i;
                continue;
            }
            if (ch == '@' && just_saw_comma) {
                trailing_prefix = true;
                just_saw_comma = false;
                ++i;
                continue;
            }

            // Ordinary atom character.
            trailing_prefix = false;
            just_saw_comma = false;
            ++i;
        }

        if (!has_content) {
            return InputStatus::Empty;
        }
        if (in_string || paren_depth > 0 || trailing_prefix) {
            return InputStatus::Incomplete;
        }
        return InputStatus::Complete;
    }

    // Line-buffered interactive/piped REPL loop.
    void run_repl(Frame::CompileEnv& compile_env, Frame::Env& global_env, Expander::Expander& expander) {
        const bool interactive = is_interactive_stdin();
        std::string buffer;
        std::string line;

        while (true) {
            if (interactive) {
                std::cout << (buffer.empty() ? "scm> " : "  .. ") << std::flush;
            }

            if (!std::getline(std::cin, line)) {
                // EOF reached: evaluate any incomplete leftover so Reader reports syntax error.
                if (!buffer.empty()) {
                    std::istringstream iss(buffer);
                    eval_stream(iss, compile_env, global_env, expander);
                }
                if (interactive) {
                    std::cout << '\n';
                }
                break;
            }

            buffer += line;
            buffer.push_back('\n');

            const InputStatus status = check_input_status(buffer);
            if (status == InputStatus::Empty) {
                buffer.clear();
            } else if (status == InputStatus::Complete) {
                std::istringstream iss(buffer);
                eval_stream(iss, compile_env, global_env, expander);
                buffer.clear();
            }
            // If Incomplete, keep buffer and read the next line.
        }
    }
}

// Selected Bonuses:
// - Bonus A: Proper Tail Recursion (implemented in Evaluator via TailCall trampoline)
// - Bonus C: Be A Contributor (documentation/issue PRs)
int main(int argc, char* argv[]) {
    Expander::Expander expander;
    Frame::CompileEnv compile_env;
    std::shared_ptr<Frame::Env> global_env = Evaluator::make_global_environment(compile_env);

    // Script execution mode: ./SCHEME_INT <file1.scm> [file2.scm ...]
    if (argc > 1) {
        for (int i = 1; i < argc; ++i) {
            std::ifstream file(argv[i]);
            if (!file) {
                std::cerr << "Failed to open file: " << argv[i] << '\n';
                return 1;
            }
            eval_stream(file, compile_env, *global_env, expander);
        }
        return 0;
    }

    // Interactive or piped REPL mode
    run_repl(compile_env, *global_env, expander);
    return 0;
}
#include "Expander.h"
#include "Exception.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace {
    using namespace Datum_Utility;

    constexpr int kMaxExpansionDepth = 1000;

    // -------------------------------------------------------------------------
    // Basic Datum inspection and construction helpers
    // -------------------------------------------------------------------------

    bool is_symbol(const Datum& d) {
        return d.getType() == Datum_Type::D_Symbol;
    }

    const std::string& as_symbol(const Datum& d) {
        return std::static_pointer_cast<SymbolDatum>(d.base)->value;
    }

    const std::pair<Datum, Datum>& as_pair(const Datum& d) {
        return std::static_pointer_cast<PairDatum>(d.base)->value;
    }

    bool is_ellipsis(const Datum& d) {
        return is_symbol(d) && as_symbol(d) == "...";
    }

    Datum make_symbol(std::string name) {
        return Datum(std::make_shared<SymbolDatum>(std::move(name)));
    }

    Datum make_bool(bool value) {
        return Datum(std::make_shared<BooleanDatum>(value));
    }

    Datum make_pair(Datum car, Datum cdr) {
        return Datum(std::make_shared<PairDatum>(
            std::pair<Datum, Datum>{std::move(car), std::move(cdr)}));
    }

    Datum make_list(const std::vector<Datum>& items,
                    Datum tail = NilAccessor::nil_datum()) {
        Datum result = std::move(tail);
        for (size_t i = items.size(); i > 0; --i) {
            result = make_pair(items[i - 1], std::move(result));
        }
        return result;
    }

    // Flatten a proper list into a vector; returns std::nullopt for dotted pairs or non-lists.
    std::optional<std::vector<Datum>> to_proper_list(const Datum& d) {
        std::vector<Datum> items;
        Datum curr = d;
        while (curr.getType() == Datum_Type::D_Pair) {
            const auto& p = as_pair(curr);
            items.push_back(p.first);
            curr = p.second;
        }
        if (curr.getType() != Datum_Type::D_NIL) {
            return std::nullopt;
        }
        return items;
    }

    // Decompose any datum along its Pair spine into (elements, final_tail).
    // For a proper list, tail is D_NIL; for a non-pair atom, elements is empty and tail is d.
    std::pair<std::vector<Datum>, Datum> decompose_list(const Datum& d) {
        std::vector<Datum> elems;
        Datum curr = d;
        while (curr.getType() == Datum_Type::D_Pair) {
            const auto& p = as_pair(curr);
            elems.push_back(p.first);
            curr = p.second;
        }
        return {std::move(elems), std::move(curr)};
    }

    // Extract bound parameter names from lambda/define formals for lexical shadowing tracking.
    void extract_formal_names(const Datum& formals, std::unordered_set<std::string>& out) {
        Datum curr = formals;
        while (curr.getType() == Datum_Type::D_Pair) {
            const auto& p = as_pair(curr);
            if (is_symbol(p.first)) {
                out.insert(as_symbol(p.first));
            }
            curr = p.second;
        }
        if (is_symbol(curr)) {
            out.insert(as_symbol(curr));
        }
    }

    // Structural equality used for pattern constants and repeated pattern variables.
    bool datum_syntax_equal(const Datum& a, const Datum& b) {
        if (a.base == b.base) {
            return true;
        }
        if (a.getType() != b.getType()) {
            return false;
        }
        switch (a.getType()) {
            case Datum_Type::D_NIL:
                return true;
            case Datum_Type::D_Boolean:
                return std::static_pointer_cast<BooleanDatum>(a.base)->value ==
                       std::static_pointer_cast<BooleanDatum>(b.base)->value;
            case Datum_Type::D_Integer:
                return std::static_pointer_cast<IntegerDatum>(a.base)->value ==
                       std::static_pointer_cast<IntegerDatum>(b.base)->value;
            case Datum_Type::D_Rational:
                return std::static_pointer_cast<RationalNumberDatum>(a.base)->value ==
                       std::static_pointer_cast<RationalNumberDatum>(b.base)->value;
            case Datum_Type::D_Character:
                return std::static_pointer_cast<CharacterDatum>(a.base)->value ==
                       std::static_pointer_cast<CharacterDatum>(b.base)->value;
            case Datum_Type::D_String:
                return std::static_pointer_cast<StringDatum>(a.base)->value ==
                       std::static_pointer_cast<StringDatum>(b.base)->value;
            case Datum_Type::D_Symbol:
                return as_symbol(a) == as_symbol(b);
            case Datum_Type::D_Pair: {
                const auto& pa = as_pair(a);
                const auto& pb = as_pair(b);
                return datum_syntax_equal(pa.first, pb.first) &&
                       datum_syntax_equal(pa.second, pb.second);
            }
            default:
                return false;
        }
    }

    // Determine whether an expanded top-level datum belongs to the definition section.
    bool is_definition_form(const Datum& d) {
        if (d.getType() != Datum_Type::D_Pair) {
            return false;
        }
        const auto& p = as_pair(d);
        if (!is_symbol(p.first)) {
            return false;
        }
        const std::string& head = as_symbol(p.first);
        if (head == "define") {
            return true;
        }
        if (head == "begin") {
            auto elems_opt = to_proper_list(d);
            if (!elems_opt || elems_opt->size() < 2) {
                return false;
            }
            for (size_t i = 1; i < elems_opt->size(); ++i) {
                if (!is_definition_form((*elems_opt)[i])) {
                    return false;
                }
            }
            return true;
        }
        return false;
    }

    // -------------------------------------------------------------------------
    // Pattern matching data structures (Module 3 & Module 4)
    // -------------------------------------------------------------------------

    // Jagged tree holding captured syntax fragments:
    // - Depth 0: a single Datum leaf
    // - Depth d > 0: vector of depth-(d-1) MatchValues
    struct MatchValue {
        std::variant<Datum, std::vector<MatchValue>> data;

        static MatchValue leaf(Datum d) {
            return MatchValue{std::move(d)};
        }

        static MatchValue list(std::vector<MatchValue> items) {
            return MatchValue{std::move(items)};
        }

        bool is_leaf() const {
            return std::holds_alternative<Datum>(data);
        }
    };

    using MatchEnv = std::unordered_map<std::string, MatchValue>;

    bool match_value_equal(const MatchValue& a, const MatchValue& b) {
        if (a.is_leaf() != b.is_leaf()) {
            return false;
        }
        if (a.is_leaf()) {
            return datum_syntax_equal(std::get<Datum>(a.data), std::get<Datum>(b.data));
        }
        const auto& va = std::get<std::vector<MatchValue>>(a.data);
        const auto& vb = std::get<std::vector<MatchValue>>(b.data);
        if (va.size() != vb.size()) {
            return false;
        }
        for (size_t i = 0; i < va.size(); ++i) {
            if (!match_value_equal(va[i], vb[i])) {
                return false;
            }
        }
        return true;
    }

    // Merge src bindings into dst; repeated pattern variables must match equal syntax.
    bool merge_match_env(MatchEnv& dst, const MatchEnv& src) {
        for (const auto& [name, val] : src) {
            auto it = dst.find(name);
            if (it == dst.end()) {
                dst.emplace(name, val);
            } else if (!match_value_equal(it->second, val)) {
                return false;
            }
        }
        return true;
    }

    struct SyntaxRule {
        Datum pattern_tail = NilAccessor::nil_datum();  // Pattern cdr (after macro keyword)
        Datum template_datum = NilAccessor::nil_datum();
        std::unordered_map<std::string, int> var_depths;
    };

    struct MacroDef {
        std::string name;
        std::unordered_set<std::string> literals;
        std::vector<SyntaxRule> rules;
    };

    // Validate a subpattern and record every pattern variable's ellipsis depth.
    void validate_pattern(const Datum& pat,
                          const std::unordered_set<std::string>& literals,
                          int depth,
                          std::unordered_map<std::string, int>& var_depths) {
        if (is_symbol(pat)) {
            const std::string& sym = as_symbol(pat);
            if (sym == "...") {
                throw SchemeException::Expander_Error(
                    "syntax-rules: unexpected '...' in pattern");
            }
            if (sym == "_" || literals.contains(sym)) {
                return;
            }
            auto it = var_depths.find(sym);
            if (it != var_depths.end() && it->second != depth) {
                throw SchemeException::Expander_Error(
                    "syntax-rules: pattern variable '" + sym +
                    "' used at conflicting ellipsis depths");
            }
            var_depths[sym] = depth;
            return;
        }

        if (pat.getType() != Datum_Type::D_Pair) {
            // Constants (booleans, numbers, chars, strings, nil) are valid patterns.
            return;
        }

        const auto [spine, tail] = decompose_list(pat);
        std::optional<size_t> ellipsis_idx;
        for (size_t i = 0; i < spine.size(); ++i) {
            if (is_ellipsis(spine[i])) {
                if (i == 0 || ellipsis_idx.has_value()) {
                    throw SchemeException::Expander_Error(
                        "syntax-rules: misplaced or duplicate '...' in pattern list");
                }
                ellipsis_idx = i;
            }
        }

        for (size_t i = 0; i < spine.size(); ++i) {
            if (ellipsis_idx.has_value() && i == *ellipsis_idx) {
                continue;
            }
            const bool is_repeated = ellipsis_idx.has_value() && (i + 1 == *ellipsis_idx);
            validate_pattern(spine[i], literals, depth + (is_repeated ? 1 : 0), var_depths);
        }

        if (is_ellipsis(tail)) {
            throw SchemeException::Expander_Error(
                "syntax-rules: '...' cannot appear as a dotted pattern tail");
        }
        validate_pattern(tail, literals, depth, var_depths);
    }

    // Collect all pattern variable names occurring within a subpattern.
    void collect_pattern_vars(const Datum& pat,
                              const std::unordered_set<std::string>& literals,
                              std::unordered_set<std::string>& vars) {
        if (is_symbol(pat)) {
            const std::string& sym = as_symbol(pat);
            if (sym != "_" && sym != "..." && !literals.contains(sym)) {
                vars.insert(sym);
            }
            return;
        }
        if (pat.getType() == Datum_Type::D_Pair) {
            const auto& p = as_pair(pat);
            collect_pattern_vars(p.first, literals, vars);
            collect_pattern_vars(p.second, literals, vars);
        }
    }

    // Validate template ellipsis depths against the rule's pattern variable depths.
    // Returns the maximum pattern variable depth found inside tmpl (or -1 if none).
    int validate_template(const Datum& tmpl,
                          const std::unordered_map<std::string, int>& var_depths,
                          int ellipsis_depth) {
        if (is_symbol(tmpl)) {
            const std::string& sym = as_symbol(tmpl);
            if (sym == "...") {
                throw SchemeException::Expander_Error(
                    "syntax-rules: unexpected standalone '...' in template");
            }
            auto it = var_depths.find(sym);
            if (it == var_depths.end()) {
                return -1;
            }
            if (it->second > ellipsis_depth) {
                throw SchemeException::Expander_Error(
                    "syntax-rules: pattern variable '" + sym +
                    "' requires ellipsis depth " + std::to_string(it->second));
            }
            return it->second;
        }

        if (tmpl.getType() != Datum_Type::D_Pair) {
            return -1;
        }

        const auto [spine, tail] = decompose_list(tmpl);
        if (is_ellipsis(tail)) {
            throw SchemeException::Expander_Error(
                "syntax-rules: '...' cannot appear as a dotted template tail");
        }

        int max_depth = -1;
        for (size_t i = 0; i < spine.size();) {
            if (is_ellipsis(spine[i])) {
                throw SchemeException::Expander_Error(
                    "syntax-rules: misplaced '...' in template");
            }
            int ell_count = 0;
            while (i + 1 + static_cast<size_t>(ell_count) < spine.size() &&
                   is_ellipsis(spine[i + 1 + static_cast<size_t>(ell_count)])) {
                ++ell_count;
            }
            const int sub_max = validate_template(spine[i], var_depths, ellipsis_depth + ell_count);
            if (ell_count > 0 && sub_max < ellipsis_depth + ell_count) {
                throw SchemeException::Expander_Error(
                    "syntax-rules: template ellipsis does not drive any pattern variable of matching depth");
            }
            max_depth = std::max(max_depth, sub_max);
            i += 1 + static_cast<size_t>(ell_count);
        }

        max_depth = std::max(max_depth, validate_template(tail, var_depths, ellipsis_depth));
        return max_depth;
    }

    // Collect all pattern variables referenced inside a subtemplate.
    void collect_template_vars(const Datum& tmpl,
                               const std::unordered_map<std::string, int>& var_depths,
                               std::unordered_set<std::string>& out) {
        if (is_symbol(tmpl)) {
            const std::string& sym = as_symbol(tmpl);
            if (var_depths.contains(sym)) {
                out.insert(sym);
            }
            return;
        }
        if (tmpl.getType() == Datum_Type::D_Pair) {
            const auto& p = as_pair(tmpl);
            collect_template_vars(p.first, var_depths, out);
            collect_template_vars(p.second, var_depths, out);
        }
    }

    // Recursive pattern matcher supporting _, literals, constants, dotted tails, and nested '...'.
    bool match_pattern(const Datum& pat,
                       const Datum& input,
                       const std::unordered_set<std::string>& literals,
                       MatchEnv& env) {
        if (is_symbol(pat)) {
            const std::string& sym = as_symbol(pat);
            if (sym == "_") {
                return true;
            }
            if (literals.contains(sym)) {
                return is_symbol(input) && as_symbol(input) == sym;
            }
            MatchValue captured = MatchValue::leaf(input);
            auto it = env.find(sym);
            if (it == env.end()) {
                env.emplace(sym, std::move(captured));
                return true;
            }
            return match_value_equal(it->second, captured);
        }

        if (pat.getType() != Datum_Type::D_Pair) {
            return datum_syntax_equal(pat, input);
        }

        const auto [spine, pat_tail] = decompose_list(pat);
        std::optional<size_t> ellipsis_idx;
        for (size_t i = 0; i < spine.size(); ++i) {
            if (is_ellipsis(spine[i])) {
                ellipsis_idx = i;
                break;
            }
        }

        // Case 1: No ellipsis at this list level -> walk exact spine length on input.
        if (!ellipsis_idx.has_value()) {
            Datum curr = input;
            for (const Datum& pat_elem : spine) {
                if (curr.getType() != Datum_Type::D_Pair) {
                    return false;
                }
                const auto& p = as_pair(curr);
                if (!match_pattern(pat_elem, p.first, literals, env)) {
                    return false;
                }
                curr = p.second;
            }
            return match_pattern(pat_tail, curr, literals, env);
        }

        // Case 2: Has ellipsis at *ellipsis_idx -> split into prefix, repeated, suffix, and tail.
        const size_t ell = *ellipsis_idx;
        const size_t prefix_len = ell - 1;
        const size_t suffix_len = spine.size() - ell - 1;
        const Datum& rep_pat = spine[ell - 1];

        const auto [in_elems, in_tail] = decompose_list(input);
        if (in_elems.size() < prefix_len + suffix_len) {
            return false;
        }
        const size_t rep_count = in_elems.size() - prefix_len - suffix_len;

        // 2a. Match fixed prefix elements.
        for (size_t i = 0; i < prefix_len; ++i) {
            if (!match_pattern(spine[i], in_elems[i], literals, env)) {
                return false;
            }
        }

        // 2b. Match repeated element rep_count times (including zero times).
        std::unordered_set<std::string> sub_vars;
        collect_pattern_vars(rep_pat, literals, sub_vars);

        std::unordered_map<std::string, std::vector<MatchValue>> grouped;
        for (const auto& var : sub_vars) {
            grouped[var].reserve(rep_count);
        }

        for (size_t r = 0; r < rep_count; ++r) {
            MatchEnv sub_env;
            if (!match_pattern(rep_pat, in_elems[prefix_len + r], literals, sub_env)) {
                return false;
            }
            for (const auto& var : sub_vars) {
                grouped[var].push_back(std::move(sub_env.at(var)));
            }
        }

        MatchEnv rep_merged;
        for (auto& [var, vec] : grouped) {
            rep_merged.emplace(var, MatchValue::list(std::move(vec)));
        }
        if (!merge_match_env(env, rep_merged)) {
            return false;
        }

        // 2c. Match fixed suffix elements.
        for (size_t i = 0; i < suffix_len; ++i) {
            if (!match_pattern(spine[ell + 1 + i],
                               in_elems[prefix_len + rep_count + i],
                               literals,
                               env)) {
                return false;
            }
        }

        // 2d. Match remaining dotted tail (or D_NIL for proper lists).
        return match_pattern(pat_tail, in_tail, literals, env);
    }

    // Look up the leaf Datum for pattern variable `name` along active ellipsis indices.
    Datum lookup_match_value(const MatchEnv& env,
                             const std::string& name,
                             int var_depth,
                             const std::vector<size_t>& indices) {
        const MatchValue* curr = &env.at(name);
        for (int level = 0; level < var_depth; ++level) {
            const auto& vec = std::get<std::vector<MatchValue>>(curr->data);
            curr = &vec[indices[static_cast<size_t>(level)]];
        }
        return std::get<Datum>(curr->data);
    }

    // Determine the repetition count for a subtemplate at current ellipsis nesting `indices`.
    size_t compute_ellipsis_length(const Datum& subtemplate,
                                   const SyntaxRule& rule,
                                   const MatchEnv& env,
                                   const std::vector<size_t>& indices) {
        std::unordered_set<std::string> vars;
        collect_template_vars(subtemplate, rule.var_depths, vars);

        const int current_level = static_cast<int>(indices.size());
        std::optional<size_t> expected_len;

        for (const auto& var : vars) {
            const int var_depth = rule.var_depths.at(var);
            if (var_depth <= current_level) {
                continue;  // Outer/scalar variable: broadcast across this repetition.
            }
            const MatchValue* curr = &env.at(var);
            for (int lv = 0; lv < current_level; ++lv) {
                const auto& vec = std::get<std::vector<MatchValue>>(curr->data);
                curr = &vec[indices[static_cast<size_t>(lv)]];
            }
            const size_t len = std::get<std::vector<MatchValue>>(curr->data).size();
            if (!expected_len.has_value()) {
                expected_len = len;
            } else if (*expected_len != len) {
                throw SchemeException::Expander_Error(
                    "syntax-rules: mismatched repetition lengths in macro template");
            }
        }

        if (!expected_len.has_value()) {
            throw SchemeException::Expander_Error(
                "syntax-rules: no driving pattern variable found for template ellipsis");
        }
        return *expected_len;
    }
}

namespace Expander {
    // -------------------------------------------------------------------------
    // Persistent Expander implementation (Module 1, Module 2, Module 5)
    // -------------------------------------------------------------------------
    struct Expander::Impl {
        std::unordered_map<std::string, MacroDef> macros;
        bool definition_section_closed = false;
        uint64_t hygiene_counter = 0;
        std::unordered_map<std::string, std::string> aliases;

        std::string gensym(const std::string& hint) {
            return "__hyg_" + std::to_string(++hygiene_counter) + "_" + hint;
        }

        // Symbols that should retain their original spelling during macro template hygiene renaming.
        bool should_preserve_symbol(const std::string& name, const MacroDef& macro_def) const {
            static const std::unordered_set<std::string> kReservedSyntax = {
                // Core special forms
                "quote", "if", "begin", "define", "set!", "lambda",
                // Built-in derived forms
                "let", "letrec", "cond", "and", "or",
                // Auxiliary syntax and macro keywords
                "else", "=>", "define-syntax", "syntax-rules", "..."
            };
            return kReservedSyntax.contains(name) ||
                   macro_def.literals.contains(name) ||
                   macros.contains(name);
        }

        // Parse and record (define-syntax <name> (syntax-rules (<literals>...) <rules>...)).
        void register_macro(const Datum& datum) {
            auto top_opt = to_proper_list(datum);
            if (!top_opt || top_opt->size() != 3 || !is_symbol((*top_opt)[1])) {
                throw SchemeException::Expander_Error(
                    "define-syntax expects (define-syntax <name> (syntax-rules ...))");
            }

            const std::string macro_name = as_symbol((*top_opt)[1]);
            if (macro_name == "_" || macro_name == "...") {
                throw SchemeException::Expander_Error(
                    "define-syntax: invalid macro name '" + macro_name + "'");
            }

            auto spec_opt = to_proper_list((*top_opt)[2]);
            if (!spec_opt || spec_opt->size() < 3 ||
                !is_symbol((*spec_opt)[0]) || as_symbol((*spec_opt)[0]) != "syntax-rules") {
                throw SchemeException::Expander_Error(
                    "define-syntax expects a non-empty (syntax-rules (<literals>...) <rule>...)");
            }

            // Parse literal identifier list.
            auto lit_opt = to_proper_list((*spec_opt)[1]);
            if (!lit_opt) {
                throw SchemeException::Expander_Error(
                    "syntax-rules literals must be a proper list of symbols");
            }
            MacroDef def;
            def.name = macro_name;
            for (const Datum& lit : *lit_opt) {
                if (!is_symbol(lit)) {
                    throw SchemeException::Expander_Error(
                        "syntax-rules literal must be a symbol");
                }
                const std::string& lit_name = as_symbol(lit);
                if (lit_name == "..." || lit_name == "_") {
                    throw SchemeException::Expander_Error(
                        "syntax-rules literal cannot be '_' or '...'");
                }
                def.literals.insert(lit_name);
            }

            // Parse and statically validate every (pattern template) rule.
            for (size_t i = 2; i < spec_opt->size(); ++i) {
                auto rule_opt = to_proper_list((*spec_opt)[i]);
                if (!rule_opt || rule_opt->size() != 2) {
                    throw SchemeException::Expander_Error(
                        "Each syntax-rules clause must be a 2-element list (pattern template)");
                }

                const Datum& full_pattern = (*rule_opt)[0];
                if (full_pattern.getType() != Datum_Type::D_Pair ||
                    !is_symbol(as_pair(full_pattern).first)) {
                    throw SchemeException::Expander_Error(
                        "syntax-rules pattern must be a list starting with a keyword symbol");
                }

                SyntaxRule rule;
                rule.pattern_tail = as_pair(full_pattern).second;
                rule.template_datum = (*rule_opt)[1];

                validate_pattern(rule.pattern_tail, def.literals, 0, rule.var_depths);
                validate_template(rule.template_datum, rule.var_depths, 0);
                def.rules.push_back(std::move(rule));
            }

            macros.insert_or_assign(macro_name, std::move(def));
        }

        // Instantiate a template Datum with active ellipsis indices and per-invocation hygiene renaming.
        Datum instantiate_template(const Datum& tmpl,
                                   const MacroDef& macro_def,
                                   const SyntaxRule& rule,
                                   const MatchEnv& env,
                                   std::vector<size_t>& indices,
                                   std::unordered_map<std::string, std::string>& rename_map,
                                   bool in_quote) {
            if (is_symbol(tmpl)) {
                const std::string& name = as_symbol(tmpl);
                auto var_it = rule.var_depths.find(name);
                if (var_it != rule.var_depths.end()) {
                    // Pattern variable: substitute caller's syntax datum directly (never rename).
                    return lookup_match_value(env, name, var_it->second, indices);
                }

                // Quoted symbols and reserved/macro/literal keywords stay un-renamed.
                if (in_quote || should_preserve_symbol(name, macro_def)) {
                    return tmpl;
                }

                // Template-introduced identifier: allocate one fresh name per macro invocation
                // and record a definition-site fallback alias for free global bindings.
                auto ren_it = rename_map.find(name);
                if (ren_it == rename_map.end()) {
                    std::string fresh = gensym(name);
                    aliases[fresh] = name;
                    ren_it = rename_map.emplace(name, std::move(fresh)).first;
                }
                return make_symbol(ren_it->second);
            }

            if (tmpl.getType() != Datum_Type::D_Pair) {
                return tmpl;
            }

            // Inside (quote ...), pattern variables still substitute, but template symbols are data.
            const auto& first_pair = as_pair(tmpl);
            if (!in_quote &&
                is_symbol(first_pair.first) &&
                as_symbol(first_pair.first) == "quote" &&
                !rule.var_depths.contains("quote")) {
                Datum quoted_tail = instantiate_template(
                    first_pair.second, macro_def, rule, env, indices, rename_map, true);
                return make_pair(first_pair.first, std::move(quoted_tail));
            }

            const auto [spine, tail] = decompose_list(tmpl);
            std::vector<Datum> out_elems;
            for (size_t i = 0; i < spine.size();) {
                int ell_count = 0;
                while (i + 1 + static_cast<size_t>(ell_count) < spine.size() &&
                       is_ellipsis(spine[i + 1 + static_cast<size_t>(ell_count)])) {
                    ++ell_count;
                }
                expand_ellipsis_splice(
                    spine[i], ell_count, macro_def, rule, env, indices, rename_map, in_quote, out_elems);
                i += 1 + static_cast<size_t>(ell_count);
            }

            Datum out_tail = instantiate_template(
                tail, macro_def, rule, env, indices, rename_map, in_quote);
            return make_list(out_elems, std::move(out_tail));
        }

        // Expand a subtemplate followed by `ell_count` consecutive '...' tokens into `out_elems`.
        void expand_ellipsis_splice(const Datum& subtemplate,
                                    int ell_count,
                                    const MacroDef& macro_def,
                                    const SyntaxRule& rule,
                                    const MatchEnv& env,
                                    std::vector<size_t>& indices,
                                    std::unordered_map<std::string, std::string>& rename_map,
                                    bool in_quote,
                                    std::vector<Datum>& out_elems) {
            if (ell_count == 0) {
                out_elems.push_back(instantiate_template(
                    subtemplate, macro_def, rule, env, indices, rename_map, in_quote));
                return;
            }
            const size_t count = compute_ellipsis_length(subtemplate, rule, env, indices);
            for (size_t idx = 0; idx < count; ++idx) {
                indices.push_back(idx);
                expand_ellipsis_splice(
                    subtemplate, ell_count - 1, macro_def, rule, env, indices, rename_map, in_quote, out_elems);
                indices.pop_back();
            }
        }

        // Try each rule in order for a user macro invocation and instantiate the first match.
        Datum expand_macro_call(const MacroDef& macro_def, const Datum& call_datum) {
            const Datum& call_tail = as_pair(call_datum).second;
            for (const SyntaxRule& rule : macro_def.rules) {
                MatchEnv env;
                if (match_pattern(rule.pattern_tail, call_tail, macro_def.literals, env)) {
                    std::vector<size_t> indices;
                    std::unordered_map<std::string, std::string> rename_map;
                    return instantiate_template(
                        rule.template_datum, macro_def, rule, env, indices, rename_map, false);
                }
            }
            throw SchemeException::Expander_Error(
                "No syntax-rules pattern matched macro call: " + macro_def.name);
        }

        // ---------------------------------------------------------------------
        // Built-in derived forms (Module 2): let, letrec, and, or, cond
        // ---------------------------------------------------------------------

        // Parse ((var init) ...) binding list shared by let and letrec.
        std::pair<std::vector<Datum>, std::vector<Datum>>
        parse_bindings(const Datum& bindings_datum, const std::string& form_name) {
            auto list_opt = to_proper_list(bindings_datum);
            if (!list_opt) {
                throw SchemeException::Expander_Error(
                    form_name + ": bindings must be a proper list");
            }
            std::vector<Datum> vars;
            std::vector<Datum> inits;
            std::unordered_set<std::string> seen;
            vars.reserve(list_opt->size());
            inits.reserve(list_opt->size());

            for (const Datum& entry : *list_opt) {
                auto pair_opt = to_proper_list(entry);
                if (!pair_opt || pair_opt->size() != 2 || !is_symbol((*pair_opt)[0])) {
                    throw SchemeException::Expander_Error(
                        form_name + ": each binding must have shape (<symbol> <init>)");
                }
                const std::string& var_name = as_symbol((*pair_opt)[0]);
                if (!seen.insert(var_name).second) {
                    throw SchemeException::Expander_Error(
                        form_name + ": duplicate binding variable '" + var_name + "'");
                }
                vars.push_back((*pair_opt)[0]);
                inits.push_back((*pair_opt)[1]);
            }
            return {std::move(vars), std::move(inits)};
        }

        // (let ((x e) ...) body ...) => ((lambda (x ...) body ...) e ...)
        Datum expand_let(const std::vector<Datum>& elements,
                         const std::unordered_set<std::string>& shadowed,
                         int depth) {
            if (elements.size() < 3) {
                throw SchemeException::Expander_Error(
                    "let expects a bindings list and at least 1 body expression");
            }
            auto [vars, inits] = parse_bindings(elements[1], "let");

            std::vector<Datum> lambda_form;
            lambda_form.reserve(elements.size());
            lambda_form.push_back(make_symbol("lambda"));
            lambda_form.push_back(make_list(vars));
            for (size_t i = 2; i < elements.size(); ++i) {
                lambda_form.push_back(elements[i]);
            }

            std::vector<Datum> call_form;
            call_form.reserve(1 + inits.size());
            call_form.push_back(make_list(lambda_form));
            for (auto& init : inits) {
                call_form.push_back(std::move(init));
            }
            return expand_expr(make_list(call_form), shadowed, depth + 1);
        }

        // (letrec ((x e) ...) body ...) => ((lambda (x ...) (set! x e) ... body ...) #f ...)
        Datum expand_letrec(const std::vector<Datum>& elements,
                            const std::unordered_set<std::string>& shadowed,
                            int depth) {
            if (elements.size() < 3) {
                throw SchemeException::Expander_Error(
                    "letrec expects a bindings list and at least 1 body expression");
            }
            auto [vars, inits] = parse_bindings(elements[1], "letrec");

            std::vector<Datum> lambda_form;
            lambda_form.reserve(2 + vars.size() + (elements.size() - 2));
            lambda_form.push_back(make_symbol("lambda"));
            lambda_form.push_back(make_list(vars));
            for (size_t i = 0; i < vars.size(); ++i) {
                lambda_form.push_back(make_list({make_symbol("set!"), vars[i], inits[i]}));
            }
            for (size_t i = 2; i < elements.size(); ++i) {
                lambda_form.push_back(elements[i]);
            }

            std::vector<Datum> call_form;
            call_form.reserve(1 + vars.size());
            call_form.push_back(make_list(lambda_form));
            for (size_t i = 0; i < vars.size(); ++i) {
                call_form.push_back(make_bool(false));
            }
            return expand_expr(make_list(call_form), shadowed, depth + 1);
        }

        // (and) => #t; (and e) => e; (and e1 e2 ...) => (if e1 (and e2 ...) #f)
        Datum expand_and(const std::vector<Datum>& elements,
                         const std::unordered_set<std::string>& shadowed,
                         int depth) {
            if (elements.size() == 1) {
                return make_bool(true);
            }
            if (elements.size() == 2) {
                return expand_expr(elements[1], shadowed, depth + 1);
            }

            std::vector<Datum> rest_and;
            rest_and.reserve(elements.size() - 1);
            rest_and.push_back(make_symbol("and"));
            for (size_t i = 2; i < elements.size(); ++i) {
                rest_and.push_back(elements[i]);
            }

            Datum expanded_first = expand_expr(elements[1], shadowed, depth + 1);
            Datum expanded_rest = expand_and(rest_and, shadowed, depth + 1);
            return make_list({make_symbol("if"),
                              std::move(expanded_first),
                              std::move(expanded_rest),
                              make_bool(false)});
        }

        // (or) => #f; (or e) => e;
        // (or e1 e2 ...) => ((lambda (tmp) (if tmp tmp (or e2 ...))) e1)
        Datum expand_or(const std::vector<Datum>& elements,
                        const std::unordered_set<std::string>& shadowed,
                        int depth) {
            if (elements.size() == 1) {
                return make_bool(false);
            }
            if (elements.size() == 2) {
                return expand_expr(elements[1], shadowed, depth + 1);
            }

            std::vector<Datum> rest_or;
            rest_or.reserve(elements.size() - 1);
            rest_or.push_back(make_symbol("or"));
            for (size_t i = 2; i < elements.size(); ++i) {
                rest_or.push_back(elements[i]);
            }

            Datum tmp = make_symbol(gensym("or"));
            Datum expanded_first = expand_expr(elements[1], shadowed, depth + 1);
            Datum expanded_rest = expand_or(rest_or, shadowed, depth + 1);

            Datum if_expr = make_list({make_symbol("if"), tmp, tmp, std::move(expanded_rest)});
            Datum lam = make_list({make_symbol("lambda"), make_list({tmp}), std::move(if_expr)});
            return make_list({std::move(lam), std::move(expanded_first)});
        }

        // Expand (cond clause ...) supporting normal, else, test-only, and (test => proc) clauses.
        Datum expand_cond_clauses(const std::vector<Datum>& elements,
                                  size_t idx,
                                  const std::unordered_set<std::string>& shadowed,
                                  int depth) {
            if (idx >= elements.size()) {
                // No matching clause and no else => Void via (if #f #f).
                return make_list({make_symbol("if"), make_bool(false), make_bool(false)});
            }

            auto clause_opt = to_proper_list(elements[idx]);
            if (!clause_opt || clause_opt->empty()) {
                throw SchemeException::Expander_Error(
                    "cond: each clause must be a non-empty proper list");
            }
            const auto& clause = *clause_opt;

            // Else clause: must be the final clause and contain at least one body expression.
            if (is_symbol(clause[0]) &&
                as_symbol(clause[0]) == "else" &&
                !shadowed.contains("else")) {
                if (idx + 1 != elements.size()) {
                    throw SchemeException::Expander_Error(
                        "cond: 'else' clause must be the last clause");
                }
                if (clause.size() < 2) {
                    throw SchemeException::Expander_Error(
                        "cond: 'else' clause requires at least 1 expression");
                }
                std::vector<Datum> begin_form;
                begin_form.reserve(clause.size());
                begin_form.push_back(make_symbol("begin"));
                for (size_t i = 1; i < clause.size(); ++i) {
                    begin_form.push_back(expand_expr(clause[i], shadowed, depth + 1));
                }
                return make_list(begin_form);
            }

            Datum expanded_test = expand_expr(clause[0], shadowed, depth + 1);
            Datum expanded_rest = expand_cond_clauses(elements, idx + 1, shadowed, depth + 1);

            // Test-only clause: (test)
            if (clause.size() == 1) {
                Datum tmp = make_symbol(gensym("cond"));
                Datum if_expr = make_list({make_symbol("if"), tmp, tmp, std::move(expanded_rest)});
                Datum lam = make_list({make_symbol("lambda"), make_list({tmp}), std::move(if_expr)});
                return make_list({std::move(lam), std::move(expanded_test)});
            }

            // Arrow clause: (test => proc)
            if (is_symbol(clause[1]) &&
                as_symbol(clause[1]) == "=>" &&
                !shadowed.contains("=>")) {
                if (clause.size() != 3) {
                    throw SchemeException::Expander_Error(
                        "cond: '=>' clause must have shape (test => receiver)");
                }
                Datum expanded_proc = expand_expr(clause[2], shadowed, depth + 1);
                Datum tmp = make_symbol(gensym("cond"));
                Datum apply_expr = make_list({std::move(expanded_proc), tmp});
                Datum if_expr = make_list(
                    {make_symbol("if"), tmp, std::move(apply_expr), std::move(expanded_rest)});
                Datum lam = make_list({make_symbol("lambda"), make_list({tmp}), std::move(if_expr)});
                return make_list({std::move(lam), std::move(expanded_test)});
            }

            // Standard clause: (test e1 e2 ...)
            std::vector<Datum> begin_form;
            begin_form.reserve(clause.size());
            begin_form.push_back(make_symbol("begin"));
            for (size_t i = 1; i < clause.size(); ++i) {
                begin_form.push_back(expand_expr(clause[i], shadowed, depth + 1));
            }
            return make_list({make_symbol("if"),
                              std::move(expanded_test),
                              make_list(begin_form),
                              std::move(expanded_rest)});
        }

        // ---------------------------------------------------------------------
        // Main recursive expression expander
        // ---------------------------------------------------------------------
        Datum expand_expr(const Datum& datum,
                          const std::unordered_set<std::string>& shadowed,
                          int depth) {
            if (depth > kMaxExpansionDepth) {
                throw SchemeException::Infinite_Loop(
                    "Maximum macro expansion depth exceeded",
                    SchemeException::Position::Expander);
            }

            if (datum.getType() != Datum_Type::D_Pair) {
                return datum;
            }

            const auto& first_pair = as_pair(datum);
            if (is_symbol(first_pair.first)) {
                const std::string& head = as_symbol(first_pair.first);

                if (!shadowed.contains(head)) {
                    // define-syntax is rejected outside the top-level definition section.
                    if (head == "define-syntax") {
                        throw SchemeException::Expander_Error(
                            "define-syntax is only allowed in top-level definition section");
                    }

                    // User-defined macro invocation (handled before to_proper_list to allow dotted calls).
                    auto macro_it = macros.find(head);
                    if (macro_it != macros.end()) {
                        Datum rewritten = expand_macro_call(macro_it->second, datum);
                        return expand_expr(rewritten, shadowed, depth + 1);
                    }

                    // Quote preserves its datum verbatim without recursive expansion.
                    if (head == "quote") {
                        return datum;
                    }

                    auto elems_opt = to_proper_list(datum);
                    if (!elems_opt) {
                        // Let Analyzer reject malformed dotted expressions.
                        return datum;
                    }
                    const auto& elements = *elems_opt;

                    // Core special forms: protect non-expression positions and extend shadowing.
                    if (head == "lambda") {
                        if (elements.size() < 3) {
                            return datum;
                        }
                        auto inner_shadowed = shadowed;
                        extract_formal_names(elements[1], inner_shadowed);
                        std::vector<Datum> out;
                        out.reserve(elements.size());
                        out.push_back(elements[0]);
                        out.push_back(elements[1]);
                        for (size_t i = 2; i < elements.size(); ++i) {
                            out.push_back(expand_expr(elements[i], inner_shadowed, depth + 1));
                        }
                        return make_list(out);
                    }

                    if (head == "define") {
                        if (elements.size() < 3) {
                            return datum;
                        }
                        if (is_symbol(elements[1])) {
                            if (elements.size() != 3) {
                                return datum;
                            }
                            return make_list({elements[0],
                                              elements[1],
                                              expand_expr(elements[2], shadowed, depth + 1)});
                        }
                        if (elements[1].getType() == Datum_Type::D_Pair) {
                            auto inner_shadowed = shadowed;
                            extract_formal_names(as_pair(elements[1]).second, inner_shadowed);
                            std::vector<Datum> out;
                            out.reserve(elements.size());
                            out.push_back(elements[0]);
                            out.push_back(elements[1]);
                            for (size_t i = 2; i < elements.size(); ++i) {
                                out.push_back(expand_expr(elements[i], inner_shadowed, depth + 1));
                            }
                            return make_list(out);
                        }
                        return datum;
                    }

                    if (head == "set!") {
                        if (elements.size() != 3) {
                            return datum;
                        }
                        return make_list({elements[0],
                                          elements[1],
                                          expand_expr(elements[2], shadowed, depth + 1)});
                    }

                    if (head == "if" || head == "begin") {
                        std::vector<Datum> out;
                        out.reserve(elements.size());
                        out.push_back(elements[0]);
                        for (size_t i = 1; i < elements.size(); ++i) {
                            out.push_back(expand_expr(elements[i], shadowed, depth + 1));
                        }
                        return make_list(out);
                    }

                    // Built-in derived forms.
                    if (head == "let") {
                        return expand_let(elements, shadowed, depth);
                    }
                    if (head == "letrec") {
                        return expand_letrec(elements, shadowed, depth);
                    }
                    if (head == "and") {
                        return expand_and(elements, shadowed, depth);
                    }
                    if (head == "or") {
                        return expand_or(elements, shadowed, depth);
                    }
                    if (head == "cond") {
                        return expand_cond_clauses(elements, 1, shadowed, depth);
                    }
                }
            }

            // Fallback: ordinary procedure call -> recursively expand operator and all operands.
            auto elems_opt = to_proper_list(datum);
            if (!elems_opt) {
                return datum;
            }
            std::vector<Datum> out;
            out.reserve(elems_opt->size());
            for (const Datum& elem : *elems_opt) {
                out.push_back(expand_expr(elem, shadowed, depth + 1));
            }
            return make_list(out);
        }
    };

    Expander::Expander() : impl_(std::make_unique<Impl>()) {}
    Expander::~Expander() = default;
    Expander::Expander(Expander&&) noexcept = default;
    Expander& Expander::operator=(Expander&&) noexcept = default;

    std::optional<Datum_Utility::Datum>
    Expander::expand_top_level(const Datum_Utility::Datum& datum) {
        if (datum.getType() == Datum_Type::D_Pair) {
            const auto& p = as_pair(datum);
            if (is_symbol(p.first) && as_symbol(p.first) == "define-syntax") {
                if (impl_->definition_section_closed) {
                    throw SchemeException::Expander_Error(
                        "define-syntax is not allowed after the first top-level expression");
                }
                impl_->register_macro(datum);
                return std::nullopt;
            }
        }

        Datum expanded = impl_->expand_expr(datum, {}, 0);
        if (!is_definition_form(expanded)) {
            impl_->definition_section_closed = true;
        }
        return expanded;
    }

    void Expander::register_aliases(Frame::CompileEnv& compile_env) const {
        for (const auto& [introduced, original] : impl_->aliases) {
            compile_env.add_alias(introduced, original);
        }
    }
}
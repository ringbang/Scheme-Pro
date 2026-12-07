#include "Analyzer.h"
#include "Exception.h"

#include <algorithm>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace {
    using namespace Datum_Utility;

    struct ParsedFormals {
        std::vector<std::string> names;
        size_t fixed_count = 0;
        bool has_rest = false;
    };

    // Type-checking and unboxing helpers for Datum values.
    bool is_symbol(const Datum& d) {
        return d.getType() == Datum_Type::D_Symbol;
    }

    const std::string& as_symbol(const Datum& d) {
        return std::static_pointer_cast<SymbolDatum>(d.base)->value;
    }

    const std::pair<Datum, Datum>& as_pair(const Datum& d) {
        return std::static_pointer_cast<PairDatum>(d.base)->value;
    }

    // Flatten a proper list (Pair chain ending in D_NIL) into a vector.
    // Returns std::nullopt if the datum is not a proper list (e.g. dotted pair).
    std::optional<std::vector<Datum>> to_proper_list(const Datum& d) {
        std::vector<Datum> elements;
        Datum current = d;
        while (current.getType() == Datum_Type::D_Pair) {
            const auto& p = as_pair(current);
            elements.push_back(p.first);   // Push car
            current = p.second;            // Advance to cdr
        }
        if (current.getType() != Datum_Type::D_NIL) {
            return std::nullopt;           // Dotted list or non-list
        }
        return elements;
    }

    // Forward declaration for mutual recursion across form analyzers.
    AST::ASTNode analyze_expr(const Datum& datum, Frame::CompileEnv& env, bool allow_define);

    // Parse lambda/define formal parameters into fixed parameter count, rest flag, and unique names.
    // Supports: (), (x y), (x y . rest), and args.
    ParsedFormals parse_formals(const Datum& formals) {
        ParsedFormals result;

        switch (formals.getType()) {
            case Datum_Type::D_NIL:
                // Zero-argument fixed formals: ()
                return result;

            case Datum_Type::D_Symbol:
                // Variadic formals collecting all arguments into one rest list: args
                result.names.push_back(as_symbol(formals));
                result.fixed_count = 0;
                result.has_rest = true;
                return result;

            case Datum_Type::D_Pair: {
                std::unordered_set<std::string> seen;
                Datum curr = formals;

                // Walk fixed parameters along the Pair chain
                while (curr.getType() == Datum_Type::D_Pair) {
                    const auto& p = as_pair(curr);
                    if (!is_symbol(p.first)) {
                        throw SchemeException::Incorrect_Form(
                            "Formal parameter must be a symbol",
                            SchemeException::Position::Analyzer);
                    }
                    const std::string& name = as_symbol(p.first);
                    if (!seen.insert(name).second) {
                        throw SchemeException::Incorrect_Form(
                            "Duplicate formal parameter: " + name,
                            SchemeException::Position::Analyzer);
                    }
                    result.names.push_back(name);
                    ++result.fixed_count;
                    curr = p.second;
                }

                // Check tail of the Pair chain: either D_NIL (fixed) or D_Symbol (dotted rest)
                if (curr.getType() == Datum_Type::D_NIL) {
                    result.has_rest = false;
                    return result;
                }
                if (curr.getType() == Datum_Type::D_Symbol) {
                    const std::string& rest_name = as_symbol(curr);
                    if (!seen.insert(rest_name).second) {
                        throw SchemeException::Incorrect_Form(
                            "Duplicate formal parameter: " + rest_name,
                            SchemeException::Position::Analyzer);
                    }
                    result.names.push_back(rest_name);
                    result.has_rest = true;
                    return result;
                }

                throw SchemeException::Incorrect_Form(
                    "Invalid dotted formal parameter tail",
                    SchemeException::Position::Analyzer);
            }

            default:
                throw SchemeException::Incorrect_Form(
                    "Invalid formal parameter list",
                    SchemeException::Position::Analyzer);
        }
    }

    // Shared helper that constructs a LambdaNode from formals and body slice elements[body_start..].
    AST::ASTNode build_lambda(const Datum& formals,
                              const std::vector<Datum>& elements,
                              size_t body_start,
                              Frame::CompileEnv& env) {
        if (body_start >= elements.size()) {
            throw SchemeException::Incorrect_Form(
                "lambda body must contain at least 1 expression",
                SchemeException::Position::Analyzer);
        }

        ParsedFormals parsed = parse_formals(formals);
        // Extend compile-time scope with parameter bindings (fixed params at [0..fixed_count-1],
        // optional rest param at [fixed_count]).
        Frame::CompileEnv local_env(&env, parsed.names);

        std::vector<AST::ASTNode> body;
        body.reserve(elements.size() - body_start);
        for (size_t i = body_start; i < elements.size(); ++i) {
            // Internal definitions inside lambda are forbidden in OurScheme.
            body.push_back(analyze_expr(elements[i], local_env, false));
        }

        return AST::ASTNode(std::make_shared<AST::LambdaNode>(
            parsed.fixed_count, parsed.has_rest, std::move(body)));
    }

    // Analyze (quote datum): preserve datum as raw data without recursive analysis.
    AST::ASTNode analyze_quote(const std::vector<Datum>& elements) {
        if (elements.size() != 2) {
            throw SchemeException::Incorrect_Form(
                "quote expects exactly 1 argument",
                SchemeException::Position::Analyzer);
        }
        return AST::ASTNode(std::make_shared<AST::LiteralNode>(elements[1]));
    }

    // Analyze (if test consequent [alternative]).
    AST::ASTNode analyze_if(const std::vector<Datum>& elements, Frame::CompileEnv& env) {
        if (elements.size() != 3 && elements.size() != 4) {
            throw SchemeException::Incorrect_Form(
                "if expects 2 or 3 subexpressions",
                SchemeException::Position::Analyzer);
        }
        AST::ASTNode test = analyze_expr(elements[1], env, false);
        AST::ASTNode conseq = analyze_expr(elements[2], env, false);
        if (elements.size() == 3) {
            return AST::ASTNode(std::make_shared<AST::IfNode>(
                std::move(test), std::move(conseq)));
        }
        std::optional<AST::ASTNode> alter = analyze_expr(elements[3], env, false);
        return AST::ASTNode(std::make_shared<AST::IfNode>(
            std::move(test), std::move(conseq), std::move(alter)));
    }

    // Analyze (begin e1 e2 ...): must be non-empty; preserves top-level define permission.
    AST::ASTNode analyze_begin(const std::vector<Datum>& elements,
                               Frame::CompileEnv& env,
                               bool allow_define) {
        if (elements.size() < 2) {
            throw SchemeException::Incorrect_Form(
                "begin expects at least 1 expression",
                SchemeException::Position::Analyzer);
        }
        std::vector<AST::ASTNode> exprs;
        exprs.reserve(elements.size() - 1);
        for (size_t i = 1; i < elements.size(); ++i) {
            exprs.push_back(analyze_expr(elements[i], env, allow_define));
        }
        return AST::ASTNode(std::make_shared<AST::BeginNode>(std::move(exprs)));
    }

    // Analyze (set! var expr): target variable must already be bound in lexical scope.
    AST::ASTNode analyze_set(const std::vector<Datum>& elements, Frame::CompileEnv& env) {
        if (elements.size() != 3 || !is_symbol(elements[1])) {
            throw SchemeException::Incorrect_Form(
                "set! expects a variable symbol and a value expression",
                SchemeException::Position::Analyzer);
        }
        const std::string& name = as_symbol(elements[1]);
        const auto [depth, index] = env.resolve(name);
        if (depth == -1) {
            throw SchemeException::Analyzer_Error(
                "Cannot assign to unbound variable: " + name,
                SchemeException::Position::Analyzer);
        }
        AST::ASTNode value = analyze_expr(elements[2], env, false);
        return AST::ASTNode(std::make_shared<AST::SetNode>(
            depth, index, name, std::move(value)));
    }

    // Analyze (lambda formals body ...).
    AST::ASTNode analyze_lambda(const std::vector<Datum>& elements, Frame::CompileEnv& env) {
        if (elements.size() < 3) {
            throw SchemeException::Incorrect_Form(
                "lambda expects formals and at least 1 body expression",
                SchemeException::Position::Analyzer);
        }
        return build_lambda(elements[1], elements, 2, env);
    }

    // Analyze top-level (define name expr) and function shorthand (define (name . formals) body ...).
    AST::ASTNode analyze_define(const std::vector<Datum>& elements,
                                Frame::CompileEnv& env,
                                bool allow_define) {
        if (!allow_define || !env.is_global()) {
            throw SchemeException::Incorrect_Form(
                "define is only allowed at top level",
                SchemeException::Position::Analyzer);
        }
        if (elements.size() < 3) {
            throw SchemeException::Incorrect_Form(
                "define expects a target and an initializer or body",
                SchemeException::Position::Analyzer);
        }

        std::string target_name;
        bool is_function_shorthand = false;
        Datum formals = NilAccessor::nil_datum();

        if (is_symbol(elements[1])) {
            // Variable definition: (define name expr)
            if (elements.size() != 3) {
                throw SchemeException::Incorrect_Form(
                    "Variable define expects exactly 1 value expression",
                    SchemeException::Position::Analyzer);
            }
            target_name = as_symbol(elements[1]);
        } else if (elements[1].getType() == Datum_Type::D_Pair) {
            // Function shorthand: (define (name . formals) body ...)
            const auto& header = as_pair(elements[1]);
            if (!is_symbol(header.first)) {
                throw SchemeException::Incorrect_Form(
                    "Function define target name must be a symbol",
                    SchemeException::Position::Analyzer);
            }
            target_name = as_symbol(header.first);
            formals = header.second;
            is_function_shorthand = true;
        } else {
            throw SchemeException::Incorrect_Form(
                "Invalid define target",
                SchemeException::Position::Analyzer);
        }

        // Disallow duplicate definitions in the global frame.
        if (std::find(env.local_vars.begin(), env.local_vars.end(), target_name) !=
            env.local_vars.end()) {
            throw SchemeException::Double_Definition(
                "Duplicate top-level definition: " + target_name,
                SchemeException::Position::Analyzer);
        }

        // Pre-reserve the global slot so recursive definitions can resolve target_name.
        const auto [depth, index] = env.add(target_name);
        (void)depth;  // Always 0 because env.is_global() holds.

        try {
            AST::ASTNode value_node = is_function_shorthand
                ? build_lambda(formals, elements, 2, env)
                : analyze_expr(elements[2], env, false);
            return AST::ASTNode(std::make_shared<AST::DefineNode>(
                index, std::move(target_name), std::move(value_node)));
        } catch (...) {
            // Roll back the pre-reserved slot if initializer/body analysis fails.
            env.remove_last();
            throw;
        }
    }

    // Analyze (operator operand ...): neither operator nor operands may contain define.
    AST::ASTNode analyze_call(const std::vector<Datum>& elements, Frame::CompileEnv& env) {
        AST::ASTNode callee = analyze_expr(elements[0], env, false);
        std::vector<AST::ASTNode> args;
        args.reserve(elements.size() - 1);
        for (size_t i = 1; i < elements.size(); ++i) {
            args.push_back(analyze_expr(elements[i], env, false));
        }
        return AST::ASTNode(std::make_shared<AST::CallNode>(
            std::move(callee), std::move(args)));
    }

    // Main recursive dispatcher converting a Datum into a core ASTNode.
    AST::ASTNode analyze_expr(const Datum& datum, Frame::CompileEnv& env, bool allow_define) {
        switch (datum.getType()) {
            // Self-evaluating literals
            case Datum_Type::D_Boolean:
            case Datum_Type::D_Integer:
            case Datum_Type::D_Rational:
            case Datum_Type::D_Character:
            case Datum_Type::D_String:
                return AST::ASTNode(std::make_shared<AST::LiteralNode>(datum));

            // Bare empty list () is invalid syntax in Scheme
            case Datum_Type::D_NIL:
                throw SchemeException::Incorrect_Form(
                    "Empty list () is not a valid expression; use '() for a literal empty list",
                    SchemeException::Position::Analyzer);

            // Runtime-only datum variants cannot appear in source syntax
            case Datum_Type::D_Void:
            case Datum_Type::D_Primitive:
            case Datum_Type::D_Closure:
                throw SchemeException::Incorrect_Form(
                    "Runtime value cannot appear directly as source syntax",
                    SchemeException::Position::Analyzer);

            // Lexical variable reference
            case Datum_Type::D_Symbol: {
                const std::string& name = as_symbol(datum);
                const auto [depth, index] = env.resolve(name);
                if (depth == -1) {
                    throw SchemeException::Analyzer_Error(
                        "Unbound variable: " + name,
                        SchemeException::Position::Analyzer);
                }
                return AST::ASTNode(std::make_shared<AST::VariableNode>(depth, index, name));
            }

            // Special forms and procedure calls
            case Datum_Type::D_Pair: {
                auto elements_opt = to_proper_list(datum);
                if (!elements_opt) {
                    throw SchemeException::Incorrect_Form(
                        "Expression must be a proper list, not a dotted pair",
                        SchemeException::Position::Analyzer);
                }
                const auto& elements = *elements_opt;

                if (is_symbol(elements[0])) {
                    const std::string& head = as_symbol(elements[0]);

                    if (head == "quote") {
                        return analyze_quote(elements);
                    }
                    if (head == "if") {
                        return analyze_if(elements, env);
                    }
                    if (head == "begin") {
                        return analyze_begin(elements, env, allow_define);
                    }
                    if (head == "set!") {
                        return analyze_set(elements, env);
                    }
                    if (head == "define") {
                        return analyze_define(elements, env, allow_define);
                    }
                    if (head == "lambda") {
                        return analyze_lambda(elements, env);
                    }
                }

                // Fallback: procedure call (head can be either a symbol or a compound expression)
                return analyze_call(elements, env);
            }
        }

        throw SchemeException::Fatal_Error(
            "Unknown datum type in Analyzer",
            SchemeException::Position::Analyzer);
    }
}

namespace AST {
    ASTNode::ASTNode(ASTNodeBase* value) : root(value) {}
    ASTNode::ASTNode(std::shared_ptr<ASTNodeBase> value) : root(std::move(value)) {}
    ASTNodeBase* ASTNode::operator->() const { return root.get(); }
    ASTNodeBase& ASTNode::operator*() const { return *root; }
    ASTNodeBase* ASTNode::get() const { return root.get(); }

    LiteralNode::LiteralNode(Datum_Utility::Datum val) : value(std::move(val)) {}
    Evaluator::EvalResult LiteralNode::eval(Frame::Env&, bool) const {
        throw std::logic_error("AST evaluation is not implemented");
    }

    VariableNode::VariableNode(int depth, int idx, std::string name)
        : depth(depth), index(idx), name(std::move(name)) {}
    Evaluator::EvalResult VariableNode::eval(Frame::Env&, bool) const {
        throw std::logic_error("AST evaluation is not implemented");
    }

    IfNode::IfNode(ASTNode test, ASTNode conseq, std::optional<ASTNode> alter)
        : test(std::move(test)), consequent(std::move(conseq)), alternative(std::move(alter)) {}
    Evaluator::EvalResult IfNode::eval(Frame::Env&, bool) const {
        throw std::logic_error("AST evaluation is not implemented");
    }

    BeginNode::BeginNode(std::vector<ASTNode> exprs) : expressions(std::move(exprs)) {}
    Evaluator::EvalResult BeginNode::eval(Frame::Env&, bool) const {
        throw std::logic_error("AST evaluation is not implemented");
    }

    DefineNode::DefineNode(int idx, std::string name, ASTNode val)
        : index(idx), name(std::move(name)), value(std::move(val)) {}
    Evaluator::EvalResult DefineNode::eval(Frame::Env&, bool) const {
        throw std::logic_error("AST evaluation is not implemented");
    }

    SetNode::SetNode(int depth, int idx, std::string name, ASTNode val)
        : depth(depth), index(idx), name(std::move(name)), value(std::move(val)) {}
    Evaluator::EvalResult SetNode::eval(Frame::Env&, bool) const {
        throw std::logic_error("AST evaluation is not implemented");
    }

    LambdaNode::LambdaNode(size_t cnt, bool has_res, std::vector<ASTNode> body)
        : fixed_param_count(cnt), has_rest_param(has_res), body(std::move(body)) {}
    Evaluator::EvalResult LambdaNode::eval(Frame::Env&, bool) const {
        throw std::logic_error("AST evaluation is not implemented");
    }

    CallNode::CallNode(ASTNode callee, std::vector<ASTNode> args)
        : callee(std::move(callee)), args(std::move(args)) {}
    Evaluator::EvalResult CallNode::eval(Frame::Env&, bool) const {
        throw std::logic_error("AST evaluation is not implemented");
    }
}

namespace Analyzer {
    AST::ASTNode analyze(const Datum_Utility::Datum& datum, Frame::CompileEnv& env) {
        return analyze_expr(datum, env, env.is_global());
    }
}
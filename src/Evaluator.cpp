#include "Evaluator.h"
#include "Analyzer.h"
#include "Exception.h"

#include <cstdint>
#include <iostream>
#include <limits>
#include <numeric>
#include <ostream>
#include <stdexcept>
#include <string>
#include <utility>

namespace {
    using namespace Datum_Utility;

    // Exact rational representation used internally for all numeric arithmetic.
    // Invariants: den > 0, gcd(|num|, den) == 1, and 0 is represented as {0, 1}.
    struct Rational {
        int64_t num;
        int64_t den;
    };

    // In Scheme, only #f is false; all other values (including 0 and '()) are true.
    bool is_truthy(const Datum& val) {
        if (val.getType() == Datum_Type::D_Boolean &&
            !std::static_pointer_cast<BooleanDatum>(val.base)->value) {
            return false;
        }
        return true;
    }

    Datum make_void() {
        return Datum(std::make_shared<VoidDatum>());
    }

    Datum make_bool(bool value) {
        return Datum(std::make_shared<BooleanDatum>(value));
    }

    // Unbox an integer or rational Datum into a normalized Rational.
    Rational as_rational(const Datum& d, const std::string& op_name) {
        switch (d.getType()) {
            case Datum_Type::D_Integer: {
                const int val = std::static_pointer_cast<IntegerDatum>(d.base)->value;
                return {static_cast<int64_t>(val), 1};
            }
            case Datum_Type::D_Rational: {
                const auto& frac = std::static_pointer_cast<RationalNumberDatum>(d.base)->value;
                return {static_cast<int64_t>(frac.first), static_cast<int64_t>(frac.second)};
            }
            default:
                throw SchemeException::Unexpected_Type(op_name + ": expected a number");
        }
    }

    Rational make_reduced(int64_t num, int64_t den) {
        if (den == 0) {
            throw SchemeException::Evaluator_Error("Division by zero");
        }
        if (den < 0) {
            num = -num;
            den = -den;
        }
        if (num == 0) {
            return {0, 1};
        }
        const int64_t g = std::gcd(num, den);
        return {num / g, den / g};
    }

    // Box a reduced Rational back into IntegerDatum (if den == 1) or RationalNumberDatum.
    Datum to_number_datum(Rational r) {
        constexpr int64_t kIntMin = static_cast<int64_t>(std::numeric_limits<int>::min());
        constexpr int64_t kIntMax = static_cast<int64_t>(std::numeric_limits<int>::max());
        if (r.num < kIntMin || r.num > kIntMax || r.den < 1 || r.den > kIntMax) {
            throw SchemeException::Evaluator_Error("Numeric result out of 32-bit integer range");
        }
        if (r.den == 1) {
            return Datum(std::make_shared<IntegerDatum>(static_cast<int>(r.num)));
        }
        return Datum(std::make_shared<RationalNumberDatum>(
            std::pair<int, int>{static_cast<int>(r.num), static_cast<int>(r.den)}));
    }

    Rational rat_add(Rational a, Rational b) {
        const int64_t g = std::gcd(a.den, b.den);
        const int64_t lhs_scale = b.den / g;
        const int64_t rhs_scale = a.den / g;
        return make_reduced(a.num * lhs_scale + b.num * rhs_scale, rhs_scale * b.den);
    }

    Rational rat_sub(Rational a, Rational b) {
        const int64_t g = std::gcd(a.den, b.den);
        const int64_t lhs_scale = b.den / g;
        const int64_t rhs_scale = a.den / g;
        return make_reduced(a.num * lhs_scale - b.num * rhs_scale, rhs_scale * b.den);
    }

    Rational rat_mul(Rational a, Rational b) {
        const int64_t g1 = std::gcd(a.num, b.den);
        const int64_t g2 = std::gcd(a.den, b.num);
        return make_reduced((a.num / g1) * (b.num / g2), (a.den / g2) * (b.den / g1));
    }

    Rational rat_div(Rational a, Rational b) {
        if (b.num == 0) {
            throw SchemeException::Evaluator_Error("Division by zero");
        }
        return rat_mul(a, make_reduced(b.den, b.num));
    }

    int rat_cmp(Rational a, Rational b) {
        const int64_t lhs = a.num * b.den;
        const int64_t rhs = b.num * a.den;
        if (lhs < rhs) return -1;
        if (lhs > rhs) return 1;
        return 0;
    }

    // Arithmetic primitives: +, -, *, /
    Datum prim_add(const std::vector<Datum>& args) {
        Rational acc{0, 1};
        for (const auto& arg : args) {
            acc = rat_add(acc, as_rational(arg, "+"));
        }
        return to_number_datum(acc);
    }

    Datum prim_mul(const std::vector<Datum>& args) {
        Rational acc{1, 1};
        for (const auto& arg : args) {
            acc = rat_mul(acc, as_rational(arg, "*"));
        }
        return to_number_datum(acc);
    }

    Datum prim_sub(const std::vector<Datum>& args) {
        if (args.empty()) {
            throw SchemeException::Evaluator_Error("-: expects at least 1 argument");
        }
        Rational acc = as_rational(args[0], "-");
        if (args.size() == 1) {
            return to_number_datum(make_reduced(-acc.num, acc.den));
        }
        for (size_t i = 1; i < args.size(); ++i) {
            acc = rat_sub(acc, as_rational(args[i], "-"));
        }
        return to_number_datum(acc);
    }

    Datum prim_div(const std::vector<Datum>& args) {
        if (args.empty()) {
            throw SchemeException::Evaluator_Error("/: expects at least 1 argument");
        }
        Rational acc = as_rational(args[0], "/");
        if (args.size() == 1) {
            return to_number_datum(rat_div({1, 1}, acc));
        }
        for (size_t i = 1; i < args.size(); ++i) {
            acc = rat_div(acc, as_rational(args[i], "/"));
        }
        return to_number_datum(acc);
    }

    // Shared chained comparison helper for =, <, >, <=, >=.
    template <typename Pred>
    Datum compare_numbers(const std::vector<Datum>& args,
                          const std::string& op_name,
                          Pred pred) {
        if (args.size() < 2) {
            throw SchemeException::Evaluator_Error(op_name + ": expects at least 2 arguments");
        }
        // Validate all arguments before short-circuiting so type errors are always reported.
        std::vector<Rational> nums;
        nums.reserve(args.size());
        for (const auto& arg : args) {
            nums.push_back(as_rational(arg, op_name));
        }
        for (size_t i = 0; i + 1 < nums.size(); ++i) {
            if (!pred(rat_cmp(nums[i], nums[i + 1]))) {
                return make_bool(false);
            }
        }
        return make_bool(true);
    }

    // Verify that a fixed-arity primitive received the exact expected argument count.
    void require_arity(const std::vector<Datum>& args,
                    size_t expected,
                    const std::string& op_name) {
        if (args.size() != expected) {
            throw SchemeException::Evaluator_Error(
                op_name + ": expects " + std::to_string(expected) +
                " argument(s), got " + std::to_string(args.size()));
        }
    }

    // 0-argument primitive: (newline)
    Datum prim_newline(const std::vector<Datum>& args) {
        require_arity(args, 0, "newline");
        std::cout << '\n';
        return make_void();
    }

    // 1-argument primitive with type check: (car pair)
    Datum prim_car(const std::vector<Datum>& args) {
        require_arity(args, 1, "car");
        if (args[0].getType() != Datum_Type::D_Pair) {
            throw SchemeException::Unexpected_Type("car: expected a pair");
        }
        return std::static_pointer_cast<PairDatum>(args[0].base)->value.first;
    }

    // 1-argument primitive with type check: (cdr pair)
    Datum prim_cdr(const std::vector<Datum>& args) {
        require_arity(args, 1, "cdr");
        if (args[0].getType() != Datum_Type::D_Pair) {
            throw SchemeException::Unexpected_Type("cdr: expected a pair");
        }
        return std::static_pointer_cast<PairDatum>(args[0].base)->value.second;
    }

    // 1-argument I/O primitive: (write obj) without trailing newline
    Datum prim_write(const std::vector<Datum>& args) {
        require_arity(args, 1, "write");
        args[0].base->write(std::cout);
        return make_void();
    }

    // 2-argument primitive: (cons a b)
    Datum prim_cons(const std::vector<Datum>& args) {
        require_arity(args, 2, "cons");
        return Datum(std::make_shared<PairDatum>(
            std::pair<Datum, Datum>{args[0], args[1]}));
    }

    // Variadic primitive (0 or more args, no require_arity): (list e1 e2 ...)
    Datum prim_list(const std::vector<Datum>& args) {
        Datum result = NilAccessor::nil_datum();
        for (size_t i = args.size(); i > 0; --i) {
            result = Datum(std::make_shared<PairDatum>(
                std::pair<Datum, Datum>{args[i - 1], std::move(result)}));
        }
        return result;
    }

    Datum prim_pair_p(const std::vector<Datum>& args) {
        require_arity(args, 1, "pair?");
        return make_bool(args[0].getType() == Datum_Type::D_Pair); 
    }

    Datum prim_null_p(const std::vector<Datum>& args) {
        require_arity(args, 1, "null?");
        return make_bool(args[0].getType() == Datum_Type::D_NIL); 
    }

    Datum prim_list_p(const std::vector<Datum>& args) {
        require_arity(args, 1, "list?");
        auto curr = args[0];
        while (curr.getType() == Datum_Type::D_Pair) {
            curr = std::static_pointer_cast<PairDatum>(curr.base)->value.second;
        }
        return make_bool(curr.getType() == Datum_Type::D_NIL); 
    }

    Datum prim_not(const std::vector<Datum>& args) {
        require_arity(args, 1, "not");
        return make_bool(!is_truthy(args[0]));
    }

    Datum prim_boolean_p(const std::vector<Datum>& args) {
        require_arity(args, 1, "boolean?");
        return make_bool(args[0].getType() == Datum_Type::D_Boolean);
    }

    Datum prim_number_p(const std::vector<Datum>& args) {
        require_arity(args, 1, "number?");
        return make_bool(args[0].getType() == Datum_Type::D_Integer || 
                         args[0].getType() == Datum_Type::D_Rational);
    }

    Datum prim_symbol_p(const std::vector<Datum>& args) {
        require_arity(args, 1, "symbol?");
        return make_bool(args[0].getType() == Datum_Type::D_Symbol);
    }

    Datum prim_eq_p(const std::vector<Datum>& args) {
        require_arity(args, 2, "eq?");
        if (args[0].getType() != args[1].getType()) {
            return make_bool(false);
        }
        switch (args[0].getType()) {
            case Datum_Type::D_NIL:
                return make_bool(true);
            case Datum_Type::D_Boolean:
                return make_bool(std::static_pointer_cast<BooleanDatum>(args[0].base)->value == 
                                 std::static_pointer_cast<BooleanDatum>(args[1].base)->value); 
            case Datum_Type::D_Integer:
                return make_bool(std::static_pointer_cast<IntegerDatum>(args[0].base)->value == 
                                 std::static_pointer_cast<IntegerDatum>(args[1].base)->value); 
            case Datum_Type::D_Symbol:
                return make_bool(std::static_pointer_cast<SymbolDatum>(args[0].base)->value == 
                                 std::static_pointer_cast<SymbolDatum>(args[1].base)->value);
            default:
                return make_bool(args[0].base == args[1].base);
        }
    }

    bool is_number(const Datum& d) {
        return d.getType() == Datum_Type::D_Integer ||
               d.getType() == Datum_Type::D_Rational;
    }

    // Recursive structural equality helper for equal?.
    bool datum_equal(const Datum& a, const Datum& b) {
        // Identical underlying object is always equal to itself.
        if (a.base == b.base) {
            return true;
        }
        // Numbers compare by exact mathematical value across int and rational.
        if (is_number(a) && is_number(b)) {
            return rat_cmp(as_rational(a, "equal?"), as_rational(b, "equal?")) == 0;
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
            case Datum_Type::D_Symbol:
                return std::static_pointer_cast<SymbolDatum>(a.base)->value ==
                       std::static_pointer_cast<SymbolDatum>(b.base)->value;
            case Datum_Type::D_Character:
                return std::static_pointer_cast<CharacterDatum>(a.base)->value ==
                       std::static_pointer_cast<CharacterDatum>(b.base)->value;
            case Datum_Type::D_String:
                return std::static_pointer_cast<StringDatum>(a.base)->value ==
                       std::static_pointer_cast<StringDatum>(b.base)->value;
            case Datum_Type::D_Pair: {
                const auto& pa = std::static_pointer_cast<PairDatum>(a.base)->value;
                const auto& pb = std::static_pointer_cast<PairDatum>(b.base)->value;
                return datum_equal(pa.first, pb.first) && datum_equal(pa.second, pb.second);
            }
            default:
                // Procedures and void compare by object identity (already checked above).
                return false;
        }
    }

    Datum prim_equal_p(const std::vector<Datum>& args) {
        require_arity(args, 2, "equal?");
        return make_bool(datum_equal(args[0], args[1]));
    }

    // Dispatch a single procedure application (primitive or closure).
    Evaluator::EvalResult apply_once(const Datum& proc,
                                     const std::vector<Datum>& args,
                                     Frame::Env& env) {
        if (proc.getType() != Datum_Type::D_Primitive &&
            proc.getType() != Datum_Type::D_Closure) {
            throw SchemeException::Unexpected_Type("Attempt to call a non-procedure value");
        }
        const auto callable = std::static_pointer_cast<Evaluator::ProcedureDatum>(proc.base);
        return callable->apply(args, env);
    }

    // Trampoline loop: keep bouncing TailCall results until a final Datum is produced.
    Datum resolve_eval_result(Evaluator::EvalResult res) {
        while (auto* tc = std::get_if<Evaluator::TailCall>(&res.result)) {
            // Move TailCall out before overwriting `res` so no references dangle
            // and the previous call's environment can be released immediately.
            Evaluator::TailCall current = std::move(*tc);
            res = apply_once(current.procedure, current.arguments, *current.environment);
        }
        return std::get<Datum>(std::move(res.result));
    }
}

namespace Evaluator {
    EvalResult::EvalResult(Datum value) : result(std::move(value)) {}
    EvalResult::EvalResult(TailCall call) : result(std::move(call)) {}
    EvalResult EvalResult::tail_call(Datum procedure, std::vector<Datum> arguments,
                                     std::shared_ptr<Env> environment)
    {
        return TailCall{std::move(procedure), std::move(arguments), std::move(environment)};
    }

    ProcedureDatum::ProcedureDatum(Datum_Type type) : DatumBase(type) {}
    void ProcedureDatum::write(std::ostream& output) const { output << "#<procedure>"; }

    PrimitiveProcedure::PrimitiveProcedure(
        std::string name, std::function<Datum(const std::vector<Datum>&)> function)
        : ProcedureDatum(Datum_Type::D_Primitive), name(std::move(name)),
          function(std::move(function)) {}

    EvalResult PrimitiveProcedure::apply(const std::vector<Datum>& args, Env&) const {
        return EvalResult(function(args));
    }

    ClosureProcedure::ClosureProcedure(std::vector<std::string> parameters,
                                       std::optional<std::string> rest_parameter,
                                       std::vector<ASTNode> body,
                                       std::shared_ptr<Env> captured_environment)
        : ProcedureDatum(Datum_Type::D_Closure), parameters(std::move(parameters)),
          rest_parameter(std::move(rest_parameter)), body(std::move(body)),
          captured_environment(std::move(captured_environment)) {}

    EvalResult ClosureProcedure::apply(const std::vector<Datum>& args, Env&) const {
        // Validate argument count against fixed and optional rest parameters.
        if (!rest_parameter.has_value()) {
            if (args.size() != parameters.size()) {
                throw SchemeException::Evaluator_Error(
                    "Procedure expects " + std::to_string(parameters.size()) +
                    " argument(s), got " + std::to_string(args.size()));
            }
        } else {
            if (args.size() < parameters.size()) {
                throw SchemeException::Evaluator_Error(
                    "Procedure expects at least " + std::to_string(parameters.size()) +
                    " argument(s), got " + std::to_string(args.size()));
            }
        }

        // Extend the closure's captured lexical environment with a fresh call frame.
        auto call_env = std::make_shared<Env>(captured_environment);
        for (size_t i = 0; i < parameters.size(); ++i) {
            call_env->add(args[i]);
        }

        // Pack any remaining arguments into a proper list for the rest parameter slot.
        if (rest_parameter.has_value()) {
            Datum rest_list = NilAccessor::nil_datum();
            for (size_t i = args.size(); i > parameters.size(); --i) {
                rest_list = Datum(std::make_shared<PairDatum>(
                    std::pair<Datum, Datum>{args[i - 1], std::move(rest_list)}));
            }
            call_env->add(std::move(rest_list));
        }

        // Evaluate non-tail body expressions for side effects; hand off the last one in tail position.
        for (size_t i = 0; i + 1 < body.size(); ++i) {
            Evaluator::evaluate(*body[i], *call_env, false);
        }
        return body.back()->eval(*call_env, true);
    }

    Datum evaluate(const ASTNodeBase& node, Env& env, bool tail_position) {
        return resolve_eval_result(node.eval(env, tail_position));
    }

    Datum apply(const Datum& proc, const std::vector<Datum>& args, Env& env) {
        return resolve_eval_result(apply_once(proc, args, env));
    }

    std::shared_ptr<Env> make_global_environment(CompileEnv& compile_env) {
        auto global_env = std::make_shared<Env>();
        auto register_primitive = [&](const std::string& name,
                                      std::function<Datum(const std::vector<Datum>&)> fn) {
            compile_env.add(name);
            global_env->add(Datum(std::make_shared<PrimitiveProcedure>(name, std::move(fn))));
        };

        // Arithmetic primitives
        register_primitive("+", prim_add);
        register_primitive("-", prim_sub);
        register_primitive("*", prim_mul);
        register_primitive("/", prim_div);

        // Pair and list primitives
        register_primitive("cons", prim_cons);
        register_primitive("car", prim_car);
        register_primitive("cdr", prim_cdr);
        register_primitive("list", prim_list);

        // Type and logical predicates
        register_primitive("pair?", prim_pair_p);
        register_primitive("null?", prim_null_p);
        register_primitive("list?", prim_list_p);
        register_primitive("not", prim_not);
        register_primitive("boolean?", prim_boolean_p);
        register_primitive("number?", prim_number_p);
        register_primitive("symbol?", prim_symbol_p);

        // Equivalence predicates
        register_primitive("eq?", prim_eq_p);
        register_primitive("equal?", prim_equal_p);

        // Output primitives
        register_primitive("write", prim_write);
        register_primitive("newline", prim_newline);

        // Numeric comparison primitives
        register_primitive("=", [](const std::vector<Datum>& args) {
            return compare_numbers(args, "=", [](int c) { return c == 0; });
        });
        register_primitive("<", [](const std::vector<Datum>& args) {
            return compare_numbers(args, "<", [](int c) { return c < 0; });
        });
        register_primitive(">", [](const std::vector<Datum>& args) {
            return compare_numbers(args, ">", [](int c) { return c > 0; });
        });
        register_primitive("<=", [](const std::vector<Datum>& args) {
            return compare_numbers(args, "<=", [](int c) { return c <= 0; });
        });
        register_primitive(">=", [](const std::vector<Datum>& args) {
            return compare_numbers(args, ">=", [](int c) { return c >= 0; });
        });

        // TODO Problem 4: register pair/list, predicate, equivalence, and I/O primitives.
        return global_env;
    }
}

namespace AST {
    Evaluator::EvalResult LiteralNode::eval(Frame::Env&, bool) const {
        return Evaluator::EvalResult(value);
    }

    Evaluator::EvalResult VariableNode::eval(Frame::Env& env, bool) const {
        return Evaluator::EvalResult(env.get(depth, index));
    }

    Evaluator::EvalResult IfNode::eval(Frame::Env& env, bool tail_position) const {
        if (is_truthy(Evaluator::evaluate(*test, env, false))) {
            return consequent->eval(env, tail_position);
        }
        if (alternative.has_value()) {
            return (*alternative)->eval(env, tail_position);
        }
        return Evaluator::EvalResult(make_void());
    }

    Evaluator::EvalResult BeginNode::eval(Frame::Env& env, bool tail_position) const {
        for (size_t i = 0; i + 1 < expressions.size(); ++i) {
            Evaluator::evaluate(*expressions[i], env, false);
        }
        return expressions.back()->eval(env, tail_position);
    }

    Evaluator::EvalResult DefineNode::eval(Frame::Env& env, bool) const {
        Datum val = Evaluator::evaluate(*value, env, false);
        env.define_at(index, std::move(val));
        return Evaluator::EvalResult(make_void());
    }

    Evaluator::EvalResult SetNode::eval(Frame::Env& env, bool) const {
        Datum val = Evaluator::evaluate(*value, env, false);
        env.set(depth, index, std::move(val));
        return Evaluator::EvalResult(make_void());
    }

    Evaluator::EvalResult LambdaNode::eval(Frame::Env& env, bool) const {
        auto closure = std::make_shared<Evaluator::ClosureProcedure>(
            parameters, rest_parameter, body, env.shared_from_this());
        return Evaluator::EvalResult(Datum(std::move(closure)));
    }

    Evaluator::EvalResult CallNode::eval(Frame::Env& env, bool tail_position) const {
        Datum proc = Evaluator::evaluate(*callee, env, false);
        std::vector<Datum> evaled_args;
        evaled_args.reserve(args.size());
        for (const auto& arg : args) {
            evaled_args.push_back(Evaluator::evaluate(*arg, env, false));
        }

        if (tail_position) {
            return Evaluator::EvalResult::tail_call(
                std::move(proc), std::move(evaled_args), env.shared_from_this());
        }
        return Evaluator::EvalResult(Evaluator::apply(proc, evaled_args, env));
    }
}
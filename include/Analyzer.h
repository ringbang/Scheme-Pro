#ifndef SCHEME_PRO_ANALYZER_H
#define SCHEME_PRO_ANALYZER_H

#include "Datum.h"
#include "Evaluator.h"
#include "Frame.h"

#include <memory>
#include <optional>
#include <vector>
#include <string>

namespace AST {
    class ASTNodeBase {
    public:
        virtual ~ASTNodeBase() = default;
        virtual Evaluator::EvalResult eval(Frame::Env&, bool tail_position) const = 0;
    };

    class ASTNode {
    public:
        std::shared_ptr<ASTNodeBase> root;
        ASTNode(ASTNodeBase*);
        explicit ASTNode(std::shared_ptr<ASTNodeBase>);
        ASTNodeBase* operator->() const;
        ASTNodeBase& operator*() const;
        [[nodiscard]] ASTNodeBase* get() const;
    };

    class LiteralNode : public ASTNodeBase {
    public:
        Datum_Utility::Datum value;
        explicit LiteralNode(Datum_Utility::Datum val);
        Evaluator::EvalResult eval(Frame::Env& env, bool tail_position) const override;
    };

    class VariableNode : public ASTNodeBase {
    public:
        int depth;
        int index;
        std::string name;
        explicit VariableNode(int depth, int idx, std::string name);
        Evaluator::EvalResult eval(Frame::Env&, bool tail_position) const override;
    };

    class IfNode : public ASTNodeBase {
    public:
        ASTNode test;
        ASTNode consequent;
        std::optional<ASTNode> alternative;
        explicit IfNode(ASTNode test, ASTNode conseq, std::optional<ASTNode> alter = std::nullopt);
        Evaluator::EvalResult eval(Frame::Env&, bool tail_position) const override;
    };

    class BeginNode : public ASTNodeBase {
    public:
        std::vector<ASTNode> expressions;
        explicit BeginNode(std::vector<ASTNode> exprs);
        Evaluator::EvalResult eval(Frame::Env&, bool tail_position) const override;
    };

    class DefineNode : public ASTNodeBase {
    public:
        int index;
        std::string name;
        ASTNode value;
        explicit DefineNode(int idx, std::string name, ASTNode val);
        Evaluator::EvalResult eval(Frame::Env&, bool tail_position) const override;
    };

    class SetNode : public ASTNodeBase {
    public:
        int depth;
        int index;
        std::string name;
        ASTNode value;
        explicit SetNode(int depth, int idx, std::string name, ASTNode val);
        Evaluator::EvalResult eval(Frame::Env&, bool tail_position) const override;
    };

    class LambdaNode : public ASTNodeBase {
    public:
        std::vector<std::string> parameters;
        std::optional<std::string> rest_parameter;
        std::vector<ASTNode> body;
        LambdaNode(std::vector<std::string> params,
           std::optional<std::string> rest_param,
           std::vector<ASTNode> body);
        Evaluator::EvalResult eval(Frame::Env&, bool tail_position) const override;
    };

    class CallNode : public ASTNodeBase {
    public:
        ASTNode callee;
        std::vector<ASTNode> args;
        explicit CallNode(ASTNode callee, std::vector<ASTNode> args);
        Evaluator::EvalResult eval(Frame::Env&, bool tail_position) const override;
    };
}

namespace Analyzer {
    AST::ASTNode analyze(const Datum_Utility::Datum&, Frame::CompileEnv&);
}

#endif

#include "swanc/hir/HIR.hpp"
#include <charconv>
#include <cstdint>
#include <limits>
#include "swanc/pipeline/Stages.hpp"

#include <algorithm>
#include <limits>
#include <unordered_set>
#include <utility>

namespace swanc::hir {
const Node* Module::get(NodeId id) const noexcept {
    if (id == InvalidNode || static_cast<std::size_t>(id) > nodes.size()) return nullptr;
    return &nodes[static_cast<std::size_t>(id) - 1];
}

namespace {
NodeKind expressionKind(ast::Expr::Kind kind) {
    switch (kind) {
    case ast::Expr::Kind::Identifier: return NodeKind::Identifier;
    case ast::Expr::Kind::Integer: return NodeKind::Integer;
    case ast::Expr::Kind::Float: return NodeKind::Float;
    case ast::Expr::Kind::String: return NodeKind::String;
    case ast::Expr::Kind::Boolean: return NodeKind::Boolean;
    case ast::Expr::Kind::Null: return NodeKind::Null;
    case ast::Expr::Kind::Array: return NodeKind::Array;
    case ast::Expr::Kind::Tuple: return NodeKind::Tuple;
    case ast::Expr::Kind::Unary: return NodeKind::Unary;
    case ast::Expr::Kind::Binary: return NodeKind::Binary;
    case ast::Expr::Kind::Assignment: return NodeKind::Assignment;
    case ast::Expr::Kind::Call: return NodeKind::Call;
    case ast::Expr::Kind::Member: return NodeKind::Member;
    case ast::Expr::Kind::Index: return NodeKind::Index;
    case ast::Expr::Kind::Group: return NodeKind::Group;
    case ast::Expr::Kind::Lambda: return NodeKind::Lambda;
    }
    return NodeKind::Null;
}
NodeKind statementKind(ast::Stmt::Kind kind) {
    switch (kind) {
    case ast::Stmt::Kind::Variable: return NodeKind::Variable;
    case ast::Stmt::Kind::Expression: return NodeKind::ExpressionStatement;
    case ast::Stmt::Kind::If: return NodeKind::If;
    case ast::Stmt::Kind::Guard: return NodeKind::Guard;
    case ast::Stmt::Kind::While: return NodeKind::While;
    case ast::Stmt::Kind::Loop: return NodeKind::Loop;
    case ast::Stmt::Kind::Block: return NodeKind::Block;
    case ast::Stmt::Kind::For: return NodeKind::For;
    case ast::Stmt::Kind::Function: return NodeKind::Function;
    case ast::Stmt::Kind::Return: return NodeKind::Return;
    case ast::Stmt::Kind::Import: return NodeKind::Import;
    case ast::Stmt::Kind::Export: return NodeKind::Export;
    case ast::Stmt::Kind::Type: return NodeKind::Type;
    case ast::Stmt::Kind::Struct: return NodeKind::Struct;
    case ast::Stmt::Kind::Enum: return NodeKind::Enum;
    case ast::Stmt::Kind::Field: return NodeKind::Field;
    case ast::Stmt::Kind::Variant: return NodeKind::Variant;
    case ast::Stmt::Kind::Match: return NodeKind::Match;
    case ast::Stmt::Kind::MatchArm: return NodeKind::MatchArm;
    case ast::Stmt::Kind::Namespace: return NodeKind::Namespace;
    case ast::Stmt::Kind::Trait: return NodeKind::Trait;
    case ast::Stmt::Kind::Impl: return NodeKind::Impl;
    case ast::Stmt::Kind::Try: return NodeKind::Try;
    case ast::Stmt::Kind::Catch: return NodeKind::Catch;
    case ast::Stmt::Kind::Requires:
    case ast::Stmt::Kind::Ensures: return NodeKind::ExpressionStatement;
    }
    return NodeKind::Block;
}
const char* bindingName(ast::Stmt::BindingKind kind) {
    switch (kind) {
    case ast::Stmt::BindingKind::Let: return "let";
    case ast::Stmt::BindingKind::Var: return "var";
    case ast::Stmt::BindingKind::Const: return "const";
    }
    return "let";
}
const char* visibilityName(ast::Stmt::Visibility visibility) {
    switch (visibility) {
    case ast::Stmt::Visibility::Public: return "public";
    case ast::Stmt::Visibility::Internal: return "internal";
    case ast::Stmt::Visibility::Protected: return "protected";
    case ast::Stmt::Visibility::Private: return "private";
    case ast::Stmt::Visibility::Default: return "default";
    }
    return "default";
}

class Builder {
public:
    LoweringResult result;

    NodeId add(Node node) {
        if (result.module.nodes.size() >=
            static_cast<std::size_t>(std::numeric_limits<NodeId>::max() - 1)) {
            result.diagnostics.push_back({"HIR node limit exceeded", node.location});
            return InvalidNode;
        }
        node.id = static_cast<NodeId>(result.module.nodes.size() + 1);
        result.module.nodes.push_back(std::move(node));
        return result.module.nodes.back().id;
    }

    NodeId expr(const ast::Expr* source) {
        if (!source) return InvalidNode;
        Node node;
        node.kind = expressionKind(source->kind);
        node.location = source->location;
        node.value = source->value;
        node.flag = source->isOptionalAccess;
        node.parameters = source->parameters;
        node.typeArguments = source->typeArguments;
        const NodeId id = add(std::move(node));
        if (!id) return InvalidNode;

        const NodeId left = expr(source->left.get());
        const NodeId right = expr(source->right.get());
        std::vector<NodeId> arguments;
        std::vector<NodeId> body;
        for (const auto& argument : source->arguments)
            arguments.push_back(expr(argument.get()));
        for (const auto& statement : source->body)
            body.push_back(stmt(statement.get()));

        Node& target = result.module.nodes[static_cast<std::size_t>(id) - 1];
        target.left = left;
        target.right = right;
        target.arguments = std::move(arguments);
        target.body = std::move(body);
        if (left) target.children.push_back(left);
        if (right) target.children.push_back(right);
        for (NodeId child : target.arguments) if (child) target.children.push_back(child);
        for (NodeId child : target.body) if (child) target.children.push_back(child);
        return id;
    }

    NodeId stmt(const ast::Stmt* source) {
        if (!source) return InvalidNode;
        Node node;
        node.kind = statementKind(source->kind);
        node.location = source->location;
        node.name = source->name;
        node.annotation = source->annotation;
        node.operatorSymbol = source->operatorSymbol;
        node.modifiers = source->modifiers;
        node.parameters = source->parameters;
        node.genericParameters.reserve(source->genericParameters.size());
        for (const auto& parameter : source->genericParameters)
            node.genericParameters.push_back({parameter.name, parameter.constraints});
        node.flag = source->isAsync;
        node.isExtern = source->isExtern;
        node.isThread = source->isThread;
        node.isOperator = source->isOperator;
        node.bindingKind = bindingName(source->bindingKind);
        node.visibility = visibilityName(source->visibility);
        const NodeId id = add(std::move(node));
        if (!id) return InvalidNode;

        const NodeId expression = expr(source->expression.get());
        const NodeId condition = expr(source->condition.get());
        const NodeId pattern = expr(source->pattern.get());
        std::vector<NodeId> body;
        std::vector<NodeId> alternative;
        std::vector<NodeId> defaults;
        for (const auto& child : source->body) body.push_back(stmt(child.get()));
        for (const auto& child : source->alternative) alternative.push_back(stmt(child.get()));
        for (const auto& value : source->parameterDefaults) defaults.push_back(expr(value.get()));

        Node& target = result.module.nodes[static_cast<std::size_t>(id) - 1];
        target.expression = expression;
        target.condition = condition;
        target.pattern = pattern;
        target.body = body;
        target.parameterDefaults = std::move(defaults);
        if (expression) target.children.push_back(expression);
        if (condition) target.children.push_back(condition);
        if (pattern) target.children.push_back(pattern);
        for (NodeId child : body) if (child) target.children.push_back(child);
        for (NodeId child : target.parameterDefaults)
            if (child) target.children.push_back(child);
        target.alternative = std::move(alternative);
        return id;
    }
};
} // namespace

LoweringResult Lowering::run(const ast::Program& program) {
    Builder builder;
    Node root;
    root.kind = NodeKind::Program;
    builder.result.module.root = builder.add(std::move(root));
    for (const auto& statement : program.statements) {
        const NodeId child = builder.stmt(statement.get());
        if (child) builder.result.module.nodes[0].children.push_back(child);
    }
    if (builder.result.diagnostics.empty()) {
        auto errors = Verifier::verify(builder.result.module);
        builder.result.diagnostics.insert(builder.result.diagnostics.end(), errors.begin(), errors.end());
    }
    return std::move(builder.result);
}

std::vector<Diagnostic> Verifier::verify(const Module& module) {
    std::vector<Diagnostic> errors;
    if (module.root == InvalidNode || !module.get(module.root)) {
        errors.push_back({"HIR module has no valid root node", {}});
        return errors;
    }
    const Node* root = module.get(module.root);
    if (root->kind != NodeKind::Program)
        errors.push_back({"HIR root must be a Program node", root->location});

    std::unordered_set<NodeId> reachable;
    std::vector<NodeId> work{module.root};
    while (!work.empty()) {
        const NodeId id = work.back();
        work.pop_back();
        const Node* node = module.get(id);
        if (!node) {
            errors.push_back({"HIR contains an invalid child node reference", {}});
            continue;
        }
        if (!reachable.insert(id).second) {
            errors.push_back({"HIR node is referenced more than once or contains a cycle", node->location});
            continue;
        }
        if (node->id != id)
            errors.push_back({"HIR node ID does not match its arena position", node->location});

        auto validateAlias = [&](NodeId alias, const char* label) {
            if (alias == InvalidNode) return;
            if (!module.get(alias)) {
                errors.push_back({std::string("HIR ") + label + " references an invalid node", node->location});
                return;
            }
            if (std::find(node->children.begin(), node->children.end(), alias) == node->children.end() &&
                std::find(node->alternative.begin(), node->alternative.end(), alias) == node->alternative.end())
                errors.push_back({std::string("HIR ") + label + " is not an owning child", node->location});
        };
        validateAlias(node->left, "left operand");
        validateAlias(node->right, "right operand");
        validateAlias(node->expression, "expression");
        validateAlias(node->condition, "condition");
        validateAlias(node->pattern, "pattern");
        for (NodeId child : node->arguments) validateAlias(child, "argument");
        for (NodeId child : node->body) validateAlias(child, "body");
        for (NodeId child : node->parameterDefaults) validateAlias(child, "parameter default");
        for (NodeId child : node->children) work.push_back(child);
        for (NodeId child : node->alternative) work.push_back(child);
    }
    if (reachable.size() != module.nodes.size())
        errors.push_back({"HIR contains unreachable nodes", {}});
    return errors;
}
} // namespace swanc::hir

namespace swanc::hir {
OptimizationResult Optimizer::run(Module& module, bool verifyInput) {
    OptimizationResult result;
    if (verifyInput) {
        result.diagnostics = Verifier::verify(module);
        if (!result.diagnostics.empty()) return result;
    }
    if (module.nodes.empty()) return result;
    if (module.root == InvalidNode ||
        static_cast<std::size_t>(module.root) > module.nodes.size()) {
        result.diagnostics.push_back({"HIR optimizer received an invalid root", {}});
        return result;
    }
    for (const Node& node : module.nodes) {
        if (node.id == InvalidNode ||
            static_cast<std::size_t>(node.id) > module.nodes.size()) {
            result.diagnostics.push_back({"HIR optimizer received an invalid node ID", node.location});
            return result;
        }
    }

    // Parenthesized expressions are represented as single-child Group nodes.
    // They carry no semantics after parsing, so remove them and compact the
    // arena while remapping every owning edge and typed alias.
    const std::size_t count = module.nodes.size();
    std::vector<bool> removableGroup(count + 1, false);
    for (const Node& node : module.nodes) {
        if (node.kind == NodeKind::Group &&
            node.children.size() == 1 &&
            node.left == node.children.front() &&
            node.right == InvalidNode &&
            node.arguments.empty() &&
            node.body.empty() &&
            node.alternative.empty() &&
            node.expression == InvalidNode &&
            node.condition == InvalidNode &&
            node.pattern == InvalidNode &&
            node.parameterDefaults.empty()) {
            removableGroup[node.id] = true;
        }
    }

    const auto representative = [&](NodeId initial) {
        NodeId current = initial;
        std::size_t remaining = count;
        while (current != InvalidNode &&
               static_cast<std::size_t>(current) <= count &&
               removableGroup[current] && remaining-- != 0) {
            const Node& group = module.nodes[static_cast<std::size_t>(current) - 1];
            current = group.children.front();
        }
        return current;
    };

    std::vector<NodeId> remap(count + 1, InvalidNode);
    NodeId next = 1;
    for (const Node& node : module.nodes) {
        if (!removableGroup[node.id]) remap[node.id] = next++;
    }
    for (const Node& node : module.nodes) {
        if (removableGroup[node.id]) {
            const NodeId target = representative(node.id);
            if (target == InvalidNode || static_cast<std::size_t>(target) > count ||
                remap[target] == InvalidNode) {
                result.diagnostics.push_back({
                    "HIR group expression has an invalid child", node.location
                });
                return result;
            }
            remap[node.id] = remap[target];
        }
    }

    auto mapId = [&](NodeId& id) {
        if (id != InvalidNode && static_cast<std::size_t>(id) <= count)
            id = remap[id];
    };
    auto mapIds = [&](std::vector<NodeId>& ids) {
        for (NodeId& id : ids) mapId(id);
    };

    std::vector<Node> optimized;
    optimized.reserve(static_cast<std::size_t>(next - 1));
    for (const Node& original : module.nodes) {
        if (removableGroup[original.id]) continue;
        Node node = original;
        node.id = remap[original.id];
        mapIds(node.children);
        mapIds(node.alternative);
        mapId(node.left);
        mapId(node.right);
        mapId(node.expression);
        mapId(node.condition);
        mapId(node.pattern);
        mapIds(node.arguments);
        mapIds(node.body);
        mapIds(node.parameterDefaults);
        optimized.push_back(std::move(node));
    }

    result.statistics.groupExpressionsEliminated =
        count - optimized.size();
    result.statistics.passesExecuted = 1;
    module.root = remap[module.root];
    module.nodes = std::move(optimized);

    // Fold side-effect-free integer addition/subtraction trees only when
    // every operation is representable in signed 64-bit arithmetic. Any
    // overflow or unsupported operator leaves the original tree untouched.
    const std::size_t optimizedCount = module.nodes.size();
    bool hasPlusOverload = false;
    bool hasMinusOverload = false;
    bool hasMultiplyOverload = false;
    bool hasDivideOverload = false;
    bool hasModuloOverload = false;
    for (const Node& node : module.nodes) {
        if (!node.isOperator) continue;
        hasPlusOverload = hasPlusOverload || node.operatorSymbol == "+";
        hasMinusOverload = hasMinusOverload || node.operatorSymbol == "-";
        hasMultiplyOverload = hasMultiplyOverload || node.operatorSymbol == "*";
        hasDivideOverload = hasDivideOverload || node.operatorSymbol == "/";
        hasModuloOverload = hasModuloOverload || node.operatorSymbol == "%";
    }
    auto evaluateInteger = [&](auto&& self, NodeId id, std::size_t depth,
                               std::int64_t& value) -> bool {
        if (id == InvalidNode || static_cast<std::size_t>(id) > optimizedCount ||
            depth > optimizedCount) return false;
        const Node& node = module.nodes[static_cast<std::size_t>(id) - 1];
        if (node.kind == NodeKind::Integer) {
            if (node.value.empty()) return false;
            const char* begin = node.value.data();
            const char* end = begin + node.value.size();
            const auto parsed = std::from_chars(begin, end, value);
            return parsed.ec == std::errc{} && parsed.ptr == end;
        }
        // Unary negation is folded only for a literal operand. In particular,
        // negating INT64_MIN is rejected rather than invoking signed overflow.
        if (node.kind == NodeKind::Unary && node.value == "-" &&
            !hasMinusOverload && node.children.size() == 1 &&
            node.arguments.empty() && node.body.empty() &&
            node.alternative.empty()) {
            // Frontend ASTs may represent a prefix operand in either unary
            // edge. Accept exactly one owning operand and keep the alias
            // consistent; reject malformed or multi-operand nodes.
            const NodeId operandId = node.left != InvalidNode ? node.left : node.right;
            if (operandId == InvalidNode ||
                (node.left != InvalidNode && node.right != InvalidNode) ||
                node.children.front() != operandId) return false;
            std::int64_t operand = 0;
            if (!self(self, operandId, depth + 1, operand) ||
                operand == std::numeric_limits<std::int64_t>::min()) return false;
            value = -operand;
            return true;
        }
        if (node.kind != NodeKind::Binary ||
            (node.value != "+" && node.value != "-" && node.value != "*" &&
             node.value != "/" && node.value != "%") ||
            (node.value == "+" && hasPlusOverload) ||
            (node.value == "-" && hasMinusOverload) ||
            (node.value == "*" && hasMultiplyOverload) ||
            (node.value == "/" && hasDivideOverload) ||
            (node.value == "%" && hasModuloOverload) ||
            node.left == InvalidNode || node.right == InvalidNode ||
            node.children.size() != 2 ||
            node.children[0] != node.left || node.children[1] != node.right ||
            !node.arguments.empty() || !node.body.empty() ||
            !node.alternative.empty()) return false;
        std::int64_t lhs = 0, rhs = 0;
        if (!self(self, node.left, depth + 1, lhs) ||
            !self(self, node.right, depth + 1, rhs)) return false;
        if (node.value == "+") {
            if ((rhs > 0 && lhs > std::numeric_limits<std::int64_t>::max() - rhs) ||
                (rhs < 0 && lhs < std::numeric_limits<std::int64_t>::min() - rhs))
                return false;
            value = lhs + rhs;
        } else if (node.value == "-") {
            if ((rhs < 0 && lhs > std::numeric_limits<std::int64_t>::max() + rhs) ||
                (rhs > 0 && lhs < std::numeric_limits<std::int64_t>::min() + rhs))
                return false;
            value = lhs - rhs;
        } else if (node.value == "*") {
            if (lhs != 0 && rhs != 0) {
                if ((lhs == -1 && rhs == std::numeric_limits<std::int64_t>::min()) ||
                    (rhs == -1 && lhs == std::numeric_limits<std::int64_t>::min()))
                    return false;
                if (lhs > 0) {
                    if ((rhs > 0 && lhs > std::numeric_limits<std::int64_t>::max() / rhs) ||
                        (rhs < 0 && rhs < std::numeric_limits<std::int64_t>::min() / lhs))
                        return false;
                } else {
                    if ((rhs > 0 && lhs < std::numeric_limits<std::int64_t>::min() / rhs) ||
                        (rhs < 0 && lhs < std::numeric_limits<std::int64_t>::max() / rhs))
                        return false;
                }
            }
            value = lhs * rhs;
        } else {
            if (rhs == 0 ||
                (lhs == std::numeric_limits<std::int64_t>::min() && rhs == -1))
                return false;
            value = node.value == "/" ? lhs / rhs : lhs % rhs;
        }
        return true;
    };

    std::vector<bool> folded(optimizedCount + 1, false);
    std::vector<std::int64_t> foldedValues(optimizedCount + 1, 0);
    for (const Node& node : module.nodes) {
        if (node.kind != NodeKind::Binary && node.kind != NodeKind::Unary) continue;
        std::int64_t value = 0;
        if (evaluateInteger(evaluateInteger, node.id, 0, value)) {
            folded[node.id] = true;
            foldedValues[node.id] = value;
        }
    }

    std::vector<bool> removed(optimizedCount + 1, false);
    for (const Node& node : module.nodes) {
        if (!folded[node.id]) continue;
        std::vector<NodeId> work = node.children;
        while (!work.empty()) {
            const NodeId child = work.back();
            work.pop_back();
            if (child == InvalidNode ||
                static_cast<std::size_t>(child) > optimizedCount ||
                removed[child]) continue;
            removed[child] = true;
            const Node& descendant = module.nodes[static_cast<std::size_t>(child) - 1];
            work.insert(work.end(), descendant.children.begin(), descendant.children.end());
            work.insert(work.end(), descendant.alternative.begin(), descendant.alternative.end());
        }
    }

    if (std::any_of(removed.begin(), removed.end(), [](bool value) { return value; })) {
        std::vector<NodeId> compactMap(optimizedCount + 1, InvalidNode);
        NodeId compactNext = 1;
        for (const Node& node : module.nodes)
            if (!removed[node.id]) compactMap[node.id] = compactNext++;

        auto remapId = [&](NodeId& id) {
            if (id != InvalidNode && static_cast<std::size_t>(id) <= optimizedCount)
                id = compactMap[id];
        };
        auto remapIds = [&](std::vector<NodeId>& ids) {
            for (NodeId& id : ids) remapId(id);
        };
        std::vector<Node> compacted;
        compacted.reserve(static_cast<std::size_t>(compactNext - 1));
        for (const Node& original : module.nodes) {
            if (removed[original.id]) continue;
            Node node = original;
            node.id = compactMap[original.id];
            if (folded[original.id]) {
                node.kind = NodeKind::Integer;
                node.value = std::to_string(foldedValues[original.id]);
                node.left = node.right = node.expression = InvalidNode;
                node.condition = node.pattern = InvalidNode;
                node.children.clear();
                node.alternative.clear();
                node.arguments.clear();
                node.body.clear();
                node.parameterDefaults.clear();
            } else {
                remapIds(node.children);
                remapIds(node.alternative);
                remapId(node.left);
                remapId(node.right);
                remapId(node.expression);
                remapId(node.condition);
                remapId(node.pattern);
                remapIds(node.arguments);
                remapIds(node.body);
                remapIds(node.parameterDefaults);
            }
            compacted.push_back(std::move(node));
        }
        module.root = compactMap[module.root];
        module.nodes = std::move(compacted);
        for (std::size_t id = 1; id <= optimizedCount; ++id)
            if (folded[id] && !removed[id])
                ++result.statistics.integerExpressionsFolded;
        result.statistics.passesExecuted += 1;
    }

    // Fold literal integer comparisons before semantic analysis only
    // when no declaration overloads the operator. The arena is compacted so
    // the removed operand nodes do not become unreachable HIR.
    const std::size_t comparisonCount = module.nodes.size();
    bool hasIntegerEqualOverload = false;
    bool hasIntegerNotEqualOverload = false;
    bool hasIntegerLessOverload = false;
    bool hasIntegerLessEqualOverload = false;
    bool hasIntegerGreaterOverload = false;
    bool hasIntegerGreaterEqualOverload = false;
    for (const Node& node : module.nodes) {
        if (!node.isOperator) continue;
        hasIntegerEqualOverload = hasIntegerEqualOverload || node.operatorSymbol == "==";
        hasIntegerNotEqualOverload = hasIntegerNotEqualOverload || node.operatorSymbol == "!=";
        hasIntegerLessOverload = hasIntegerLessOverload || node.operatorSymbol == "<";
        hasIntegerLessEqualOverload = hasIntegerLessEqualOverload || node.operatorSymbol == "<=";
        hasIntegerGreaterOverload = hasIntegerGreaterOverload || node.operatorSymbol == ">";
        hasIntegerGreaterEqualOverload = hasIntegerGreaterEqualOverload || node.operatorSymbol == ">=";
    }

    std::vector<bool> foldedComparisons(comparisonCount + 1, false);
    std::vector<bool> comparisonValues(comparisonCount + 1, false);
    for (const Node& node : module.nodes) {
        if (node.kind != NodeKind::Binary || node.left == InvalidNode ||
            node.right == InvalidNode || node.children.size() != 2 ||
            node.children[0] != node.left || node.children[1] != node.right ||
            !node.arguments.empty() || !node.body.empty() ||
            !node.alternative.empty() || !node.parameterDefaults.empty() ||
            node.expression != InvalidNode || node.condition != InvalidNode ||
            node.pattern != InvalidNode)
            continue;
        const bool overloaded =
            (node.value == "==" && hasIntegerEqualOverload) ||
            (node.value == "!=" && hasIntegerNotEqualOverload) ||
            (node.value == "<" && hasIntegerLessOverload) ||
            (node.value == "<=" && hasIntegerLessEqualOverload) ||
            (node.value == ">" && hasIntegerGreaterOverload) ||
            (node.value == ">=" && hasIntegerGreaterEqualOverload);
        if (overloaded || (node.value != "==" && node.value != "!=" &&
                           node.value != "<" && node.value != "<=" &&
                           node.value != ">" && node.value != ">="))
            continue;
        const Node* left = module.get(node.left);
        const Node* right = module.get(node.right);
        if (!left || !right || left->kind != NodeKind::Integer ||
            right->kind != NodeKind::Integer)
            continue;
        std::int64_t lhs = 0, rhs = 0;
        const auto parseLeft = std::from_chars(
            left->value.data(), left->value.data() + left->value.size(), lhs);
        const auto parseRight = std::from_chars(
            right->value.data(), right->value.data() + right->value.size(), rhs);
        if (parseLeft.ec != std::errc{} ||
            parseLeft.ptr != left->value.data() + left->value.size() ||
            parseRight.ec != std::errc{} ||
            parseRight.ptr != right->value.data() + right->value.size())
            continue;
        bool value = false;
        if (node.value == "==") value = lhs == rhs;
        else if (node.value == "!=") value = lhs != rhs;
        else if (node.value == "<") value = lhs < rhs;
        else if (node.value == "<=") value = lhs <= rhs;
        else if (node.value == ">") value = lhs > rhs;
        else value = lhs >= rhs;
        foldedComparisons[node.id] = true;
        comparisonValues[node.id] = value;
    }

    if (std::any_of(foldedComparisons.begin(), foldedComparisons.end(),
                    [](bool value) { return value; })) {
        std::vector<bool> removedComparisons(comparisonCount + 1, false);
        auto markComparisonSubtree = [&](auto&& self, NodeId initial) -> void {
            if (initial == InvalidNode ||
                static_cast<std::size_t>(initial) > comparisonCount ||
                removedComparisons[initial]) return;
            removedComparisons[initial] = true;
            const Node& node = module.nodes[static_cast<std::size_t>(initial) - 1];
            for (NodeId child : node.children) self(self, child);
            for (NodeId child : node.alternative) self(self, child);
        };
        for (const Node& node : module.nodes) {
            if (!foldedComparisons[node.id]) continue;
            for (NodeId child : node.children)
                markComparisonSubtree(markComparisonSubtree, child);
        }

        std::vector<NodeId> comparisonMap(comparisonCount + 1, InvalidNode);
        NodeId comparisonNext = 1;
        for (const Node& node : module.nodes)
            if (!removedComparisons[node.id]) comparisonMap[node.id] = comparisonNext++;
        auto remapComparison = [&](NodeId& id) {
            if (id != InvalidNode &&
                static_cast<std::size_t>(id) <= comparisonCount)
                id = comparisonMap[id];
        };
        auto remapComparisons = [&](std::vector<NodeId>& ids) {
            for (NodeId& id : ids) remapComparison(id);
        };

        std::vector<Node> compacted;
        compacted.reserve(static_cast<std::size_t>(comparisonNext - 1));
        for (const Node& original : module.nodes) {
            if (removedComparisons[original.id]) continue;
            Node node = original;
            node.id = comparisonMap[original.id];
            if (foldedComparisons[original.id]) {
                node.kind = NodeKind::Boolean;
                node.value = comparisonValues[original.id] ? "true" : "false";
                node.left = node.right = node.expression = InvalidNode;
                node.condition = node.pattern = InvalidNode;
                node.children.clear();
                node.alternative.clear();
                node.arguments.clear();
                node.body.clear();
                node.parameterDefaults.clear();
                ++result.statistics.integerComparisonsFolded;
            } else {
                remapComparisons(node.children);
                remapComparisons(node.alternative);
                remapComparison(node.left);
                remapComparison(node.right);
                remapComparison(node.expression);
                remapComparison(node.condition);
                remapComparison(node.pattern);
                remapComparisons(node.arguments);
                remapComparisons(node.body);
                remapComparisons(node.parameterDefaults);
            }
            compacted.push_back(std::move(node));
        }
        module.root = comparisonMap[module.root];
        module.nodes = std::move(compacted);
        result.statistics.passesExecuted += 1;
    }

    // Fold only fully literal built-in Boolean expressions. Operator
    // overload declarations disable folding for that operator globally because
    // HIR has not resolved the operand-specific overload yet.
    const std::size_t booleanCount = module.nodes.size();
    bool hasNotOverload = false;
    bool hasAndOverload = false;
    bool hasOrOverload = false;
    bool hasEqualOverload = false;
    bool hasNotEqualOverload = false;
    for (const Node& node : module.nodes) {
        if (!node.isOperator) continue;
        hasNotOverload = hasNotOverload || node.operatorSymbol == "!";
        hasAndOverload = hasAndOverload || node.operatorSymbol == "&&";
        hasOrOverload = hasOrOverload || node.operatorSymbol == "||";
        hasEqualOverload = hasEqualOverload || node.operatorSymbol == "==";
        hasNotEqualOverload = hasNotEqualOverload || node.operatorSymbol == "!=";
    }

    std::vector<bool> foldedBoolean(booleanCount + 1, false);
    std::vector<bool> booleanValues(booleanCount + 1, false);
    auto evaluateBoolean = [&](auto&& self, NodeId id, std::size_t depth,
                               bool& value) -> bool {
        if (id == InvalidNode || static_cast<std::size_t>(id) > booleanCount ||
            depth > booleanCount) return false;
        const Node& node = module.nodes[static_cast<std::size_t>(id) - 1];
        if (node.kind == NodeKind::Boolean) {
            if (node.value == "true") { value = true; return true; }
            if (node.value == "false") { value = false; return true; }
            return false;
        }
        if (node.kind == NodeKind::Unary && node.value == "!" &&
            !hasNotOverload && node.children.size() == 1 &&
            node.arguments.empty() && node.body.empty() &&
            node.alternative.empty() && node.parameterDefaults.empty() &&
            node.expression == InvalidNode && node.condition == InvalidNode &&
            node.pattern == InvalidNode) {
            const NodeId operand = node.left != InvalidNode ? node.left : node.right;
            if (operand == InvalidNode ||
                (node.left != InvalidNode && node.right != InvalidNode) ||
                node.children.front() != operand) return false;
            bool inner = false;
            if (!self(self, operand, depth + 1, inner)) return false;
            value = !inner;
            return true;
        }
        if (node.kind != NodeKind::Binary ||
            (node.value != "&&" && node.value != "||" &&
             node.value != "==" && node.value != "!=") ||
            (node.value == "&&" && hasAndOverload) ||
            (node.value == "||" && hasOrOverload) ||
            (node.value == "==" && hasEqualOverload) ||
            (node.value == "!=" && hasNotEqualOverload) ||
            node.left == InvalidNode || node.right == InvalidNode ||
            node.children.size() != 2 ||
            node.children[0] != node.left || node.children[1] != node.right ||
            !node.arguments.empty() || !node.body.empty() ||
            !node.alternative.empty() || !node.parameterDefaults.empty() ||
            node.expression != InvalidNode || node.condition != InvalidNode ||
            node.pattern != InvalidNode)
            return false;
        bool lhs = false, rhs = false;
        if (!self(self, node.left, depth + 1, lhs) ||
            !self(self, node.right, depth + 1, rhs)) return false;
        if (node.value == "&&") value = lhs && rhs;
        else if (node.value == "||") value = lhs || rhs;
        else if (node.value == "==") value = lhs == rhs;
        else value = lhs != rhs;
        return true;
    };

    for (const Node& node : module.nodes) {
        if (node.kind != NodeKind::Unary && node.kind != NodeKind::Binary) continue;
        bool value = false;
        if (evaluateBoolean(evaluateBoolean, node.id, 0, value)) {
            foldedBoolean[node.id] = true;
            booleanValues[node.id] = value;
        }
    }

    if (std::any_of(foldedBoolean.begin(), foldedBoolean.end(),
                    [](bool value) { return value; })) {
        std::vector<bool> removedBoolean(booleanCount + 1, false);
        auto markBooleanSubtree = [&](auto&& self, NodeId initial) -> void {
            if (initial == InvalidNode ||
                static_cast<std::size_t>(initial) > booleanCount ||
                removedBoolean[initial]) return;
            removedBoolean[initial] = true;
            const Node& node = module.nodes[static_cast<std::size_t>(initial) - 1];
            for (NodeId child : node.children) self(self, child);
            for (NodeId child : node.alternative) self(self, child);
        };
        for (const Node& node : module.nodes) {
            if (!foldedBoolean[node.id]) continue;
            for (NodeId child : node.children) markBooleanSubtree(markBooleanSubtree, child);
        }

        std::vector<NodeId> booleanMap(booleanCount + 1, InvalidNode);
        NodeId booleanNext = 1;
        for (const Node& node : module.nodes)
            if (!removedBoolean[node.id]) booleanMap[node.id] = booleanNext++;
        auto remapBoolean = [&](NodeId& id) {
            if (id != InvalidNode && static_cast<std::size_t>(id) <= booleanCount)
                id = booleanMap[id];
        };
        auto remapBooleans = [&](std::vector<NodeId>& ids) {
            for (NodeId& id : ids) remapBoolean(id);
        };

        std::vector<Node> compacted;
        compacted.reserve(static_cast<std::size_t>(booleanNext - 1));
        for (const Node& original : module.nodes) {
            if (removedBoolean[original.id]) continue;
            Node node = original;
            node.id = booleanMap[original.id];
            if (foldedBoolean[original.id]) {
                node.kind = NodeKind::Boolean;
                node.value = booleanValues[original.id] ? "true" : "false";
                node.left = node.right = node.expression = InvalidNode;
                node.condition = node.pattern = InvalidNode;
                node.children.clear();
                node.alternative.clear();
                node.arguments.clear();
                node.body.clear();
                node.parameterDefaults.clear();
                ++result.statistics.booleanExpressionsFolded;
            } else {
                remapBooleans(node.children);
                remapBooleans(node.alternative);
                remapBoolean(node.left);
                remapBoolean(node.right);
                remapBoolean(node.expression);
                remapBoolean(node.condition);
                remapBoolean(node.pattern);
                remapBooleans(node.arguments);
                remapBooleans(node.body);
                remapBooleans(node.parameterDefaults);
            }
            compacted.push_back(std::move(node));
        }
        module.root = booleanMap[module.root];
        module.nodes = std::move(compacted);
        result.statistics.passesExecuted += 1;
    }

    // A literal boolean condition has no effects. Replace a structurally
    // ordinary if with its selected branch, deleting the condition and the
    // unreachable branch. Keep this conservative around initializer/pattern
    // forms and any node carrying additional expression edges.
    const std::size_t branchCount = module.nodes.size();
    std::vector<bool> branchFolded(branchCount + 1, false);
    std::vector<bool> branchRemoved(branchCount + 1, false);
    std::vector<std::vector<NodeId>> selectedBranches(branchCount + 1);
    auto markSubtree = [&](auto&& self, NodeId initial) -> void {
        if (initial == InvalidNode ||
            static_cast<std::size_t>(initial) > branchCount ||
            branchRemoved[initial]) return;
        branchRemoved[initial] = true;
        const Node& node = module.nodes[static_cast<std::size_t>(initial) - 1];
        for (NodeId child : node.children) self(self, child);
        for (NodeId child : node.alternative) self(self, child);
    };

    for (const Node& node : module.nodes) {
        if (node.kind != NodeKind::If || node.condition == InvalidNode ||
            node.expression != InvalidNode || node.pattern != InvalidNode ||
            node.left != InvalidNode || node.right != InvalidNode ||
            !node.arguments.empty() || !node.parameterDefaults.empty()) continue;
        const Node* condition = module.get(node.condition);
        if (!condition || condition->kind != NodeKind::Boolean ||
            (condition->value != "true" && condition->value != "false")) continue;
        if (node.children.size() != node.body.size() + 1 ||
            node.children.front() != node.condition) continue;
        bool bodyMatches = true;
        for (std::size_t index = 0; index < node.body.size(); ++index)
            bodyMatches = bodyMatches && node.children[index + 1] == node.body[index];
        if (!bodyMatches) continue;

        const bool takeBody = condition->value == "true";
        selectedBranches[node.id] = takeBody ? node.body : node.alternative;
        branchFolded[node.id] = true;
        markSubtree(markSubtree, node.condition);
        const auto& discarded = takeBody ? node.alternative : node.body;
        for (NodeId child : discarded) markSubtree(markSubtree, child);
    }

    if (std::any_of(branchFolded.begin(), branchFolded.end(),
                    [](bool value) { return value; })) {
        std::vector<NodeId> branchMap(branchCount + 1, InvalidNode);
        NodeId branchNext = 1;
        for (const Node& node : module.nodes)
            if (!branchRemoved[node.id]) branchMap[node.id] = branchNext++;

        auto remapBranch = [&](NodeId& id) {
            if (id != InvalidNode && static_cast<std::size_t>(id) <= branchCount)
                id = branchMap[id];
        };
        auto remapBranches = [&](std::vector<NodeId>& ids) {
            for (NodeId& id : ids) remapBranch(id);
        };

        std::vector<Node> compacted;
        compacted.reserve(static_cast<std::size_t>(branchNext - 1));
        for (const Node& original : module.nodes) {
            if (branchRemoved[original.id]) continue;
            Node node = original;
            node.id = branchMap[original.id];
            if (branchFolded[original.id]) {
                node.kind = NodeKind::Block;
                node.condition = InvalidNode;
                node.children = selectedBranches[original.id];
                node.body = selectedBranches[original.id];
                node.alternative.clear();
            }
            remapBranches(node.children);
            remapBranches(node.alternative);
            remapBranch(node.left);
            remapBranch(node.right);
            remapBranch(node.expression);
            remapBranch(node.condition);
            remapBranch(node.pattern);
            remapBranches(node.arguments);
            remapBranches(node.body);
            remapBranches(node.parameterDefaults);
            compacted.push_back(std::move(node));
        }
        module.root = branchMap[module.root];
        module.nodes = std::move(compacted);
        for (std::size_t id = 1; id <= branchCount; ++id)
            if (branchFolded[id] && !branchRemoved[id])
                ++result.statistics.constantBranchesFolded;
        result.statistics.passesExecuted += 1;
    }

    // A structurally ordinary while(false) has no iterations. Remove its
    // condition and body while retaining an empty block at the original
    // statement position. Never apply this to a loop with extra expression,
    // pattern, or argument edges.
    const std::size_t loopCount = module.nodes.size();
    std::vector<bool> emptyLoops(loopCount + 1, false);
    std::vector<bool> loopRemoved(loopCount + 1, false);
    auto markLoopSubtree = [&](auto&& self, NodeId initial) -> void {
        if (initial == InvalidNode ||
            static_cast<std::size_t>(initial) > loopCount ||
            loopRemoved[initial]) return;
        loopRemoved[initial] = true;
        const Node& node = module.nodes[static_cast<std::size_t>(initial) - 1];
        for (NodeId child : node.children) self(self, child);
        for (NodeId child : node.alternative) self(self, child);
    };

    for (const Node& node : module.nodes) {
        if (node.kind != NodeKind::While || node.condition == InvalidNode ||
            node.expression != InvalidNode || node.pattern != InvalidNode ||
            node.left != InvalidNode || node.right != InvalidNode ||
            !node.arguments.empty() || !node.parameterDefaults.empty() ||
            !node.alternative.empty()) continue;
        const Node* condition = module.get(node.condition);
        if (!condition || condition->kind != NodeKind::Boolean ||
            condition->value != "false") continue;
        if (node.children.size() != node.body.size() + 1 ||
            node.children.front() != node.condition) continue;
        bool bodyMatches = true;
        for (std::size_t index = 0; index < node.body.size(); ++index)
            bodyMatches = bodyMatches && node.children[index + 1] == node.body[index];
        if (!bodyMatches) continue;

        emptyLoops[node.id] = true;
        markLoopSubtree(markLoopSubtree, node.condition);
        for (NodeId child : node.body) markLoopSubtree(markLoopSubtree, child);
    }

    if (std::any_of(emptyLoops.begin(), emptyLoops.end(),
                    [](bool value) { return value; })) {
        std::vector<NodeId> loopMap(loopCount + 1, InvalidNode);
        NodeId loopNext = 1;
        for (const Node& node : module.nodes)
            if (!loopRemoved[node.id]) loopMap[node.id] = loopNext++;

        auto remapLoop = [&](NodeId& id) {
            if (id != InvalidNode && static_cast<std::size_t>(id) <= loopCount)
                id = loopMap[id];
        };
        auto remapLoops = [&](std::vector<NodeId>& ids) {
            for (NodeId& id : ids) remapLoop(id);
        };
        std::vector<Node> compacted;
        compacted.reserve(static_cast<std::size_t>(loopNext - 1));
        for (const Node& original : module.nodes) {
            if (loopRemoved[original.id]) continue;
            Node node = original;
            node.id = loopMap[original.id];
            if (emptyLoops[original.id]) {
                node.kind = NodeKind::Block;
                node.condition = InvalidNode;
                node.children.clear();
                node.body.clear();
                node.alternative.clear();
            } else {
                remapLoops(node.children);
                remapLoops(node.alternative);
                remapLoop(node.left);
                remapLoop(node.right);
                remapLoop(node.expression);
                remapLoop(node.condition);
                remapLoop(node.pattern);
                remapLoops(node.arguments);
                remapLoops(node.body);
                remapLoops(node.parameterDefaults);
            }
            compacted.push_back(std::move(node));
        }
        module.root = loopMap[module.root];
        module.nodes = std::move(compacted);
        for (std::size_t id = 1; id <= loopCount; ++id)
            if (emptyLoops[id] && !loopRemoved[id])
                ++result.statistics.constantLoopsEliminated;
        result.statistics.passesExecuted += 1;
    }

    result.diagnostics = Verifier::verify(module);
    return result;
}

pipeline::StageResult Lowering::run() { return pipeline::scaffolded("HIR lowering requires an AST input"); }
pipeline::StageResult Verifier::run() { return pipeline::scaffolded("HIR verifier requires a HIR module input"); }
}

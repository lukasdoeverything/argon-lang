#include "swanc/thir/THIR.hpp"
#include "swanc/pipeline/Stages.hpp"

#include <utility>
#include <unordered_map>
#include <unordered_set>

namespace swanc::thir {

const TypedNode* Module::get(hir::NodeId id) const noexcept {
    if (id == hir::InvalidNode || static_cast<std::size_t>(id) > nodes.size()) return nullptr;
    return &nodes[static_cast<std::size_t>(id) - 1];
}


namespace {
std::vector<hir::NodeId> expressionOperands(const hir::Node& node) {
    std::vector<hir::NodeId> operands;
    if (node.left != hir::InvalidNode) operands.push_back(node.left);
    if (node.right != hir::InvalidNode) operands.push_back(node.right);
    for (const hir::NodeId argument : node.arguments)
        if (argument != hir::InvalidNode) operands.push_back(argument);
    return operands;
}

Type makeType(const std::string& spelling) {
    Type type;
    type.spelling = spelling;
    if (spelling == "void" || spelling == "Void") type.category = TypeCategory::Void;
    else if (spelling == "bool" || spelling == "Bool" || spelling == "Boolean")
        type.category = TypeCategory::Boolean;
    else if (spelling == "int" || spelling == "Int" || spelling == "Integer" ||
             spelling == "i8" || spelling == "i16" || spelling == "i32" ||
             spelling == "i64" || spelling == "u8" || spelling == "u16" ||
             spelling == "u32" || spelling == "u64")
        type.category = TypeCategory::Integer;
    else if (spelling == "float" || spelling == "Float" || spelling == "f32" ||
             spelling == "f64" || spelling == "double" || spelling == "Double")
        type.category = TypeCategory::Floating;
    else if (spelling == "string" || spelling == "String" || spelling == "str" ||
             spelling == "Str") type.category = TypeCategory::String;
    else if (spelling == "null" || spelling == "Null") type.category = TypeCategory::Null;
    else if (spelling == "never") type.category = TypeCategory::Never;
    else if (spelling.find("Array<") == 0 || spelling.find("array<") == 0)
        type.category = TypeCategory::Array;
    else if (spelling.find("Task<") == 0 || spelling.find("Task") == 0)
        type.category = TypeCategory::Task;
    else if (spelling.find("Iterator<") == 0) type.category = TypeCategory::Iterator;
    else if (spelling.find("Tuple<") == 0 || (!spelling.empty() && spelling.front() == '('))
        type.category = TypeCategory::Tuple;
    else if (spelling.find("Function<") == 0 || spelling.find("->") != std::string::npos)
        type.category = TypeCategory::Function;
    else if (!spelling.empty() && spelling.back() == '*')
        type.category = TypeCategory::Pointer;
    else if (!spelling.empty())
        type.category = TypeCategory::Aggregate;
    return type;
}

class Annotator {
public:
    Annotator(Module& output, const semantic::SemanticModel& model)
        : output_(output), model_(model) {}

    void run(const ast::Program& program) {
        // HIR reserves node 1 for its Program root.
        output_.nodes.push_back(TypedNode{1});
        for (const auto& statement : program.statements) stmt(statement.get());
        if (next_ != output_.source.nodes.size() + 1)
            errors_.push_back({"AST and HIR node traversal diverged", {}});
    }

    std::vector<Diagnostic> errors_;

private:
    Module& output_;
    const semantic::SemanticModel& model_;
    hir::NodeId next_{2};

    TypedNode& append(SourceLocation location) {
        if (next_ > output_.source.nodes.size()) {
            errors_.push_back({"THIR traversal produced more nodes than its HIR source", location});
            static TypedNode invalid;
            return invalid;
        }
        const hir::Node* source = output_.source.get(next_);
        if (!source) {
            errors_.push_back({"THIR traversal reached an invalid HIR node", location});
            static TypedNode invalid;
            return invalid;
        }
        if (source->id != next_)
            errors_.push_back({"THIR source node ID is inconsistent", source->location});
        output_.nodes.push_back(TypedNode{next_});
        ++next_;
        return output_.nodes.back();
    }

    void expr(const ast::Expr* expression) {
        if (!expression) return;
        TypedNode& typed = append(expression->location);
        if (const std::string* spelling = model_.typeOf(*expression);
            spelling && !spelling->empty()) {
            typed.type = makeType(*spelling);
            typed.hasType = true;
        }
        if (const semantic::SymbolInfo* symbol = model_.resolve(*expression)) {
            typed.symbol = symbol->id;
            typed.hasSymbol = true;
        } else {
            const auto binding = model_.patternBindings.find(expression);
            if (binding != model_.patternBindings.end()) {
                typed.symbol = binding->second;
                typed.hasSymbol = true;
            } else {
                const auto overload = model_.operatorResolutions.find(expression);
                if (overload != model_.operatorResolutions.end()) {
                    typed.symbol = overload->second;
                    typed.hasSymbol = true;
                }
            }
        }
        const auto generic = model_.genericInstantiations.find(expression);
        if (generic != model_.genericInstantiations.end()) {
            typed.symbol = generic->second.genericFunction;
            typed.hasSymbol = true;
            typed.genericTypeArguments.reserve(generic->second.typeArguments.size());
            for (const auto& argument : generic->second.typeArguments)
                typed.genericTypeArguments.push_back(argument);
        }
        expr(expression->left.get());
        expr(expression->right.get());
        for (const auto& argument : expression->arguments) expr(argument.get());
        for (const auto& statement : expression->body) stmt(statement.get());
    }

    void stmt(const ast::Stmt* statement) {
        if (!statement) return;
        TypedNode& typed = append(statement->location);
        if (const semantic::SymbolInfo* symbol = model_.declaredBy(*statement)) {
            typed.symbol = symbol->id;
            typed.hasSymbol = true;
            typed.isMutable = symbol->isMutable;
            typed.isConstant = symbol->isConstant;
            if (!symbol->declaredType.empty()) {
                typed.type = makeType(symbol->declaredType);
                typed.hasType = true;
            } else if (!symbol->returnType.empty()) {
                typed.type = makeType(symbol->returnType);
                typed.hasType = true;
            }
        }
        if (const auto* parameters = model_.parametersOf(*statement)) {
            typed.parameters = *parameters;
            typed.parameterTypes.reserve(parameters->size());
            for (semantic::SymbolId parameter : *parameters) {
                const semantic::SymbolInfo* parameterSymbol = model_.find(parameter);
                if (!parameterSymbol || parameterSymbol->declaredType.empty()) {
                    typed.parameterTypes.emplace_back();
                } else {
                    typed.parameterTypes.push_back(makeType(parameterSymbol->declaredType));
                }
            }
        }

        expr(statement->expression.get());
        expr(statement->condition.get());
        expr(statement->pattern.get());
        for (const auto& child : statement->body) stmt(child.get());
        for (const auto& child : statement->alternative) stmt(child.get());
        for (const auto& value : statement->parameterDefaults) expr(value.get());
    }
};

class FlowBuilder {
public:
    FlowBuilder(const Module& module, FunctionBody& output)
        : module_(module), source_(module.source), output_(output) {}

    void run(const hir::Node& declaration) {
        output_.entryBlock = createBlock();
        (void)emitStatements(output_.entryBlock, declaration.body);
    }

private:
    const Module& module_;
    const hir::Module& source_;
    FunctionBody& output_;

    std::uint32_t createBlock() {
        FlowBlock block;
        block.id = static_cast<std::uint32_t>(output_.blocks.size() + 1);
        output_.blocks.push_back(std::move(block));
        return output_.blocks.back().id;
    }

    FlowBlock* getBlock(std::uint32_t id) {
        if (id == 0 || static_cast<std::size_t>(id) > output_.blocks.size())
            return nullptr;
        FlowBlock& block = output_.blocks[static_cast<std::size_t>(id) - 1];
        return block.id == id ? &block : nullptr;
    }

    std::uint32_t emitStatements(std::uint32_t current,
                                 const std::vector<hir::NodeId>& statements) {
        for (const hir::NodeId id : statements) {
            const hir::Node* node = source_.get(id);
            FlowBlock* block = getBlock(current);
            if (!node || !block) return 0;
            switch (node->kind) {
            case hir::NodeKind::Return:
                block->terminator.kind = FlowTerminatorKind::Return;
                block->terminator.returnValue = node->expression;
                return 0;
            case hir::NodeKind::If: {
                const TypedNode* typed = module_.get(id);
                if (typed && typed->hasConstantBranch) {
                    const auto& selected = typed->constantBranchTaken
                        ? node->body : node->alternative;
                    current = emitStatements(current, selected);
                    if (current == 0) return 0;
                    break;
                }
                const std::uint32_t thenBlock = createBlock();
                const std::uint32_t elseBlock = createBlock();
                const std::uint32_t mergeBlock = createBlock();
                block = getBlock(current);
                block->terminator.kind = FlowTerminatorKind::Conditional;
                block->terminator.condition = node->condition;
                block->terminator.first = thenBlock;
                block->terminator.second = elseBlock;

                const std::uint32_t thenExit = emitStatements(thenBlock, node->body);
                const std::uint32_t elseExit = emitStatements(elseBlock, node->alternative);
                if (thenExit != 0) {
                    FlowBlock* exit = getBlock(thenExit);
                    if (exit && exit->terminator.kind == FlowTerminatorKind::Fallthrough) {
                        exit->terminator.kind = FlowTerminatorKind::Branch;
                        exit->terminator.first = mergeBlock;
                    }
                }
                if (elseExit != 0) {
                    FlowBlock* exit = getBlock(elseExit);
                    if (exit && exit->terminator.kind == FlowTerminatorKind::Fallthrough) {
                        exit->terminator.kind = FlowTerminatorKind::Branch;
                        exit->terminator.first = mergeBlock;
                    }
                }
                const bool thenContinues = thenExit != 0;
                const bool elseContinues = elseExit != 0;
                if (!thenContinues && !elseContinues) {
                    // Both arms terminate. Do not manufacture a live merge
                    // block that could incorrectly absorb following statements.
                    FlowBlock* merge = getBlock(mergeBlock);
                    if (merge) merge->terminator.kind = FlowTerminatorKind::Unreachable;
                    return 0;
                }
                current = mergeBlock;
                break;
            }
            case hir::NodeKind::While: {
                const TypedNode* typed = module_.get(id);
                if (typed && typed->hasConstantLoopCondition &&
                    !typed->constantLoopCondition) {
                    current = emitStatements(current, node->alternative);
                    if (current == 0) return 0;
                    break;
                }
                const std::uint32_t conditionBlock = createBlock();
                const std::uint32_t bodyBlock = createBlock();
                const std::uint32_t exitBlock = createBlock();
                block = getBlock(current);
                block->terminator.kind = FlowTerminatorKind::Branch;
                block->terminator.first = conditionBlock;

                FlowBlock* condition = getBlock(conditionBlock);
                condition->terminator.kind = FlowTerminatorKind::Conditional;
                condition->terminator.condition = node->condition;
                condition->terminator.first = bodyBlock;
                condition->terminator.second = exitBlock;

                const std::uint32_t bodyExit = emitStatements(bodyBlock, node->body);
                if (bodyExit != 0) {
                    FlowBlock* exit = getBlock(bodyExit);
                    if (exit && exit->terminator.kind == FlowTerminatorKind::Fallthrough) {
                        exit->terminator.kind = FlowTerminatorKind::Branch;
                        exit->terminator.first = conditionBlock;
                    }
                }
                current = emitStatements(exitBlock, node->alternative);
                if (current == 0) return 0;
                break;
            }
            case hir::NodeKind::Loop: {
                const std::uint32_t bodyBlock = createBlock();
                block = getBlock(current);
                block->terminator.kind = FlowTerminatorKind::Branch;
                block->terminator.first = bodyBlock;
                const std::uint32_t bodyExit = emitStatements(bodyBlock, node->body);
                if (bodyExit != 0) {
                    FlowBlock* exit = getBlock(bodyExit);
                    if (exit && exit->terminator.kind == FlowTerminatorKind::Fallthrough) {
                        exit->terminator.kind = FlowTerminatorKind::Branch;
                        exit->terminator.first = bodyBlock;
                    }
                }
                return 0;
            }
            case hir::NodeKind::Block:
                current = emitStatements(current, node->body);
                if (current == 0) return 0;
                break;
            case hir::NodeKind::Function:
                // Nested declarations are represented by their own function body.
                break;
            default:
                block->statements.push_back(id);
                break;
            }
        }
        return current;
    }
};

} // namespace

void rebuildControlFlow(Module& module) {
    module.functions.clear();
    for (const hir::Node& declaration : module.source.nodes) {
        if (declaration.kind != hir::NodeKind::Function) continue;
        const TypedNode* typed = module.get(declaration.id);
        if (!typed || !typed->hasSymbol) {
            if (declaration.body.empty()) continue;
            continue;
        }
        FunctionBody body;
        body.declaration = declaration.id;
        body.symbol = typed->symbol;
        FlowBuilder(module, body).run(declaration);
        module.functions.push_back(std::move(body));
    }
}

LoweringResult Lowering::run(
    const ast::Program& program,
    const semantic::SemanticModel& semantics
) {
    LoweringResult result;
    hir::LoweringResult source = hir::Lowering::run(program);
    if (!source.ok()) {
        for (const auto& diagnostic : source.diagnostics)
            result.diagnostics.push_back({diagnostic.message, diagnostic.location});
        return result;
    }
    result.module.source = std::move(source.module);
    result.module.root = result.module.source.root;

    Annotator annotator(result.module, semantics);
    annotator.run(program);
    result.diagnostics = std::move(annotator.errors_);
    if (result.diagnostics.empty()) {
        // Materialize typed expression edges only after annotation has finished:
        // the node vector may reallocate while the AST/HIR traversal is running.
        for (const hir::Node& sourceNode : result.module.source.nodes) {
            TypedNode* typedNode = sourceNode.id == hir::InvalidNode ||
                    static_cast<std::size_t>(sourceNode.id) > result.module.nodes.size()
                ? nullptr
                : &result.module.nodes[static_cast<std::size_t>(sourceNode.id) - 1];
            if (!typedNode) {
                result.diagnostics.push_back({
                    "THIR expression graph references a missing typed node",
                    sourceNode.location
                });
                continue;
            }
            typedNode->operands = expressionOperands(sourceNode);
            switch (sourceNode.kind) {
            case hir::NodeKind::Unary:
            case hir::NodeKind::Binary:
            case hir::NodeKind::Assignment:
                typedNode->operation = sourceNode.value;
                break;
            case hir::NodeKind::Integer:
            case hir::NodeKind::Float:
            case hir::NodeKind::String:
            case hir::NodeKind::Boolean:
            case hir::NodeKind::Null:
                typedNode->literal = sourceNode.value;
                typedNode->hasLiteral = true;
                break;
            default:
                break;
            }
        }
    }
    if (result.diagnostics.empty()) {
        for (const hir::Node& declaration : result.module.source.nodes) {
            if (declaration.kind != hir::NodeKind::Function) continue;
            const TypedNode* typed = result.module.get(declaration.id);
            if (!typed || !typed->hasSymbol) {
                // Trait/interface prototypes have no executable body and may
                // intentionally remain unresolved until an implementation is selected.
                if (declaration.body.empty()) continue;
                result.diagnostics.push_back({
                    "THIR function declaration has no resolved symbol",
                    declaration.location
                });
                continue;
            }
            FunctionBody body;
            body.declaration = declaration.id;
            body.symbol = typed->symbol;
            FlowBuilder(result.module, body).run(declaration);
            result.module.functions.push_back(std::move(body));
        }
    }
    if (result.diagnostics.empty()) {
        auto errors = Verifier::verify(result.module, semantics);
        result.diagnostics.insert(result.diagnostics.end(), errors.begin(), errors.end());
    }
    return result;
}

std::vector<Diagnostic> Verifier::verify(
    const Module& module,
    const semantic::SemanticModel& semantics
) {
    std::vector<Diagnostic> errors;
    if (module.root == hir::InvalidNode || module.root != module.source.root)
        errors.push_back({"THIR root does not match its source HIR root", {}});
    const auto hirErrors = hir::Verifier::verify(module.source);
    for (const auto& error : hirErrors) errors.push_back({error.message, error.location});
    if (module.nodes.size() != module.source.nodes.size()) {
        errors.push_back({"THIR node count does not match source HIR", {}});
        return errors;
    }
    for (std::size_t index = 0; index < module.nodes.size(); ++index) {
        const TypedNode& node = module.nodes[index];
        const hir::Node& source = module.source.nodes[index];
        if (node.operands != expressionOperands(source))
            errors.push_back({"THIR expression operands disagree with source HIR expression edges",
                              source.location});
        for (const hir::NodeId operand : node.operands) {
            if (!module.source.get(operand))
                errors.push_back({"THIR expression operand references an invalid HIR node",
                                  source.location});
        }
        const bool operatorNode = source.kind == hir::NodeKind::Unary ||
            source.kind == hir::NodeKind::Binary ||
            source.kind == hir::NodeKind::Assignment;
        if (operatorNode && node.operation != source.value)
            errors.push_back({"THIR operator fact disagrees with source HIR",
                              source.location});
        if (!operatorNode && !node.operation.empty())
            errors.push_back({"non-operator THIR node carries an operator fact",
                              source.location});
        const bool literalNode = source.kind == hir::NodeKind::Integer ||
            source.kind == hir::NodeKind::Float ||
            source.kind == hir::NodeKind::String ||
            source.kind == hir::NodeKind::Boolean ||
            source.kind == hir::NodeKind::Null;
        if (node.hasLiteral != literalNode ||
            (literalNode && node.literal != source.value))
            errors.push_back({"THIR literal fact disagrees with source HIR",
                              source.location});
        const hir::NodeId expected = static_cast<hir::NodeId>(index + 1);
        if (node.id != expected || source.id != expected)
            errors.push_back({"THIR node ID does not match source HIR position", source.location});
        const semantic::SymbolInfo* nodeSymbol =
            node.hasSymbol ? semantics.find(node.symbol) : nullptr;
        if (node.hasSymbol && !nodeSymbol)
            errors.push_back({"THIR node references an unknown semantic symbol", source.location});

        // Declaration annotations are copied from the semantic symbol table.
        // Verify every copied fact here so later ownership, monomorphization,
        // and lowering passes cannot consume stale or fabricated mutability.
        if (nodeSymbol && source.kind != hir::NodeKind::Identifier &&
            source.kind != hir::NodeKind::Integer &&
            source.kind != hir::NodeKind::Float &&
            source.kind != hir::NodeKind::String &&
            source.kind != hir::NodeKind::Boolean &&
            source.kind != hir::NodeKind::Null &&
            source.kind != hir::NodeKind::Array &&
            source.kind != hir::NodeKind::Tuple &&
            source.kind != hir::NodeKind::Unary &&
            source.kind != hir::NodeKind::Binary &&
            source.kind != hir::NodeKind::Assignment &&
            source.kind != hir::NodeKind::Call &&
            source.kind != hir::NodeKind::Member &&
            source.kind != hir::NodeKind::Index &&
            source.kind != hir::NodeKind::Group &&
            source.kind != hir::NodeKind::Lambda) {
            if (node.isMutable != nodeSymbol->isMutable)
                errors.push_back({"THIR declaration mutability disagrees with semantic symbol facts",
                                  source.location});
            if (node.isConstant != nodeSymbol->isConstant)
                errors.push_back({"THIR declaration constness disagrees with semantic symbol facts",
                                  source.location});
            const std::string& expectedType = !nodeSymbol->declaredType.empty()
                ? nodeSymbol->declaredType : nodeSymbol->returnType;
            if (!expectedType.empty() &&
                (!node.hasType || node.type.spelling != expectedType))
                errors.push_back({"THIR declaration type disagrees with semantic symbol facts",
                                  source.location});
        }
        if (!node.genericTypeArguments.empty()) {
            if (source.kind != hir::NodeKind::Call || !nodeSymbol ||
                nodeSymbol->genericParameters.empty()) {
                errors.push_back({"THIR generic substitutions do not target a resolved generic call",
                                  source.location});
            } else {
                std::unordered_set<std::string> declaredParameters(
                    nodeSymbol->genericParameters.begin(),
                    nodeSymbol->genericParameters.end());
                std::unordered_set<std::string> suppliedParameters;
                for (const auto& [name, value] : node.genericTypeArguments) {
                    if (!declaredParameters.count(name))
                        errors.push_back({"THIR generic substitution names an undeclared type parameter",
                                          source.location});
                    if (name.empty() || value.empty() || value == "unknown")
                        errors.push_back({"THIR generic substitution has an unresolved name or type",
                                          source.location});
                    if (!suppliedParameters.insert(name).second)
                        errors.push_back({"THIR generic substitution repeats a type parameter",
                                          source.location});
                }
                if (suppliedParameters.size() != declaredParameters.size())
                    errors.push_back({"THIR generic substitution count disagrees with its declaration",
                                      source.location});
            }
        }
        if (node.parameterTypes.size() != node.parameters.size())
            errors.push_back({"THIR function parameter types do not match parameter symbol count",
                              source.location});
        for (std::size_t parameterIndex = 0;
             parameterIndex < node.parameters.size(); ++parameterIndex) {
            const semantic::SymbolInfo* parameter = semantics.find(node.parameters[parameterIndex]);
            if (!parameter) {
                errors.push_back({"THIR function parameter references an unknown semantic symbol",
                                  source.location});
                continue;
            }
            if (parameterIndex < node.parameterTypes.size() &&
                !node.parameterTypes[parameterIndex].spelling.empty() &&
                node.parameterTypes[parameterIndex].spelling != parameter->declaredType)
                errors.push_back({"THIR parameter type disagrees with semantic symbol facts",
                                  source.location});
        }
        if (node.hasType && node.type.spelling.empty())
            errors.push_back({"THIR typed node has an empty type spelling", source.location});
        if (node.hasType && !node.type.spelling.empty()) {
            const Type expectedType = makeType(node.type.spelling);
            if (node.type.category != expectedType.category)
                errors.push_back({"THIR type category disagrees with its canonical spelling",
                                  source.location});
        }
        if (!node.genericTypeArguments.empty()) {
            if (!node.hasSymbol)
                errors.push_back({"THIR generic instantiation has no resolved function symbol",
                                  source.location});
            std::unordered_set<std::string> argumentNames;
            for (const auto& [name, value] : node.genericTypeArguments) {
                if (name.empty() || value.empty())
                    errors.push_back({"THIR generic type argument has an empty name or type",
                                      source.location});
                if (!argumentNames.insert(name).second)
                    errors.push_back({"THIR generic instantiation repeats a type parameter",
                                      source.location});
            }
        }
    }

    std::unordered_set<semantic::SymbolId> functionSymbols;
    std::unordered_set<hir::NodeId> functionDeclarations;
    std::unordered_map<hir::NodeId, hir::NodeId> executableStatementOwners;
    for (const FunctionBody& function : module.functions) {
        const hir::Node* declaration = module.source.get(function.declaration);
        const TypedNode* typedDeclaration = module.get(function.declaration);
        if (!declaration || declaration->kind != hir::NodeKind::Function ||
            !typedDeclaration || !typedDeclaration->hasSymbol ||
            typedDeclaration->symbol != function.symbol) {
            errors.push_back({"THIR executable body does not match a typed function declaration", {}});
            continue;
        }
        if (!functionSymbols.insert(function.symbol).second ||
            !functionDeclarations.insert(function.declaration).second)
            errors.push_back({"THIR contains duplicate executable function bodies",
                              declaration->location});
        const semantic::SymbolInfo* functionSymbol = semantics.find(function.symbol);
        const bool hasDeclaredReturnType =
            functionSymbol && !functionSymbol->returnType.empty();
        const Type declaredReturnType = hasDeclaredReturnType
            ? makeType(functionSymbol->returnType) : Type{};
        const bool returnsVoid = hasDeclaredReturnType &&
            declaredReturnType.category == TypeCategory::Void;
        if (function.blocks.empty() || function.entryBlock == 0 ||
            static_cast<std::size_t>(function.entryBlock) > function.blocks.size()) {
            errors.push_back({"THIR function has no valid entry block", declaration->location});
            continue;
        }
        // Executable flow is function-local. Build the complete owned HIR
        // subtree once so a malformed THIR body cannot borrow statements or
        // values from a different function while still passing node-ID checks.
        std::unordered_set<hir::NodeId> functionSubtree;
        std::vector<hir::NodeId> subtreeWorklist(
            declaration->body.begin(), declaration->body.end());
        while (!subtreeWorklist.empty()) {
            const hir::NodeId id = subtreeWorklist.back();
            subtreeWorklist.pop_back();
            if (functionSubtree.count(id)) continue;
            const hir::Node* owned = module.source.get(id);
            if (!owned || owned->kind == hir::NodeKind::Function) {
                // A nested named function is a separate declaration and
                // executable ownership domain.
                continue;
            }
            functionSubtree.insert(id);
            if (owned->kind == hir::NodeKind::Lambda) {
                // The lambda expression itself is evaluated in this function,
                // but its block body belongs to the closure's execution domain.
                continue;
            }
            subtreeWorklist.insert(subtreeWorklist.end(),
                                   owned->children.begin(), owned->children.end());
            subtreeWorklist.insert(subtreeWorklist.end(),
                                   owned->alternative.begin(), owned->alternative.end());
        }

        std::unordered_set<std::uint32_t> blockIds;
        std::unordered_map<std::uint32_t, const FlowBlock*> blocks;
        std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> successors;
        std::unordered_set<hir::NodeId> statements;
        for (const FlowBlock& block : function.blocks) {
            if (block.id == 0 || !blockIds.insert(block.id).second)
                errors.push_back({"THIR flow block IDs must be unique and nonzero",
                                  declaration->location});
            blocks.emplace(block.id, &block);
            for (hir::NodeId statement : block.statements) {
                const hir::Node* sourceStatement = module.source.get(statement);
                if (!sourceStatement || sourceStatement->kind == hir::NodeKind::Function) {
                    errors.push_back({"THIR flow block references an invalid executable statement",
                                      declaration->location});
                } else if (!functionSubtree.count(statement)) {
                    errors.push_back({"THIR executable statement is not owned by its function declaration",
                                      sourceStatement->location});
                }
                const auto owner = executableStatementOwners.emplace(statement, function.declaration);
                if (!owner.second && owner.first->second != function.declaration)
                    errors.push_back({"THIR executable statement is shared by multiple function bodies",
                                      sourceStatement ? sourceStatement->location : declaration->location});
                if (!statements.insert(statement).second)
                    errors.push_back({"THIR executable statement appears in multiple flow blocks",
                                      sourceStatement ? sourceStatement->location : declaration->location});
            }
        }
        for (const FlowBlock& block : function.blocks) {
            const FlowTerminator& terminator = block.terminator;
            const auto validTarget = [&](std::uint32_t target) {
                if (target == 0 || !blocks.count(target)) {
                    errors.push_back({"THIR flow terminator references an unknown block",
                                      declaration->location});
                    return false;
                }
                return true;
            };
            switch (terminator.kind) {
            case FlowTerminatorKind::Fallthrough:
            case FlowTerminatorKind::Unreachable:
                if (terminator.condition != hir::InvalidNode ||
                    terminator.returnValue != hir::InvalidNode ||
                    terminator.first != 0 || terminator.second != 0)
                    errors.push_back({"THIR terminal block carries unexpected operands",
                                      declaration->location});
                break;
            case FlowTerminatorKind::Branch:
                if (validTarget(terminator.first))
                    successors[block.id].push_back(terminator.first);
                if (terminator.condition != hir::InvalidNode ||
                    terminator.returnValue != hir::InvalidNode || terminator.second != 0)
                    errors.push_back({"THIR branch terminator carries unexpected operands",
                                      declaration->location});
                break;
            case FlowTerminatorKind::Conditional: {
                if (validTarget(terminator.first))
                    successors[block.id].push_back(terminator.first);
                if (validTarget(terminator.second))
                    successors[block.id].push_back(terminator.second);
                const TypedNode* condition = module.get(terminator.condition);
                if (!condition || !condition->hasType ||
                    condition->type.category != TypeCategory::Boolean)
                    errors.push_back({"THIR conditional terminator requires a typed boolean condition",
                                      declaration->location});
                if (terminator.condition != hir::InvalidNode &&
                    !functionSubtree.count(terminator.condition))
                    errors.push_back({"THIR conditional value is not owned by its function declaration",
                                      declaration->location});
                if (terminator.returnValue != hir::InvalidNode)
                    errors.push_back({"THIR conditional terminator carries a return value",
                                      declaration->location});
                break;
            }
            case FlowTerminatorKind::Return:
                if (terminator.condition != hir::InvalidNode ||
                    terminator.first != 0 || terminator.second != 0)
                    errors.push_back({"THIR return terminator carries unexpected branch operands",
                                      declaration->location});
                if (terminator.returnValue != hir::InvalidNode) {
                    if (!functionSubtree.count(terminator.returnValue))
                        errors.push_back({"THIR return value is not owned by its function declaration",
                                          declaration->location});
                    const TypedNode* returnValue = module.get(terminator.returnValue);
                    if (!returnValue || !returnValue->hasType) {
                        errors.push_back({"THIR return terminator references an invalid or untyped value",
                                          declaration->location});
                    } else if (returnsVoid) {
                        errors.push_back({"THIR void function returns a value",
                                          declaration->location});
                    } else if (hasDeclaredReturnType &&
                               returnValue->type.category != declaredReturnType.category) {
                        errors.push_back({"THIR return value category disagrees with the function signature",
                                          declaration->location});
                    }
                } else if (hasDeclaredReturnType && !returnsVoid) {
                    errors.push_back({"THIR non-void function has a value-less return",
                                      declaration->location});
                }
                break;
            }
        }

        std::unordered_set<std::uint32_t> reachable;
        std::vector<std::uint32_t> worklist{function.entryBlock};
        while (!worklist.empty()) {
            const std::uint32_t id = worklist.back();
            worklist.pop_back();
            if (!reachable.insert(id).second) continue;
            const auto next = successors.find(id);
            if (next != successors.end())
                worklist.insert(worklist.end(), next->second.begin(), next->second.end());
        }
        for (const FlowBlock& block : function.blocks) {
            const bool isReachable = reachable.count(block.id) != 0;
            if (!isReachable && block.terminator.kind != FlowTerminatorKind::Unreachable)
                errors.push_back({"THIR flow block is disconnected but not marked unreachable",
                                  declaration->location});
            if (isReachable && block.terminator.kind == FlowTerminatorKind::Unreachable)
                errors.push_back({"THIR reachable flow block is marked unreachable",
                                  declaration->location});

        }
    }

    for (const hir::Node& declaration : module.source.nodes) {
        if (declaration.kind == hir::NodeKind::Function &&
            !declaration.body.empty() &&
            !functionDeclarations.count(declaration.id))
            errors.push_back({"THIR function declaration has no executable flow body",
                              declaration.location});
    }
    return errors;
}

pipeline::StageResult Lowering::run() {
    return pipeline::scaffolded("THIR lowering requires AST and semantic model inputs");
}
pipeline::StageResult Verifier::run() {
    return pipeline::scaffolded("THIR verifier requires a typed module and semantic model");
}

} // namespace swanc::thir

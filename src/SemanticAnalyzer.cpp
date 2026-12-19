#include "swanc/semantic/SemanticAnalyzer.hpp"

#include <algorithm>
#include <cctype>
#include <functional>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace swanc::semantic {

namespace {
bool integerTypeName(const std::string& type) {
    return type == "int" || type == "Int" || type == "Integer" ||
           type == "i8" || type == "i16" || type == "i32" || type == "i64" ||
           type == "u8" || type == "u16" || type == "u32" || type == "u64";
}
bool floatingTypeName(const std::string& type) {
    return type == "float" || type == "Float" || type == "Double" ||
           type == "f32" || type == "f64";
}
bool numericType(const std::string& type) {
    return integerTypeName(type) || floatingTypeName(type);
}
std::vector<std::string> tupleTypeElements(const std::string& type) {
    if (type.size() < 2 || type.front() != '(' || type.back() != ')') return {};
    const std::string contents = type.substr(1, type.size() - 2);
    if (contents.empty()) return {};
    std::vector<std::string> elements;
    std::size_t start = 0;
    int parenDepth = 0;
    int genericDepth = 0;
    for (std::size_t i = 0; i < contents.size(); ++i) {
        if (contents[i] == '(') ++parenDepth;
        else if (contents[i] == ')') --parenDepth;
        else if (contents[i] == '<') ++genericDepth;
        else if (contents[i] == '>') --genericDepth;
        else if (contents[i] == ',' && parenDepth == 0 && genericDepth == 0) {
            elements.push_back(contents.substr(start, i - start));
            start = i + 1;
        }
    }
    elements.push_back(contents.substr(start));
    return elements;
}

bool isTupleType(const std::string& type) {
    return type.size() >= 2 && type.front() == '(' && type.back() == ')';
}

std::vector<std::string> genericTypeArguments(
    const std::string& type,
    const std::string& base
) {
    const std::string prefix = base + "<";
    if (type.size() <= prefix.size() ||
        type.compare(0, prefix.size(), prefix) != 0 || type.back() != '>') return {};
    const std::string contents = type.substr(prefix.size(), type.size() - prefix.size() - 1);
    std::vector<std::string> arguments;
    std::size_t start = 0;
    int depth = 0;
    for (std::size_t index = 0; index < contents.size(); ++index) {
        if (contents[index] == '<') ++depth;
        else if (contents[index] == '>') --depth;
        else if (contents[index] == ',' && depth == 0) {
            arguments.push_back(contents.substr(start, index - start));
            start = index + 1;
        }
    }
    arguments.push_back(contents.substr(start));
    for (std::string& argument : arguments) {
        const auto first = argument.find_first_not_of(" \t");
        const auto last = argument.find_last_not_of(" \t");
        if (first == std::string::npos) argument.clear();
        else argument = argument.substr(first, last - first + 1);
    }
    return arguments;
}

bool isFunctionType(const std::string& type) {
    return !genericTypeArguments(type, "Function").empty();
}

bool bindGenericType(
    const std::string& pattern,
    const std::string& actual,
    const std::unordered_set<std::string>& genericNames,
    std::unordered_map<std::string, std::string>& bindings
) {
    if (genericNames.find(pattern) != genericNames.end()) {
        const auto inserted = bindings.emplace(pattern, actual);
        return inserted.second || inserted.first->second == actual;
    }
    if (isTupleType(pattern) || isTupleType(actual)) {
        if (!isTupleType(pattern) || !isTupleType(actual)) return false;
        const auto expectedElements = tupleTypeElements(pattern);
        const auto actualElements = tupleTypeElements(actual);
        if (expectedElements.size() != actualElements.size()) return false;
        for (std::size_t index = 0; index < expectedElements.size(); ++index)
            if (!bindGenericType(expectedElements[index], actualElements[index],
                                 genericNames, bindings)) return false;
        return true;
    }
    const auto expectedFunction = genericTypeArguments(pattern, "Function");
    const auto actualFunction = genericTypeArguments(actual, "Function");
    if (!expectedFunction.empty() || !actualFunction.empty()) {
        if (expectedFunction.size() != actualFunction.size()) return false;
        for (std::size_t index = 0; index < expectedFunction.size(); ++index)
            if (!bindGenericType(expectedFunction[index], actualFunction[index],
                                 genericNames, bindings)) return false;
        return true;
    }
    for (const std::string& container : {"Array", "Task", "Iterator"}) {
        const auto expectedArguments = genericTypeArguments(pattern, container);
        const auto actualArguments = genericTypeArguments(actual, container);
        if (!expectedArguments.empty() || !actualArguments.empty()) {
            if (expectedArguments.size() != 1 || actualArguments.size() != 1) return false;
            return bindGenericType(expectedArguments.front(), actualArguments.front(),
                                   genericNames, bindings);
        }
    }
    return true;
}

std::string substituteGenericType(
    const std::string& type,
    const std::unordered_map<std::string, std::string>& bindings
) {
    std::string result;
    for (std::size_t index = 0; index < type.size();) {
        const unsigned char ch = static_cast<unsigned char>(type[index]);
        if (std::isalpha(ch) || ch == '_') {
            const std::size_t start = index++;
            while (index < type.size()) {
                const unsigned char next = static_cast<unsigned char>(type[index]);
                if (!std::isalnum(next) && next != '_') break;
                ++index;
            }
            const std::string token = type.substr(start, index - start);
            const auto found = bindings.find(token);
            result += found == bindings.end() ? token : found->second;
        } else {
            result += type[index++];
        }
    }
    return result;
}

bool blockAlwaysReturns(
    const std::vector<std::unique_ptr<ast::Stmt>>& statements,
    const std::unordered_set<const ast::Stmt*>& exhaustiveMatches);
bool statementAlwaysReturns(
    const ast::Stmt& statement,
    const std::unordered_set<const ast::Stmt*>& exhaustiveMatches) {
    using K = ast::Stmt::Kind;
    if (statement.kind == K::Return) return true;
    if (statement.kind == K::Expression && statement.expression &&
        statement.expression->kind == ast::Expr::Kind::Unary &&
        (statement.expression->value == "throw" ||
         statement.expression->value == "rethrow")) return true;
    if (statement.kind == K::Block)
        return blockAlwaysReturns(statement.body, exhaustiveMatches);
    if (statement.kind == K::If)
        return !statement.alternative.empty() &&
               blockAlwaysReturns(statement.body, exhaustiveMatches) &&
               blockAlwaysReturns(statement.alternative, exhaustiveMatches);
    if (statement.kind == K::Try) {
        if (statement.alternative.empty() ||
            !blockAlwaysReturns(statement.body, exhaustiveMatches)) return false;
        for (const auto& handler : statement.alternative) {
            if (!handler || !blockAlwaysReturns(handler->body, exhaustiveMatches))
                return false;
        }
        return true;
    }
    if (statement.kind == K::Match &&
        exhaustiveMatches.find(&statement) != exhaustiveMatches.end()) {
        if (statement.body.empty()) return false;
        for (const auto& arm : statement.body) {
            if (!arm || !blockAlwaysReturns(arm->body, exhaustiveMatches)) return false;
        }
        return true;
    }
    return false;
}
bool blockAlwaysReturns(
    const std::vector<std::unique_ptr<ast::Stmt>>& statements,
    const std::unordered_set<const ast::Stmt*>& exhaustiveMatches) {
    for (const auto& statement : statements) {
        if (statement && statementAlwaysReturns(*statement, exhaustiveMatches)) return true;
    }
    return false;
}
} // namespace
struct SemanticAnalyzer::Symbol {
    enum class Kind { Variable, Function, Type, Module, Parameter, LoopVariable, Field, Variant };
    Kind kind{Kind::Variable};
    std::string name;
    std::size_t arity{0};
    std::size_t minArity{0};
    std::string declaredType;
    bool mutableBinding{false};
    bool compileTimeConstant{false};
    bool isAsync{false};
    bool isThread{false};
    bool isOperator{false};
    std::string operatorSymbol;
    std::vector<std::string> parameterTypes;
    std::vector<std::string> genericParameters;
    std::string returnType;
    SymbolId id{0};
    SourceLocation location{};
    ast::Stmt::Visibility visibility{ast::Stmt::Visibility::Default};
    std::size_t ownerScope{0};
};

struct SemanticAnalyzer::Scope {
    std::unordered_map<std::string, Symbol> symbols;
    std::size_t parent{static_cast<std::size_t>(-1)};
};

bool AnalysisResult::ok() const noexcept {
    return std::none_of(diagnostics.begin(), diagnostics.end(),
                        [](const Diagnostic& d) { return d.severity == Severity::Error; });
}

SemanticAnalyzer::SemanticAnalyzer(AnalysisOptions options)
    : options_(std::move(options)) {}

SemanticAnalyzer::~SemanticAnalyzer() = default;

void SemanticAnalyzer::report(const std::string& message, SourceLocation location) {
    diagnostics_.push_back({Severity::Error, message, location});
}

void SemanticAnalyzer::validateTypeName(const std::string& name, SourceLocation location) {
    if (name.empty()) return;
    if (isTupleType(name)) {
        for (const std::string& element : tupleTypeElements(name))
            validateTypeName(element, location);
        return;
    }
    const auto functionArguments = genericTypeArguments(name, "Function");
    if (!functionArguments.empty()) {
        for (const std::string& argument : functionArguments)
            validateTypeName(argument, location);
        return;
    }
    for (const std::string& container : {"Array", "Task", "Iterator"}) {
        const auto arguments = genericTypeArguments(name, container);
        if (!arguments.empty()) {
            if (arguments.size() != 1)
                report(container + " types require exactly one type argument", location);
            for (const std::string& argument : arguments)
                validateTypeName(argument, location);
            return;
        }
    }
    const auto* symbol = lookup(name);
    const bool builtin = std::find(options_.builtinTypes.begin(), options_.builtinTypes.end(), name)
                         != options_.builtinTypes.end();
    if (name == "optional") return;
    if (!builtin && (!symbol || symbol->kind != Symbol::Kind::Type))
        report("Unknown type '" + name + "'", location);
}

void SemanticAnalyzer::enterScope() {
    Scope scope;
    scope.parent = currentScope_;
    scopes_.push_back(std::move(scope));
    currentScope_ = scopes_.size() - 1;
}

void SemanticAnalyzer::leaveScope() {
    if (currentScope_ < scopes_.size() && scopes_[currentScope_].parent != static_cast<std::size_t>(-1))
        currentScope_ = scopes_[currentScope_].parent;
}

bool SemanticAnalyzer::declare(const std::string& name, const std::string& kind,
                               SourceLocation location) {
    if (name.empty()) return false;
    auto& symbols = scopes_[currentScope_].symbols;
    auto found = symbols.find(name);
    if (found != symbols.end()) {
        std::ostringstream message;
        message << "Duplicate declaration of '" << name << "' (previously declared here)";
        report(message.str(), location);
        return false;
    }
    Symbol symbol;
    symbol.name = name;
    symbol.location = location;
    if (kind == "function") symbol.kind = Symbol::Kind::Function;
    else if (kind == "type") symbol.kind = Symbol::Kind::Type;
    else if (kind == "module") symbol.kind = Symbol::Kind::Module;
    else if (kind == "parameter") symbol.kind = Symbol::Kind::Parameter;
    else if (kind == "loop variable") symbol.kind = Symbol::Kind::LoopVariable;
    else if (kind == "field") symbol.kind = Symbol::Kind::Field;
    else if (kind == "variant") symbol.kind = Symbol::Kind::Variant;
    symbol.id = static_cast<SymbolId>(model_.symbols.size());
    SymbolInfo publicSymbol;
    publicSymbol.id = symbol.id;
    publicSymbol.name = symbol.name;
    publicSymbol.declaredType = symbol.declaredType;
    publicSymbol.declaration = location;
    if (kind == "function") publicSymbol.kind = SymbolKind::Function;
    else if (kind == "type") publicSymbol.kind = SymbolKind::Type;
    else if (kind == "module") publicSymbol.kind = SymbolKind::Module;
    else if (kind == "parameter") publicSymbol.kind = SymbolKind::Parameter;
    else if (kind == "loop variable") publicSymbol.kind = SymbolKind::LoopVariable;
    else if (kind == "field") publicSymbol.kind = SymbolKind::Field;
    else if (kind == "variant") publicSymbol.kind = SymbolKind::Variant;
    else publicSymbol.kind = SymbolKind::Variable;
    model_.symbols.push_back(std::move(publicSymbol));
    symbols.emplace(name, std::move(symbol));
    ++symbolsDeclared_;
    return true;
}

bool SemanticAnalyzer::canAccess(const Symbol& symbol) const {
    if (symbol.visibility == ast::Stmt::Visibility::Public ||
        symbol.visibility == ast::Stmt::Visibility::Internal ||
        symbol.visibility == ast::Stmt::Visibility::Default) return true;
    if (symbol.visibility == ast::Stmt::Visibility::Protected ||
        symbol.visibility == ast::Stmt::Visibility::Private) {
        auto scope = currentScope_;
        while (scope != static_cast<std::size_t>(-1)) {
            if (scope == symbol.ownerScope) return true;
            scope = scopes_[scope].parent;
        }
    }
    return false;
}

const SemanticAnalyzer::Symbol* SemanticAnalyzer::lookup(const std::string& name) const {
    auto scope = currentScope_;
    while (scope != static_cast<std::size_t>(-1)) {
        const auto found = scopes_[scope].symbols.find(name);
        if (found != scopes_[scope].symbols.end()) return &found->second;
        scope = scopes_[scope].parent;
    }
    return nullptr;
}

void SemanticAnalyzer::predeclare(const ast::Stmt& statement) {
    using K = ast::Stmt::Kind;
    if (statement.kind == K::Trait || statement.kind == K::Impl)
        hasTraitDeclarations_ = true;
    std::string declarationName = statement.name;
    if (statement.kind == K::Function && statement.isOperator)
        declarationName += "#" + std::to_string(model_.symbols.size());
    switch (statement.kind) {
    case K::Function:
        if (declare(declarationName, "function", statement.location)) {
            auto& symbol = scopes_[currentScope_].symbols.at(declarationName);
            if (statement.isOperator) {
                symbol.name = statement.name;
                model_.symbols[symbol.id].name = statement.name;
            }
            symbol.arity = statement.parameters.size();
            symbol.minArity = statement.parameters.size();
            for (std::size_t index = 0; index < statement.parameters.size(); ++index) {
                if (index < statement.parameterDefaults.size() &&
                    statement.parameterDefaults[index]) {
                    symbol.minArity = index;
                    break;
                }
            }
            for (const auto& parameter : statement.parameters) {
                const auto separator = parameter.find(':');
                symbol.parameterTypes.push_back(separator == std::string::npos ? std::string{} : parameter.substr(separator + 1));
                model_.symbols[symbol.id].parameterTypes = symbol.parameterTypes;
            }
            symbol.returnType = statement.annotation;
            for (const auto& parameter : statement.genericParameters) {
                symbol.genericParameters.push_back(parameter.name);
                model_.symbols[symbol.id].genericParameterDetails.push_back(
                    {parameter.name, parameter.constraints});
            }
            model_.symbols[symbol.id].genericParameters = symbol.genericParameters;
            symbol.isAsync = statement.isAsync;
            symbol.isThread = statement.isThread;
            symbol.isOperator = statement.isOperator;
            symbol.operatorSymbol = statement.operatorSymbol;
            if (statement.isOperator)
                model_.operatorOverloads[statement.operatorSymbol].push_back(symbol.id);
            model_.symbols[symbol.id].arity = symbol.arity;
            model_.symbols[symbol.id].minArity = symbol.minArity;
            model_.symbols[symbol.id].isExtern = statement.isExtern;
            model_.symbols[symbol.id].isAsync = statement.isAsync;
            model_.symbols[symbol.id].isThread = statement.isThread;
            model_.symbols[symbol.id].returnType = statement.annotation;
            model_.declarations[&statement] = symbol.id;
        }
        break;
    case K::Impl:
        for (const auto& member : statement.body)
            if (member) predeclare(*member);
        break;
    case K::Trait:
        // Trait members are contracts, not standalone function declarations.
        break;
    case K::Struct:
    case K::Enum:
        if (declare(statement.name, "type", statement.location)) {
            const auto id = scopes_[currentScope_].symbols.at(statement.name).id;
            model_.declarations[&statement] = id;
            model_.typeSymbols[statement.name] = id;

            const auto parentScope = currentScope_;
            enterScope();
            for (const auto& member : statement.body) {
                if (!member) continue;
                predeclare(*member);
                if (member->kind == K::Variant) {
                    const auto variantDeclaration = model_.declarations.find(member.get());
                    if (variantDeclaration != model_.declarations.end()) {
                        SymbolInfo& variant = model_.symbols[variantDeclaration->second];
                        variant.declaredType = statement.name;
                        variant.arity = member->parameters.size();
                        for (const std::string& payload : member->parameters) {
                            const std::size_t separator = payload.find(':');
                            variant.parameterTypes.push_back(
                                separator == std::string::npos
                                    ? std::string{}
                                    : payload.substr(separator + 1)
                            );
                        }
                    }
                }
            }

            AggregateInfo info;
            info.symbol = id;
            info.isEnum = statement.kind == K::Enum;
            for (const auto& member : statement.body) {
                if (member && member->kind == K::Variant &&
                    !member->parameters.empty()) {
                    info.hasPayload = true;
                }
            }
            for (const auto& member : statement.body) {
                if (!member) continue;
                const auto declaration = model_.declarations.find(member.get());
                if (declaration != model_.declarations.end()) {
                    info.members.emplace(member->name, declaration->second);
                    info.membersInDeclarationOrder.push_back(declaration->second);
                }
            }
            model_.aggregates[id] = std::move(info);
            aggregateScopeIndices_[&statement] = currentScope_;
            currentScope_ = parentScope;
        }
        break;
    case K::Namespace:
        if (declare(statement.name, "module", statement.location)) {
            const auto id = scopes_[currentScope_].symbols.at(statement.name).id;
            model_.declarations[&statement] = id;
            const auto parentScope = currentScope_;
            enterScope();
            namespaceScopeIndices_[id] = currentScope_;
            for (const auto& member : statement.body)
                if (member) predeclare(*member);
            currentScope_ = parentScope;
        }
        break;
    case K::Type:
        if (declare(statement.name, "type", statement.location)) {
            auto& typeSymbol = scopes_[currentScope_].symbols.at(statement.name);
            const auto id = typeSymbol.id;
            if (!statement.annotation.empty()) {
                typeSymbol.declaredType = statement.annotation;
                model_.symbols[id].declaredType = statement.annotation;
            } else if (statement.expression &&
                       statement.expression->kind == ast::Expr::Kind::Identifier) {
                typeSymbol.declaredType = statement.expression->value;
                model_.symbols[id].declaredType = typeSymbol.declaredType;
            }
            model_.declarations[&statement] = id;
            model_.typeSymbols[statement.name] = id;
        }
        break;
    case K::Import: {
        const std::string localName =
            statement.annotation.empty() ? statement.name : statement.annotation;
        if (declare(localName, "module", statement.location))
            model_.declarations[&statement] = scopes_[currentScope_].symbols.at(localName).id;
        break;
    }
    case K::Field:
        if (declare(statement.name, "field", statement.location)) {
            auto& symbol = scopes_[currentScope_].symbols.at(statement.name);
            symbol.declaredType = statement.annotation;
            symbol.mutableBinding = true;
            model_.symbols[symbol.id].declaredType = statement.annotation;
            model_.symbols[symbol.id].isMutable = true;
            model_.symbols[symbol.id].isConstant = symbol.compileTimeConstant;
            model_.declarations[&statement] = symbol.id;
        }
        break;
    case K::Variant:
        if (declare(statement.name, "variant", statement.location))
            model_.declarations[&statement] = scopes_[currentScope_].symbols.at(statement.name).id;
        break;
    case K::Export:
        // Exports are resolved after all declarations in the current scope
        // have been predeclared, so forward exports are deterministic.
        break;
    default:
        break;
    }
    const auto declaration = model_.declarations.find(&statement);
    if (declaration != model_.declarations.end()) {
        auto& symbols = scopes_[currentScope_].symbols;
        const auto found = symbols.find(declarationName);
        if (found != symbols.end() && found->second.id == declaration->second) {
            found->second.visibility = statement.visibility;
            found->second.ownerScope = currentScope_;
            auto& info = model_.symbols[declaration->second];
            switch (statement.visibility) {
            case ast::Stmt::Visibility::Public: info.visibility = SemanticVisibility::Public; break;
            case ast::Stmt::Visibility::Internal: info.visibility = SemanticVisibility::Internal; break;
            case ast::Stmt::Visibility::Protected: info.visibility = SemanticVisibility::Protected; break;
            case ast::Stmt::Visibility::Private: info.visibility = SemanticVisibility::Private; break;
            default: info.visibility = SemanticVisibility::Default; break;
            }
        }
    }
}

void SemanticAnalyzer::analyzeExpression(const ast::Expr& expression) {
    using K = ast::Expr::Kind;
    // The AST records optional member/index syntax, but the current type model
    // has no Optional<T> payload representation. Reject it rather than silently
    // treating a potentially absent value as an ordinary member/index result.
    if (expression.isOptionalAccess) {
        report("Optional member and index access are not supported until optional payload types are defined",
               expression.location);
    }
    switch (expression.kind) {
    case K::Identifier: {
        const auto* symbol = lookup(expression.value);
        if (symbol) {
            if (!canAccess(*symbol))
                report("Access to '" + symbol->name + "' is not permitted by its visibility", expression.location);
            model_.resolvedReferences[&expression] = symbol->id;
        } else if (expression.value == "self" && !currentAggregateType_.empty()) {
            const auto* aggregate = lookup(currentAggregateType_);
            if (aggregate && aggregate->kind == Symbol::Kind::Type)
                model_.resolvedReferences[&expression] = aggregate->id;
        } else if (expression.value != "self" &&
                   std::find(options_.builtins.begin(), options_.builtins.end(), expression.value) == options_.builtins.end() &&
                   std::find(options_.builtinTypes.begin(), options_.builtinTypes.end(), expression.value) == options_.builtinTypes.end()) {
            report("Use of undeclared identifier '" + expression.value + "'", expression.location);
        }
        break;
    }
    case K::Call:
        for (const auto& argument : expression.arguments) {
            if (argument) analyzeExpression(*argument);
        }
        analyzeCall(expression);
        break;
    case K::Lambda:
        analyzeLambda(expression);
        break;
    case K::Array:
    case K::Tuple:
        for (const auto& element : expression.arguments) {
            if (element) analyzeExpression(*element);
        }
        break;
    case K::Assignment:
        if (!expression.left ||
            (expression.left->kind != K::Identifier &&
             expression.left->kind != K::Member &&
             expression.left->kind != K::Index)) {
            report("Invalid assignment target", expression.location);
        } else {
            if (expression.left->kind == K::Identifier) {
                const auto* target = lookup(expression.left->value);
                if (target) {
                    const bool binding = target->kind == Symbol::Kind::Variable ||
                                         target->kind == Symbol::Kind::Parameter ||
                                         target->kind == Symbol::Kind::LoopVariable;
                    if (binding && !target->mutableBinding)
                        report("Cannot assign to immutable binding '" + target->name + "'",
                               expression.location);
                    else if (!binding && target->kind != Symbol::Kind::Field)
                        report("Expression '" + target->name + "' is not an assignable binding",
                               expression.location);
                }
            }
            analyzeExpression(*expression.left);
            if (expression.left->kind == K::Member) {
                const auto* member = model_.resolve(*expression.left);
                if (!member || member->kind != SymbolKind::Field)
                    report("Only stored fields can be assigned through member access",
                           expression.left->location);
            } else if (expression.left->kind == K::Index) {
                const auto baseType = expression.left->left
                    ? inferExpressionType(*expression.left->left) : std::string{};
                if (canonicalType(baseType) == "string")
                    report("String indices are read-only", expression.left->location);
            }
        }
        if (expression.right) analyzeExpression(*expression.right);
        break;
    case K::Unary:
        if (expression.right) analyzeExpression(*expression.right);
        break;
    case K::Binary:
    case K::Member: {
        const Symbol* owner = nullptr;
        if (expression.left && expression.left->kind == K::Identifier)
            owner = lookup(expression.left->value);
        if (owner && owner->kind == Symbol::Kind::Module) {
            const auto scope = namespaceScopeIndices_.find(owner->id);
            if (scope == namespaceScopeIndices_.end()) {
                report("Module '" + owner->name + "' has no semantic namespace scope", expression.location);
                break;
            }
            const auto member = scopes_[scope->second].symbols.find(expression.value);
            if (member == scopes_[scope->second].symbols.end()) {
                report("Namespace '" + owner->name + "' has no member '" + expression.value + "'", expression.location);
                break;
            }
            if (!canAccess(member->second))
                report("Access to '" + member->second.name + "' is not permitted by its visibility", expression.location);
            model_.resolvedReferences[&expression] = member->second.id;
            if (!member->second.declaredType.empty())
                model_.expressionTypes[&expression] = member->second.declaredType;
        } else {
            if (expression.left) analyzeExpression(*expression.left);
            if (expression.right) analyzeExpression(*expression.right);
        }
        break;
    }
    case K::Index:
        if (expression.left) analyzeExpression(*expression.left);
        if (expression.right) analyzeExpression(*expression.right);
        break;
    case K::Group:
        if (expression.left) analyzeExpression(*expression.left);
        break;
    case K::Integer:
    case K::Float:
    case K::String:
    case K::Boolean:
    case K::Null:
        break;
    }
    inferExpressionType(expression);
}

std::string SemanticAnalyzer::canonicalType(const std::string& type) const {
    // Type canonicalization is called repeatedly while checking expressions.
    // Follow aliases by reference and use the finite symbol count as a cycle
    // bound instead of allocating and hashing a fresh visited set per call.
    const auto nextAlias = [this](const std::string* name) -> const std::string* {
        const auto* symbol = lookup(*name);
        if (!symbol || symbol->kind != Symbol::Kind::Type ||
            symbol->declaredType.empty()) return nullptr;
        return &symbol->declaredType;
    };

    const std::string* current = &type;
    for (std::size_t depth = 0; depth <= model_.symbols.size(); ++depth) {
        const std::string& value = *current;
        if (value.empty()) return value;
        if (value == "Int" || value == "Integer" || value == "i64") return "int";
        if (value == "Float" || value == "Double" || value == "f64") return "float";
        if (integerTypeName(value) || floatingTypeName(value)) return value;
        if (value == "String" || value == "Str" || value == "str") return "string";
        if (value == "Bool" || value == "Boolean") return "bool";
        if (value == "Void") return "void";
        if (value == "int" || value == "float" || value == "string" ||
            value == "bool" || value == "void" || value == "null" ||
            value == "optional" || value == "never") return value;
        if (isTupleType(value)) {
            const auto elements = tupleTypeElements(value);
            std::string tuple = "(";
            for (std::size_t i = 0; i < elements.size(); ++i) {
                if (i) tuple += ",";
                tuple += canonicalType(elements[i]);
            }
            return tuple + ")";
        }
        for (const std::string& container : {"Array", "Task", "Iterator"}) {
            const auto arguments = genericTypeArguments(value, container);
            if (!arguments.empty()) {
                std::string normalized = container + "<";
                for (std::size_t index = 0; index < arguments.size(); ++index) {
                    if (index) normalized += ",";
                    normalized += canonicalType(arguments[index]);
                }
                return normalized + ">";
            }
        }
        const auto functionArguments = genericTypeArguments(value, "Function");
        if (!functionArguments.empty()) {
            std::string result = "Function<";
            for (std::size_t index = 0; index < functionArguments.size(); ++index) {
                if (index) result += ",";
                result += canonicalType(functionArguments[index]);
            }
            return result + ">";
        }

        const std::string* next = nextAlias(current);
        if (!next) return value;
        if (depth == model_.symbols.size()) {
            // Only the exceptional cyclic-alias path pays for cycle-entry
            // discovery. Compare names rather than string addresses because
            // the first spelling may be owned by the caller.
            const std::string* slow = &type;
            const std::string* fast = &type;
            do {
                slow = nextAlias(slow);
                fast = nextAlias(fast);
                fast = fast ? nextAlias(fast) : nullptr;
            } while (slow && fast && *slow != *fast);

            if (slow && fast) {
                slow = &type;
                while (*slow != *fast) {
                    slow = nextAlias(slow);
                    fast = nextAlias(fast);
                }
                return *slow;
            }
            return value;
        }
        current = next;
    }

    return *current;
}

bool SemanticAnalyzer::typesCompatible(const std::string& expected, const std::string& actual) const {
    if (expected.empty() || actual.empty() || actual == "never") return true;
    const auto isCanonicalScalar = [](const std::string& value) {
        return integerTypeName(value) || floatingTypeName(value) ||
               value == "string" || value == "bool" || value == "void";
    };
    if (isCanonicalScalar(expected) && isCanonicalScalar(actual)) {
        const std::string lhs = canonicalType(expected);
        const std::string rhs = canonicalType(actual);
        return lhs == rhs || (lhs == "float" && rhs == "int");
    }
    const auto isArray = [](const std::string& value) {
        return value.size() > 7 && value.compare(0, 6, "Array<") == 0 &&
               value.back() == '>';
    };
    if (isTupleType(expected) || isTupleType(actual)) {
        if (!isTupleType(expected) || !isTupleType(actual)) return false;
        const auto lhs = tupleTypeElements(expected);
        const auto rhs = tupleTypeElements(actual);
        if (lhs.size() != rhs.size()) return false;
        for (std::size_t i = 0; i < lhs.size(); ++i)
            if (!typesCompatible(lhs[i], rhs[i])) return false;
        return true;
    }
    const auto expectedFunction = genericTypeArguments(expected, "Function");
    const auto actualFunction = genericTypeArguments(actual, "Function");
    if (!expectedFunction.empty() || !actualFunction.empty()) {
        if (expectedFunction.empty() ||
            expectedFunction.size() != actualFunction.size()) return false;
        for (std::size_t index = 0; index < expectedFunction.size(); ++index) {
            if (!typesCompatible(expectedFunction[index], actualFunction[index]))
                return false;
        }
        return true;
    }
    if (isArray(expected) || isArray(actual)) {
        if (!isArray(expected) || !isArray(actual)) return false;
        return typesCompatible(
            expected.substr(6, expected.size() - 7),
            actual.substr(6, actual.size() - 7)
        );
    }
    for (const std::string& container : {"Task", "Iterator"}) {
        const auto expectedArguments = genericTypeArguments(expected, container);
        const auto actualArguments = genericTypeArguments(actual, container);
        if (!expectedArguments.empty() || !actualArguments.empty()) {
            return expectedArguments.size() == 1 && actualArguments.size() == 1 &&
                   typesCompatible(expectedArguments.front(), actualArguments.front());
        }
    }
    // The current AST has no optional payload type. Until it does, optional
    // values can only be initialized or assigned with null, never arbitrary T.
    if (expected == "optional") return actual == "null" || actual == "optional";
    if (actual == "optional") return expected == "optional";
    const auto lhs = canonicalType(expected);
    const auto rhs = canonicalType(actual);
    return lhs == rhs || (lhs == "float" && rhs == "int");
}

std::string SemanticAnalyzer::inferExpressionType(const ast::Expr& expression) {
    using K = ast::Expr::Kind;
    const auto cached = model_.expressionTypes.find(&expression);
    if (cached != model_.expressionTypes.end()) return cached->second;

    const auto numeric = [this](const std::string& type) {
        const auto canonical = canonicalType(type);
        return numericType(canonical);
    };
    const auto integer = [this](const std::string& type) {
        return integerTypeName(canonicalType(type));
    };
    const auto compatible = [this](const std::string& lhs, const std::string& rhs) {
        return typesCompatible(lhs, rhs) || typesCompatible(rhs, lhs) ||
               lhs == "null" || rhs == "null";
    };

    std::string result;
    switch (expression.kind) {
    case K::Integer:
        result = "int";
        break;
    case K::Float:
        result = "float";
        break;
    case K::String:
        result = "string";
        break;
    case K::Boolean:
        result = "bool";
        break;
    case K::Null:
        result = "null";
        break;
    case K::Tuple: {
        std::string tuple = "(";
        for (std::size_t i = 0; i < expression.arguments.size(); ++i) {
            if (i) tuple += ",";
            const auto& element = expression.arguments[i];
            tuple += element ? canonicalType(inferExpressionType(*element)) : "unknown";
        }
        result = tuple + ")";
        break;
    }
    case K::Array: {
        std::string elementType;
        for (const auto& element : expression.arguments) {
            if (!element) continue;
            const std::string current = inferExpressionType(*element);
            if (current.empty()) continue;
            if (elementType.empty()) {
                elementType = current;
            } else if (!typesCompatible(elementType, current)) {
                report("Array literal elements must have a consistent element type",
                       element->location);
            } else if (canonicalType(current) == "float") {
                elementType = "float";
            }
        }
        if (elementType.empty()) {
            report("An empty array literal requires an explicit array type",
                   expression.location);
        } else {
            result = "Array<" + canonicalType(elementType) + ">";
        }
        break;
    }
    case K::Identifier: {
        if (expression.value == "self" && !currentAggregateType_.empty()) {
            result = currentAggregateType_;
            break;
        }
        const auto* symbol = lookup(expression.value);
        if (symbol) {
            if (symbol->kind == Symbol::Kind::Type) {
                result = symbol->name;
            } else if (symbol->kind == Symbol::Kind::Function) {
                std::string returnType = symbol->isAsync
                    ? "Task<" + (symbol->returnType.empty() ? std::string("void") :
                                  symbol->returnType) + ">"
                    : (symbol->returnType.empty() ? std::string("void") :
                       symbol->returnType);
                result = "Function<" + returnType;
                for (const std::string& parameterType : symbol->parameterTypes)
                    result += "," + parameterType;
                result += ">";
            } else {
                result = symbol->declaredType;
            }
        }
        break;
    }
    case K::Group:
        if (expression.left) result = inferExpressionType(*expression.left);
        break;
    case K::Lambda:
        result.clear();
        break;
    case K::Unary: {
        const auto operand = expression.right
            ? inferExpressionType(*expression.right) : std::string{};
        const auto overloads = model_.operatorOverloads.find(expression.value);
        if (overloads != model_.operatorOverloads.end() &&
            (expression.value == "+" || expression.value == "-" ||
             expression.value == "~")) {
            int bestScore = -1;
            std::vector<SymbolId> bestMatches;
            for (SymbolId id : overloads->second) {
                const SymbolInfo* candidate = model_.find(id);
                if (!candidate || candidate->arity != 1 ||
                    candidate->parameterTypes.size() != 1 ||
                    candidate->returnType.empty() || operand.empty() ||
                    !typesCompatible(candidate->parameterTypes.front(), operand)) continue;
                const int score = canonicalType(candidate->parameterTypes.front()) ==
                    canonicalType(operand) ? 2 : 1;
                if (score > bestScore) {
                    bestScore = score;
                    bestMatches.clear();
                }
                if (score == bestScore) bestMatches.push_back(id);
            }
            if (bestMatches.size() == 1) {
                model_.operatorResolutions[&expression] = bestMatches.front();
                const SymbolInfo* candidate = model_.find(bestMatches.front());
                result = candidate ? candidate->returnType : std::string{};
                break;
            }
            if (bestMatches.size() > 1) {
                report("Ambiguous overload for unary operator '" + expression.value + "'",
                       expression.location);
                break;
            }
            const std::string canonicalOperand = canonicalType(operand);
            if (canonicalOperand != "int" && canonicalOperand != "float") {
                report("No unary operator '" + expression.value +
                       "' overload matches operand type " + operand,
                       expression.location);
                break;
            }
        }
        if (expression.value == "await") {
            if (asyncDepth_ == 0)
                report("'await' is only valid inside an async function", expression.location);
            if (operand.size() > 6 && operand.compare(0, 5, "Task<") == 0 &&
                operand.back() == '>') {
                result = operand.substr(5, operand.size() - 6);
            } else if (!operand.empty()) {
                report("'await' requires an asynchronous operation, got " + operand,
                       expression.location);
            }
        } else if (expression.value == "!" || expression.value == "not") {
            if (!operand.empty() && canonicalType(operand) != "bool")
                report("Logical negation requires bool, got " + operand, expression.location);
            result = "bool";
        } else if (expression.value == "~") {
            if (!operand.empty() && !integer(operand))
                report("Bitwise negation requires int, got " + operand, expression.location);
            result = "int";
        } else if (expression.value == "-") {
            if (!operand.empty() && !numeric(operand))
                report("Numeric negation requires a number, got " + operand, expression.location);
            result = operand;
        } else if (expression.value == "try") {
            if (tryDepth_ == 0)
                report("'try' expressions must appear inside a try/catch statement",
                       expression.location);
            result = operand;
        } else if (expression.value == "throw") {
            if (!expression.right) {
                report("'throw' requires an error value of type Error", expression.location);
            } else if (!operand.empty() && canonicalType(operand) != "Error") {
                report("'throw' requires a value of type Error, got " + operand,
                       expression.right->location);
            }
            result = "never";
        } else if (expression.value == "rethrow") {
            if (catchDepth_ == 0)
                report("'rethrow' is only valid inside a catch handler",
                       expression.location);
            if (expression.right)
                report("'rethrow' does not accept an explicit value; use 'throw' instead",
                       expression.location);
            result = "never";
        } else if (expression.value == "new" || expression.value == "alloc" ||
                   expression.value == "cast") {
            report("Operator '" + expression.value +
                   "' does not yet have a defined semantic type in Swan", expression.location);
        } else {
            result = operand;
        }
        break;
    }
    case K::Assignment: {
        const auto lhs = expression.left
            ? inferExpressionType(*expression.left) : std::string{};
        const auto rhs = expression.right
            ? inferExpressionType(*expression.right) : std::string{};
        if (!lhs.empty() && !rhs.empty() && !typesCompatible(lhs, rhs))
            report("Cannot assign " + rhs + " to " + lhs, expression.location);
        if (expression.value != "=" && !lhs.empty() && !rhs.empty()) {
            const auto op = expression.value.substr(0, expression.value.size() - 1);
            const bool bitwise = op == "&" || op == "|" || op == "^" ||
                                 op == "<<" || op == ">>" || op == ">>>";
            if (op == "??") {
                report("Null-coalescing assignment is not yet supported by the type system",
                       expression.location);
            } else if (bitwise && (!integer(lhs) || !integer(rhs))) {
                report("Compound bitwise assignment requires int operands", expression.location);
            } else if (op == "+" && canonicalType(lhs) == "string" &&
                       canonicalType(rhs) == "string") {
                // String concatenation assignment.
            } else if (!numeric(lhs) || !numeric(rhs)) {
                report("Compound arithmetic assignment requires numeric operands",
                       expression.location);
            } else if (op == "/" && canonicalType(lhs) == "int") {
                report("'/=' produces float and cannot be assigned to an int binding",
                       expression.location);
            }
        }
        result = lhs;
        break;
    }
    case K::Binary: {
        const auto lhs = expression.left
            ? inferExpressionType(*expression.left) : std::string{};
        const auto rhs = expression.right
            ? inferExpressionType(*expression.right) : std::string{};
        const auto& op = expression.value;

        const auto overloads = model_.operatorOverloads.find(op);
        if (overloads != model_.operatorOverloads.end()) {
            int bestScore = -1;
            std::vector<SymbolId> bestMatches;
            for (SymbolId id : overloads->second) {
                const SymbolInfo* candidate = model_.find(id);
                if (!candidate || candidate->arity != 2 ||
                    candidate->parameterTypes.size() != 2 ||
                    candidate->returnType.empty() || lhs.empty() || rhs.empty()) continue;
                if (!typesCompatible(candidate->parameterTypes[0], lhs) ||
                    !typesCompatible(candidate->parameterTypes[1], rhs)) continue;
                const int score =
                    (canonicalType(candidate->parameterTypes[0]) == canonicalType(lhs) ? 2 : 1) +
                    (canonicalType(candidate->parameterTypes[1]) == canonicalType(rhs) ? 2 : 1);
                if (score > bestScore) {
                    bestScore = score;
                    bestMatches.clear();
                }
                if (score == bestScore) bestMatches.push_back(id);
            }
            if (bestMatches.size() == 1) {
                model_.operatorResolutions[&expression] = bestMatches.front();
                const SymbolInfo* candidate = model_.find(bestMatches.front());
                result = candidate ? candidate->returnType : std::string{};
                break;
            }
            const bool primitiveOperands = numeric(lhs) || numeric(rhs) ||
                canonicalType(lhs) == "string" || canonicalType(rhs) == "string" ||
                canonicalType(lhs) == "bool" || canonicalType(rhs) == "bool";
            if (bestMatches.size() > 1) {
                report("Ambiguous overload for operator '" + op + "'", expression.location);
                break;
            }
            if (!primitiveOperands) {
                report("No operator '" + op + "' overload matches operand types " +
                       lhs + " and " + rhs, expression.location);
                break;
            }
        }

        if (op == "&&" || op == "||" || op == "and" || op == "or" || op == "^^") {
            if ((!lhs.empty() && canonicalType(lhs) != "bool") ||
                (!rhs.empty() && canonicalType(rhs) != "bool"))
                report("Logical operators require bool operands", expression.location);
            result = "bool";
        } else if (op == "==" || op == "!=") {
            if (!lhs.empty() && !rhs.empty() && !compatible(lhs, rhs))
                report("Cannot compare " + lhs + " with " + rhs, expression.location);
            result = "bool";
        } else if (op == "<" || op == "<=" || op == ">" || op == ">=") {
            const bool bothNumeric = numeric(lhs) && numeric(rhs);
            const bool bothString = canonicalType(lhs) == "string" &&
                                    canonicalType(rhs) == "string";
            if (!lhs.empty() && !rhs.empty() && !bothNumeric && !bothString)
                report("Relational comparison requires two numbers or two strings",
                       expression.location);
            result = "bool";
        } else if (op == "is") {
            if (expression.right && expression.right->kind == K::Identifier)
                validateTypeName(expression.right->value, expression.right->location);
            else
                report("The right side of 'is' must be a type name", expression.location);
            result = "bool";
        } else if (op == "as") {
            if (expression.right && expression.right->kind == K::Identifier) {
                validateTypeName(expression.right->value, expression.right->location);
                const auto target = expression.right->value;
                if (!lhs.empty() && !typesCompatible(target, lhs) &&
                    !(numeric(lhs) && numeric(target)))
                    report("Cannot cast " + lhs + " to " + target, expression.location);
                result = target;
            } else {
                report("The right side of 'as' must be a type name", expression.location);
            }
        } else if (op == "<=>") {
            if (!lhs.empty() && !rhs.empty() &&
                !((numeric(lhs) && numeric(rhs)) ||
                  (canonicalType(lhs) == "string" && canonicalType(rhs) == "string")))
                report("Three-way comparison requires two numbers or two strings",
                       expression.location);
            result = "int";
        } else if (op == "+" && canonicalType(lhs) == "string" &&
                   canonicalType(rhs) == "string") {
            result = "string";
        } else {
            const bool bitwise = op == "&" || op == "|" || op == "^" ||
                                 op == "<<" || op == ">>" || op == ">>>";
            const bool compatibleOperands = lhs.empty() || rhs.empty() ||
                typesCompatible(lhs, rhs) || typesCompatible(rhs, lhs);
            if (!compatibleOperands)
                report("Arithmetic operands have incompatible numeric widths or signedness",
                       expression.location);
            if (bitwise) {
                if ((!lhs.empty() && !integer(lhs)) ||
                    (!rhs.empty() && !integer(rhs)))
                    report("Bitwise operators require int operands", expression.location);
                result = !lhs.empty() ? canonicalType(lhs) : "int";
            } else if (op == "%" || op == "//") {
                if ((!lhs.empty() && !integer(lhs)) ||
                    (!rhs.empty() && !integer(rhs)))
                    report("Remainder and integer division require int operands",
                           expression.location);
                result = !lhs.empty() ? canonicalType(lhs) : "int";
            } else {
                if ((!lhs.empty() && !numeric(lhs)) ||
                    (!rhs.empty() && !numeric(rhs))) {
                    report("Arithmetic operator '" + op +
                           "' requires numeric operands", expression.location);
                }
                const std::string leftType = canonicalType(lhs);
                const std::string rightType = canonicalType(rhs);
                if (lhs.empty()) result = rhs;
                else if (rhs.empty()) result = lhs;
                else if (floatingTypeName(leftType) && floatingTypeName(rightType) &&
                         leftType == rightType)
                    result = leftType;
                else if (floatingTypeName(leftType))
                    result = leftType;
                else if (floatingTypeName(rightType))
                    result = rightType;
                else if (op == "/")
                    result = "float";
                else if (leftType == rightType)
                    result = leftType;
                else
                    result = "int";
            }
        }
        break;
    }
    case K::Member: {
        const auto baseType = expression.left
            ? inferExpressionType(*expression.left) : std::string{};
        const std::string canonicalMemberBase = canonicalType(baseType);
        if (canonicalMemberBase.size() > 7 &&
            canonicalMemberBase.compare(0, 6, "Array<") == 0 &&
            canonicalMemberBase.back() == '>' &&
            expression.value == "length") {
            result = "int";
            break;
        }
        const auto payloadEnum = model_.typeSymbols.find(canonicalMemberBase);
        if (expression.value == "tag" && payloadEnum != model_.typeSymbols.end()) {
            const auto aggregate = model_.aggregates.find(payloadEnum->second);
            if (aggregate != model_.aggregates.end() &&
                aggregate->second.isEnum && aggregate->second.hasPayload) {
                result = "int";
                break;
            }
        }
        std::string aggregateType = canonicalMemberBase;
        const auto* aggregateSymbol = lookup(aggregateType);
        const auto typeId = aggregateSymbol && aggregateSymbol->kind == Symbol::Kind::Type
            ? aggregateSymbol->id
            : (model_.typeSymbols.find(aggregateType) != model_.typeSymbols.end()
                ? model_.typeSymbols.at(aggregateType) : static_cast<SymbolId>(-1));
        if (typeId != static_cast<SymbolId>(-1)) {
            const auto aggregate = model_.aggregates.find(typeId);
            if (aggregate != model_.aggregates.end()) {
                const auto member = aggregate->second.members.find(expression.value);
                if (member != aggregate->second.members.end()) {
                    model_.resolvedReferences[&expression] = member->second;
                    const auto* info = model_.find(member->second);
                    if (info) {
                        if (info->kind == SymbolKind::Field) result = info->declaredType;
                        else if (info->kind == SymbolKind::Function) result = "function";
                        else if (info->kind == SymbolKind::Variant)
                            result = model_.symbols[aggregate->second.symbol].name;
                    }
                } else {
                    report("Type '" + aggregateType + "' has no member '" +
                           expression.value + "'", expression.location);
                }
            } else if (!baseType.empty()) {
                report("Type '" + aggregateType + "' has no declared members",
                       expression.location);
            }
        } else if (!baseType.empty() && canonicalType(baseType) != "unknown") {
            report("Cannot access member '" + expression.value +
                   "' on value of type '" + baseType + "'", expression.location);
        }
        break;
    }
    case K::Index: {
        const auto baseType = expression.left
            ? inferExpressionType(*expression.left) : std::string{};
        const auto indexType = expression.right
            ? inferExpressionType(*expression.right) : std::string{};
        if (!indexType.empty() && !integer(indexType))
            report("Collection index must have type int, got " + indexType,
                   expression.right ? expression.right->location : expression.location);
        const std::string canonicalBase = canonicalType(baseType);
        if (canonicalBase == "string") {
            result = "string";
        } else if (canonicalBase.size() > 7 &&
                   canonicalBase.compare(0, 6, "Array<") == 0 &&
                   canonicalBase.back() == '>') {
            result = canonicalBase.substr(6, canonicalBase.size() - 7);
        } else if (!baseType.empty()) {
            report("Type '" + baseType +
                   "' is not indexable by the currently supported type system",
                   expression.location);
        }
        break;
    }
    case K::Call: {
        if (expression.left) {
            const auto* callee = model_.resolve(*expression.left);
            if (callee && callee->kind == SymbolKind::Function) {
                result = callee->isAsync
                    ? "Task<" + (callee->returnType.empty() ? std::string("void") :
                                  callee->returnType) + ">"
                    : callee->returnType;
            } else if (callee && callee->kind == SymbolKind::Variant) {
                result = callee->declaredType;
            } else if (callee && model_.functionValues.find(callee->id) !=
                                      model_.functionValues.end()) {
                const auto* target = model_.find(model_.functionValues.at(callee->id));
                if (target) {
                    result = target->isAsync
                        ? "Task<" + (target->returnType.empty()
                            ? std::string("void") : target->returnType) + ">"
                        : target->returnType;
                }
            } else if (callee && isFunctionType(callee->declaredType)) {
                const auto signature = genericTypeArguments(
                    callee->declaredType,
                    "Function"
                );
                if (!signature.empty()) result = signature.front();
            } else if (expression.left->kind == K::Identifier) {
                const auto* named = lookup(expression.left->value);
                if (named && named->kind == Symbol::Kind::Type) {
                    const auto aggregate = model_.aggregates.find(named->id);
                    if (aggregate != model_.aggregates.end() && !aggregate->second.isEnum)
                        result = named->name;
                } else if (std::find(options_.builtins.begin(), options_.builtins.end(),
                                     expression.left->value) != options_.builtins.end()) {
                    result = expression.left->value == "len" ? "int" : "void";
                }
            }
        }
        break;
    }
    }

    model_.expressionTypes.emplace(&expression, result);
    return result;
}

void SemanticAnalyzer::analyzeCall(const ast::Expr& expression) {
    if (!expression.left) return;

    const auto& callee = *expression.left;
    if (callee.kind == ast::Expr::Kind::Identifier) {
        const auto* symbol = lookup(callee.value);
        const bool builtin = std::find(options_.builtins.begin(), options_.builtins.end(),
                                       callee.value) != options_.builtins.end();
        if (symbol && !canAccess(*symbol))
            report("Access to '" + symbol->name + "' is not permitted by its visibility", callee.location);
        if (symbol) model_.resolvedReferences[&callee] = symbol->id;
        if (!symbol && !builtin) {
            report("Call to undeclared function '" + callee.value + "'", callee.location);
            return;
        }
        if (builtin) {
            if (callee.value == "len") {
                if (expression.arguments.size() != 1 || !expression.arguments.front()) {
                    report("len expects exactly one array or string argument", expression.location);
                    return;
                }
                const std::string argumentType =
                    canonicalType(inferExpressionType(*expression.arguments.front()));
                if (argumentType.rfind("Array<", 0) != 0 && argumentType != "string") {
                    report("len accepts only arrays and strings", expression.arguments.front()->location);
                }
            } else if (callee.value == "abort") {
                if (expression.arguments.size() != 1 || !expression.arguments.front()) {
                    report("abort expects exactly one string message", expression.location);
                    return;
                }
                if (canonicalType(inferExpressionType(*expression.arguments.front())) != "string")
                    report("abort message must be a string", expression.arguments.front()->location);
            }
            return;
        }
        if (symbol && symbol->kind == Symbol::Kind::Type) {
            const auto aggregate = model_.aggregates.find(symbol->id);
            if (aggregate == model_.aggregates.end() || aggregate->second.isEnum) {
                report("Enum types are not callable; construct a declared variant instead",
                       callee.location);
                return;
            }
            const auto& fields = aggregate->second.membersInDeclarationOrder;
            if (fields.size() != expression.arguments.size()) {
                report("Initializer for '" + callee.value + "' expects " +
                       std::to_string(fields.size()) + " field argument(s), but " +
                       std::to_string(expression.arguments.size()) + " provided",
                       expression.location);
            }
            const auto count = std::min(fields.size(), expression.arguments.size());
            for (std::size_t index = 0; index < count; ++index) {
                const auto* field = model_.find(fields[index]);
                if (!field || field->kind != SymbolKind::Field || !expression.arguments[index])
                    continue;
                const auto actual = inferExpressionType(*expression.arguments[index]);
                if (!actual.empty() && !typesCompatible(field->declaredType, actual)) {
                    report("Field '" + field->name + "' of '" + callee.value +
                           "' expects " + field->declaredType + ", got " + actual,
                           expression.arguments[index]->location);
                }
            }
            return;
        }
        if (symbol && symbol->kind != Symbol::Kind::Function &&
            !isFunctionType(symbol->declaredType) &&
            model_.functionValues.find(symbol->id) == model_.functionValues.end()) {
            report("'" + callee.value + "' is not callable", callee.location);
            return;
        }
    } else {
        analyzeExpression(callee);
    }

    const SymbolInfo* callable = model_.resolve(callee);
    if (callable && callable->kind == SymbolKind::Variable) {
        const auto target = model_.functionValues.find(callable->id);
        if (target != model_.functionValues.end())
            callable = model_.find(target->second);
    }
    if (callable && callable->kind != SymbolKind::Function &&
        isFunctionType(callable->declaredType)) {
        const auto signature = genericTypeArguments(
            callable->declaredType,
            "Function"
        );
        if (signature.empty()) {
            report("Function value has an invalid signature type", callee.location);
            return;
        }
        if (signature.size() - 1 != expression.arguments.size()) {
            report("Function value expects " +
                   std::to_string(signature.size() - 1) +
                   " argument(s), but " +
                   std::to_string(expression.arguments.size()) + " provided",
                   expression.location);
            return;
        }
        for (std::size_t index = 1; index < signature.size(); ++index) {
            if (!expression.arguments[index - 1]) continue;
            const std::string actual =
                inferExpressionType(*expression.arguments[index - 1]);
            if (!actual.empty() && !typesCompatible(signature[index], actual)) {
                report("Function argument " + std::to_string(index) +
                       " expects " + signature[index] + ", got " + actual,
                       expression.arguments[index - 1]->location);
            }
        }
        return;
    }
    if (callable && callable->kind == SymbolKind::Variant) {
        if (callable->arity != expression.arguments.size()) {
            report("Enum variant '" + callable->name + "' expects " +
                   std::to_string(callable->arity) + " payload value(s), but " +
                   std::to_string(expression.arguments.size()) + " provided",
                   expression.location);
            return;
        }
        const std::size_t count = std::min(
            callable->parameterTypes.size(),
            expression.arguments.size()
        );
        for (std::size_t index = 0; index < count; ++index) {
            if (!expression.arguments[index] ||
                callable->parameterTypes[index].empty()) continue;
            const std::string actual = inferExpressionType(*expression.arguments[index]);
            if (!actual.empty() &&
                !typesCompatible(callable->parameterTypes[index], actual)) {
                report("Payload " + std::to_string(index + 1) + " of enum variant '" +
                       callable->name + "' expects " + callable->parameterTypes[index] +
                       ", got " + actual,
                       expression.arguments[index]->location);
            }
        }
        return;
    }
    if (!callable || callable->kind != SymbolKind::Function) {
        if (callee.kind != ast::Expr::Kind::Identifier)
            report("Expression is not callable", callee.location);
        return;
    }

    if (callable->arity != static_cast<std::size_t>(-1) &&
        (expression.arguments.size() < callable->minArity ||
         expression.arguments.size() > callable->arity)) {
        std::ostringstream message;
        message << "Function '" << callable->name << "' expects ";
        if (callable->minArity == callable->arity) {
            message << callable->arity;
        } else {
            message << "between " << callable->minArity << " and " << callable->arity;
        }
        message << " argument(s), but " << expression.arguments.size() << " provided";
        report(message.str(), expression.location);
        return;
    }

    const auto count = std::min(callable->parameterTypes.size(), expression.arguments.size());
    std::unordered_map<std::string, std::string> genericBindings;
    bool genericInferenceValid = true;
    const std::unordered_set<std::string> genericNames(
        callable->genericParameters.begin(), callable->genericParameters.end());

    if (!expression.typeArguments.empty()) {
        if (expression.typeArguments.size() != callable->genericParameters.size()) {
            genericInferenceValid = false;
            report("Generic function '" + callable->name + "' expects " +
                   std::to_string(callable->genericParameters.size()) +
                   " explicit type argument(s), but " +
                   std::to_string(expression.typeArguments.size()) + " provided",
                   expression.location);
        } else {
            for (std::size_t index = 0; index < expression.typeArguments.size(); ++index) {
                const auto& typeArgument = expression.typeArguments[index];
                const std::size_t diagnosticCount = diagnostics_.size();
                validateTypeName(typeArgument, expression.location);
                if (diagnostics_.size() != diagnosticCount) {
                    genericInferenceValid = false;
                }
                genericBindings.emplace(callable->genericParameters[index], typeArgument);
            }
        }
    }

    for (std::size_t index = 0; index < count; ++index) {
        if (callable->parameterTypes[index].empty() || !expression.arguments[index]) continue;
        const auto actual = inferExpressionType(*expression.arguments[index]);
        if (!actual.empty() &&
            !bindGenericType(callable->parameterTypes[index], actual,
                             genericNames, genericBindings)) {
            genericInferenceValid = false;
            report("Generic parameters of '" + callable->name +
                   "' are inferred inconsistently from the supplied arguments",
                   expression.arguments[index]->location);
        }
    }
    for (const auto& generic : callable->genericParameters) {
        if (genericBindings.find(generic) == genericBindings.end()) {
            genericInferenceValid = false;
            report("Cannot infer generic parameter '" + generic + "' for call to '" +
                   callable->name + "'; provide an argument whose type determines it",
                   expression.location);
        }
    }
    if (!callable->genericParameters.empty()) {
        for (std::size_t index = 0; index < count; ++index) {
            if (callable->parameterTypes[index].empty() || !expression.arguments[index]) continue;
            const auto expected = substituteGenericType(
                callable->parameterTypes[index], genericBindings);
            const auto actual = inferExpressionType(*expression.arguments[index]);
            if (!actual.empty() && !typesCompatible(expected, actual)) {
                genericInferenceValid = false;
                report("Argument " + std::to_string(index + 1) + " of generic function '" +
                       callable->name + "' expects " + expected + ", got " + actual,
                       expression.arguments[index]->location);
            }
        }
        model_.expressionTypes[&expression] = substituteGenericType(
            callable->isAsync
                ? "Task<" + (callable->returnType.empty() ? std::string("void") : callable->returnType) + ">"
                : callable->returnType,
            genericBindings);
    }
    if (!callable->genericParameters.empty() && genericInferenceValid) {
        model_.genericInstantiations[&expression] = {
            callable->id, genericBindings
        };
    }
    else {
        for (std::size_t index = 0; index < count; ++index) {
            if (callable->parameterTypes[index].empty() || !expression.arguments[index]) continue;
            const auto actual = inferExpressionType(*expression.arguments[index]);
            if (!actual.empty() && !typesCompatible(callable->parameterTypes[index], actual)) {
                report("Argument " + std::to_string(index + 1) + " of '" +
                       callable->name + "' expects " + callable->parameterTypes[index] +
                       ", got " + actual, expression.arguments[index]->location);
            }
        }
        model_.expressionTypes[&expression] = callable->isAsync
            ? "Task<" + (callable->returnType.empty() ? std::string("void") : callable->returnType) + ">"
            : callable->returnType;
    }
}

void SemanticAnalyzer::bindPattern(
    const ast::Expr& pattern, const std::string& valueType,
    bool mutableBinding, bool loopBinding
) {
    using E = ast::Expr::Kind;
    if (pattern.kind == E::Identifier) {
        if (pattern.value == "_") return;
        if (pattern.value == "self") {
            report("'self' cannot be introduced by a destructuring binding", pattern.location);
            return;
        }
        if (!declare(pattern.value, loopBinding ? "loop variable" : "variable", pattern.location)) return;
        auto& symbol = scopes_[currentScope_].symbols.at(pattern.value);
        symbol.declaredType = valueType;
        symbol.mutableBinding = mutableBinding;
        model_.symbols[symbol.id].declaredType = valueType;
        model_.symbols[symbol.id].isMutable = mutableBinding;
        model_.symbols[symbol.id].isConstant = false;
        model_.patternBindings[&pattern] = symbol.id;
        return;
    }
    if (pattern.kind == E::Tuple) {
        if (!isTupleType(valueType)) {
            report("Tuple destructuring requires a tuple value, got " + valueType, pattern.location);
            return;
        }
        const auto elements = tupleTypeElements(valueType);
        if (elements.size() != pattern.arguments.size()) {
            report("Tuple pattern expects " + std::to_string(pattern.arguments.size()) +
                   " element(s), but value has " + std::to_string(elements.size()), pattern.location);
            return;
        }
        for (std::size_t i = 0; i < elements.size(); ++i)
            if (pattern.arguments[i])
                bindPattern(*pattern.arguments[i], elements[i], mutableBinding, loopBinding);
        return;
    }
    if (pattern.kind == E::Array) {
        const std::string canonical = canonicalType(valueType);
        if (canonical.size() < 8 || canonical.compare(0, 6, "Array<") != 0 ||
            canonical.back() != '>') {
            report("Array destructuring requires an array value, got " + valueType, pattern.location);
            return;
        }
        const std::string elementType = canonical.substr(6, canonical.size() - 7);
        for (const auto& element : pattern.arguments)
            if (element) bindPattern(*element, elementType, mutableBinding, loopBinding);
        return;
    }
    report("Unsupported destructuring pattern", pattern.location);
}

void SemanticAnalyzer::analyzeBlock(const std::vector<std::unique_ptr<ast::Stmt>>& body) {
    enterScope();
    analyzeStatements(body);
    leaveScope();
}

void SemanticAnalyzer::analyzeAggregate(const ast::Stmt& statement) {
    const auto declaration = model_.declarations.find(&statement);
    const auto scope = aggregateScopeIndices_.find(&statement);
    if (declaration == model_.declarations.end() ||
        scope == aggregateScopeIndices_.end()) return;

    const auto parentScope = scopes_[scope->second].parent;
    const auto enclosingAggregateType = currentAggregateType_;
    currentAggregateType_ = statement.name;
    currentScope_ = scope->second;

    auto& memberIds = model_.aggregateMembers[&statement];
    for (const auto& member : statement.body) {
        if (!member) continue;
        const auto found = model_.declarations.find(member.get());
        if (found != model_.declarations.end())
            memberIds.push_back(found->second);
    }

    for (const auto& member : statement.body) {
        if (member) analyzeStatement(*member);
    }
    currentScope_ = parentScope;
    currentAggregateType_ = enclosingAggregateType;
}

void SemanticAnalyzer::analyzeLambda(const ast::Expr& expression) {
    const auto enclosingReturnType = currentReturnType_;
    const auto enclosingLoopDepth = loopDepth_;
    const auto enclosingAsyncDepth = asyncDepth_;
    const auto enclosingTryDepth = tryDepth_;
    const auto enclosingCatchDepth = catchDepth_;
    loopDepth_ = 0;
    asyncDepth_ = 0;
    tryDepth_ = 0;
    catchDepth_ = 0;
    currentReturnType_ = expression.value;
    ++functionDepth_;
    enterScope();

    std::vector<std::string> parameterTypes;
    parameterTypes.reserve(expression.parameters.size());
    for (const std::string& parameter : expression.parameters) {
        const std::size_t separator = parameter.find(':');
        const std::string name = parameter.substr(0, separator);
        const std::string type = separator == std::string::npos
            ? std::string{} : parameter.substr(separator + 1);
        if (type.empty()) {
            report("Lambda parameter '" + name + "' requires an explicit type",
                   expression.location);
        } else {
            validateTypeName(type, expression.location);
        }
        parameterTypes.push_back(type);
        if (declare(name, "parameter", expression.location)) {
            auto& symbol = scopes_[currentScope_].symbols.at(name);
            symbol.declaredType = type;
            model_.symbols[symbol.id].declaredType = type;
        }
    }

    std::string returnType = expression.value;
    if (expression.left) {
        analyzeExpression(*expression.left);
        const std::string inferred = inferExpressionType(*expression.left);
        if (returnType.empty()) returnType = inferred.empty() ? "void" : inferred;
        else if (!inferred.empty() && !typesCompatible(returnType, inferred))
            report("Lambda body has type " + inferred + ", expected " + returnType,
                   expression.left->location);
    } else {
        analyzeStatements(expression.body);
        if (returnType.empty()) {
            returnType = "void";
            const auto containsValueReturn = [&](const auto& self,
                const std::vector<std::unique_ptr<ast::Stmt>>& statements) -> bool {
                for (const auto& statement : statements) {
                    if (!statement) continue;
                    if (statement->kind == ast::Stmt::Kind::Return &&
                        statement->expression) return true;
                    if (self(self, statement->body) || self(self, statement->alternative))
                        return true;
                }
                return false;
            };
            if (containsValueReturn(containsValueReturn, expression.body))
                report("A block-bodied lambda with value returns requires an explicit return type",
                       expression.location);
        }
        if (canonicalType(returnType) != "void" &&
            !blockAlwaysReturns(expression.body, model_.exhaustiveMatches))
            report("Not all lambda control-flow paths return a value of type " + returnType,
                   expression.location);
    }

    std::string signature = "Function<" + (returnType.empty() ? "void" : returnType);
    for (const std::string& type : parameterTypes) signature += "," + type;
    signature += ">";
    model_.expressionTypes[&expression] = signature;

    leaveScope();
    --functionDepth_;
    currentReturnType_ = enclosingReturnType;
    loopDepth_ = enclosingLoopDepth;
    asyncDepth_ = enclosingAsyncDepth;
    tryDepth_ = enclosingTryDepth;
    catchDepth_ = enclosingCatchDepth;
}

void SemanticAnalyzer::analyzeFunction(const ast::Stmt& statement) {
    const auto enclosingLoopDepth = loopDepth_;
    const auto enclosingReturnType = currentReturnType_;
    const auto enclosingAsyncDepth = asyncDepth_;
    const auto enclosingTryDepth = tryDepth_;
    const auto enclosingCatchDepth = catchDepth_;
    loopDepth_ = 0;
    asyncDepth_ = statement.isAsync ? enclosingAsyncDepth + 1 : 0;
    tryDepth_ = 0;
    catchDepth_ = 0;
    currentReturnType_ = statement.annotation;
    if (statement.isOperator) {
        const std::size_t arity = statement.parameters.size();
        const bool validArity = statement.operatorSymbol == "+" ||
            statement.operatorSymbol == "-"
            ? (arity == 1 || arity == 2)
            : statement.operatorSymbol == "~" ? arity == 1 : arity == 2;
        if (!validArity) {
            report("Operator '" + statement.operatorSymbol +
                   "' requires a unary or binary signature with the supported arity",
                   statement.location);
        }
        if (statement.annotation.empty())
            report("Operator declarations require an explicit return type", statement.location);
        if (!statement.genericParameters.empty())
            report("Generic operator overloads are not yet supported", statement.location);
    }
    ++functionDepth_;
    enterScope();
    for (const auto& generic : statement.genericParameters) {
        if (declare(generic.name, "type", statement.location)) {
            auto& typeParameter = scopes_[currentScope_].symbols.at(generic.name);
            typeParameter.declaredType = generic.name;
            model_.symbols[typeParameter.id].declaredType = generic.name;
        }
    }
    // Generic parameters are in scope for both parameter and return annotations.
    validateTypeName(statement.annotation, statement.location);
    for (std::size_t index = 0; index < statement.parameters.size(); ++index) {
        const auto& parameter = statement.parameters[index];
        const auto separator = parameter.find(':');
        const auto name = parameter.substr(0, separator);
        if (declare(name, "parameter", statement.location)) {
            auto& parameterSymbol = scopes_[currentScope_].symbols.at(name);
            const auto typeSeparator = parameter.find(':');
            if (typeSeparator != std::string::npos) {
                parameterSymbol.declaredType = parameter.substr(typeSeparator + 1);
                model_.symbols[parameterSymbol.id].declaredType = parameterSymbol.declaredType;
                validateTypeName(parameterSymbol.declaredType, statement.location);
            }
            model_.functionParameters[&statement].push_back(parameterSymbol.id);

            if (index < statement.parameterDefaults.size() &&
                statement.parameterDefaults[index]) {
                const auto& defaultValue = *statement.parameterDefaults[index];
                analyzeExpression(defaultValue);
                const auto actualType = inferExpressionType(defaultValue);
                if (!parameterSymbol.declaredType.empty() && !actualType.empty() &&
                    !typesCompatible(parameterSymbol.declaredType, actualType)) {
                    report("Default value for parameter '" + name + "' has type " +
                           actualType + ", expected " + parameterSymbol.declaredType,
                           defaultValue.location);
                }
            }
        }
    }
    analyzeStatements(statement.body);
    if (!statement.isExtern && !statement.annotation.empty() &&
        canonicalType(statement.annotation) != "void" &&
        !blockAlwaysReturns(statement.body, model_.exhaustiveMatches)) {
        report("Not all control-flow paths return a value of type " +
               statement.annotation, statement.location);
    }
    leaveScope();
    --functionDepth_;
    loopDepth_ = enclosingLoopDepth;
    currentReturnType_ = enclosingReturnType;
    asyncDepth_ = enclosingAsyncDepth;
    tryDepth_ = enclosingTryDepth;
    catchDepth_ = enclosingCatchDepth;
}

void SemanticAnalyzer::analyzeStatement(const ast::Stmt& statement) {
    using K = ast::Stmt::Kind;
    switch (statement.kind) {
    case K::Variable: {
        if (statement.pattern) {
            if (!statement.expression) {
                report("Destructuring declarations require an initializer", statement.location);
                break;
            }
            analyzeExpression(*statement.expression);
            const std::string inferred = inferExpressionType(*statement.expression);
            if (inferred.empty()) {
                report("Cannot infer the value type for destructuring declaration",
                       statement.expression->location);
                break;
            }
            const std::size_t firstSymbol = model_.symbols.size();
            bindPattern(*statement.pattern, inferred,
                        statement.bindingKind == ast::Stmt::BindingKind::Var);
            if (model_.symbols.size() > firstSymbol)
                model_.declarations[&statement] = static_cast<SymbolId>(firstSymbol);
            break;
        }
        const bool declared = declare(statement.name, "variable", statement.location);
        if (declared) {
            auto& symbol = scopes_[currentScope_].symbols.at(statement.name);
            symbol.declaredType = statement.annotation;
            symbol.mutableBinding = statement.bindingKind == ast::Stmt::BindingKind::Var;
            symbol.compileTimeConstant = false;
            model_.symbols[symbol.id].declaredType = statement.annotation;
            model_.symbols[symbol.id].isMutable = symbol.mutableBinding;
            model_.symbols[symbol.id].isConstant = symbol.compileTimeConstant;
            model_.declarations[&statement] = symbol.id;
        }
        validateTypeName(statement.annotation, statement.location);
        if (statement.expression) {
            analyzeExpression(*statement.expression);
            const auto inferred = inferExpressionType(*statement.expression);
            if (!statement.annotation.empty() && !inferred.empty() &&
                !typesCompatible(statement.annotation, inferred))
                report("Initializer for '" + statement.name + "' has type " + inferred +
                       ", expected " + statement.annotation, statement.expression->location);

            if (declared) {
                auto& symbol = scopes_[currentScope_].symbols.at(statement.name);
                if (symbol.declaredType.empty()) {
                    symbol.declaredType = inferred;
                    model_.symbols[symbol.id].declaredType = inferred;
                }
                if (statement.expression->kind == ast::Expr::Kind::Identifier) {
                    const auto* initializer = model_.resolve(*statement.expression);
                    if (initializer && initializer->kind == SymbolKind::Function) {
                        model_.functionValues[symbol.id] = initializer->id;
                    }
                }
                if (statement.bindingKind == ast::Stmt::BindingKind::Const) {
                    const auto isConstant = [&](const auto& self, const ast::Expr& value) -> bool {
                        using E = ast::Expr::Kind;
                        switch (value.kind) {
                        case E::Integer:
                        case E::Float:
                        case E::String:
                        case E::Boolean:
                        case E::Null:
                            return true;
                        case E::Group:
                            return value.left && self(self, *value.left);
                        case E::Unary:
                            return (value.value == "-" || value.value == "!" ||
                                    value.value == "not" || value.value == "~") &&
                                   value.right && self(self, *value.right);
                        case E::Binary:
                            return value.value != "as" && value.value != "is" &&
                                   value.left && value.right &&
                                   self(self, *value.left) && self(self, *value.right);
                        case E::Identifier: {
                            const auto* referenced = lookup(value.value);
                            return referenced && referenced->compileTimeConstant;
                        }
                        default:
                            return false;
                        }
                    };
                    const bool constant = isConstant(isConstant, *statement.expression);
                    symbol.compileTimeConstant = constant;
                    model_.symbols[symbol.id].isConstant = constant;
                    if (!constant)
                        report("Initializer for const '" + statement.name +
                               "' must be a compile-time constant expression",
                               statement.expression->location);
                }
            }
        }
        break;
    }
    case K::Function:
        analyzeFunction(statement);
        break;
    case K::If:
    case K::Guard:
        if (statement.condition) {
            analyzeExpression(*statement.condition);
            const auto type = inferExpressionType(*statement.condition);
            if (!type.empty() && canonicalType(type) != "bool")
                report("Condition must be bool, got " + type, statement.condition->location);
        }
        if (statement.kind == K::Guard && statement.alternative.empty())
            report("'guard' requires an 'else' block", statement.location);
        analyzeBlock(statement.body);
        if (!statement.alternative.empty()) analyzeBlock(statement.alternative);
        if (statement.kind == K::Guard && !statement.alternative.empty() &&
            !blockAlwaysReturns(statement.alternative, model_.exhaustiveMatches)) {
            report("The 'else' block of a guard must exit the current control flow",
                   statement.location);
        }
        break;
    case K::While:
        if (statement.condition) {
            analyzeExpression(*statement.condition);
            const auto type = inferExpressionType(*statement.condition);
            if (!type.empty() && canonicalType(type) != "bool")
                report("While condition must be bool, got " + type, statement.condition->location);
        }
        ++loopDepth_;
        analyzeBlock(statement.body);
        --loopDepth_;
        if (!statement.alternative.empty()) analyzeBlock(statement.alternative);
        break;
    case K::Loop:
        ++loopDepth_;
        analyzeBlock(statement.body);
        --loopDepth_;
        break;
    case K::For: {
        if (statement.expression) analyzeExpression(*statement.expression);
        if (statement.condition) analyzeExpression(*statement.condition);
        std::string elementType;
        if (statement.annotation == "range") {
            const auto first = statement.expression
                ? inferExpressionType(*statement.expression) : std::string{};
            const auto last = statement.condition
                ? inferExpressionType(*statement.condition) : std::string{};
            if ((!first.empty() && !numericType(canonicalType(first))) ||
                (!last.empty() && !numericType(canonicalType(last))))
                report("Range bounds must be numeric", statement.location);
            elementType = canonicalType(first) == "float" ||
                          canonicalType(last) == "float" ? "float" : "int";
        } else if (statement.expression) {
            const auto iterableType = inferExpressionType(*statement.expression);
            if (canonicalType(iterableType) == "string") {
                elementType = "string";
            } else if (iterableType.size() > 7 &&
                       iterableType.compare(0, 6, "Array<") == 0 &&
                       iterableType.back() == '>') {
                elementType = iterableType.substr(6, iterableType.size() - 7);
            } else if (!iterableType.empty()) {
                report("Type '" + iterableType +
                       "' is not iterable by the currently supported type system",
                       statement.expression->location);
            }
        }
        ++loopDepth_;
        enterScope();
        if (statement.pattern) {
            const std::size_t firstSymbol = model_.symbols.size();
            bindPattern(*statement.pattern, elementType, false, true);
            if (model_.symbols.size() > firstSymbol)
                model_.declarations[&statement] = static_cast<SymbolId>(firstSymbol);
        } else if (declare(statement.name, "loop variable", statement.location)) {
            auto& variable = scopes_[currentScope_].symbols.at(statement.name);
            variable.declaredType = elementType;
            model_.symbols[variable.id].declaredType = elementType;
            model_.declarations[&statement] = variable.id;
        }
        analyzeStatements(statement.body);
        leaveScope();
        --loopDepth_;
        break;
    }
    case K::Namespace: {
        const auto declaration = model_.declarations.find(&statement);
        if (declaration == model_.declarations.end()) break;
        const auto scope = namespaceScopeIndices_.find(declaration->second);
        if (scope == namespaceScopeIndices_.end()) break;
        const auto parentScope = currentScope_;
        currentScope_ = scope->second;
        for (const auto& member : statement.body)
            if (member) analyzeStatement(*member);
        currentScope_ = parentScope;
        break;
    }
    case K::Try: {
        ++tryDepth_;
        analyzeBlock(statement.body);
        --tryDepth_;
        if (statement.alternative.empty())
            report("A try statement requires at least one catch handler",
                   statement.location);
        std::unordered_set<std::string> caughtTypes;
        bool hasCatchAll = false;
        for (const auto& handler : statement.alternative) {
            if (!handler) continue;
            const std::string caughtType = handler->annotation.empty()
                ? std::string("Error") : handler->annotation;
            if (hasCatchAll)
                report("Unreachable catch clause after an untyped catch-all",
                       handler->location);
            if (handler->annotation.empty()) {
                hasCatchAll = true;
            } else {
                validateTypeName(handler->annotation, handler->location);
                if (canonicalType(handler->annotation) != "Error")
                    report("Typed catch clauses currently require the built-in Error type; "
                           "user-defined exception hierarchies are not supported",
                           handler->location);
                if (!caughtTypes.insert(canonicalType(handler->annotation)).second)
                    report("Duplicate catch clause for type '" + handler->annotation + "'",
                           handler->location);
            }
            enterScope();
            if (!handler->name.empty()) {
                if (declare(handler->name, "variable", handler->location)) {
                    auto& binding = scopes_[currentScope_].symbols.at(handler->name);
                    binding.declaredType = caughtType;
                    model_.symbols[binding.id].declaredType = caughtType;
                    model_.declarations[handler.get()] = binding.id;
                }
            }
            ++catchDepth_;
            analyzeStatements(handler->body);
            --catchDepth_;
            leaveScope();
        }
        break;
    }
    case K::Catch:
        analyzeBlock(statement.body);
        break;
    case K::Requires:
    case K::Ensures:
        report("'requires' and 'ensures' are only valid at the start of a function body",
               statement.location);
        break;

    case K::Block:
        analyzeBlock(statement.body);
        break;
    case K::Return:
        if (functionDepth_ == 0)
            report("'return' is only valid inside a function", statement.location);
        if (statement.expression) analyzeExpression(*statement.expression);
        if (functionDepth_ > 0) {
            if (statement.expression) {
                const auto actual = inferExpressionType(*statement.expression);
                if (currentReturnType_.empty())
                    report("Returning a value requires an explicit function return type", statement.location);
                else if (!actual.empty() && !typesCompatible(currentReturnType_, actual))
                    report("Return type mismatch: expected " + currentReturnType_ +
                           ", got " + actual, statement.location);
            } else if (!currentReturnType_.empty() &&
                       canonicalType(currentReturnType_) != "void") {
                report("Function must return a value of type " + currentReturnType_, statement.location);
            }
        }
        break;
    case K::Match: {
        if (statement.expression) analyzeExpression(*statement.expression);
        const auto subjectType = statement.expression
            ? inferExpressionType(*statement.expression) : std::string{};
        const auto canonicalSubject = canonicalType(subjectType);
        const auto* subjectSymbol = lookup(canonicalSubject);
        const auto typeId = subjectSymbol && subjectSymbol->kind == Symbol::Kind::Type
            ? subjectSymbol->id
            : (model_.typeSymbols.find(canonicalSubject) != model_.typeSymbols.end()
                ? model_.typeSymbols.at(canonicalSubject) : static_cast<SymbolId>(-1));
        const AggregateInfo* enumInfo = nullptr;
        if (typeId != static_cast<SymbolId>(-1)) {
            const auto aggregate = model_.aggregates.find(typeId);
            if (aggregate != model_.aggregates.end() && aggregate->second.isEnum)
                enumInfo = &aggregate->second;
        }

        std::unordered_set<std::string> covered;
        std::unordered_set<std::string> enumVariants;
        bool coversTrue = false;
        bool coversFalse = false;
        bool hasWildcard = false;
        for (const auto& arm : statement.body) {
            if (!arm) continue;
            if (hasWildcard) {
                report("Unreachable match arm after wildcard case", arm->location);
            }
            enterScope();
            if (arm->pattern) {
                auto& pattern = *arm->pattern;
                if (pattern.kind == ast::Expr::Kind::Identifier &&
                    pattern.value == "_") {
                    hasWildcard = true;
                } else {
                    bool resolvedVariant = false;
                    if (enumInfo) {
                        std::string variantName;
                        if (pattern.kind == ast::Expr::Kind::Identifier) {
                            variantName = pattern.value;
                        } else if (pattern.kind == ast::Expr::Kind::Member &&
                                   pattern.left &&
                                   pattern.left->kind == ast::Expr::Kind::Identifier &&
                                   canonicalType(pattern.left->value) == canonicalSubject) {
                            variantName = pattern.value;
                        }
                        if (!variantName.empty()) {
                            const auto variant = enumInfo->members.find(variantName);
                            if (variant != enumInfo->members.end()) {
                                const auto* variantInfo = model_.find(variant->second);
                                if (variantInfo && variantInfo->kind == SymbolKind::Variant) {
                                    model_.resolvedReferences[&pattern] = variant->second;
                                    model_.expressionTypes[&pattern] = subjectType;
                                    enumVariants.insert(variantName);
                                    resolvedVariant = true;
                                }
                            }
                        }
                    }
                    if (!resolvedVariant) {
                        analyzeExpression(pattern);
                        const auto patternType = inferExpressionType(pattern);
                        if (!subjectType.empty() && !patternType.empty() &&
                            !typesCompatible(subjectType, patternType))
                            report("Match case has type " + patternType +
                                   ", but the matched value has type " + subjectType,
                                   pattern.location);
                        if (pattern.kind == ast::Expr::Kind::Boolean) {
                            if (pattern.value == "true") coversTrue = true;
                            if (pattern.value == "false" || pattern.value == "?" ||
                                pattern.value == "none") coversFalse = true;
                        }
                    }
                    const auto key = pattern.kind == ast::Expr::Kind::Boolean
                        ? std::string("bool:") +
                            ((pattern.value == "true") ? "true" : "false")
                        : std::to_string(static_cast<int>(pattern.kind)) +
                            ":" + pattern.value;
                    if (!covered.insert(key).second)
                        report("Duplicate match case '" + pattern.value + "'",
                               pattern.location);
                }
            } else {
                report("Match arm requires a case pattern", arm->location);
            }
            analyzeStatements(arm->body);
            leaveScope();
        }

        bool exhaustive = hasWildcard;
        if (!exhaustive && canonicalSubject == "bool")
            exhaustive = coversTrue && coversFalse;
        if (!exhaustive && enumInfo) {
            exhaustive = true;
            for (const auto& member : enumInfo->members) {
                const auto* info = model_.find(member.second);
                if (info && info->kind == SymbolKind::Variant &&
                    enumVariants.find(member.first) == enumVariants.end()) {
                    exhaustive = false;
                    break;
                }
            }
        }
        if (exhaustive) {
            model_.exhaustiveMatches.insert(&statement);
        } else {
            report("Non-exhaustive match; add the missing cases or a wildcard '_' case",
                   statement.location);
        }
        break;
    }
    case K::MatchArm:
        analyzeStatements(statement.body);
        break;
    case K::Expression:
        if (statement.expression) {
            if (statement.expression->kind == ast::Expr::Kind::Identifier &&
                (statement.expression->value == "break" || statement.expression->value == "continue")) {
                if (loopDepth_ == 0)
                    report("'" + statement.expression->value + "' is only valid inside a loop", statement.location);
            } else {
                analyzeExpression(*statement.expression);
                // Expression statements still require full type/semantic
                // validation. Without this, standalone throws, operators, and
                // other value expressions could bypass inference diagnostics.
                inferExpressionType(*statement.expression);
            }
        }
        break;
    case K::Trait: {
        std::unordered_set<std::string> methods;
        for (const auto& method : statement.body) {
            if (!method || method->kind != K::Function) {
                if (method)
                    report("Trait bodies may contain only function signatures",
                           method->location);
                continue;
            }
            if (!methods.insert(method->name).second)
                report("Duplicate method '" + method->name +
                       "' in trait '" + statement.name + "'", method->location);
            for (const auto& parameter : method->parameters) {
                const auto separator = parameter.find(':');
                if (separator != std::string::npos)
                    validateTypeName(parameter.substr(separator + 1), method->location);
            }
            validateTypeName(method->annotation, method->location);
        }
        break;
    }
    case K::Impl:
        for (const auto& method : statement.body)
            if (method && method->kind == K::Function)
                analyzeFunction(*method);
        break;
    case K::Struct:
    case K::Enum:
        analyzeAggregate(statement);
        break;
    case K::Field:
        validateTypeName(statement.annotation, statement.location);
        if (statement.expression) {
            analyzeExpression(*statement.expression);
            const auto actual = inferExpressionType(*statement.expression);
            if (!statement.annotation.empty() && !actual.empty() &&
                !typesCompatible(statement.annotation, actual))
                report("Initializer for field '" + statement.name + "' has type " +
                       actual + ", expected " + statement.annotation,
                       statement.expression->location);
        }
        break;
    case K::Type: {
        std::string target;
        SourceLocation targetLocation = statement.location;
        if (!statement.annotation.empty()) {
            target = statement.annotation;
        } else if (statement.expression &&
                   statement.expression->kind == ast::Expr::Kind::Identifier) {
            target = statement.expression->value;
            targetLocation = statement.expression->location;
        } else if (statement.expression) {
            report("A type alias must refer to a named type", statement.expression->location);
            break;
        }

        if (!target.empty()) {
            validateTypeName(target, targetLocation);
            // Alias chains are followed only for simple named aliases. Generic
            // and qualified type spellings are validated as types, not treated
            // as symbol names in this cycle walk.
            std::unordered_set<std::string> visited{statement.name};
            std::string current = target;
            while (current.find_first_of("<.[?(") == std::string::npos) {
                if (!visited.insert(current).second) {
                    report("Cyclic type alias involving '" + current + "'",
                           statement.location);
                    break;
                }
                const auto* alias = lookup(current);
                if (!alias || alias->kind != Symbol::Kind::Type ||
                    alias->declaredType.empty()) break;
                current = alias->declaredType;
            }
        }
        break;
    }
    case K::Variant:
        for (const std::string& payload : statement.parameters) {
            const std::size_t separator = payload.find(':');
            if (separator == std::string::npos) {
                report("Enum payload fields require an explicit type", statement.location);
            } else {
                validateTypeName(payload.substr(separator + 1), statement.location);
            }
        }
        if (statement.expression) analyzeExpression(*statement.expression);
        break;
    case K::Import:
        // Module discovery and cross-module resolution belong to the module
        // loader; the local module symbol is still recorded here.
        break;
    case K::Export: {
        bool moduleScope = currentScope_ == 0;
        if (!moduleScope) {
            for (const auto& namespaceScope : namespaceScopeIndices_) {
                if (namespaceScope.second == currentScope_) {
                    moduleScope = true;
                    break;
                }
            }
        }
        if (!moduleScope) {
            report("Export declarations are only valid at module scope", statement.location);
            break;
        }
        const auto* exported = lookup(statement.name);
        if (!exported) {
            report("Cannot export undeclared symbol '" + statement.name + "'", statement.location);
            break;
        }
        if (exported->kind == Symbol::Kind::Function &&
            std::find(options_.builtins.begin(), options_.builtins.end(), statement.name) !=
                options_.builtins.end()) {
            report("Runtime builtin '" + statement.name + "' cannot be exported", statement.location);
            break;
        }
        if (std::find(model_.exports.begin(), model_.exports.end(), exported->id) !=
            model_.exports.end()) {
            report("Duplicate export of '" + statement.name + "'", statement.location);
            break;
        }
        model_.exports.push_back(exported->id);
        break;
    }
    }
}

void SemanticAnalyzer::analyzeStatements(
    const std::vector<std::unique_ptr<ast::Stmt>>& statements) {
    // Hoist declarations within this lexical scope before resolving bodies.
    for (const auto& statement : statements)
        if (statement) predeclare(*statement);
    for (const auto& statement : statements)
        if (statement) analyzeStatement(*statement);
}


AnalysisResult SemanticAnalyzer::analyze(const parser::ParseResult& parsed) {
    if (!parsed.ok()) {
        AnalysisResult result;
        result.diagnostics.reserve(parsed.diagnostics.size());
        for (const auto& diagnostic : parsed.diagnostics)
            result.diagnostics.push_back(
                {Severity::Error, diagnostic.message, diagnostic.location});
        return result;
    }
    return analyze(parsed.program);
}

AnalysisResult SemanticAnalyzer::analyze(const ast::Program& program) {
    diagnostics_.clear();
    model_ = SemanticModel{};
    scopes_.clear();
    aggregateScopeIndices_.clear();
    namespaceScopeIndices_.clear();
    currentScope_ = 0;
    loopDepth_ = 0;
    functionDepth_ = 0;
    asyncDepth_ = 0;
    tryDepth_ = 0;
    catchDepth_ = 0;
    currentReturnType_.clear();
    currentAggregateType_.clear();
    symbolsDeclared_ = 0;
    hasTraitDeclarations_ = false;
    scopes_.push_back(Scope{});
    for (const auto& builtin : options_.builtins) {
        Symbol symbol;
        symbol.kind = Symbol::Kind::Function;
        symbol.name = builtin;
        symbol.arity = static_cast<std::size_t>(-1); // Runtime intrinsic: variadic.
        symbol.id = static_cast<SymbolId>(model_.symbols.size());
        SymbolInfo builtinInfo;
        builtinInfo.id = symbol.id;
        builtinInfo.kind = SymbolKind::Builtin;
        builtinInfo.name = builtin;
        builtinInfo.arity = symbol.arity;
        model_.symbols.push_back(std::move(builtinInfo));
        scopes_[0].symbols.emplace(builtin, std::move(symbol));
    }
    analyzeStatements(program.statements);

    // Collect trait contracts and implementations after declaration analysis so
    // their method signatures are fully available to trait resolution.
    const auto collectTraits = [&](const auto& self,
        const std::vector<std::unique_ptr<ast::Stmt>>& statements) -> void {
        for (const auto& statement : statements) {
            if (!statement) continue;
            const auto methodInfo = [](const ast::Stmt& method) {
                TraitMethodInfo info;
                info.name = method.name;
                info.arity = method.parameters.size();
                info.returnType = method.annotation;
                for (const auto& parameter : method.parameters) {
                    const auto separator = parameter.find(':');
                    info.parameterTypes.push_back(separator == std::string::npos
                        ? std::string{} : parameter.substr(separator + 1));
                }
                return info;
            };
            if (statement->kind == ast::Stmt::Kind::Trait) {
                TraitDeclarationInfo trait;
                trait.name = statement->name;
                for (const auto& member : statement->body)
                    if (member && member->kind == ast::Stmt::Kind::Function)
                        trait.methods.push_back(methodInfo(*member));
                if (!model_.traits.emplace(trait.name, std::move(trait)).second)
                    report("Duplicate trait declaration '" + statement->name + "'",
                           statement->location);
            } else if (statement->kind == ast::Stmt::Kind::Impl) {
                TraitImplementationInfo implementation;
                implementation.traitName = statement->name;
                implementation.typeName = statement->annotation;
                for (const auto& member : statement->body)
                    if (member && member->kind == ast::Stmt::Kind::Function)
                        implementation.methods.push_back(methodInfo(*member));
                model_.traitImplementations.push_back(std::move(implementation));
            }
            self(self, statement->body);
            self(self, statement->alternative);
        }
    };
    if (hasTraitDeclarations_)
        collectTraits(collectTraits, program.statements);

    // CMM is the sole language memory model. Allocation and lifetime-control
    // APIs are forbidden even when a program declares a function with that name.
    static const std::unordered_set<std::string> forbiddenMemoryOperations = {
        "alloc", "allocate", "aligned_alloc", "new", "malloc", "calloc",
        "realloc", "reallocarray", "strdup", "free", "dealloc", "deallocate",
        "delete", "operator_new", "operator_delete", "retain", "release",
        "autorelease", "mmap", "munmap", "deinit", "destroy", "dispose",
        "drop", "finalize"
    };
    const auto calledName = [](const auto& self, const ast::Expr& callee) -> std::string {
        using E = ast::Expr::Kind;
        if (callee.kind == E::Identifier || callee.kind == E::Member)
            return callee.value;
        if (callee.kind == E::Group && callee.left)
            return self(self, *callee.left);
        return {};
    };
    // Walk every AST-owned expression edge. In particular, block-bodied
    // lambdas own statements and function parameters own default expressions;
    // neither is reachable through Expr::left/right/arguments alone.
    std::function<void(const ast::Expr&)> inspectExpression;
    std::function<void(const std::vector<std::unique_ptr<ast::Stmt>>&)> inspectStatements;
    inspectExpression = [&](const ast::Expr& expression) {
        using E = ast::Expr::Kind;
        if (expression.kind == E::Call && expression.left) {
            const auto operation = calledName(calledName, *expression.left);
            if (forbiddenMemoryOperations.find(operation) != forbiddenMemoryOperations.end()) {
                report("CMM forbids explicit memory operation '" + operation +
                       "'; storage and object lifetimes are compiler-managed",
                       expression.left->location);
            }
        }
        if (expression.kind == E::Unary &&
            (expression.value == "new" || expression.value == "alloc")) {
            report("CMM forbids explicit heap allocation; use ordinary values and let the compiler manage storage",
                   expression.location);
        }
        if (expression.left) inspectExpression(*expression.left);
        if (expression.right) inspectExpression(*expression.right);
        for (const auto& argument : expression.arguments)
            if (argument) inspectExpression(*argument);
        inspectStatements(expression.body);
    };
    inspectStatements = [&](const std::vector<std::unique_ptr<ast::Stmt>>& statements) {
        for (const auto& statement : statements) {
            if (!statement) continue;
            if ((statement->kind == ast::Stmt::Kind::Function ||
                 statement->kind == ast::Stmt::Kind::Field) &&
                forbiddenMemoryOperations.find(statement->name) !=
                    forbiddenMemoryOperations.end()) {
                report("CMM forbids explicit lifetime-control declaration '" +
                       statement->name + "'; object lifetimes are compiler-managed",
                       statement->location);
            }
            if (statement->expression) inspectExpression(*statement->expression);
            if (statement->condition) inspectExpression(*statement->condition);
            if (statement->pattern) inspectExpression(*statement->pattern);
            for (const auto& defaultValue : statement->parameterDefaults)
                if (defaultValue) inspectExpression(*defaultValue);
            inspectStatements(statement->body);
            inspectStatements(statement->alternative);
        }
    };
    inspectStatements(program.statements);

    return {diagnostics_, symbolsDeclared_, scopes_.size(), std::move(model_)};
}

} // namespace swanc::semantic

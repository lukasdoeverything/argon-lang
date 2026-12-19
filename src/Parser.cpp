#include "swanc/parser/Parser.hpp"

#include <algorithm>
#include <array>
#include <iterator>
#include <utility>

namespace swanc::parser {

using K = TokenKind;
using T = Token;
using E = ast::Expr;
using S = ast::Stmt;

namespace {

bool isTypeToken(K kind) {
    return kind == K::Identifier || kind == K::KwReserved;
}

bool isTypeStart(K kind) {
    return isTypeToken(kind) || kind == K::LeftParen;
}

bool isBlockStatement(const ast::Stmt& statement) {
    using Kind = ast::Stmt::Kind;

    switch (statement.kind) {
    case Kind::If:
    case Kind::Guard:
    case Kind::While:
    case Kind::Loop:
    case Kind::Block:
    case Kind::For:
    case Kind::Struct:
    case Kind::Enum:
    case Kind::Match:
    case Kind::Namespace:
    case Kind::Trait:
    case Kind::Impl:
    case Kind::Try:
        return true;
    case Kind::Function:
        return !statement.isExtern;
    case Kind::Variable:
        // A block-bodied lambda consumes its own indented body and therefore
        // supplies the declaration's statement boundary.
        return statement.expression &&
               statement.expression->kind == ast::Expr::Kind::Lambda &&
               !statement.expression->body.empty();
    default:
        return false;
    }
}

bool isAssignmentOperator(K kind) {
    switch (kind) {
    case K::Equal:
    case K::PlusEqual:
    case K::MinusEqual:
    case K::StarEqual:
    case K::SlashEqual:
    case K::PercentEqual:
    case K::PowerEqual:
    case K::IntegerDivideEqual:
    case K::AmpersandEqual:
    case K::PipeEqual:
    case K::CaretEqual:
    case K::ShiftLeftEqual:
    case K::ShiftRightEqual:
    case K::ShiftRightUnsignedEqual:
    case K::NullCoalescingEqual:
        return true;
    default:
        return false;
    }
}


// Contract expressions are lowered to ordinary control-flow before HIR lowering.
// This keeps contract enforcement on the same optimized/code-generated path as
// user-written conditionals rather than adding a parallel backend mechanism.
std::unique_ptr<E> cloneExpression(const E& source) {
    auto copy = std::make_unique<E>();
    copy->kind = source.kind;
    copy->location = source.location;
    copy->value = source.value;
    copy->isOptionalAccess = source.isOptionalAccess;
    copy->typeArguments = source.typeArguments;
    copy->parameters = source.parameters;
    if (source.left) copy->left = cloneExpression(*source.left);
    if (source.right) copy->right = cloneExpression(*source.right);
    for (const auto& argument : source.arguments)
        if (argument) copy->arguments.push_back(cloneExpression(*argument));
    for (const auto& child : source.body) {
        if (!child) continue;
        auto statement = std::make_unique<S>();
        statement->kind = child->kind;
        statement->location = child->location;
        statement->name = child->name;
        statement->annotation = child->annotation;
        statement->expression = child->expression
            ? cloneExpression(*child->expression) : nullptr;
        copy->body.push_back(std::move(statement));
    }
    return copy;
}

std::unique_ptr<S> contractFailureGuard(const E& condition) {
    auto guard = std::make_unique<S>();
    guard->kind = S::Kind::If;
    guard->location = condition.location;
    auto negated = std::make_unique<E>();
    negated->kind = E::Kind::Unary;
    negated->location = condition.location;
    negated->value = "!";
    negated->right = cloneExpression(condition);
    guard->condition = std::move(negated);

    auto failure = std::make_unique<S>();
    failure->kind = S::Kind::Expression;
    failure->location = condition.location;
    auto call = std::make_unique<E>();
    call->kind = E::Kind::Call;
    call->location = condition.location;
    call->left = std::make_unique<E>();
    call->left->kind = E::Kind::Identifier;
    call->left->location = condition.location;
    call->left->value = "abort";
    auto message = std::make_unique<E>();
    message->kind = E::Kind::String;
    message->location = condition.location;
    message->value = "Swan contract violation";
    call->arguments.push_back(std::move(message));
    failure->expression = std::move(call);
    guard->body.push_back(std::move(failure));
    return guard;
}

void lowerPostconditions(std::vector<std::unique_ptr<S>>& statements,
                         const std::vector<std::unique_ptr<E>>& conditions,
                         const std::string& returnType) {
    for (auto& statement : statements) {
        if (!statement) continue;
        if (statement->kind == S::Kind::Function) continue;
        if (statement->kind == S::Kind::Return) {
            auto wrapped = std::make_unique<S>();
            wrapped->kind = S::Kind::Block;
            wrapped->location = statement->location;
            const bool hasReturnValue = static_cast<bool>(statement->expression);
            if (hasReturnValue) {
                auto result = std::make_unique<S>();
                result->kind = S::Kind::Variable;
                result->location = statement->location;
                result->name = "result";
                result->annotation = returnType;
                result->bindingKind = S::BindingKind::Let;
                result->expression = std::move(statement->expression);
                wrapped->body.push_back(std::move(result));
            }
            for (const auto& condition : conditions)
                if (condition) wrapped->body.push_back(contractFailureGuard(*condition));
            auto returned = std::make_unique<S>();
            returned->kind = S::Kind::Return;
            returned->location = statement->location;
            if (hasReturnValue) {
                returned->expression = std::make_unique<E>();
                returned->expression->kind = E::Kind::Identifier;
                returned->expression->location = statement->location;
                returned->expression->value = "result";
            }
            wrapped->body.push_back(std::move(returned));
            statement = std::move(wrapped);
            continue;
        }
        lowerPostconditions(statement->body, conditions, returnType);
        lowerPostconditions(statement->alternative, conditions, returnType);
    }
}

} // namespace

Parser::Parser(std::vector<T> tokens)
    : tokens_(std::move(tokens)) {
    if (tokens_.empty() || tokens_.back().kind != K::EndOfFile) {
        T eof;
        eof.kind = K::EndOfFile;
        if (!tokens_.empty()) {
            eof.location = tokens_.back().endLocation;
        }
        tokens_.push_back(std::move(eof));
    }
}

const T& Parser::peek(std::size_t lookahead) const {
    const std::size_t index = current_ + lookahead;
    return tokens_[std::min(index, tokens_.size() - 1)];
}

const T& Parser::previous() const {
    return tokens_[current_ == 0 ? 0 : current_ - 1];
}

bool Parser::atEnd() const {
    return check(K::EndOfFile);
}

bool Parser::check(K kind) const {
    return peek().kind == kind;
}

bool Parser::match(K kind) {
    if (!check(kind)) {
        return false;
    }

    advance();
    return true;
}

const T& Parser::advance() {
    if (!atEnd()) {
        ++current_;
    }

    return previous();
}

const T& Parser::consume(K kind, const std::string& message) {
    if (check(kind)) {
        return advance();
    }

    report(message);
    return peek();
}

void Parser::report(const std::string& message) {
    diagnostics_.push_back({message, peek().location});
}

void Parser::skipSeparators() {
    while (check(K::Newline) || check(K::Semicolon)) {
        advance();
    }
}

void Parser::synchronize() {
    while (!atEnd()) {
        if (check(K::Dedent)) {
            return;
        }

        if (current_ > 0 && previous().kind == K::Newline) {
            return;
        }

        switch (peek().kind) {
        case K::KwLet:
        case K::KwVar:
        case K::KwConst:
        case K::KwFn:
        case K::KwFnThread:
        case K::KwIf:
        case K::KwGuard:
        case K::KwMatch:
        case K::KwWhile:
        case K::KwFor:
        case K::KwLoop:
        case K::KwReturn:
        case K::KwImport:
        case K::KwFrom:
        case K::KwExport:
        case K::KwType:
        case K::KwStruct:
        case K::KwEnum:
        case K::KwExtern:
            return;
        default:
            advance();
            break;
        }
    }
}

ParseResult Parser::parse() {
    ast::Program program;
    skipSeparators();

    while (!atEnd()) {
        const std::size_t start = current_;
        auto node = declaration();

        if (node) {
            const bool needsTerminator = !isBlockStatement(*node);
            program.statements.push_back(std::move(node));

            if (needsTerminator &&
                !check(K::Newline) &&
                !check(K::Semicolon) &&
                !atEnd()) {
                report("Expected end of statement");
            }
        }

        if (current_ == start) {
            report("Parser made no progress while parsing a declaration");
            advance();
        }

        if (!diagnostics_.empty() &&
            !check(K::Newline) &&
            !check(K::Dedent) &&
            !atEnd()) {
            synchronize();
        }

        skipSeparators();
    }

    return {std::move(program), std::move(diagnostics_)};
}

std::unique_ptr<S> Parser::declaration() {
    if (check(K::KwReserved)) {
        const std::string modifier = peek().lexeme;
        if (modifier == "static" || modifier == "inline" ||
            modifier == "final" || modifier == "pre" || modifier == "post") {
            advance();
            auto target = declaration();
            if (target) target->modifiers.push_back(modifier);
            return target;
        }
    }

    if (check(K::KwReserved)) {
        S::Visibility visibility = S::Visibility::Default;
        if (peek().lexeme == "public") visibility = S::Visibility::Public;
        else if (peek().lexeme == "internal") visibility = S::Visibility::Internal;
        else if (peek().lexeme == "protected") visibility = S::Visibility::Protected;
        else if (peek().lexeme == "private") visibility = S::Visibility::Private;
        if (visibility != S::Visibility::Default) {
            advance();
            auto member = declaration();
            if (member) member->visibility = visibility;
            return member;
        }
    }

    if (match(K::KwExtern)) {
        if (!match(K::KwFn)) {
            report("'extern' must be followed by 'fn'");
            synchronize();
            return nullptr;
        }

        return functionDeclaration(true);
    }

    if (check(K::KwReserved) && peek().lexeme == "async") {
        advance();

        bool isThread = false;
        if (match(K::KwFnThread)) {
            isThread = true;
        } else if (!match(K::KwFn)) {
            report("'async' must be followed by a function declaration");
            synchronize();
            return nullptr;
        }

        auto function = functionDeclaration();
        if (function) {
            function->isAsync = true;
            function->isThread = isThread;
        }
        return function;
    }

    if (match(K::KwLet)) {
        return variableDeclaration(S::BindingKind::Let);
    }

    if (match(K::KwVar)) {
        return variableDeclaration(S::BindingKind::Var);
    }

    if (match(K::KwConst)) {
        return variableDeclaration(S::BindingKind::Const);
    }

    if (match(K::KwFn) || match(K::KwFnThread)) {
        const bool isThread = previous().kind == K::KwFnThread;
        auto function = functionDeclaration();
        if (function) {
            function->isThread = isThread;
        }
        return function;
    }

    if (match(K::KwFrom)) {
        const T& fromToken = previous();
        auto node = std::make_unique<S>();
        node->kind = S::Kind::Import;
        node->location = fromToken.location;
        if (!check(K::Identifier)) {
            report("Expected module path after 'from'");
            return node;
        }
        node->name = advance().lexeme;
        while (match(K::Dot)) {
            if (!check(K::Identifier)) {
                report("Expected name after '.' in module path");
                break;
            }
            node->name += "." + advance().lexeme;
        }
        consume(K::KwImport, "Expected 'import' after module path");
        if (!check(K::Identifier)) {
            report("Expected at least one imported name");
            return node;
        }
        do {
            if (!check(K::Identifier)) {
                report("Expected imported name");
                break;
            }
            node->parameters.push_back(advance().lexeme);
        } while (match(K::Comma));
        return node;
    }

    if (match(K::KwImport)) {
        return simpleDeclaration(S::Kind::Import);
    }

    if (match(K::KwExport)) {
        return simpleDeclaration(S::Kind::Export);
    }

    if (match(K::KwType)) {
        return simpleDeclaration(S::Kind::Type);
    }

    if (match(K::KwStruct)) {
        return simpleDeclaration(S::Kind::Struct);
    }

    if (check(K::KwReserved) &&
        (peek().lexeme == "class" ||
         peek().lexeme == "union" ||
         peek().lexeme == "root")) {
        const std::string aggregateKind = advance().lexeme;
        auto aggregate = simpleDeclaration(S::Kind::Struct);
        if (aggregate) {
            aggregate->annotation = aggregateKind;
        }
        return aggregate;
    }

    if (match(K::KwEnum)) {
        return simpleDeclaration(S::Kind::Enum);
    }

    if (check(K::KwReserved) && peek().lexeme == "namespace") {
        advance();
        return simpleDeclaration(S::Kind::Namespace);
    }

    if (check(K::KwReserved) && peek().lexeme == "trait") {
        advance();
        return simpleDeclaration(S::Kind::Trait);
    }

    if (check(K::KwReserved) && peek().lexeme == "impl") {
        advance();
        return simpleDeclaration(S::Kind::Impl);
    }

    if (check(K::KwReserved) && peek().lexeme == "operator") {
        advance();
        return operatorDeclaration();
    }

    return statement();
}

bool Parser::consumeTypeGreater() {
    if (check(K::Greater)) {
        advance();
        return true;
    }

    const T& token = peek();
    std::array<T, 4> closingTokens{};
    std::size_t closingTokenCount = 0;

    std::size_t closingCount = 0;
    bool hasAssignment = false;

    switch (token.kind) {
    case K::GreaterEqual:
        closingCount = 1;
        hasAssignment = true;
        break;
    case K::ShiftRight:
        closingCount = 2;
        break;
    case K::ShiftRightUnsigned:
        closingCount = 3;
        break;
    case K::ShiftRightEqual:
        closingCount = 2;
        hasAssignment = true;
        break;
    default:
        report("Expected '>' after generic type arguments");
        return false;
    }

    for (std::size_t index = 0; index < closingCount; ++index) {
        SourceLocation location = token.location;
        location.offset += index;
        location.column += index;

        SourceLocation endLocation = location;
        ++endLocation.offset;
        ++endLocation.column;

        closingTokens[closingTokenCount++] = {K::Greater, ">", location, endLocation};
    }

    if (hasAssignment) {
        SourceLocation location = token.location;
        location.offset += closingCount;
        location.column += closingCount;

        SourceLocation endLocation = location;
        ++endLocation.offset;
        ++endLocation.column;

        closingTokens[closingTokenCount++] = {K::Equal, "=", location, endLocation};
    }

    tokens_[current_] = std::move(closingTokens[0]);
    tokens_.insert(
        tokens_.begin() + static_cast<std::ptrdiff_t>(current_ + 1),
        std::make_move_iterator(closingTokens.begin() + 1),
        std::make_move_iterator(closingTokens.begin() + closingTokenCount)
    );
    advance();
    return true;
}

bool Parser::looksLikeGenericCall() const {
    if (!check(K::Less)) return false;

    int depth = 0;
    for (std::size_t index = current_; index < tokens_.size(); ++index) {
        const K kind = tokens_[index].kind;
        switch (kind) {
        case K::Less:
            ++depth;
            break;
        case K::Greater:
        case K::GreaterEqual:
            --depth;
            break;
        case K::ShiftRight:
        case K::ShiftRightEqual:
            depth -= 2;
            break;
        case K::ShiftRightUnsigned:
            depth -= 3;
            break;
        case K::Newline:
        case K::Semicolon:
        case K::Dedent:
        case K::EndOfFile:
            return false;
        default:
            break;
        }

        if (depth <= 0) {
            // A generic argument list is only unambiguous as a call when the
            // closing angle token is immediately followed by an argument list.
            return index + 1 < tokens_.size() &&
                   tokens_[index + 1].kind == K::LeftParen;
        }
    }
    return false;
}

std::string Parser::typeAnnotation() {
    if (match(K::LeftParen)) {
        std::vector<std::string> elements;
        if (!check(K::RightParen)) {
            do {
                const std::size_t before = current_;
                elements.push_back(typeAnnotation());
                if (current_ == before) {
                    report("Expected tuple type element");
                    break;
                }
            } while (match(K::Comma) && !check(K::RightParen));
        }
        consume(K::RightParen, "Expected ')' after tuple type");
        std::string tuple = "(";
        for (std::size_t i = 0; i < elements.size(); ++i) {
            if (i) tuple += ",";
            tuple += elements[i];
        }
        tuple += ")";
        if (match(K::Question)) tuple += "?";
        return tuple;
    }

    if (!isTypeToken(peek().kind)) {
        report("Expected type name");
        return {};
    }

    std::string name = advance().lexeme;

    while (match(K::Dot)) {
        if (!isTypeToken(peek().kind)) {
            report("Expected a type name after '.'");
            break;
        }
        name += ".";
        name += advance().lexeme;
    }

    if (match(K::Less)) {
        std::vector<std::string> arguments;

        if (check(K::Greater) || check(K::ShiftRight) ||
            check(K::ShiftRightUnsigned) || check(K::GreaterEqual) ||
            check(K::ShiftRightEqual)) {
            report("Generic type argument lists cannot be empty");
        } else {
            do {
                const std::size_t before = current_;
                arguments.push_back(typeAnnotation());

                if (current_ == before) {
                    report("Expected generic type argument");
                    break;
                }
            } while (match(K::Comma));
        }

        consumeTypeGreater();

        name += "<";
        for (std::size_t index = 0; index < arguments.size(); ++index) {
            if (index != 0) {
                name += ",";
            }
            name += arguments[index];
        }
        name += ">";
    }

    while (match(K::LeftBracket)) {
        consume(K::RightBracket, "Expected ']' in array type");
        name += "[]";
    }

    if (match(K::Question)) {
        name += "?";
    }

    return name;
}

std::unique_ptr<S> Parser::variableDeclaration(S::BindingKind bindingKind) {
    auto node = std::make_unique<S>();
    node->kind = S::Kind::Variable;
    node->location = previous().location;
    node->bindingKind = bindingKind;

    if (check(K::LeftParen) || check(K::LeftBracket)) {
        node->pattern = pattern();
    } else if (check(K::Identifier)) {
        node->name = advance().lexeme;
    } else {
        consume(K::Identifier, "Expected variable name or destructuring pattern");
    }

    if (!node->pattern && (peek().kind == K::LeftParen ||
        (isTypeToken(peek().kind) &&
         (peek(1).kind == K::Equal ||
          peek(1).kind == K::Less ||
          peek(1).kind == K::Question ||
          peek(1).kind == K::LeftBracket ||
          peek(1).kind == K::Dot)))) {
        node->annotation = typeAnnotation();
    } else if (!node->pattern && match(K::QuestionQuestion)) {
        node->annotation = "optional";
    }

    if (match(K::Equal)) {
        node->expression = expression();
    } else {
        report("Expected '=' and an initializer");
    }

    return node;
}

std::unique_ptr<S> Parser::ifStatement() {
    auto node = std::make_unique<S>();
    node->kind = S::Kind::If;
    node->location = previous().location;
    node->condition = expression();
    node->body = block();

    skipSeparators();

    if (match(K::KwElse)) {
        if (match(K::KwIf)) {
            auto nested = ifStatement();
            if (nested) {
                node->alternative.push_back(std::move(nested));
            }
        } else {
            node->alternative = block();
        }
    }

    return node;
}

std::unique_ptr<S> Parser::guardStatement() {
    auto node = std::make_unique<S>();
    node->kind = S::Kind::Guard;
    node->location = previous().location;
    node->condition = expression();
    node->body = block();

    skipSeparators();

    if (match(K::KwElse)) {
        node->alternative = block();
    } else {
        report("Expected 'else' after guard body");
    }

    return node;
}

std::unique_ptr<S> Parser::matchStatement() {
    auto node = std::make_unique<S>();
    node->kind = S::Kind::Match;
    node->location = previous().location;
    node->expression = expression();

    skipSeparators();
    consume(K::Indent, "Expected an indented match body");
    skipSeparators();

    while (!atEnd() && !check(K::Dedent)) {
        if (!(check(K::KwReserved) && peek().lexeme == "case")) {
            report("Expected 'case' in match body");
            synchronize();

            if (check(K::Newline)) {
                skipSeparators();
            } else if (!check(K::Dedent) && !atEnd()) {
                advance();
            }
            continue;
        }

        auto arm = std::make_unique<S>();
        arm->kind = S::Kind::MatchArm;
        arm->location = advance().location;
        arm->pattern = expression();

        if (match(K::KwIf)) {
            arm->condition = expression();
        }

        skipSeparators();
        arm->body = block();
        node->body.push_back(std::move(arm));
        skipSeparators();
    }

    consume(K::Dedent, "Expected end of match body");
    return node;
}

std::unique_ptr<S> Parser::tryStatement() {
    auto node = std::make_unique<S>();
    node->kind = S::Kind::Try;
    node->location = previous().location;
    node->body = block();

    skipSeparators();
    while (check(K::KwReserved) && peek().lexeme == "catch") {
        auto handler = std::make_unique<S>();
        handler->kind = S::Kind::Catch;
        handler->location = advance().location;

        if (!check(K::Newline) && !check(K::Indent) &&
            !check(K::Dedent) && !atEnd()) {
            if (isTypeStart(peek().kind)) {
                const std::size_t before = current_;
                const std::string first = typeAnnotation();
                if (isTypeStart(peek().kind) &&
                    (peek().kind == K::Identifier || peek().kind == K::KwReserved)) {
                    handler->name = first;
                    handler->annotation = typeAnnotation();
                } else {
                    handler->annotation = first;
                }
                if (current_ == before) report("Expected catch type or binding");
            }
        }

        handler->body = block();
        node->alternative.push_back(std::move(handler));
        skipSeparators();
    }

    if (node->alternative.empty()) {
        report("A try block must be followed by at least one catch clause");
    }
    return node;
}

std::unique_ptr<S> Parser::operatorDeclaration() {
    static const auto isOperatorToken = [](K kind) {
        switch (kind) {
        case K::Plus: case K::Minus: case K::Star: case K::Slash:
        case K::Percent: case K::Power: case K::IntegerDivide:
        case K::EqualEqual: case K::BangEqual: case K::Less:
        case K::LessEqual: case K::Greater: case K::GreaterEqual:
        case K::Spaceship: case K::Ampersand: case K::Pipe:
        case K::Caret: case K::Tilde: case K::ShiftLeft:
        case K::ShiftRight: case K::ShiftRightUnsigned:
        case K::AndAnd: case K::OrOr: case K::LogicalXor:
        case K::Range: case K::RangeInclusive: case K::RangeExclusive:
        case K::CustomOperator:
            return true;
        default:
            return false;
        }
    };
    if (!isOperatorToken(peek().kind)) {
        report("Expected an operator symbol after 'operator'");
        synchronize();
        return nullptr;
    }
    return functionDeclaration(false, true);
}

std::unique_ptr<S> Parser::whileStatement() {
    auto node = std::make_unique<S>();
    node->kind = S::Kind::While;
    node->location = previous().location;
    node->condition = expression();
    node->body = block();
    if (match(K::KwThen)) node->alternative = block();
    return node;
}

std::unique_ptr<S> Parser::loopStatement() {
    auto node = std::make_unique<S>();
    node->kind = S::Kind::Loop;
    node->location = previous().location;
    node->body = block();
    return node;
}

std::unique_ptr<S> Parser::blockStatement() {
    auto node = std::make_unique<S>();
    node->kind = S::Kind::Block;
    node->location = previous().location;
    node->body = block();
    return node;
}

std::unique_ptr<S> Parser::forStatement() {
    auto node = std::make_unique<S>();
    node->kind = S::Kind::For;
    node->location = previous().location;

    if (check(K::Identifier)) {
        node->name = advance().lexeme;
    } else if (check(K::LeftParen) || check(K::LeftBracket)) {
        node->pattern = pattern();
    } else {
        report("Expected loop variable or destructuring pattern");
    }

    if (match(K::KwIn)) {
        node->annotation = "in";
        node->expression = expression();

        if (match(K::KwUpto)) {
            node->annotation = "range";
            node->condition = expression();
        }
    } else {
        report("Expected 'in' after loop variable");
    }

    node->body = block();
    return node;
}

void Parser::genericParameters(ast::Stmt& declaration) {
    if (!match(K::Less)) return;

    if (check(K::Greater)) {
        report("Generic parameter lists cannot be empty");
        consumeTypeGreater();
        return;
    }

    do {
        if (!check(K::Identifier)) {
            report("Expected generic parameter name");
            break;
        }

        ast::Stmt::GenericParameter parameter;
        parameter.name = advance().lexeme;

        if (std::any_of(declaration.genericParameters.begin(),
                        declaration.genericParameters.end(),
                        [&](const auto& existing) { return existing.name == parameter.name; })) {
            report("Duplicate generic parameter '" + parameter.name + "'");
        }

        // Example: fn compare<T is Comparable>(left T, right T)
        if (check(K::KwReserved) && peek().lexeme == "is") {
            advance();
            if (!isTypeStart(peek().kind)) {
                report("Expected a constraint name after 'is'");
            } else {
                parameter.constraints.push_back(typeAnnotation());
            }
            while (match(K::Ampersand)) {
                if (!isTypeStart(peek().kind)) {
                    report("Expected a constraint after '&'");
                    break;
                }
                parameter.constraints.push_back(typeAnnotation());
            }
        }

        declaration.genericParameters.push_back(std::move(parameter));
    } while (match(K::Comma));

    consumeTypeGreater();
}

std::unique_ptr<S> Parser::functionDeclaration(bool isExtern, bool isOperator) {
    auto node = std::make_unique<S>();
    node->kind = S::Kind::Function;
    node->location = previous().location;
    node->isExtern = isExtern;
    node->isOperator = isOperator;

    if (isOperator) {
        node->operatorSymbol = advance().lexeme;
        node->name = "operator" + node->operatorSymbol;
    } else if (check(K::Identifier) ||
        (check(K::KwReserved) &&
         (peek().lexeme == "init" ||
          peek().lexeme == "deinit" ||
          peek().lexeme == "operator"))) {
        node->name = advance().lexeme;
    } else {
        consume(K::Identifier, "Expected function name");
    }

    genericParameters(*node);

    consume(K::LeftParen, "Expected '(' after function name");

    if (!check(K::RightParen)) {
        bool sawDefaultParameter = false;
        do {
            if (!check(K::Identifier)) {
                report("Expected parameter name");
                break;
            }

            std::string parameter = advance().lexeme;
            const bool duplicateParameter = std::any_of(
                node->parameters.begin(), node->parameters.end(),
                [&](const std::string& existing) {
                    const std::size_t separator = existing.find(':');
                    return existing.substr(0, separator) == parameter;
                }
            );
            if (duplicateParameter) {
                report("Duplicate function parameter '" + parameter + "'");
            }

            if (isTypeStart(peek().kind)) {
                parameter += ":" + typeAnnotation();
            } else {
                report("Expected parameter type");
            }

            std::unique_ptr<E> defaultValue;
            if (match(K::Equal)) {
                sawDefaultParameter = true;
                defaultValue = expression();
            } else if (sawDefaultParameter) {
                report("Required parameter cannot follow a default parameter");
            }

            node->parameters.push_back(std::move(parameter));
            node->parameterDefaults.push_back(std::move(defaultValue));
        } while (match(K::Comma) && !check(K::RightParen));
    }

    consume(K::RightParen, "Expected ')' after parameters");

    if (match(K::Arrow)) {
        if (isTypeStart(peek().kind)) {
            node->annotation = typeAnnotation();
        } else {
            report("Expected return type after '->'");
        }
    }

    if (!isExtern && aggregateMode_ != 3) {
        node->body = block();
        std::vector<std::unique_ptr<E>> requiresConditions;
        std::vector<std::unique_ptr<E>> ensuresConditions;
        bool sawEnsures = false;
        std::size_t clauseCount = 0;
        while (clauseCount < node->body.size() && node->body[clauseCount] &&
               (node->body[clauseCount]->kind == S::Kind::Requires ||
                node->body[clauseCount]->kind == S::Kind::Ensures)) {
            auto clause = std::move(node->body[clauseCount]);
            if (clause->kind == S::Kind::Requires) {
                if (sawEnsures)
                    report("'requires' clauses must appear before 'ensures' clauses");
                if (clause->condition)
                    requiresConditions.push_back(std::move(clause->condition));
            } else {
                sawEnsures = true;
                if (clause->condition)
                    ensuresConditions.push_back(std::move(clause->condition));
            }
            ++clauseCount;
        }
        node->body.erase(node->body.begin(),
                         node->body.begin() + static_cast<std::ptrdiff_t>(clauseCount));

        std::vector<std::unique_ptr<S>> loweredRequires;
        loweredRequires.reserve(requiresConditions.size());
        for (const auto& condition : requiresConditions)
            if (condition) loweredRequires.push_back(contractFailureGuard(*condition));
        loweredRequires.insert(loweredRequires.end(),
            std::make_move_iterator(node->body.begin()),
            std::make_move_iterator(node->body.end()));
        node->body = std::move(loweredRequires);

        if (!ensuresConditions.empty()) {
            lowerPostconditions(node->body, ensuresConditions, node->annotation);
            if (node->annotation.empty() || node->annotation == "void" ||
                node->annotation == "Void") {
                for (const auto& condition : ensuresConditions)
                    if (condition) node->body.push_back(contractFailureGuard(*condition));
            }
        }
    }

    return node;
}

std::unique_ptr<S> Parser::returnStatement() {
    auto node = std::make_unique<S>();
    node->kind = S::Kind::Return;
    node->location = previous().location;

    if (!check(K::Newline) &&
        !check(K::Dedent) &&
        !check(K::Semicolon) &&
        !atEnd()) {
        node->expression = expression();
    }

    return node;
}

std::unique_ptr<S> Parser::simpleDeclaration(S::Kind kind) {
    auto node = std::make_unique<S>();
    node->kind = kind;
    node->location = previous().location;

    if (check(K::Identifier) || check(K::String)) {
        node->name = advance().lexeme;
        if (kind == S::Kind::Import || kind == S::Kind::Export) {
            while (match(K::Dot)) {
                if (!check(K::Identifier)) {
                    report("Expected name after '.' in import path");
                    break;
                }
                node->name += "." + advance().lexeme;
            }
            if (kind == S::Kind::Import &&
                check(K::KwReserved) && peek().lexeme == "as") {
                advance();
                if (check(K::Identifier)) node->annotation = advance().lexeme;
                else report("Expected import alias after 'as'");
            }
        }
    } else {
        report("Expected declaration name");
    }

    if (kind == S::Kind::Struct || kind == S::Kind::Enum ||
        kind == S::Kind::Trait || kind == S::Kind::Type) {
        genericParameters(*node);
    }

    if (kind == S::Kind::Impl) {
        if (!match(K::KwFor)) {
            report("Expected 'for' between trait and implementing type");
        } else {
            node->annotation = typeAnnotation();
        }
        node->body = block();
    } else if (kind == S::Kind::Type) {
        if (match(K::Equal)) {
            node->annotation = typeAnnotation();
        } else {
            report("Expected '=' and aliased type");
        }
    } else if (kind == S::Kind::Struct || kind == S::Kind::Enum ||
               kind == S::Kind::Block || kind == S::Kind::Namespace ||
               kind == S::Kind::Trait) {
        const int oldMode = aggregateMode_;
        aggregateMode_ = kind == S::Kind::Struct ? 1 :
                         kind == S::Kind::Enum ? 2 :
                         kind == S::Kind::Trait ? 3 : 0;
        node->body = block();
        aggregateMode_ = oldMode;
    }

    return node;
}

std::vector<std::unique_ptr<S>> Parser::block() {
    std::vector<std::unique_ptr<S>> statements;

    if (match(K::Newline)) {
        skipSeparators();
    }

    if (!match(K::Indent)) {
        report("Expected an indented block");
        return statements;
    }

    skipSeparators();

    while (!atEnd() && !check(K::Dedent)) {
        const std::size_t before = current_;
        auto item = declaration();

        if (item) {
            const bool needsTerminator = !isBlockStatement(*item);
            statements.push_back(std::move(item));

            if (needsTerminator &&
                !check(K::Newline) &&
                !check(K::Semicolon) &&
                !check(K::Dedent) &&
                !atEnd()) {
                report("Expected end of statement");
            }
        }

        if (current_ == before) {
            report("Could not parse block statement");
            if (!atEnd() && !check(K::Dedent)) {
                advance();
            }
        }

        if (!diagnostics_.empty() &&
            !check(K::Newline) &&
            !check(K::Dedent) &&
            !atEnd()) {
            synchronize();
        }

        skipSeparators();
    }

    if (check(K::Dedent)) {
        advance();
    } else {
        report("Expected end of indented block");
    }

    return statements;
}

std::unique_ptr<S> Parser::statement() {
    if (match(K::KwThen)) {
        // A then-prefixed bare binding is a concise sequential declaration:
        // "then final = compute()" is equivalent to "then let final = compute()".
        if (check(K::Identifier) && peek(1).kind == K::Equal)
            return variableDeclaration(S::BindingKind::Let);
        return statement();
    }

    if (match(K::KwRequires) || match(K::KwEnsures)) {
        auto clause = std::make_unique<S>();
        clause->kind = previous().kind == K::KwRequires
            ? S::Kind::Requires : S::Kind::Ensures;
        clause->location = previous().location;
        clause->condition = expression();
        return clause;
    }

    if (aggregateMode_ == 1 && check(K::Identifier)) {
        auto node = std::make_unique<S>();
        node->kind = S::Kind::Field;
        node->location = peek().location;
        node->name = advance().lexeme;

        if (isTypeStart(peek().kind)) {
            node->annotation = typeAnnotation();
        } else {
            report("Expected field type");
        }

        if (match(K::Equal)) {
            node->expression = expression();
        }

        return node;
    }

    if (aggregateMode_ == 2 && check(K::Identifier)) {
        auto node = std::make_unique<S>();
        node->kind = S::Kind::Variant;
        node->location = peek().location;
        node->name = advance().lexeme;

        if (match(K::LeftParen)) {
            if (!check(K::RightParen)) {
                do {
                    if (!check(K::Identifier)) {
                        report("Expected enum payload field name");
                        break;
                    }

                    std::string payload = advance().lexeme;

                    if (!isTypeToken(peek().kind)) {
                        report("Expected enum payload field type");
                        break;
                    }

                    payload += ":" + typeAnnotation();
                    node->parameters.push_back(std::move(payload));
                } while (match(K::Comma) && !check(K::RightParen));
            }

            consume(K::RightParen, "Expected ')' after enum payload fields");
        }

        return node;
    }

    if (match(K::KwIf)) {
        return ifStatement();
    }

    if (match(K::KwLoop)) {
        return loopStatement();
    }

    if (match(K::KwBlock)) {
        return blockStatement();
    }

    if (match(K::KwGuard)) {
        return guardStatement();
    }

    if (match(K::KwMatch)) {
        return matchStatement();
    }

    if (check(K::KwReserved) && peek().lexeme == "try") {
        advance();
        return tryStatement();
    }

    if (match(K::KwWhile)) {
        return whileStatement();
    }

    if (match(K::KwFor)) {
        return forStatement();
    }

    if (match(K::KwReturn)) {
        return returnStatement();
    }

    if (check(K::KwReserved) && peek().lexeme == "switch") {
        advance();
        return matchStatement();
    }

    if (match(K::KwBreak) || match(K::KwContinue)) {
        auto node = std::make_unique<S>();
        node->kind = S::Kind::Expression;
        node->location = previous().location;

        auto value = std::make_unique<E>();
        value->kind = E::Kind::Identifier;
        value->location = previous().location;
        value->value = previous().lexeme;
        node->expression = std::move(value);
        return node;
    }

    if (check(K::KwReserved) && peek().lexeme == "pass") {
        auto node = std::make_unique<S>();
        node->kind = S::Kind::Expression;
        node->location = advance().location;

        auto value = std::make_unique<E>();
        value->kind = E::Kind::Null;
        value->location = node->location;
        node->expression = std::move(value);
        return node;
    }

    auto node = std::make_unique<S>();
    node->kind = S::Kind::Expression;
    node->location = peek().location;
    node->expression = expression();
    return node;
}

std::unique_ptr<E> Parser::binary(
    std::unique_ptr<E> left,
    const T& operation,
    std::unique_ptr<E> right
) {
    auto node = std::make_unique<E>();
    node->kind = E::Kind::Binary;
    node->location = operation.location;
    node->value = operation.lexeme;
    node->left = std::move(left);
    node->right = std::move(right);
    return node;
}

std::unique_ptr<E> Parser::expression() {
    return assignment();
}

std::unique_ptr<E> Parser::assignment() {
    auto left = logicalCoalesce();

    if (!isAssignmentOperator(peek().kind)) {
        return left;
    }

    const T operation = advance();
    auto right = assignment();

    auto node = std::make_unique<E>();
    node->kind = E::Kind::Assignment;
    node->location = operation.location;
    node->value = operation.lexeme;
    node->left = std::move(left);
    node->right = std::move(right);
    return node;
}

std::unique_ptr<E> Parser::logicalCoalesce() {
    auto value = logicalOr();
    if (match(K::QuestionQuestion)) {
        const T operation = previous();
        value = binary(std::move(value), operation, logicalCoalesce());
    }
    return value;
}

std::unique_ptr<E> Parser::logicalOr() {
    auto value = logicalXor();

    while (match(K::OrOr) ||
           ((check(K::KwReserved) || check(K::Identifier)) &&
            peek().lexeme == "or" && (advance(), true))) {
        const T operation = previous();
        value = binary(std::move(value), operation, logicalXor());
    }

    return value;
}

std::unique_ptr<E> Parser::logicalXor() {
    auto value = logicalAnd();

    while (match(K::LogicalXor)) {
        const T operation = previous();
        value = binary(std::move(value), operation, logicalAnd());
    }

    return value;
}

std::unique_ptr<E> Parser::logicalAnd() {
    auto value = bitwiseOr();

    while (match(K::AndAnd) ||
           ((check(K::KwReserved) || check(K::Identifier)) &&
            peek().lexeme == "and" && (advance(), true))) {
        const T operation = previous();
        value = binary(std::move(value), operation, bitwiseOr());
    }

    return value;
}

std::unique_ptr<E> Parser::bitwiseOr() {
    auto value = bitwiseXor();

    while (match(K::Pipe)) {
        const T operation = previous();
        value = binary(std::move(value), operation, bitwiseXor());
    }

    return value;
}

std::unique_ptr<E> Parser::bitwiseXor() {
    auto value = bitwiseAnd();

    while (match(K::Caret)) {
        const T operation = previous();
        value = binary(std::move(value), operation, bitwiseAnd());
    }

    return value;
}

std::unique_ptr<E> Parser::bitwiseAnd() {
    auto value = equality();

    while (match(K::Ampersand)) {
        const T operation = previous();
        value = binary(std::move(value), operation, equality());
    }

    return value;
}

std::unique_ptr<E> Parser::equality() {
    auto value = comparison();

    while (match(K::EqualEqual) || match(K::BangEqual)) {
        const T operation = previous();
        value = binary(std::move(value), operation, comparison());
    }

    return value;
}

std::unique_ptr<E> Parser::comparison() {
    auto value = shift();

    while (match(K::Less) ||
           match(K::LessEqual) ||
           match(K::Greater) ||
           match(K::GreaterEqual) ||
           match(K::Spaceship) ||
           match(K::Range) ||
           match(K::RangeInclusive) ||
           match(K::RangeExclusive) ||
           match(K::KwIn) ||
           (check(K::KwReserved) &&
            (peek().lexeme == "is" || peek().lexeme == "as") &&
            (advance(), true))) {
        const T operation = previous();
        std::unique_ptr<E> right;
        if (operation.lexeme == "is" || operation.lexeme == "as") {
            right = std::make_unique<E>();
            right->kind = E::Kind::Identifier;
            right->location = peek().location;
            right->value = typeAnnotation();
        } else {
            right = shift();
        }
        value = binary(std::move(value), operation, std::move(right));
    }

    return value;
}

std::unique_ptr<E> Parser::shift() {
    auto value = term();

    while (match(K::ShiftLeft) ||
           match(K::ShiftRight) ||
           match(K::ShiftRightUnsigned)) {
        const T operation = previous();
        value = binary(std::move(value), operation, term());
    }

    return value;
}

std::unique_ptr<E> Parser::term() {
    auto value = factor();

    while (match(K::Plus) || match(K::Minus)) {
        const T operation = previous();
        value = binary(std::move(value), operation, factor());
    }

    return value;
}

std::unique_ptr<E> Parser::factor() {
    auto value = unary();

    while (match(K::Star) ||
           match(K::Slash) ||
           match(K::Percent) ||
           match(K::IntegerDivide)) {
        const T operation = previous();
        value = binary(std::move(value), operation, unary());
    }

    return value;
}

std::unique_ptr<E> Parser::unary() {
    if (match(K::Bang) || match(K::Minus) || match(K::Tilde) ||
        match(K::Plus) || match(K::PlusPlus) || match(K::MinusMinus)) {
        const T operation = previous();

        auto node = std::make_unique<E>();
        node->kind = E::Kind::Unary;
        node->location = operation.location;
        node->value = operation.lexeme;
        node->right = unary();
        return node;
    }

    if (check(K::KwReserved) || check(K::Identifier)) {
        const std::string& keyword = peek().lexeme;
        const bool prefixOperator =
            keyword == "not" ||
            keyword == "await" ||
            keyword == "try" ||
            keyword == "cast" ||
            keyword == "throw" ||
            keyword == "rethrow" ||
            keyword == "new" ||
            keyword == "alloc";

        if (prefixOperator) {
            const T operation = advance();

            auto node = std::make_unique<E>();
            node->kind = E::Kind::Unary;
            node->location = operation.location;
            node->value = operation.lexeme;
            // rethrow propagates the active exception and has no operand.
            if (operation.lexeme != "rethrow")
                node->right = unary();
            return node;
        }
    }

    return power();
}

std::unique_ptr<E> Parser::power() {
    auto value = postfix();

    if (match(K::Power)) {
        const T operation = previous();
        value = binary(std::move(value), operation, unary());
    }

    return value;
}

std::unique_ptr<E> Parser::postfix() {
    auto value = primary();

    for (;;) {
        std::vector<std::string> explicitTypeArguments;
        if (check(K::Less) && looksLikeGenericCall()) {
            advance();
            if (check(K::Greater) || check(K::ShiftRight) ||
                check(K::ShiftRightUnsigned) || check(K::GreaterEqual) ||
                check(K::ShiftRightEqual)) {
                report("Generic call argument lists cannot be empty");
            } else {
                do {
                    const std::size_t before = current_;
                    explicitTypeArguments.push_back(typeAnnotation());
                    if (current_ == before) {
                        report("Expected explicit generic type argument");
                        break;
                    }
                } while (match(K::Comma));
            }
            consumeTypeGreater();
        }

        if (match(K::LeftParen)) {
            auto call = std::make_unique<E>();
            call->kind = E::Kind::Call;
            call->location = previous().location;
            call->left = std::move(value);
            call->typeArguments = std::move(explicitTypeArguments);

            if (!check(K::RightParen)) {
                do {
                    call->arguments.push_back(expression());
                } while (match(K::Comma) && !check(K::RightParen));
            }

            consume(K::RightParen, "Expected ')' after call arguments");
            value = std::move(call);
            continue;
        }

        if (match(K::Dot) || match(K::QuestionDot)) {
            const T operation = previous();

            auto member = std::make_unique<E>();
            member->kind = E::Kind::Member;
            member->location = operation.location;
            member->left = std::move(value);

            if (check(K::Identifier) || check(K::KwReserved)) {
                member->value = advance().lexeme;
            } else {
                consume(K::Identifier, "Expected member name");
            }

            member->isOptionalAccess = operation.kind == K::QuestionDot;

            value = std::move(member);
            continue;
        }

        if (match(K::LeftBracket) || match(K::QuestionLeftBracket)) {
            const T operation = previous();

            auto index = std::make_unique<E>();
            index->kind = E::Kind::Index;
            index->location = operation.location;
            index->left = std::move(value);
            index->right = expression();

            consume(K::RightBracket, "Expected ']' after index expression");

            index->isOptionalAccess = operation.kind == K::QuestionLeftBracket;

            value = std::move(index);
            continue;
        }

        if (match(K::PlusPlus) || match(K::MinusMinus)) {
            const T operation = previous();

            auto postfix = std::make_unique<E>();
            postfix->kind = E::Kind::Unary;
            postfix->location = operation.location;
            postfix->value = "post" + operation.lexeme;
            postfix->left = std::move(value);
            value = std::move(postfix);
            continue;
        }

        break;
    }

    return value;
}

std::unique_ptr<E> Parser::pattern() {
    const T token = peek();
    if (match(K::Identifier) || match(K::KwSelf)) {
        auto identifier = std::make_unique<E>();
        identifier->kind = E::Kind::Identifier;
        identifier->location = token.location;
        identifier->value = token.lexeme;
        return identifier;
    }

    if (match(K::LeftParen) || match(K::LeftBracket)) {
        const bool tuple = token.kind == K::LeftParen;
        const K closing = tuple ? K::RightParen : K::RightBracket;
        auto composite = std::make_unique<E>();
        composite->kind = tuple ? E::Kind::Tuple : E::Kind::Array;
        composite->location = token.location;
        if (!check(closing)) {
            do {
                const std::size_t before = current_;
                auto element = pattern();
                if (element) composite->arguments.push_back(std::move(element));
                if (current_ == before) {
                    report("Expected binding in destructuring pattern");
                    break;
                }
            } while (match(K::Comma) && !check(closing));
        }
        consume(closing, tuple ? "Expected ')' after tuple pattern" :
                                 "Expected ']' after array pattern");
        return composite;
    }

    report("Expected identifier, tuple, or array destructuring pattern");
    return nullptr;
}

std::unique_ptr<E> Parser::lambdaExpression() {
    const T start = consume(K::KwFn, "Expected 'fn' for lambda expression");
    auto node = std::make_unique<E>();
    node->kind = E::Kind::Lambda;
    node->location = start.location;

    consume(K::LeftParen, "Expected '(' after lambda 'fn'");
    if (!check(K::RightParen)) {
        do {
            if (!check(K::Identifier)) {
                report("Expected lambda parameter name");
                break;
            }
            std::string parameter = advance().lexeme;
            if (std::any_of(node->parameters.begin(), node->parameters.end(),
                [&](const std::string& existing) {
                    const std::size_t separator = existing.find(':');
                    return existing.substr(0, separator) == parameter;
                })) {
                report("Duplicate lambda parameter '" + parameter + "'");
            }
            if (isTypeStart(peek().kind)) {
                parameter += ":" + typeAnnotation();
            }
            node->parameters.push_back(std::move(parameter));
        } while (match(K::Comma) && !check(K::RightParen));
    }
    consume(K::RightParen, "Expected ')' after lambda parameters");

    if (match(K::Arrow)) {
        node->value = typeAnnotation();
    }

    if (match(K::FatArrow)) {
        node->left = expression();
    } else {
        node->body = block();
        if (node->body.empty()) {
            report("A block-bodied lambda must contain at least one statement");
        }
    }
    return node;
}

std::unique_ptr<E> Parser::primary() {
    const T token = peek();

    if (check(K::KwFn)) {
        return lambdaExpression();
    }

    switch (token.kind) {
    case K::Identifier:
    case K::KwSelf:
    case K::KwReserved: {
        advance();

        auto node = std::make_unique<E>();
        node->kind = E::Kind::Identifier;
        node->location = token.location;
        node->value = token.lexeme;
        return node;
    }

    case K::Integer:
    case K::Float:
    case K::String: {
        advance();

        auto node = std::make_unique<E>();
        node->kind = token.kind == K::Integer ? E::Kind::Integer :
                     token.kind == K::Float ? E::Kind::Float :
                     E::Kind::String;
        node->location = token.location;
        node->value = token.lexeme;
        return node;
    }

    case K::KwTrue:
    case K::KwFalse:
    case K::Question: {
        advance();

        auto node = std::make_unique<E>();
        node->kind = E::Kind::Boolean;
        node->location = token.location;
        node->value = token.lexeme;
        return node;
    }

    case K::KwNull: {
        advance();

        auto node = std::make_unique<E>();
        node->kind = E::Kind::Null;
        node->location = token.location;
        node->value = token.lexeme;
        return node;
    }

    case K::LeftParen: {
        advance();

        if (match(K::RightParen)) {
            auto emptyTuple = std::make_unique<E>();
            emptyTuple->kind = E::Kind::Tuple;
            emptyTuple->location = token.location;
            return emptyTuple;
        }

        auto first = expression();
        if (match(K::Comma)) {
            auto tuple = std::make_unique<E>();
            tuple->kind = E::Kind::Tuple;
            tuple->location = token.location;
            if (first) tuple->arguments.push_back(std::move(first));
            while (!check(K::RightParen) && !atEnd()) {
                const std::size_t before = current_;
                tuple->arguments.push_back(expression());
                if (current_ == before) break;
                if (!match(K::Comma)) break;
            }
            consume(K::RightParen, "Expected ')' after tuple expression");
            return tuple;
        }

        auto group = std::make_unique<E>();
        group->kind = E::Kind::Group;
        group->location = token.location;
        group->left = std::move(first);
        consume(K::RightParen, "Expected ')' after grouped expression");
        return group;
    }

    case K::LeftBracket: {
        advance();

        auto node = std::make_unique<E>();
        node->kind = E::Kind::Array;
        node->location = token.location;

        if (!check(K::RightBracket)) {
            do {
                node->arguments.push_back(expression());
            } while (match(K::Comma) && !check(K::RightBracket));
        }

        consume(K::RightBracket, "Expected ']' after array literal");
        return node;
    }

    case K::Error:
        report("Invalid lexer token '" + token.lexeme + "'");
        advance();
        return nullptr;

    case K::Newline:
    case K::Dedent:
    case K::EndOfFile:
        report("Expected expression before end of statement");
        return nullptr;

    default:
        report("Expected expression");
        if (!atEnd() && !check(K::Newline) && !check(K::Dedent)) {
            advance();
        }
        return nullptr;
    }
}

} // namespace swanc::parser

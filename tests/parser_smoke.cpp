#include "swanc/Lexer.hpp"
#include "swanc/parser/Parser.hpp"

#include <cassert>
#include <string>
#include <utility>

static swanc::parser::ParseResult parse(const std::string& source) {
    swanc::Lexer lexer(source, "swan-parser-test.swan");
    auto lexed = lexer.tokenize();
    assert(lexed.ok());
    swanc::parser::Parser parser(std::move(lexed.tokens));
    return parser.parse();
}

int main() {
    {
        const auto parsed = parse(
            "let age int = 13\n"
            "if age < 13\n"
            "    print(\"Too young\")\n"
            "else\n"
            "    print(\"Welcome\")\n");

        assert(parsed.ok());
        assert(parsed.program.statements.size() == 2);
        const auto& variable = parsed.program.statements[0];
        assert(variable->kind == swanc::ast::Stmt::Kind::Variable);
        assert(variable->name == "age");
        assert(variable->annotation == "int");
        assert(variable->expression);
        assert(variable->expression->kind == swanc::ast::Expr::Kind::Integer);

        const auto& conditional = parsed.program.statements[1];
        assert(conditional->kind == swanc::ast::Stmt::Kind::If);
        assert(conditional->body.size() == 1);
        assert(conditional->alternative.size() == 1);
    }

    {
        const auto parsed = parse(
            "fn add(a int, b int) -> int\n"
            "    return a + b\n"
            "fn main()\n"
            "    let result int = add(2, 3)\n"
            "    print(result)\n");

        assert(parsed.ok());
        assert(parsed.program.statements.size() == 2);
        const auto& add = parsed.program.statements[0];
        assert(add->kind == swanc::ast::Stmt::Kind::Function);
        assert(add->parameters.size() == 2);
        assert(add->annotation == "int");
        assert(add->body.size() == 1);
        assert(add->body[0]->kind == swanc::ast::Stmt::Kind::Return);
        assert(parsed.program.statements[1]->kind == swanc::ast::Stmt::Kind::Function);
    }

    {
        const auto parsed = parse(
            "struct Player\n"
            "    public health int\n"
            "    private speed float\n"
            "enum State\n"
            "    Ready\n"
            "    Busy\n");

        assert(parsed.ok());
        assert(parsed.program.statements.size() == 2);
        const auto& player = parsed.program.statements[0];
        assert(player->kind == swanc::ast::Stmt::Kind::Struct);
        assert(player->body.size() == 2);
        assert(player->body[0]->kind == swanc::ast::Stmt::Kind::Field);
        assert(player->body[0]->annotation == "int");
        assert(player->body[0]->visibility == swanc::ast::Stmt::Visibility::Public);
        assert(player->body[1]->visibility == swanc::ast::Stmt::Visibility::Private);
        const auto& state = parsed.program.statements[1];
        assert(state->kind == swanc::ast::Stmt::Kind::Enum);
        assert(state->body.size() == 2);
        assert(state->body[0]->kind == swanc::ast::Stmt::Kind::Variant);
    }

    {
        const auto parsed = parse(
            "fn main()\n"
            "    var total int = 0\n"
            "    for index in 0 upto 10\n"
            "        total += index\n"
            "    match total\n"
            "        case 0\n"
            "            print(\"zero\")\n"
            "        case 55\n"
            "            print(\"sum\")\n");

        assert(parsed.ok());
        const auto& main = parsed.program.statements[0];
        assert(main->kind == swanc::ast::Stmt::Kind::Function);
        assert(main->body.size() == 3);
        assert(main->body[1]->kind == swanc::ast::Stmt::Kind::For);
        assert(main->body[1]->annotation == "range");
        assert(main->body[2]->kind == swanc::ast::Stmt::Kind::Match);
        assert(main->body[2]->body.size() == 2);
    }

    {
        const auto parsed = parse(
            "async fn fetch() -> int\n"
            "    return await load()\n"
            "thread_fn worker()\n"
            "    pass\n"
            "extern fn puts(value int) -> int\n");

        assert(parsed.ok());
        assert(parsed.program.statements.size() == 3);
        assert(parsed.program.statements[0]->kind == swanc::ast::Stmt::Kind::Function);
        assert(parsed.program.statements[1]->kind == swanc::ast::Stmt::Kind::Function);
        assert(parsed.program.statements[2]->isExtern);
    }

    {
        const auto parsed = parse(
            "let enabled bool = ?\n"
            "let disabled bool = none\n"
            "let absent = null\n");

        assert(parsed.ok());
        assert(parsed.program.statements.size() == 3);
        assert(parsed.program.statements[0]->expression->kind == swanc::ast::Expr::Kind::Boolean);
        assert(parsed.program.statements[1]->expression->kind == swanc::ast::Expr::Kind::Boolean);
        assert(parsed.program.statements[2]->expression->kind == swanc::ast::Expr::Kind::Null);
    }

    {
        const auto parsed = parse(
            "struct Player\n"
            "    public health int\n"
            "    public speed float\n"
            "fn create_player() -> Player\n"
            "    let player = Player()\n"
            "    let converted = cast health\n"
            "    return player\n");

        assert(parsed.ok());
        const auto& factory = parsed.program.statements[1];
        assert(factory->kind == swanc::ast::Stmt::Kind::Function);
        assert(factory->body.size() == 3);
        assert(factory->body[0]->expression->kind == swanc::ast::Expr::Kind::Call);
        assert(factory->body[1]->expression->kind == swanc::ast::Expr::Kind::Unary);
        assert(factory->body[1]->expression->value == "cast");
    }

    {
        const auto parsed = parse(
            "enum Result\n"
            "    Ok(value int)\n"
            "    Failed\n");
        assert(parsed.ok());
        assert(parsed.program.statements[0]->body[0]->parameters.size() == 1);
        assert(parsed.program.statements[0]->body[0]->parameters[0] == "value:int");
    }

    {
        const auto parsed = parse(
            "fn apply(callback Function<int,int>, value int) -> int\n"
            "    return callback(value)\n");
        assert(parsed.ok());
        assert(parsed.program.statements[0]->parameters[0] ==
               "callback:Function<int,int>");
    }

    {
        const auto parsed = parse(
            "let values = [1, 2, 3]\n");
        assert(parsed.ok());
        assert(parsed.program.statements[0]->expression->kind ==
               swanc::ast::Expr::Kind::Array);
        assert(parsed.program.statements[0]->expression->arguments.size() == 3);
    }

    {
        const auto parsed = parse("let broken int =\n");
        assert(!parsed.ok());
        assert(!parsed.diagnostics.empty());
    }

    {
        const auto parsed = parse(
            "let result int = 1 + 2 * 3 ** 2\n");
        assert(parsed.ok());
        const auto& expression = parsed.program.statements[0]->expression;
        assert(expression->kind == swanc::ast::Expr::Kind::Binary);
        assert(expression->value == "+");
        assert(expression->right->kind == swanc::ast::Expr::Kind::Binary);
        assert(expression->right->value == "*");
        assert(expression->right->right->kind == swanc::ast::Expr::Kind::Binary);
        assert(expression->right->right->value == "**");
    }

    {
        const auto parsed = parse(
            "let table Map<String, Array<Int>>? = null\n"
            "fn transform(value Result<Int, String>) -> Array<Int>\n"
            "    return value.items\n");
        assert(parsed.ok());
        assert(parsed.program.statements[0]->annotation ==
               "Map<String,Array<Int>>?");
        assert(parsed.program.statements[1]->parameters[0] ==
               "value:Result<Int,String>");
        assert(parsed.program.statements[1]->annotation == "Array<Int>");
    }

    {
        const auto parsed = parse(
            "fn main()\n"
            "    let item = values?[0]?.name\n"
            "    let answer = -2 ** 3\n"
            "    if answer > 0\n"
            "        pass\n"
            "    else\n"
            "        guard answer < 0\n"
            "            pass\n"
            "        else\n"
            "            return\n");
        assert(parsed.ok());
        const auto& main = parsed.program.statements[0];
        assert(main->body.size() == 3);
        assert(main->body[0]->expression->kind ==
               swanc::ast::Expr::Kind::Member);
        assert(main->body[0]->expression->isOptionalAccess);
        assert(main->body[0]->expression->left->kind ==
               swanc::ast::Expr::Kind::Index);
        assert(main->body[0]->expression->left->isOptionalAccess);
        assert(main->body[1]->expression->kind ==
               swanc::ast::Expr::Kind::Unary);
        assert(main->body[2]->kind == swanc::ast::Stmt::Kind::If);
        assert(main->body[2]->alternative[0]->kind ==
               swanc::ast::Stmt::Kind::Guard);
    }

    {
        const auto parsed = parse(
            "fn broken()\n"
            "    let value int =\n"
            "    print(1)\n");
        assert(!parsed.ok());
        assert(!parsed.diagnostics.empty());
    }

    {
        const auto parsed = parse(
            "fn collect(first int, second int,) -> Array<Int>\n"
            "    return [first, second,]\n"
            "fn main()\n"
            "    print(1, 2,)\n");
        assert(parsed.ok());
        assert(parsed.program.statements.size() == 2);
        assert(parsed.program.statements[0]->parameters.size() == 2);
        assert(parsed.program.statements[0]->body[0]->expression->arguments.size() == 2);
        assert(parsed.program.statements[1]->body[0]->expression->arguments.size() == 2);
    }

    {
        const auto parsed = parse(
            "class Entity\n"
            "    id int\n"
            "union Storage\n"
            "    count int\n"
            "match value\n"
            "    case 1..3\n"
            "        pass\n");
        assert(parsed.ok());
        assert(parsed.program.statements[0]->kind ==
               swanc::ast::Stmt::Kind::Struct);
        assert(parsed.program.statements[0]->annotation == "class");
        assert(parsed.program.statements[1]->annotation == "union");
        assert(parsed.program.statements[2]->body[0]->pattern->kind ==
               swanc::ast::Expr::Kind::Binary);
        assert(parsed.program.statements[2]->body[0]->pattern->value == "..");
    }

    {
        const auto parsed = parse(
            "let first int = 1 let second int = 2\n");
        assert(!parsed.ok());
    }

    {
        const auto parsed = parse(
            "fn configure(retries int = 3, label String = \"safe\") -> int\n"
            "    return retries\n"
            "match status\n"
            "    case 1 if ready\n"
            "        pass\n");
        assert(parsed.ok());
        const auto& function = parsed.program.statements[0];
        assert(function->parameters.size() == 2);
        assert(function->parameterDefaults.size() == 2);
        assert(function->parameterDefaults[0]);
        assert(function->parameterDefaults[0]->kind ==
               swanc::ast::Expr::Kind::Integer);
        assert(function->parameterDefaults[0]->value == "3");
        assert(function->parameterDefaults[1]);
        assert(function->parameterDefaults[1]->kind ==
               swanc::ast::Expr::Kind::String);
        const auto& match = parsed.program.statements[1];
        assert(match->kind == swanc::ast::Stmt::Kind::Match);
        assert(match->body.size() == 1);
        assert(match->body[0]->condition);
        assert(match->body[0]->condition->kind ==
               swanc::ast::Expr::Kind::Identifier);
        assert(match->body[0]->condition->value == "ready");
    }

    {
        const auto parsed = parse(
            "let point (int, String) = (4, \"north\")\n"
            "fn origin() -> (int, int)\n"
            "    return (0, 0)\n"
            "let unit = ()\n"
            "let singleton = (42,)\n");
        assert(parsed.ok());
        assert(parsed.program.statements.size() == 4);

        const auto& point = parsed.program.statements[0];
        assert(point->annotation == "(int,String)");
        assert(point->expression->kind == swanc::ast::Expr::Kind::Tuple);
        assert(point->expression->arguments.size() == 2);

        const auto& origin = parsed.program.statements[1];
        assert(origin->annotation == "(int,int)");
        assert(origin->body[0]->expression->kind ==
               swanc::ast::Expr::Kind::Tuple);

        const auto& unit = parsed.program.statements[2];
        assert(unit->expression->kind == swanc::ast::Expr::Kind::Tuple);
        assert(unit->expression->arguments.empty());

        const auto& singleton = parsed.program.statements[3];
        assert(singleton->expression->kind ==
               swanc::ast::Expr::Kind::Tuple);
        assert(singleton->expression->arguments.size() == 1);
    }

    {
        const auto parsed = parse(
            "fn invalid(first int = 1, required String)\n"
            "    pass\n");
        assert(!parsed.ok());
    }


    {
        const auto parsed = parse(
            "fn identity<T>(value T) -> T\n"
            "    return value\n"
            "fn compare<T is Comparable & Equatable>(left T, right T) -> bool\n"
            "    return left == right\n"
            "struct Box<T>\n"
            "    value T\n"
            "enum Outcome<T, E>\n"
            "    Success(value T)\n"
            "    Failure(error E)\n");
        assert(parsed.ok());
        const auto& identity = parsed.program.statements[0];
        assert(identity->genericParameters.size() == 1);
        assert(identity->genericParameters[0].name == "T");
        assert(identity->genericParameters[0].constraints.empty());

        const auto& compare = parsed.program.statements[1];
        assert(compare->genericParameters.size() == 1);
        assert(compare->genericParameters[0].constraints.size() == 2);
        assert(compare->genericParameters[0].constraints[0] == "Comparable");
        assert(compare->genericParameters[0].constraints[1] == "Equatable");

        const auto& box = parsed.program.statements[2];
        assert(box->kind == swanc::ast::Stmt::Kind::Struct);
        assert(box->genericParameters.size() == 1);
        assert(box->genericParameters[0].name == "T");

        const auto& outcome = parsed.program.statements[3];
        assert(outcome->kind == swanc::ast::Stmt::Kind::Enum);
        assert(outcome->genericParameters.size() == 2);
        assert(outcome->genericParameters[0].name == "T");
        assert(outcome->genericParameters[1].name == "E");
    }

    {
        const auto parsed = parse(
            "fn invalid<T, T>(value T) -> T\n"
            "    return value\n");
        assert(!parsed.ok());
    }


    {
        const auto parsed = parse(
            "let (x, y) = point\n"
            "let [first, second] = values\n"
            "let (head, (middle, tail)) = nested\n"
            "let transform = fn(value int) -> int => value * 2\n"
            "let add = fn(left int, right int) => left + right\n");
        assert(parsed.ok());
        assert(parsed.program.statements.size() == 5);

        const auto& pair = parsed.program.statements[0];
        assert(pair->kind == swanc::ast::Stmt::Kind::Variable);
        assert(pair->pattern);
        assert(pair->pattern->kind == swanc::ast::Expr::Kind::Tuple);
        assert(pair->pattern->arguments.size() == 2);

        const auto& array = parsed.program.statements[1];
        assert(array->pattern);
        assert(array->pattern->kind == swanc::ast::Expr::Kind::Array);

        const auto& nested = parsed.program.statements[2];
        assert(nested->pattern->arguments[1]->kind ==
               swanc::ast::Expr::Kind::Tuple);

        const auto& transform = parsed.program.statements[3]->expression;
        assert(transform->kind == swanc::ast::Expr::Kind::Lambda);
        assert(transform->parameters.size() == 1);
        assert(transform->parameters[0] == "value:int");
        assert(transform->value == "int");
        assert(transform->left->kind == swanc::ast::Expr::Kind::Binary);

        const auto& add = parsed.program.statements[4]->expression;
        assert(add->kind == swanc::ast::Expr::Kind::Lambda);
        assert(add->parameters.size() == 2);
    }

    {
        const auto parsed = parse("let (x, [y, z]) = values\n");
        assert(parsed.ok());
        assert(parsed.program.statements[0]->pattern->arguments[1]->kind ==
               swanc::ast::Expr::Kind::Array);
    }

    {
        const auto parsed = parse(
            "namespace Graphics\n"
            "    public fn draw()\n"
            "        pass\n"
            "    internal fn helper()\n"
            "        pass\n"
            "    namespace Shapes\n"
            "        private struct Circle\n"
            "            protected radius float\n");
        assert(parsed.ok());
        assert(parsed.program.statements.size() == 1);
        const auto& graphics = parsed.program.statements[0];
        assert(graphics->kind == swanc::ast::Stmt::Kind::Namespace);
        assert(graphics->name == "Graphics");
        assert(graphics->body.size() == 3);
        assert(graphics->body[0]->kind == swanc::ast::Stmt::Kind::Function);
        assert(graphics->body[0]->visibility == swanc::ast::Stmt::Visibility::Public);
        assert(graphics->body[1]->kind == swanc::ast::Stmt::Kind::Function);
        assert(graphics->body[1]->visibility == swanc::ast::Stmt::Visibility::Internal);
        const auto& shapes = graphics->body[2];
        assert(shapes->kind == swanc::ast::Stmt::Kind::Namespace);
        assert(shapes->name == "Shapes");
        assert(shapes->body[0]->kind == swanc::ast::Stmt::Kind::Struct);
        assert(shapes->body[0]->visibility == swanc::ast::Stmt::Visibility::Private);
        assert(shapes->body[0]->body[0]->visibility ==
               swanc::ast::Stmt::Visibility::Protected);
    }


    {
        const auto parsed = parse(
            "trait Printable<T>\n"
            "    fn display(value T) -> String\n"
            "impl Printable for Player\n"
            "    fn display(value Player) -> String\n"
            "        return \"player\"\n");
        assert(parsed.ok());
        assert(parsed.program.statements.size() == 2);
        const auto& trait = parsed.program.statements[0];
        assert(trait->kind == swanc::ast::Stmt::Kind::Trait);
        assert(trait->name == "Printable");
        assert(trait->genericParameters.size() == 1);
        assert(trait->body.size() == 1);
        assert(trait->body[0]->kind == swanc::ast::Stmt::Kind::Function);
        const auto& implementation = parsed.program.statements[1];
        assert(implementation->kind == swanc::ast::Stmt::Kind::Impl);
        assert(implementation->name == "Printable");
        assert(implementation->annotation == "Player");
        assert(implementation->body.size() == 1);
    }

    {
        const auto parsed = parse(
            "fn load()\n"
            "    try\n"
            "        throw Failure()\n"
            "    catch error Failure\n"
            "        recover(error)\n"
            "    catch\n"
            "        fallback()\n");
        assert(parsed.ok());
        const auto& load = parsed.program.statements[0];
        assert(load->body.size() == 1);
        const auto& attempt = load->body[0];
        assert(attempt->kind == swanc::ast::Stmt::Kind::Try);
        assert(attempt->body.size() == 1);
        assert(attempt->alternative.size() == 2);
        assert(attempt->alternative[0]->kind == swanc::ast::Stmt::Kind::Catch);
        assert(attempt->alternative[0]->name == "error");
        assert(attempt->alternative[0]->annotation == "Failure");
        assert(attempt->alternative[1]->name.empty());
        assert(attempt->alternative[1]->annotation.empty());
    }

    {
        const auto parsed = parse(
            "operator +(left int, right int) -> int\n"
            "    return left + right\n"
            "static inline fn helper(value int) -> int\n"
            "    return value\n"
            "final struct Immutable\n"
            "    value int\n"
            "pre fn validate()\n"
            "    pass\n"
            "post fn finalize()\n"
            "    pass\n");
        assert(parsed.ok());
        assert(parsed.program.statements.size() == 5);
        const auto& addition = parsed.program.statements[0];
        assert(addition->kind == swanc::ast::Stmt::Kind::Function);
        assert(addition->isOperator);
        assert(addition->operatorSymbol == "+");
        assert(addition->parameters.size() == 2);

        const auto& helper = parsed.program.statements[1];
        assert(helper->kind == swanc::ast::Stmt::Kind::Function);
        assert(helper->modifiers.size() == 2);

        const auto& immutable = parsed.program.statements[2];
        assert(immutable->kind == swanc::ast::Stmt::Kind::Struct);
        assert(immutable->modifiers.size() == 1);
        assert(immutable->modifiers[0] == "final");

        assert(parsed.program.statements[3]->modifiers[0] == "pre");
        assert(parsed.program.statements[4]->modifiers[0] == "post");
    }


    {
        const auto parsed = parse(
            "fn identity<T>(value T) -> T\n"
            "    return value\n"
            "let result = identity<Map<String, Array<Int>>>(input)\n"
            "let comparison = left < right(1)\n");
        assert(parsed.ok());
        const auto& call = parsed.program.statements[1]->expression;
        assert(call->kind == swanc::ast::Expr::Kind::Call);
        assert(call->typeArguments.size() == 1);
        assert(call->typeArguments[0] == "Map<String,Array<Int>>");
        assert(call->arguments.size() == 1);
        const auto& comparison = parsed.program.statements[2]->expression;
        assert(comparison->kind == swanc::ast::Expr::Kind::Binary);
        assert(comparison->value == "<");
    }

    {
        const auto duplicateParameters = parse(
            "fn invalid(value int, value String)\n"
            "    pass\n");
        assert(!duplicateParameters.ok());

        const auto emptyGeneric = parse(
            "let values Array<> = []\n");
        assert(!emptyGeneric.ok());

        const auto emptyGenericCall = parse("let value = identity<>()\n");
        assert(!emptyGenericCall.ok());

        const auto duplicateLambdaParameters = parse(
            "let callback = fn(value int, value int) => value\n");
        assert(!duplicateLambdaParameters.ok());
    }

    {
        const auto parsed = parse(
            "import std.io as io\n"
            "type IntList = Array<Int>\n");
        assert(parsed.ok());
        const auto& imported = parsed.program.statements[0];
        assert(imported->kind == swanc::ast::Stmt::Kind::Import);
        assert(imported->name == "std.io");
        assert(imported->annotation == "io");
        const auto& alias = parsed.program.statements[1];
        assert(alias->kind == swanc::ast::Stmt::Kind::Type);
        assert(alias->name == "IntList");
        assert(alias->annotation == "Array<Int>");
        assert(!alias->expression);
    }

    {
        const auto parsed = parse(
            "let present = value is Array<Int>\n"
            "let converted = value as Array<Int>\n"
            "let found = item in items\n"
            "let fallback = value ?? defaultValue\n");
        assert(parsed.ok());
        const auto& isTest = parsed.program.statements[0]->expression;
        assert(isTest->kind == swanc::ast::Expr::Kind::Binary);
        assert(isTest->value == "is");
        assert(isTest->right->value == "Array<Int>");
        const auto& cast = parsed.program.statements[1]->expression;
        assert(cast->value == "as");
        assert(cast->right->value == "Array<Int>");
        const auto& membership = parsed.program.statements[2]->expression;
        assert(membership->kind == swanc::ast::Expr::Kind::Binary);
        assert(membership->value == "in");
        const auto& coalesce = parsed.program.statements[3]->expression;
        assert(coalesce->kind == swanc::ast::Expr::Kind::Binary);
        assert(coalesce->value == "??");
    }

    {
        const auto parsed = parse(
            "for (key, value) in entries\n"
            "    pass\n"
            "for [first, second] in rows\n"
            "    pass\n");
        assert(parsed.ok());
        assert(parsed.program.statements.size() == 2);
        assert(parsed.program.statements[0]->pattern);
        assert(parsed.program.statements[0]->pattern->kind ==
               swanc::ast::Expr::Kind::Tuple);
        assert(parsed.program.statements[1]->pattern);
        assert(parsed.program.statements[1]->pattern->kind ==
               swanc::ast::Expr::Kind::Array);
    }

    {
        const auto parsed = parse(
            "let transform = fn(value int) -> int\n"
            "    let doubled = value * 2\n"
            "    return doubled\n"
            "let after int = transform(21)\n");
        assert(parsed.ok());
        assert(parsed.program.statements.size() == 2);
        const auto& lambda = parsed.program.statements[0]->expression;
        assert(lambda->kind == swanc::ast::Expr::Kind::Lambda);
        assert(!lambda->left);
        assert(lambda->body.size() == 2);
        assert(lambda->body[0]->kind == swanc::ast::Stmt::Kind::Variable);
        assert(lambda->body[1]->kind == swanc::ast::Stmt::Kind::Return);
    }

    {
        const auto recovered = parse(
            "let broken int =\n"
            "let valid int = 42\n"
            "fn after_error()\n"
            "    return valid\n");
        assert(!recovered.ok());
        assert(recovered.program.statements.size() == 3);
        assert(recovered.program.statements[1]->kind ==
               swanc::ast::Stmt::Kind::Variable);
        assert(recovered.program.statements[1]->name == "valid");
        assert(recovered.program.statements[2]->kind ==
               swanc::ast::Stmt::Kind::Function);
        assert(recovered.program.statements[2]->body.size() == 1);
    }

    {
        const auto parsed = parse(
            "fn bounded(a u64, b u64) -> u64\n"
            "    requires a <= b\n"
            "    ensures result == b\n"
            "    return b\n");
        assert(parsed.ok());
        const auto& function = parsed.program.statements[0];
        assert(function->body.size() == 2);
        assert(function->body[0]->kind == swanc::ast::Stmt::Kind::If);
        assert(function->body[1]->kind == swanc::ast::Stmt::Kind::Block);
        assert(function->body[1]->body.size() == 3);
        assert(function->body[1]->body[0]->kind == swanc::ast::Stmt::Kind::Variable);
        assert(function->body[1]->body[1]->kind == swanc::ast::Stmt::Kind::If);
        assert(function->body[1]->body[2]->kind == swanc::ast::Stmt::Kind::Return);
    }

    {
        const auto parsed = parse(
            "fn count()\n"
            "    while false\n"
            "        pass\n"
            "    then\n"
            "        print(\"finished\")\n");
        assert(parsed.ok());
        const auto& loop = parsed.program.statements[0]->body[0];
        assert(loop->kind == swanc::ast::Stmt::Kind::While);
        assert(loop->alternative.size() == 1);
    }

    {
        const auto parsed = parse(
            "fn sequence()\n"
            "    then finalValue = 1\n");
        assert(parsed.ok());
        assert(parsed.program.statements[0]->body.size() == 1);
        assert(parsed.program.statements[0]->body[0]->kind ==
               swanc::ast::Stmt::Kind::Variable);
        assert(parsed.program.statements[0]->body[0]->name == "finalValue");
    }

    return 0;
}

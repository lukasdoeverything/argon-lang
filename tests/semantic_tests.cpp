#include "swanc/Lexer.hpp"
#include "swanc/parser/Parser.hpp"
#include "swanc/semantic/SemanticAnalyzer.hpp"

#include <cassert>
#include <cstdio>
#include <string>
#include <utility>

static swanc::semantic::AnalysisResult analyze(const std::string& source) {
    swanc::Lexer lexer(source, "semantic-test.swan");
    auto lexed = lexer.tokenize();
    assert(lexed.ok());
    swanc::parser::Parser parser(std::move(lexed.tokens));
    auto parsed = parser.parse();
    if (!parsed.ok()) {
        std::fprintf(stderr, "source under test:\n%s\n", source.c_str());
        for (const auto& diagnostic : parsed.diagnostics)
            std::fprintf(stderr, "parse error at %zu:%zu: %s\n",
                         diagnostic.location.line, diagnostic.location.column,
                         diagnostic.message.c_str());
    }
    assert(parsed.ok());
    swanc::semantic::SemanticAnalyzer analyzer;
    return analyzer.analyze(parsed);
}

int main() {
    auto valid = analyze(
        "fn greet(name String) -> String\n"
        "    return name\n"
        "let answer int = 42\n"
        "greet(\"hello\")\n"
        "print(answer)\n");
    assert(valid.ok());
    assert(valid.model.symbols.size() >= 4);
    assert(!valid.model.functionParameters.empty());

    auto modelResult = analyze(
        "fn greet(name String) -> String\n"
        "    return name\n"
        "let item int = 1\n"
        "print(item)\n"
        "struct User\n"
        "    id int\n"
        "enum State\n"
        "    Ready\n");
    auto validExports = analyze(
        "fn greet() -> void\n"
        "    pass\n"
        "let version int = 1\n"
        "export greet\n"
        "export version\n");
    assert(validExports.ok());
    assert(validExports.model.exports.size() == 2);
    auto missingExport = analyze("export missing\n");
    assert(!missingExport.ok());
    auto duplicateExport = analyze(
        "let version int = 1\n"
        "export version\n"
        "export version\n");
    assert(!duplicateExport.ok());
    auto nestedExport = analyze(
        "fn invalid() -> void\n"
        "    let value int = 1\n"
        "    export value\n");
    assert(!nestedExport.ok());
    assert(modelResult.ok());
    assert(!modelResult.model.declarations.empty());
    assert(!modelResult.model.resolvedReferences.empty());
    assert(modelResult.model.aggregateMembers.size() == 2);
    for (const auto& aggregate : modelResult.model.aggregateMembers)
        assert(modelResult.model.membersOf(*aggregate.first) != nullptr);

    auto typedDeclarations = analyze(
        "type UserId = int\n"
        "struct User\n"
        "    id UserId\n"
        "enum State\n"
        "    Ready\n");
    assert(typedDeclarations.ok());

    auto aliasCompatible = analyze(
        "type UserId = int\n"
        "let id UserId = 42\n");
    assert(aliasCompatible.ok());
    auto optionalNull = analyze("let value ?? = null\n");
    assert(optionalNull.ok());
    auto optionalNonNull = analyze("let value ?? = 42\n");
    assert(!optionalNonNull.ok());
    auto shortStringAlias = analyze("let value str = \"swan\"\n");
    assert(shortStringAlias.ok());
    auto aliasMismatch = analyze(
        "type UserId = int\n"
        "let id UserId = \"invalid\"\n");
    assert(!aliasMismatch.ok());

    auto cyclicAliases = analyze(
        "type First = Second\n"
        "type Second = First\n");
    assert(!cyclicAliases.ok());

    auto constExpression = analyze(
        "const base int = 40 + 2\n"
        "const answer int = base + 1\n");
    assert(constExpression.ok());
    auto nonConstant = analyze(
        "fn compute() -> int\n"
        "    return 1\n"
        "const answer int = compute()\n");
    assert(!nonConstant.ok());

    auto aggregateMembers = analyze(
        "struct User\n"
        "    name String\n"
        "    age int\n"
        "let username String = User.name\n");
    assert(aggregateMembers.ok());
    auto structConstruction = analyze(
        "struct User\n"
        "    name String\n"
        "    age int\n"
        "let user User = User(\"Ada\", 37)\n");
    assert(structConstruction.ok());
    auto structConstructionMismatch = analyze(
        "struct User\n"
        "    name String\n"
        "    age int\n"
        "let user User = User(37, \"Ada\")\n");
    assert(!structConstructionMismatch.ok());
    auto structConstructionArity = analyze(
        "struct User\n"
        "    name String\n"
        "    age int\n"
        "let user User = User(\"Ada\")\n");
    assert(!structConstructionArity.ok());
    auto forwardAggregateMember = analyze(
        "fn getName() -> String\n"
        "    return User.name\n"
        "struct User\n"
        "    name String\n");
    assert(forwardAggregateMember.ok());
    auto unknownMember = analyze(
        "struct User\n"
        "    name String\n"
        "let username String = User.missing\n");
    assert(!unknownMember.ok());
    auto memberTypeMismatch = analyze(
        "struct User\n"
        "    name String\n"
        "let age int = User.name\n");
    assert(!memberTypeMismatch.ok());
    auto fieldAssignment = analyze(
        "struct User\n"
        "    name String\n"
        "    fn rename() -> void\n"
        "        self.name = \"Swan\"\n");
    assert(fieldAssignment.ok());
    auto invalidMemberAssignment = analyze(
        "struct User\n"
        "    fn getName() -> String\n"
        "        return \"Swan\"\n"
        "User.getName = \"Swan\"\n");
    assert(!invalidMemberAssignment.ok());
    auto invalidFieldInitializer = analyze(
        "struct User\n"
        "    age int = \"old\"\n");
    assert(!invalidFieldInitializer.ok());

    auto methodCall = analyze(
        "struct Math\n"
        "    fn add(a int, b int) -> int\n"
        "        return a + b\n"
        "let result int = Math.add(1, 2)\n");
    assert(methodCall.ok());
    auto methodArgumentMismatch = analyze(
        "struct Math\n"
        "    fn add(a int, b int) -> int\n"
        "        return a + b\n"
        "let result int = Math.add(\"one\", 2)\n");
    assert(!methodArgumentMismatch.ok());
    auto selfMember = analyze(
        "struct User\n"
        "    name String\n"
        "    fn getName() -> String\n"
        "        return self.name\n");
    assert(selfMember.ok());

    auto dynamicFunctionValue = analyze(
        "fn apply(callback Function<int,int>, value int) -> int\n"
        "    return callback(value)\n"
        "fn increment(value int) -> int\n"
        "    return value + 1\n"
        "fn main() -> int\n"
        "    return apply(increment, 41)\n");
    assert(dynamicFunctionValue.ok());

    auto expressionLambda = analyze(
        "let increment = fn(value int) -> int => value + 1\n"
        "let result int = increment(41)\n");
    assert(expressionLambda.ok());
    auto lambdaCapture = analyze(
        "let offset int = 5\n"
        "let addOffset = fn(value int) -> int => value + offset\n"
        "let result int = addOffset(37)\n");
    assert(lambdaCapture.ok());
    auto blockLambda = analyze(
        "let increment = fn(value int) -> int\n"
        "    let next int = value + 1\n"
        "    return next\n"
        "let result int = increment(41)\n");
    assert(blockLambda.ok());
    auto lambdaParameterMissingType = analyze(
        "let callback = fn(value) => value\n");
    assert(!lambdaParameterMissingType.ok());
    auto lambdaReturnMismatch = analyze(
        "let callback = fn(value int) -> String => value\n");
    assert(!lambdaReturnMismatch.ok());
    auto lambdaCallArgumentMismatch = analyze(
        "let increment = fn(value int) -> int => value + 1\n"
        "increment(\"wrong\")\n");
    assert(!lambdaCallArgumentMismatch.ok());

    auto genericIdentity = analyze(
        "fn identity<T>(value T) -> T\n"
        "    return value\n"
        "let number int = identity(42)\n"
        "let word String = identity(\"swan\")\n");
    assert(genericIdentity.ok());
    assert(genericIdentity.model.genericInstantiations.size() == 2);
    auto constrainedGeneric = analyze(
        "fn constrained<T is Comparable & Hashable>(value T) -> T\n"
        "    return value\n"
        "let number int = constrained(7)\n");
    assert(constrainedGeneric.ok());
    auto explicitGeneric = analyze(
        "fn identity<T>(value T) -> T\n"
        "    return value\n"
        "let number int = identity<int>(42)\n");
    assert(explicitGeneric.ok());
    auto explicitGenericMismatch = analyze(
        "fn identity<T>(value T) -> T\n"
        "    return value\n"
        "let number int = identity<String>(42)\n");
    assert(!explicitGenericMismatch.ok());
    auto explicitGenericArity = analyze(
        "fn pair<T, U>(left T, right U) -> T\n"
        "    return left\n"
        "let number int = pair<int>(42, 1)\n");
    assert(!explicitGenericArity.ok());
    auto explicitGenericUnknownType = analyze(
        "fn identity<T>(value T) -> T\n"
        "    return value\n"
        "let number int = identity<MissingType>(42)\n");
    assert(!explicitGenericUnknownType.ok());
    assert(explicitGenericUnknownType.model.genericInstantiations.empty());
    bool preservedGenericConstraints = false;
    for (const auto& symbol : constrainedGeneric.model.symbols) {
        if (symbol.name != "constrained") continue;
        assert(symbol.genericParameterDetails.size() == 1);
        assert(symbol.genericParameterDetails[0].name == "T");
        assert(symbol.genericParameterDetails[0].constraints.size() == 2);
        assert(symbol.genericParameterDetails[0].constraints[0] == "Comparable");
        assert(symbol.genericParameterDetails[0].constraints[1] == "Hashable");
        preservedGenericConstraints = true;
    }
    assert(preservedGenericConstraints);
    auto genericRepeatedType = analyze(
        "fn same<T>(left T, right T) -> T\n"
        "    return left\n"
        "let result int = same(1, 2)\n");
    assert(genericRepeatedType.ok());
    auto genericRepeatedMismatch = analyze(
        "fn same<T>(left T, right T) -> T\n"
        "    return left\n"
        "let result int = same(1, \"two\")\n");
    assert(!genericRepeatedMismatch.ok());
    auto genericReturnMismatch = analyze(
        "fn identity<T>(value T) -> T\n"
        "    return value\n"
        "let result String = identity(42)\n");
    assert(!genericReturnMismatch.ok());
    auto genericArray = analyze(
        "fn echo<T>(value Array<T>) -> Array<T>\n"
        "    return value\n"
        "let numbers Array<int> = echo([1, 2, 3])\n");
    assert(genericArray.ok());
    auto genericArrayMismatch = analyze(
        "fn combine<T>(left Array<T>, right Array<T>) -> Array<T>\n"
        "    return left\n"
        "let values Array<int> = combine([1, 2], [\"wrong\"])\n");
    assert(!genericArrayMismatch.ok());
    auto genericTuple = analyze(
        "fn echoTuple<T>(value (T, int)) -> (T, int)\n"
        "    return value\n"
        "let pair (int, int) = echoTuple((42, 1))\n");
    assert(genericTuple.ok());
    auto asyncAwait = analyze(
        "async fn compute(value int) -> int\n"
        "    return value + 1\n"
        "async fn caller() -> int\n"
        "    return await compute(41)\n");
    assert(asyncAwait.ok());

    auto taskTypeAnnotation = analyze(
        "async fn compute() -> int\n"
        "    return 42\n"
        "let task Task<int> = compute()\n");
    assert(taskTypeAnnotation.ok());
    auto genericTaskInference = analyze(
        "async fn compute() -> int\n"
        "    return 42\n"
        "fn preserve<T>(task Task<T>) -> Task<T>\n"
        "    return task\n"
        "let task Task<int> = preserve(compute())\n");
    assert(genericTaskInference.ok());
    auto unknownTaskPayload = analyze(
        "async fn compute() -> int\n"
        "    return 42\n"
        "let task Task<Missing> = compute()\n");
    assert(!unknownTaskPayload.ok());

    auto nestedClosure = analyze(
        "fn outer(value int) -> int\n"
        "    var offset int = 5\n"
        "    fn inner() -> int\n"
        "        return value + offset\n"
        "    let callback = inner\n"
        "    return callback()\n");
    assert(nestedClosure.ok());

    auto payloadEnum = analyze(
        "enum Result\n"
        "    Ok(value int)\n"
        "    Failed\n"
        "let success = Result.Ok(42)\n"
        "let failed = Result.Failed\n"
        "match success\n"
        "    case Result.Ok\n"
        "        pass\n"
        "    case Result.Failed\n"
        "        pass\n");
    assert(payloadEnum.ok());
    auto payloadMismatch = analyze(
        "enum Result\n"
        "    Ok(value int)\n"
        "let invalid = Result.Ok(\"wrong\")\n");
    assert(!payloadMismatch.ok());
    auto payloadArityMismatch = analyze(
        "enum Result\n"
        "    Ok(value int)\n"
        "let invalid = Result.Ok()\n");
    assert(!payloadArityMismatch.ok());

    auto enumMatch = analyze(
        "enum State\n"
        "    Ready\n"
        "    Running\n"
        "let state State = State.Ready\n"
        "match state\n"
        "    case Ready\n"
        "        pass\n"
        "    case Running\n"
        "        pass\n");
    assert(enumMatch.ok());
    auto incompleteEnumMatch = analyze(
        "enum State\n"
        "    Ready\n"
        "    Running\n"
        "let state State = State.Ready\n"
        "match state\n"
        "    case Ready\n"
        "        pass\n");
    assert(!incompleteEnumMatch.ok());
    auto qualifiedEnumMatch = analyze(
        "enum State\n"
        "    Ready\n"
        "    Running\n"
        "let state State = State.Ready\n"
        "match state\n"
        "    case State.Ready\n"
        "        pass\n"
        "    case State.Running\n"
        "        pass\n");
    assert(qualifiedEnumMatch.ok());
    auto booleanMatch = analyze(
        "let enabled bool = true\n"
        "match enabled\n"
        "    case true\n"
        "        pass\n"
        "    case false\n"
        "        pass\n");
    assert(booleanMatch.ok());
    auto duplicateFalseAliases = analyze(
        "let enabled bool = false\n"
        "match enabled\n"
        "    case false\n"
        "        pass\n"
        "    case none\n"
        "        pass\n");
    assert(!duplicateFalseAliases.ok());
    auto matchReturn = analyze(
        "fn choose(flag bool) -> int\n"
        "    match flag\n"
        "        case true\n"
        "            return 1\n"
        "        case false\n"
        "            return 0\n");
    assert(matchReturn.ok());

    auto arrayValues = analyze(
        "let values = [1, 2, 3]\n"
        "let first int = values[0]\n"
        "let count int = values.length\n");
    assert(arrayValues.ok());
    auto mixedArray = analyze("let values = [1, \"two\"]\n");
    assert(!mixedArray.ok());
    auto invalidArrayIndex = analyze(
        "let values = [1, 2]\n"
        "let item = values[\"x\"]\n");
    assert(!invalidArrayIndex.ok());
    auto arrayIteration = analyze(
        "let values = [1, 2, 3]\n"
        "for item in values\n"
        "    let doubled int = item * 2\n");
    assert(arrayIteration.ok());

    auto stringIndex = analyze(
        "let first String = \"abc\"[0]\n");
    assert(stringIndex.ok());
    auto invalidStringIndex = analyze(
        "let first String = \"abc\"[\"zero\"]\n");
    assert(!invalidStringIndex.ok());
    auto tuplePatternLoop = analyze(
        "for (value, label) in [(1, \"one\"), (2, \"two\")]\n"
        "    let valid bool = value > 0\n"
        "    print(label)\n");
    assert(tuplePatternLoop.ok());
    bool loopPatternKindsValid = false;
    for (const auto& symbol : tuplePatternLoop.model.symbols) {
        if (symbol.name == "value")
            loopPatternKindsValid = symbol.kind == swanc::semantic::SymbolKind::LoopVariable;
    }
    assert(loopPatternKindsValid);
    auto nestedArrayPatternLoop = analyze(
        "for [left, right] in [[1, 2], [3, 4]]\n"
        "    let sum int = left + right\n");
    assert(nestedArrayPatternLoop.ok());
    auto invalidLoopPattern = analyze(
        "for (left, right) in [1, 2]\n"
        "    pass\n");
    assert(!invalidLoopPattern.ok());
    auto numericRange = analyze(
        "for index in 0 upto 10\n"
        "    let value int = index\n");
    assert(numericRange.ok());
    auto invalidRange = analyze(
        "for index in \"zero\" upto 10\n"
        "    pass\n");
    assert(!invalidRange.ok());

    auto validGuard = analyze(
        "fn check() -> int\n"
        "    guard true\n"
        "        pass\n"
        "    else\n"
        "        return 0\n"
        "    return 1\n");
    assert(validGuard.ok());
    auto invalidGuard = analyze(
        "fn check() -> int\n"
        "    guard true\n"
        "        pass\n"
        "    else\n"
        "        pass\n"
        "    return 1\n");
    assert(!invalidGuard.ok());

    auto tupleValues = analyze(
        "let point (int, String) = (4, \"north\")\n"
        "let origin (int, int) = (0, 0)\n"
        "let nested (int, (String, bool)) = (1, (\"swan\", true))\n"
        "let unit () = ()\n");
    assert(tupleValues.ok());
    auto tupleDestructuring = analyze(
        "let (x, y) = (4, 9)\n"
        "let sum int = x + y\n");
    assert(tupleDestructuring.ok());
    assert(tupleDestructuring.model.patternBindings.size() == 2);
    auto nestedTupleDestructuring = analyze(
        "let (x, (label, enabled)) = (4, (\"swan\", true))\n"
        "let result bool = enabled\n");
    assert(nestedTupleDestructuring.ok());
    auto tupleDestructuringArity = analyze("let (x, y) = (4, 9, 12)\n");
    assert(!tupleDestructuringArity.ok());
    auto tupleDestructuringType = analyze("let (x, y) = [4, 9]\n");
    assert(!tupleDestructuringType.ok());
    auto arrayDestructuring = analyze(
        "let [first, second, _] = [4, 9, 12]\n"
        "let sum int = first + second\n");
    assert(arrayDestructuring.ok());
    auto mutableDestructuring = analyze(
        "var (left, right) = (1, 2)\n"
        "left = 3\n");
    assert(mutableDestructuring.ok());
    auto immutableDestructuring = analyze(
        "let (left, right) = (1, 2)\n"
        "left = 3\n");
    assert(!immutableDestructuring.ok());
    auto duplicateDestructuring = analyze("let (value, value) = (1, 2)\n");
    assert(!duplicateDestructuring.ok());
    auto tupleMismatch = analyze(
        "let point (int, String) = (4, 5)\n");
    assert(!tupleMismatch.ok());
    auto tupleArityMismatch = analyze(
        "let point (int, String) = (4, \"north\", true)\n");
    assert(!tupleArityMismatch.ok());

    auto defaultParameters = analyze(
        "fn repeat(count int = 2, label String = \"swan\") -> int\n"
        "    return count\n"
        "let one int = repeat()\n"
        "let three int = repeat(3)\n"
        "let named int = repeat(4, \"bird\")\n");
    assert(defaultParameters.ok());
    auto invalidDefaultParameter = analyze(
        "fn repeat(count int = \"many\") -> int\n"
        "    return count\n");
    assert(!invalidDefaultParameter.ok());
    auto tooFewRequiredParameters = analyze(
        "fn join(prefix String, count int = 1) -> String\n"
        "    return prefix\n"
        "let value String = join()\n");
    assert(!tooFewRequiredParameters.ok());

    auto unknownType = analyze("let value MissingType = 1\n");
    assert(!unknownType.ok());
    auto unknown = analyze("let value = missing\n");
    assert(!unknown.ok());
    auto duplicate = analyze("let item = 1\nlet item = 2\n");
    assert(!duplicate.ok());

    auto immutable = analyze("let item = 1\nitem = 2\n");
    assert(!immutable.ok());
    auto mutableBinding = analyze("var item int = 1\nitem = 2\n");
    assert(mutableBinding.ok());
    auto constant = analyze("const item int = 1\nitem = 2\n");
    assert(!constant.ok());
    auto bindingMetadata = analyze(
        "let frozen int = 1\n"
        "var mutable int = 2\n"
        "const fixed int = 3\n");
    assert(bindingMetadata.ok());
    bool foundLet = false;
    bool foundVar = false;
    bool foundConst = false;
    for (const auto& symbol : bindingMetadata.model.symbols) {
        if (symbol.name == "frozen")
            foundLet = !symbol.isMutable && !symbol.isConstant;
        if (symbol.name == "mutable")
            foundVar = symbol.isMutable && !symbol.isConstant;
        if (symbol.name == "fixed")
            foundConst = !symbol.isMutable && symbol.isConstant;
    }
    assert(foundLet && foundVar && foundConst);

    auto arity = analyze(
        "fn add(a int, b int)\n"
        "    return a\n"
        "add(1)\n");
    assert(!arity.ok());
    assert(arity.diagnostics.back().message.find("expects 2") != std::string::npos);

    auto initializerMismatch = analyze("let count int = \"many\"\n");
    assert(!initializerMismatch.ok());
    auto invalidArithmetic = analyze("let result int = true + 1\n");
    assert(!invalidArithmetic.ok());
    auto invalidCast = analyze("let result int = 1 as String\n");
    assert(!invalidCast.ok());
    auto operatorOverloadResolution = analyze(
        "struct Vec\n"
        "    x int\n"
        "struct Point\n"
        "    x int\n"
        "operator +(left Vec, right Vec) -> Vec\n"
        "    return left\n"
        "operator +(left Point, right Point) -> Point\n"
        "    return left\n"
        "operator -(value Vec) -> Vec\n"
        "    return value\n"
        "let first Vec = Vec(1)\n"
        "let second Vec = Vec(2)\n"
        "let vector Vec = first + second\n"
        "let negative Vec = -first\n"
        "let pointA Point = Point(3)\n"
        "let pointB Point = Point(4)\n"
        "let point Point = pointA + pointB\n");
    assert(operatorOverloadResolution.ok());
    assert(operatorOverloadResolution.model.operatorOverloads.at("+").size() == 2);
    assert(operatorOverloadResolution.model.operatorResolutions.size() == 3);
    auto genericOperatorUnsupported = analyze(
        "operator +<T>(left T, right T) -> T\n"
        "    return left\n");
    assert(!genericOperatorUnsupported.ok());
    auto ambiguousOperatorOverload = analyze(
        "struct Vec\n"
        "    x int\n"
        "operator +(left Vec, right Vec) -> Vec\n"
        "    return left\n"
        "operator +(left Vec, right Vec) -> Vec\n"
        "    return right\n"
        "let first Vec = Vec(1)\n"
        "let second Vec = Vec(2)\n"
        "let result Vec = first + second\n");
    assert(!ambiguousOperatorOverload.ok());
    auto missingOperatorOverload = analyze(
        "struct Vec\n"
        "    x int\n"
        "let first Vec = Vec(1)\n"
        "let result Vec = first + 1\n");
    assert(!missingOperatorOverload.ok());
    auto invalidOperatorArity = analyze(
        "operator +(left int, middle int, right int) -> int\n"
        "    return left\n");
    assert(!invalidOperatorArity.ok());

    auto typedCatchBinding = analyze(
        "fn raise(error Error) -> int\n"
        "    try\n"
        "        throw error\n"
        "    catch error Error\n"
        "        let captured Error = error\n"
        "        return 0\n");
    assert(typedCatchBinding.ok());
    auto throwTerminatesFunction = analyze(
        "fn fail(error Error) -> int\n"
        "    throw error\n");
    assert(throwTerminatesFunction.ok());
    auto throwWrongType = analyze(
        "fn fail(message String) -> int\n"
        "    throw message\n");
    assert(!throwWrongType.ok());
    auto throwInteger = analyze(
        "fn fail() -> int\n"
        "    throw 42\n");
    assert(!throwInteger.ok());
    auto rethrowInsideHandler = analyze(
        "fn relay(error Error) -> int\n"
        "    try\n"
        "        throw error\n"
        "    catch Error\n"
        "        rethrow\n");
    assert(rethrowInsideHandler.ok());
    auto rethrowOutsideHandler = analyze(
        "fn relay() -> int\n"
        "    rethrow\n");
    assert(!rethrowOutsideHandler.ok());
    auto nestedFunctionDoesNotInheritCatch = analyze(
        "fn relay(error Error) -> int\n"
        "    try\n"
        "        throw error\n"
        "    catch Error\n"
        "        fn nested() -> int\n"
        "            rethrow\n"
        "        return 0\n");
    assert(!nestedFunctionDoesNotInheritCatch.ok());
    auto unsupportedTypedCatch = analyze(
        "try\n"
        "    pass\n"
        "catch message String\n"
        "    pass\n");
    assert(!unsupportedTypedCatch.ok());
    auto tryExpression = analyze(
        "fn compute() -> int\n"
        "    return 42\n"
        "try\n"
        "    let value int = try compute()\n"
        "catch Error\n"
        "    pass\n");
    assert(tryExpression.ok());
    auto exhaustiveTryReturns = analyze(
        "fn guarded() -> int\n"
        "    try\n"
        "        return 1\n"
        "    catch Error\n"
        "        return 2\n");
    assert(exhaustiveTryReturns.ok());
    auto throwCatchReturns = analyze(
        "fn guarded(error Error) -> int\n"
        "    try\n"
        "        throw error\n"
        "    catch Error\n"
        "        return 0\n");
    assert(throwCatchReturns.ok());
    auto incompleteCatchReturn = analyze(
        "fn guarded() -> int\n"
        "    try\n"
        "        return 1\n"
        "    catch Error\n"
        "        pass\n");
    assert(!incompleteCatchReturn.ok());
    auto duplicateCatch = analyze(
        "try\n"
        "    pass\n"
        "catch Error\n"
        "    pass\n"
        "catch Error\n"
        "    pass\n");
    assert(!duplicateCatch.ok());
    auto catchAfterCatchAll = analyze(
        "try\n"
        "    pass\n"
        "catch\n"
        "    pass\n"
        "catch Error\n"
        "    pass\n");
    assert(!catchAfterCatchAll.ok());
    auto nestedFunctionDoesNotInheritTry = analyze(
        "fn compute() -> int\n"
        "    return 1\n"
        "try\n"
        "    fn nested() -> int\n"
        "        return try compute()\n"
        "catch Error\n"
        "    pass\n");
    assert(!nestedFunctionDoesNotInheritTry.ok());
    auto tryOutsideHandler = analyze("let value = try 1\n");
    assert(!tryOutsideHandler.ok());
    auto unsupportedAllocation = analyze("let result = new User\n");
    assert(!unsupportedAllocation.ok());
    auto invalidLogical = analyze("let result bool = 1 and true\n");
    assert(!invalidLogical.ok());
    auto invalidCompoundAssignment = analyze(
        "var count int = 1\n"
        "count += \"one\"\n");
    assert(!invalidCompoundAssignment.ok());
    auto readonlyStringIndex = analyze(
        "var value String = \"abc\"\n"
        "value[0] = \"x\"\n");
    assert(!readonlyStringIndex.ok());
    auto argumentMismatch = analyze(
        "fn greet(name String) -> String\n"
        "    return name\n"
        "greet(42)\n");
    assert(!argumentMismatch.ok());
    auto nestedCallTypes = analyze(
        "fn getValue() -> int\n"
        "    return 42\n"
        "fn consume(value int) -> int\n"
        "    return value\n"
        "let result int = consume(getValue())\n");
    assert(nestedCallTypes.ok());
    auto nestedCallMismatch = analyze(
        "fn getValue() -> String\n"
        "    return \"forty-two\"\n"
        "fn consume(value int) -> int\n"
        "    return value\n"
        "let result int = consume(getValue())\n");
    assert(!nestedCallMismatch.ok());
    auto returnMismatch = analyze(
        "fn count() -> int\n"
        "    return \"one\"\n");
    assert(!returnMismatch.ok());
    auto threadFunction = analyze(
        "thread_fn worker() -> int\n"
        "    return 1\n");
    assert(threadFunction.ok());
    bool foundThreadFunction = false;
    for (const auto& symbol : threadFunction.model.symbols) {
        if (symbol.name == "worker") foundThreadFunction = symbol.isThread;
    }
    assert(foundThreadFunction);
    auto awaitOutsideAsync = analyze(
        "async fn fetch() -> int\n"
        "    return 42\n"
        "fn run() -> int\n"
        "    return await fetch()\n");
    assert(!awaitOutsideAsync.ok());
    auto missingAwait = analyze(
        "async fn fetch() -> int\n"
        "    return 42\n"
        "fn run() -> int\n"
        "    return fetch()\n");
    assert(!missingAwait.ok());
    auto missingReturn = analyze(
        "fn count() -> int\n"
        "    let value int = 1\n");
    assert(!missingReturn.ok());
    auto completeReturn = analyze(
        "fn choose(flag bool) -> int\n"
        "    if flag\n"
        "        return 1\n"
        "    else\n"
        "        return 2\n");
    assert(completeReturn.ok());
    auto conditionMismatch = analyze("if 42\n    pass\n");
    assert(!conditionMismatch.ok());
    auto inferredBinding = analyze("let count = 1\ncount = 2\n");
    assert(!inferredBinding.ok());

    auto control = analyze("break\nreturn 1\n");
    assert(!control.ok());
    assert(control.diagnostics.size() == 2);
    auto scoped = analyze("if true\n    let hidden = 1\nprint(hidden)\n");
    assert(!scoped.ok());

    // CMM rejects allocation APIs even if user code declares them itself.
    auto declaredAllocator = analyze(
        "fn malloc(size int) -> int\n"
        "    return size\n"
        "let buffer int = malloc(64)\n");
    assert(!declaredAllocator.ok());
    bool sawCmmDiagnostic = false;
    for (const auto& diagnostic : declaredAllocator.diagnostics)
        sawCmmDiagnostic |= diagnostic.message.find("CMM forbids") != std::string::npos;
    assert(sawCmmDiagnostic);

    auto namespaceResolution = analyze(
        "namespace Graphics\n"
        "    fn draw() -> int\n"
        "        return 7\n"
        "let result int = Graphics.draw()\n");
    assert(namespaceResolution.ok());
    auto unknownNamespaceMember = analyze(
        "namespace Graphics\n"
        "    fn draw()\n"
        "        pass\n"
        "Graphics.erase()\n");
    assert(!unknownNamespaceMember.ok());
    auto namespaceBodyIsAnalyzed = analyze(
        "namespace Graphics\n"
        "    fn draw() -> int\n"
        "        return missingValue\n");
    assert(!namespaceBodyIsAnalyzed.ok());
    auto privateNamespaceAccess = analyze(
        "namespace Graphics\n"
        "    private fn helper() -> int\n"
        "        return 1\n"
        "Graphics.helper()\n");
    assert(!privateNamespaceAccess.ok());
    auto privateNamespaceInternalAccess = analyze(
        "namespace Graphics\n"
        "    private fn helper() -> int\n"
        "        return 1\n"
        "    fn draw() -> int\n"
        "        return helper()\n"
        "let result int = Graphics.draw()\n");
    assert(privateNamespaceInternalAccess.ok());
    auto publicNamespaceAccess = analyze(
        "namespace Graphics\n"
        "    public fn draw() -> int\n"
        "        return 1\n"
        "let result int = Graphics.draw()\n");
    assert(publicNamespaceAccess.ok());
    auto namespaceIsolation = analyze(
        "namespace Graphics\n"
        "    let internalValue int = 1\n"
        "let result = internalValue\n");
    assert(!namespaceIsolation.ok());

    auto allocatorMember = analyze(
        "struct Heap\n"
        "    fn alloc(size int) -> int\n"
        "        return size\n"
        "let result int = Heap.alloc(8)\n");
    assert(!allocatorMember.ok());

    auto allocatorInBlockLambda = analyze(
        "let callback = fn()\n"
        "    malloc(8)\n");
    assert(!allocatorInBlockLambda.ok());
    bool sawLambdaCmmDiagnostic = false;
    for (const auto& diagnostic : allocatorInBlockLambda.diagnostics)
        sawLambdaCmmDiagnostic |= diagnostic.message.find("CMM forbids") != std::string::npos;
    assert(sawLambdaCmmDiagnostic);

    auto allocatorInDefaultArgument = analyze(
        "fn consume(value int = malloc(8)) -> int\n"
        "    return value\n");
    assert(!allocatorInDefaultArgument.ok());
    bool sawDefaultCmmDiagnostic = false;
    for (const auto& diagnostic : allocatorInDefaultArgument.diagnostics)
        sawDefaultCmmDiagnostic |= diagnostic.message.find("CMM forbids") != std::string::npos;
    assert(sawDefaultCmmDiagnostic);

    auto explicitDeinitializer = analyze(
        "struct Resource\n"
        "    fn deinit() -> void\n"
        "        pass\n");
    assert(!explicitDeinitializer.ok());
    bool sawDeinitializerDiagnostic = false;
    for (const auto& diagnostic : explicitDeinitializer.diagnostics)
        sawDeinitializerDiagnostic |= diagnostic.message.find(
            "CMM forbids explicit lifetime-control declaration") != std::string::npos;
    assert(sawDeinitializerDiagnostic);

    // Optional chaining must not be silently typed as an ordinary access:
    // the semantic type system has no payload-aware Optional<T> yet.
    auto optionalMemberAccess = analyze(
        "struct User\n"
        "    name String\n"
        "let user User = User(\"Ada\")\n"
        "let name = user?.name\n");
    assert(!optionalMemberAccess.ok());
    bool sawOptionalMemberDiagnostic = false;
    for (const auto& diagnostic : optionalMemberAccess.diagnostics)
        sawOptionalMemberDiagnostic |= diagnostic.message.find(
            "Optional member and index access are not supported") != std::string::npos;
    assert(sawOptionalMemberDiagnostic);

    auto optionalIndexAccess = analyze(
        "let values = [1, 2]\n"
        "let item = values?[0]\n");
    assert(!optionalIndexAccess.ok());
    bool sawOptionalIndexDiagnostic = false;
    for (const auto& diagnostic : optionalIndexAccess.diagnostics)
        sawOptionalIndexDiagnostic |= diagnostic.message.find(
            "Optional member and index access are not supported") != std::string::npos;
    assert(sawOptionalIndexDiagnostic);

    // Fixed-width integer and floating-point spellings are first-class builtins
    // and remain distinct types through parameter and return checking.
    auto fixedWidthTypes = analyze(
        "fn signed8(value i8) -> i8\n"
        "    return value\n"
        "fn unsigned16(value u16) -> u16\n"
        "    return value\n"
        "fn signed32(value i32) -> i32\n"
        "    return value\n"
        "fn unsigned64(value u64) -> u64\n"
        "    return value\n"
        "fn single(value f32) -> f32\n"
        "    return value\n"
        "fn double(value f64) -> f64\n"
        "    return value\n");
    assert(fixedWidthTypes.ok());
    auto defaultWidthAliases = analyze(
        "fn signed64(value i64) -> Int\n"
        "    return value\n"
        "fn defaultInteger(value Int) -> i64\n"
        "    return value\n"
        "fn doublePrecision(value f64) -> Float\n"
        "    return value\n"
        "fn defaultFloat(value Float) -> f64\n"
        "    return value\n"
        "fn integerAlias(value Integer) -> Int\n"
        "    return value\n"
        "fn doubleAlias(value Double) -> Float\n"
        "    return value\n");
    assert(defaultWidthAliases.ok());
    auto widthPreservingArithmetic = analyze(
        "fn addSingle(left f32, right f32) -> f32\n"
        "    return left + right\n"
        "fn addUnsigned(left u32, right u32) -> u32\n"
        "    return left + right\n");
    assert(widthPreservingArithmetic.ok());
    auto mixedWidthArithmetic = analyze(
        "fn invalidAdd(left i8, right i16) -> i8\n"
        "    return left + right\n");
    assert(!mixedWidthArithmetic.ok());
    auto mixedSignednessArithmetic = analyze(
        "fn invalidSignedAdd(left i32, right u32) -> i32\n"
        "    return left + right\n");
    assert(!mixedSignednessArithmetic.ok());
    auto mixedFloatWidths = analyze(
        "fn invalidFloatAdd(left f32, right f64) -> f32\n"
        "    return left + right\n");
    assert(!mixedFloatWidths.ok());
    auto mismatchedWidths = analyze(
        "fn narrow(value i8) -> i16\n"
        "    return value\n");
    assert(!mismatchedWidths.ok());
    auto contracts = analyze(
        "fn bounded(a u64, b u64) -> u64\n"
        "    requires a <= b\n"
        "    ensures result == b\n"
        "    return b\n");
    assert(contracts.ok());
    auto invalidContractType = analyze(
        "fn bounded(a u64) -> u64\n"
        "    requires a\n"
        "    return a\n");
    assert(!invalidContractType.ok());
    auto thenAfterWhile = analyze(
        "fn count() -> int\n"
        "    var index int = 0\n"
        "    while index < 2\n"
        "        index += 1\n"
        "    then\n"
        "        print(index)\n"
        "    return index\n");
    assert(thenAfterWhile.ok());

    auto thenBinding = analyze(
        "fn sequence() -> int\n"
        "    then finalValue = 1\n"
        "    return finalValue\n");
    assert(thenBinding.ok());

    return 0;
}

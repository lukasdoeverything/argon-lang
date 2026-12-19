#include "swanc/Compiler.hpp"
#include "swanc/Lexer.hpp"
#include "swanc/parser/Parser.hpp"
#include "swanc/semantic/SemanticAnalyzer.hpp"
#include "swanc/cmm/SourcePipeline.hpp"
#include "swanc/pipeline/Stages.hpp"

#include <algorithm>

#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

int main() {
    swanc::Compiler compiler;

    const std::string validSource =
        "fn main()\n"
        "    print(\"Hello, World!\")\n";

    const swanc::CompilationResult valid =
        compiler.compile(validSource, "valid.swan");

    assert(valid.ok());
    bool sawEntrySourceFile = false;
    for (const auto& function : valid.module.functions)
        sawEntrySourceFile |= function.name == "main" &&
            function.sourceFile == "valid.swan";
    assert(sawEntrySourceFile);
    assert(valid.statistics.tokenCount > 0);
    assert(valid.statistics.topLevelStatementCount == 1);
    assert(valid.statistics.hirNodeCount == valid.hirModule.nodes.size());
    assert(valid.statistics.thirNodeCount == valid.thirModule.nodes.size());
    assert(valid.thirModule.root == valid.hirModule.root);
    assert(valid.thirModule.nodes.size() == valid.hirModule.nodes.size());
    assert(valid.thirModule.functions.size() == 1);
    // THIR carries explicit typed operand edges and literal/operator facts,
    // rather than requiring later stages to reinterpret HIR node payloads.
    const auto expressionGraphCompilation = compiler.compile(
        "fn calculate(left Int, right Int) -> Int\n"
        "    let total = left + right\n"
        "    return total\n",
        "thir-expression-graph.swan");
    assert(expressionGraphCompilation.ok());
    bool sawTypedBinary = false;
    for (std::size_t index = 0;
         index < expressionGraphCompilation.thirModule.nodes.size(); ++index) {
        const auto& typedNode = expressionGraphCompilation.thirModule.nodes[index];
        const auto& sourceNode = expressionGraphCompilation.thirModule.source.nodes[index];
        if (sourceNode.kind == swanc::hir::NodeKind::Binary) {
            assert(typedNode.hasType);
            assert(typedNode.operation == "+");
            assert(typedNode.operands.size() == 2);
            assert(typedNode.operands[0] == sourceNode.left);
            assert(typedNode.operands[1] == sourceNode.right);
            sawTypedBinary = true;
        }
        if (sourceNode.kind == swanc::hir::NodeKind::Integer ||
            sourceNode.kind == swanc::hir::NodeKind::String) {
            assert(typedNode.hasLiteral);
            assert(typedNode.literal == sourceNode.value);
        }
    }
    assert(sawTypedBinary);
    assert(valid.thirModule.functions.front().entryBlock == 1);
    assert(valid.thirModule.functions.front().blocks.size() == 1);
    assert(valid.thirModule.functions.front().blocks.front().statements.size() == 1);
    bool hasTypedFunction = false;
    for (const auto& node : valid.thirModule.nodes) {
        if (node.hasSymbol) hasTypedFunction = true;
    }
    assert(hasTypedFunction);
    assert(valid.hirModule.root != swanc::hir::InvalidNode);
    assert(swanc::hir::Verifier::verify(valid.hirModule).empty());
    const auto flowCompilation = compiler.compile(
        "fn choose(value Int) -> Int\n"
        "    if value > 0\n"
        "        return value\n"
        "    else\n"
        "        return 0\n"
        "    return 99\n"
        "fn main() -> Int\n"
        "    return choose(2)\n",
        "thir-flow.swan");
    assert(flowCompilation.ok());
    assert(flowCompilation.thirModule.functions.size() == 2);
    bool sawConditionalFlow = false;
    std::size_t flowReturnCount = 0;
    std::size_t unreachableFlowCount = 0;
    for (const auto& function : flowCompilation.thirModule.functions) {
        for (const auto& block : function.blocks) {
            sawConditionalFlow |=
                block.terminator.kind == swanc::thir::FlowTerminatorKind::Conditional;
            flowReturnCount +=
                block.terminator.kind == swanc::thir::FlowTerminatorKind::Return ? 1 : 0;
            unreachableFlowCount +=
                block.terminator.kind == swanc::thir::FlowTerminatorKind::Unreachable ? 1 : 0;
        }
    }
    assert(sawConditionalFlow);
    assert(flowReturnCount == 3);
    assert(unreachableFlowCount == 1);
    const auto optimizedFlowCompilation = compiler.compile(
        "fn main() -> Int\n"
        "    if true\n"
        "        return 1\n"
        "    else\n"
        "        return 2\n"
        "    while false\n"
        "        return 3\n",
        "thir-optimized-flow.swan");
    assert(optimizedFlowCompilation.ok());
    assert(optimizedFlowCompilation.thirModule.functions.size() == 1);
    const auto& optimizedFlow = optimizedFlowCompilation.thirModule.functions.front();
    std::size_t optimizedFlowReturns = 0;
    std::size_t optimizedFlowConditionals = 0;
    for (const auto& block : optimizedFlow.blocks) {
        optimizedFlowReturns +=
            block.terminator.kind == swanc::thir::FlowTerminatorKind::Return ? 1 : 0;
        optimizedFlowConditionals +=
            block.terminator.kind == swanc::thir::FlowTerminatorKind::Conditional ? 1 : 0;
    }
    assert(optimizedFlowReturns == 1);
    assert(optimizedFlowConditionals == 0);
    assert(optimizedFlowCompilation.statistics.functionCount > 0);
    assert(flowCompilation.statistics.functionCount > 0);
    assert(valid.statistics.hirOptimization.passesExecuted == 1);
    assert(valid.statistics.silDemandedValueCount > 0);
    assert(valid.statistics.silDemandReachableBlockCount > 0);
    assert(!valid.mirModule.functions.empty());
    assert(valid.statistics.mirBlockCount > 0);
    assert(valid.statistics.mirLocalCount > 0);
    assert(swanc::mir::Verifier::verify(valid.mirModule).empty());
    // CMM performs source planning before lexing, then verifies typed MIR
    // ownership/storage facts and materializes the runtime operations into IR.
    assert(valid.cmmPlan.ok());
    assert(valid.cmmPlan.analysis.functions.size() == valid.mirModule.functions.size());
    assert(valid.statistics.cmmOperationCount == valid.cmmPlan.operations.size());
    assert(valid.statistics.cmmBindingCount == 0);
    assert(valid.statistics.cmmPlannedOperationCount == 0);
    assert(swanc::ir::Verifier{}.verify(valid.module).empty());

    // Fixed-width scalar signatures survive semantic analysis, IR generation,
    // SIL/MIR lowering, CMM layout, and native code generation.
    const auto fixedWidthCompilation = compiler.compile(
        "fn signed8(value i8) -> i8\n"
        "    return value\n"
        "fn unsigned32(value u32) -> u32\n"
        "    return value\n"
        "fn single(value f32) -> f32\n"
        "    return value\n"
        "fn signed64(value i64) -> i64\n"
        "    return value\n"
        "fn doublePrecision(value f64) -> f64\n"
        "    return value\n"
        "fn addSingle(left f32, right f32) -> f32\n"
        "    return left + right\n"
        "fn addUnsigned(left u32, right u32) -> u32\n"
        "    return left + right\n",
        "fixed-width.swan");
    assert(fixedWidthCompilation.ok());
    assert(swanc::ir::Verifier{}.verify(fixedWidthCompilation.module).empty());
    bool sawI8 = false;
    bool sawU32 = false;
    bool sawF32 = false;
    bool sawI64 = false;
    bool sawF64 = false;
    for (const auto& function : fixedWidthCompilation.module.functions) {
        sawI8 |= function.returnType.name == "i8";
        sawU32 |= function.returnType.name == "u32";
        sawF32 |= function.returnType.name == "f32";
        sawI64 |= function.returnType.name == "i64";
        sawF64 |= function.returnType.name == "f64";
    }
    assert(sawI8 && sawU32 && sawF32 && sawI64 && sawF64);
    bool sawF32Arithmetic = false;
    bool sawU32Arithmetic = false;
    for (const auto& function : fixedWidthCompilation.module.functions) {
        for (const auto& block : function.blocks) {
            for (const auto& instruction : block.instructions) {
                if (instruction.opcode != swanc::ir::Opcode::Binary ||
                    instruction.text != "+") continue;
                sawF32Arithmetic |= instruction.type.kind == swanc::ir::TypeKind::Float &&
                                    instruction.type.name == "f32";
                sawU32Arithmetic |= instruction.type.kind == swanc::ir::TypeKind::Int &&
                                    instruction.type.name == "u32";
            }
        }
    }
    assert(sawF32Arithmetic && sawU32Arithmetic);

    // THIR declaration facts must remain consistent with the semantic model.
    {
        const std::string typedSource =
            "fn main()\n"
            "    let value int = 1\n"
            "    let result = value + 2\n";
        swanc::ast::Arena arena;
        swanc::ast::ArenaScope arenaScope(arena);
        swanc::Lexer lexer(typedSource, "thir-verifier.swan");
        auto lexed = lexer.tokenize();
        assert(lexed.ok());
        swanc::parser::Parser parser(std::move(lexed.tokens));
        auto parsed = parser.parse();
        assert(parsed.ok());
        swanc::semantic::SemanticAnalyzer analyzer;
        auto analyzed = analyzer.analyze(parsed);
        assert(analyzed.ok());
        auto typed = swanc::thir::Lowering::run(parsed.program, analyzed.model);
        assert(typed.ok());
        auto inconsistentMutability = typed.module;
        bool changedDeclaration = false;
        for (auto& node : inconsistentMutability.nodes) {
            if (node.hasSymbol && node.isMutable == false &&
                inconsistentMutability.source.get(node.id)->kind ==
                    swanc::hir::NodeKind::Variable) {
                node.isMutable = true;
                changedDeclaration = true;
                break;
            }
        }
        assert(changedDeclaration);
        const auto mutabilityErrors =
            swanc::thir::Verifier::verify(inconsistentMutability, analyzed.model);
        assert(!mutabilityErrors.empty());

        auto inconsistentConstness = typed.module;
        bool changedConstness = false;
        for (auto& node : inconsistentConstness.nodes) {
            const auto* source = inconsistentConstness.source.get(node.id);
            if (node.hasSymbol && source &&
                source->kind == swanc::hir::NodeKind::Variable) {
                node.isConstant = !node.isConstant;
                changedConstness = true;
                break;
            }
        }
        assert(changedConstness);
        const auto constnessErrors =
            swanc::thir::Verifier::verify(inconsistentConstness, analyzed.model);
        assert(!constnessErrors.empty());

        auto inconsistentType = typed.module;
        for (auto& node : inconsistentType.nodes) {
            if (node.hasType && node.type.spelling == "int") {
                node.type.category = swanc::thir::TypeCategory::Floating;
                break;
            }
        }
        const auto typeErrors =
            swanc::thir::Verifier::verify(inconsistentType, analyzed.model);
        assert(!typeErrors.empty());

        auto inconsistentOperands = typed.module;
        bool changedOperands = false;
        for (auto& node : inconsistentOperands.nodes) {
            const auto* source = inconsistentOperands.source.get(node.id);
            if (source && source->kind == swanc::hir::NodeKind::Binary) {
                node.operands.clear();
                changedOperands = true;
                break;
            }
        }
        assert(changedOperands);
        const auto operandErrors =
            swanc::thir::Verifier::verify(inconsistentOperands, analyzed.model);
        assert(!operandErrors.empty());

        auto inconsistentOperator = typed.module;
        bool changedOperator = false;
        for (auto& node : inconsistentOperator.nodes) {
            const auto* source = inconsistentOperator.source.get(node.id);
            if (source && source->kind == swanc::hir::NodeKind::Binary) {
                node.operation = "-";
                changedOperator = true;
                break;
            }
        }
        assert(changedOperator);
        const auto operatorErrors =
            swanc::thir::Verifier::verify(inconsistentOperator, analyzed.model);
        assert(!operatorErrors.empty());

        auto inconsistentLiteral = typed.module;
        bool changedLiteral = false;
        for (auto& node : inconsistentLiteral.nodes) {
            const auto* source = inconsistentLiteral.source.get(node.id);
            if (source && source->kind == swanc::hir::NodeKind::Integer) {
                node.literal = "999";
                changedLiteral = true;
                break;
            }
        }
        assert(changedLiteral);
        const auto literalErrors =
            swanc::thir::Verifier::verify(inconsistentLiteral, analyzed.model);
        assert(!literalErrors.empty());
    }

    // Executable THIR bodies must not borrow statements or values from
    // another function, even when the referenced HIR nodes are globally valid.
    {
        const std::string ownershipSource =
            "fn first() -> Int\n"
            "    let firstValue = 1\n"
            "    return firstValue\n"
            "fn second() -> Int\n"
            "    let secondValue = 2\n"
            "    return secondValue\n"
            "fn third(flag Bool) -> Int\n"
            "    if flag\n"
            "        return 3\n"
            "    else\n"
            "        return 4\n";
        swanc::ast::Arena arena;
        swanc::ast::ArenaScope arenaScope(arena);
        swanc::Lexer lexer(ownershipSource, "thir-function-ownership.swan");
        auto lexed = lexer.tokenize();
        assert(lexed.ok());
        swanc::parser::Parser parser(std::move(lexed.tokens));
        auto parsed = parser.parse();
        assert(parsed.ok());
        swanc::semantic::SemanticAnalyzer analyzer;
        auto analyzed = analyzer.analyze(parsed);
        assert(analyzed.ok());
        auto typed = swanc::thir::Lowering::run(parsed.program, analyzed.model);
        assert(typed.ok());
        assert(typed.module.functions.size() == 3);

        auto borrowedStatement = typed.module;
        const auto& secondBlock = borrowedStatement.functions[1].blocks.front();
        assert(!secondBlock.statements.empty());
        borrowedStatement.functions[0].blocks.front().statements.push_back(
            secondBlock.statements.front());
        const auto statementOwnershipErrors =
            swanc::thir::Verifier::verify(borrowedStatement, analyzed.model);
        assert(std::any_of(statementOwnershipErrors.begin(),
                           statementOwnershipErrors.end(),
            [](const auto& error) {
                return error.message.find("not owned by its function") != std::string::npos;
            }));

        auto borrowedReturnValue = typed.module;
        auto secondReturn = std::find_if(
            borrowedReturnValue.functions[1].blocks.begin(),
            borrowedReturnValue.functions[1].blocks.end(),
            [](const auto& block) {
                return block.terminator.kind ==
                    swanc::thir::FlowTerminatorKind::Return;
            });
        auto firstReturn = std::find_if(
            borrowedReturnValue.functions[0].blocks.begin(),
            borrowedReturnValue.functions[0].blocks.end(),
            [](const auto& block) {
                return block.terminator.kind ==
                    swanc::thir::FlowTerminatorKind::Return;
            });
        assert(secondReturn != borrowedReturnValue.functions[1].blocks.end());
        assert(firstReturn != borrowedReturnValue.functions[0].blocks.end());
        assert(secondReturn->terminator.returnValue != swanc::hir::InvalidNode);
        firstReturn->terminator.returnValue = secondReturn->terminator.returnValue;
        const auto returnOwnershipErrors =
            swanc::thir::Verifier::verify(borrowedReturnValue, analyzed.model);
        assert(std::any_of(returnOwnershipErrors.begin(),
                           returnOwnershipErrors.end(),
            [](const auto& error) {
                return error.message.find("return value is not owned") != std::string::npos;
            }));

        // Conditional operands must obey the same function-local ownership
        // rule as executable statements and return values.
        auto borrowedCondition = typed.module;
        const auto foreignCondition = std::find_if(
            borrowedCondition.source.nodes.begin(), borrowedCondition.source.nodes.end(),
            [](const auto& node) { return node.kind == swanc::hir::NodeKind::If; });
        assert(foreignCondition != borrowedCondition.source.nodes.end());
        auto& firstEntry = borrowedCondition.functions.front().blocks.front();
        firstEntry.terminator.kind = swanc::thir::FlowTerminatorKind::Conditional;
        firstEntry.terminator.condition = foreignCondition->condition;
        firstEntry.terminator.returnValue = swanc::hir::InvalidNode;
        firstEntry.terminator.first = firstEntry.id;
        firstEntry.terminator.second = firstEntry.id;
        const auto conditionOwnershipErrors =
            swanc::thir::Verifier::verify(borrowedCondition, analyzed.model);
        assert(std::any_of(conditionOwnershipErrors.begin(),
                           conditionOwnershipErrors.end(),
            [](const auto& error) {
                return error.message.find("conditional value is not owned") != std::string::npos;
            }));
    }

    // Lexically nested functions retain independent executable ownership:
    // an outer function must not borrow a nested function's local declarations.
    {
        const std::string nestedFunctionSource =
            "fn outer() -> Int\n"
            "    fn inner() -> Int\n"
            "        let innerValue = 2\n"
            "        return innerValue\n"
            "    return 1\n"
            "fn main() -> Int\n"
            "    return outer()\n";
        swanc::ast::Arena arena;
        swanc::ast::ArenaScope arenaScope(arena);
        swanc::Lexer lexer(nestedFunctionSource, "thir-nested-function-ownership.swan");
        auto lexed = lexer.tokenize();
        assert(lexed.ok());
        swanc::parser::Parser parser(std::move(lexed.tokens));
        auto parsed = parser.parse();
        assert(parsed.ok());
        swanc::semantic::SemanticAnalyzer analyzer;
        auto analyzed = analyzer.analyze(parsed);
        assert(analyzed.ok());
        auto typed = swanc::thir::Lowering::run(parsed.program, analyzed.model);
        assert(typed.ok());
        const auto nestedLocal = std::find_if(
            typed.module.source.nodes.begin(), typed.module.source.nodes.end(),
            [](const auto& node) {
                return node.kind == swanc::hir::NodeKind::Variable &&
                       node.name == "innerValue";
            });
        assert(nestedLocal != typed.module.source.nodes.end());
        auto borrowedNestedLocal = typed.module;
        auto outerFunction = std::find_if(
            borrowedNestedLocal.functions.begin(), borrowedNestedLocal.functions.end(),
            [&](const auto& function) {
                const auto* declaration =
                    borrowedNestedLocal.source.get(function.declaration);
                return declaration && declaration->name == "outer";
            });
        assert(outerFunction != borrowedNestedLocal.functions.end());
        outerFunction->blocks.front().statements.push_back(nestedLocal->id);
        const auto nestedOwnershipErrors =
            swanc::thir::Verifier::verify(borrowedNestedLocal, analyzed.model);
        assert(std::any_of(nestedOwnershipErrors.begin(), nestedOwnershipErrors.end(),
            [](const auto& error) {
                return error.message.find("not owned by its function") != std::string::npos;
            }));
    }

    // Block-bodied lambdas are independent executable ownership domains,
    // just like nested named functions.
    {
        const std::string lambdaOwnershipSource =
            "fn outer() -> Int\n"
            "    let callback = fn() -> Int\n"
            "        let lambdaValue = 2\n"
            "        return lambdaValue\n"
            "    return 1\n"
            "fn main() -> Int\n"
            "    return outer()\n";
        swanc::ast::Arena arena;
        swanc::ast::ArenaScope arenaScope(arena);
        swanc::Lexer lexer(lambdaOwnershipSource, "thir-lambda-ownership.swan");
        auto lexed = lexer.tokenize();
        assert(lexed.ok());
        swanc::parser::Parser parser(std::move(lexed.tokens));
        auto parsed = parser.parse();
        assert(parsed.ok());
        swanc::semantic::SemanticAnalyzer analyzer;
        auto analyzed = analyzer.analyze(parsed);
        assert(analyzed.ok());
        auto typed = swanc::thir::Lowering::run(parsed.program, analyzed.model);
        assert(typed.ok());
        const auto lambdaLocal = std::find_if(
            typed.module.source.nodes.begin(), typed.module.source.nodes.end(),
            [](const auto& node) {
                return node.kind == swanc::hir::NodeKind::Variable &&
                       node.name == "lambdaValue";
            });
        assert(lambdaLocal != typed.module.source.nodes.end());
        auto borrowedLambdaLocal = typed.module;
        auto outerFunction = std::find_if(
            borrowedLambdaLocal.functions.begin(), borrowedLambdaLocal.functions.end(),
            [&](const auto& function) {
                const auto* declaration =
                    borrowedLambdaLocal.source.get(function.declaration);
                return declaration && declaration->name == "outer";
            });
        assert(outerFunction != borrowedLambdaLocal.functions.end());
        outerFunction->blocks.front().statements.push_back(lambdaLocal->id);
        const auto lambdaOwnershipErrors =
            swanc::thir::Verifier::verify(borrowedLambdaLocal, analyzed.model);
        assert(std::any_of(lambdaOwnershipErrors.begin(), lambdaOwnershipErrors.end(),
            [](const auto& error) {
                return error.message.find("not owned by its function") != std::string::npos;
            }));

        // The closure expression remains an outer-function value even though
        // its block body is excluded from the outer executable ownership set.
        const std::string returnedLambdaSource =
            "fn make() -> Function<Int>\n"
            "    return fn() -> Int => 2\n";
        swanc::ast::Arena returnArena;
        swanc::ast::ArenaScope returnArenaScope(returnArena);
        swanc::Lexer returnLexer(returnedLambdaSource, "thir-returned-lambda.swan");
        auto returnLexed = returnLexer.tokenize();
        assert(returnLexed.ok());
        swanc::parser::Parser returnParser(std::move(returnLexed.tokens));
        auto returnParsed = returnParser.parse();
        assert(returnParsed.ok());
        swanc::semantic::SemanticAnalyzer returnAnalyzer;
        auto returnAnalyzed = returnAnalyzer.analyze(returnParsed);
        assert(returnAnalyzed.ok());
        const auto returnedLambda =
            swanc::thir::Lowering::run(returnParsed.program, returnAnalyzed.model);
        assert(returnedLambda.ok());
    }

    // Generic substitution metadata must be unique and complete in THIR.
    {
        const std::string genericTypedSource =
            "fn identity<T>(value T) -> T\n"
            "    return value\n"
            "fn main() -> int\n"
            "    let number int = identity(1)\n"
            "    return number\n";
        swanc::ast::Arena arena;
        swanc::ast::ArenaScope arenaScope(arena);
        swanc::Lexer lexer(genericTypedSource, "thir-generic-verifier.swan");
        auto lexed = lexer.tokenize();
        assert(lexed.ok());
        swanc::parser::Parser parser(std::move(lexed.tokens));
        auto parsed = parser.parse();
        assert(parsed.ok());
        swanc::semantic::SemanticAnalyzer analyzer;
        auto analyzed = analyzer.analyze(parsed);
        assert(analyzed.ok());
        auto typed = swanc::thir::Lowering::run(parsed.program, analyzed.model);
        assert(typed.ok());
        const auto specializationPlan =
            swanc::thir::Monomorphizer::collect(typed.module);
        assert(specializationPlan.ok());
        assert(specializationPlan.callSites.size() == 1);
        assert(specializationPlan.uniqueSpecializations == 1);
        auto duplicateSubstitution = typed.module;
        bool foundGenericCall = false;
        for (auto& node : duplicateSubstitution.nodes) {
            if (node.genericTypeArguments.empty()) continue;
            node.genericTypeArguments.push_back(node.genericTypeArguments.front());
            foundGenericCall = true;
            break;
        }
        assert(foundGenericCall);
        const auto genericErrors =
            swanc::thir::Verifier::verify(duplicateSubstitution, analyzed.model);
        assert(!genericErrors.empty());

        auto unknownSubstitution = typed.module;
        for (auto& node : unknownSubstitution.nodes) {
            if (node.genericTypeArguments.empty()) continue;
            node.genericTypeArguments.front().first = "NotADeclaredParameter";
            break;
        }
        const auto unknownErrors =
            swanc::thir::Verifier::verify(unknownSubstitution, analyzed.model);
        assert(!unknownErrors.empty());
    }

    const std::string genericSource =
        "fn identity<T>(value T) -> T\n"
        "    return value\n"
        "fn main() -> int\n"
        "    let number int = identity(42)\n"
        "    let repeated int = identity(7)\n"
        "    let word String = identity(\"swan\")\n"
        "    return number + repeated\n";
    const swanc::CompilationResult genericResult =
        compiler.compile(genericSource, "generic.swan");
    if (!genericResult.ok()) {
        for (const auto& diagnostic : genericResult.diagnostics)
            std::cerr << diagnostic.message << "\n";
    }
    assert(genericResult.ok());
    assert(genericResult.statistics.thirGenericCallSiteCount == 3);
    assert(genericResult.statistics.thirUniqueSpecializationCount == 2);
    assert(genericResult.statistics.cmmBindingCount == 3);
    assert(genericResult.statistics.cmmPlannedOperationCount >= 4);
    assert(genericResult.statistics.cmmEscapeCount >= 1);

    const auto moduleRoot = std::filesystem::temp_directory_path() / "swan-module-resolution-test";
    std::filesystem::create_directories(moduleRoot);
    {
        std::ofstream helper(moduleRoot / "helper.swan", std::ios::binary);
        helper << "fn addOne(value Int) -> Int\n"
                  "    return value + 1\n";
    }
    swanc::CompilerOptions moduleOptions;
    moduleOptions.moduleSearchPaths.push_back(moduleRoot.string());
    swanc::Compiler moduleCompiler(moduleOptions);
    const auto importedModule = moduleCompiler.compile(
        "import helper\n"
        "fn main() -> Int\n"
        "    return helper.addOne(41)\n",
        "module-entry.swan"
    );
    if (!importedModule.ok()) {
        for (const auto& diagnostic : importedModule.diagnostics)
            std::cerr << diagnostic.filename << ": " << diagnostic.message << "\n";
    }
    assert(importedModule.ok());
    assert(importedModule.statistics.functionCount >= 2);
    bool sawImportedSourceFile = false;
    bool sawImportedEntryFile = false;
    for (const auto& function : importedModule.module.functions) {
        sawImportedSourceFile |=
            std::filesystem::path(function.sourceFile).filename() == "helper.swan";
        sawImportedEntryFile |= function.name == "main" &&
            function.sourceFile == "module-entry.swan";
    }
    assert(sawImportedSourceFile && sawImportedEntryFile);
    std::filesystem::remove_all(moduleRoot);

#ifdef SWAN_TEST_STDLIB_DIR
    swanc::CompilerOptions mathOptions;
    mathOptions.moduleSearchPaths.push_back(SWAN_TEST_STDLIB_DIR);
    swanc::Compiler mathCompiler(mathOptions);
    const auto mathResult = mathCompiler.compile(
        "import math\n"
        "fn main() -> Int\n"
        "    return math.sum([1, 2, 3])\n",
        "math-entry.swan"
    );
    if (!mathResult.ok()) {
        for (const auto& diagnostic : mathResult.diagnostics)
            std::cerr << diagnostic.filename << ": " << diagnostic.message << "\n";
    }
    assert(mathResult.ok());

    const auto stdResult = mathCompiler.compile(
        "import std\n"
        "fn main()\n"
        "    std.println(\"Swan\")\n"
        "    std.assert(true)\n",
        "std-entry.swan"
    );
    if (!stdResult.ok()) {
        for (const auto& diagnostic : stdResult.diagnostics)
            std::cerr << diagnostic.filename << ": " << diagnostic.message << "\n";
    }
    assert(stdResult.ok());
#endif
    assert(genericResult.hirModule.root != swanc::hir::InvalidNode);
    assert(genericResult.thirModule.root != swanc::hir::InvalidNode);
    assert(genericResult.statistics.thirNodeCount == genericResult.statistics.hirNodeCount);
    bool hirHasGenericDeclaration = false;
    for (const auto& node : genericResult.hirModule.nodes) {
        if (node.kind == swanc::hir::NodeKind::Function &&
            node.name == "identity" && node.genericParameters.size() == 1)
            hirHasGenericDeclaration = true;
    }
    assert(hirHasGenericDeclaration);
    bool thirHasTypedGeneric = false;
    for (const auto& node : genericResult.thirModule.nodes) {
        if (node.hasSymbol && node.hasType) thirHasTypedGeneric = true;
    }
    assert(thirHasTypedGeneric);
    std::size_t genericTemplates = 0;
    std::size_t genericSpecializations = 0;
    for (const auto& function : genericResult.module.functions) {
        if (function.isGenericTemplate) ++genericTemplates;
        if (function.genericSpecializationOf != swanc::ir::InvalidSymbol)
            ++genericSpecializations;
    }
    assert(genericTemplates == 1);
    assert(genericSpecializations == 2);

    const std::string nestedGenericSource =
        "fn inner<U>(value U) -> U\n"
        "    return value\n"
        "fn outer<T>(value T) -> T\n"
        "    return inner(value)\n"
        "fn main() -> int\n"
        "    return outer(42)\n";
    const swanc::CompilationResult nestedGenericResult =
        compiler.compile(nestedGenericSource, "nested-generic.swan");
    assert(nestedGenericResult.ok());
    std::size_t nestedSpecializations = 0;
    for (const auto& function : nestedGenericResult.module.functions) {
        if (function.genericSpecializationOf != swanc::ir::InvalidSymbol)
            ++nestedSpecializations;
    }
    assert(nestedSpecializations == 2);

    const std::string validTraitSource =
        "fn constrained<T is Comparable & Hashable>(value T) -> T\n"
        "    return value\n"
        "fn main() -> int\n"
        "    return constrained(42)\n";
    const auto validTraitResult = compiler.compile(validTraitSource, "valid-trait.swan");
    assert(validTraitResult.ok());

    const std::string invalidTraitSource =
        "fn numeric<T is Numeric>(value T) -> T\n"
        "    return value\n"
        "fn main() -> String\n"
        "    return numeric(\"not numeric\")\n";
    const auto invalidTraitResult = compiler.compile(invalidTraitSource, "invalid-trait.swan");
    assert(!invalidTraitResult.ok());
    assert(invalidTraitResult.diagnostics.front().stage ==
           swanc::CompilationStage::TraitResolution);

    const std::string userTraitSource =
        "trait Printable\n"
        "    fn display(value Player) -> String\n"
        "struct Player\n"
        "    health int\n"
        "impl Printable for Player\n"
        "    fn display(value Player) -> String\n"
        "        return \"player\"\n"
        "fn preserve<T is Printable>(value T) -> T\n"
        "    return value\n"
        "fn main() -> Player\n"
        "    return preserve(Player(0))\n";
    const auto userTraitResult = compiler.compile(userTraitSource, "user-trait.swan");
    assert(userTraitResult.ok());
    bool hirHasTrait = false;
    bool hirHasImplementation = false;
    for (const auto& node : userTraitResult.hirModule.nodes) {
        hirHasTrait = hirHasTrait || node.kind == swanc::hir::NodeKind::Trait;
        hirHasImplementation = hirHasImplementation || node.kind == swanc::hir::NodeKind::Impl;
    }
    assert(hirHasTrait && hirHasImplementation);

    const std::string incompleteTraitSource =
        "trait Printable\n"
        "    fn display(value Player) -> String\n"
        "struct Player\n"
        "    health int\n"
        "impl Printable for Player\n"
        "    pass\n"
        "fn preserve<T is Printable>(value T) -> T\n"
        "    return value\n"
        "fn main() -> Player\n"
        "    return preserve(Player(0))\n";
    const auto incompleteTraitResult =
        compiler.compile(incompleteTraitSource, "incomplete-trait.swan");
    assert(!incompleteTraitResult.ok());
    assert(incompleteTraitResult.diagnostics.front().stage ==
           swanc::CompilationStage::TraitResolution);

    const std::string unknownTraitSource =
        "fn custom<T is MadeUp>(value T) -> T\n"
        "    return value\n"
        "fn main() -> int\n"
        "    return custom(1)\n";
    const auto unknownTraitResult = compiler.compile(unknownTraitSource, "unknown-trait.swan");
    assert(!unknownTraitResult.ok());
    assert(unknownTraitResult.diagnostics.front().stage ==
           swanc::CompilationStage::TraitResolution);

    const std::string lexicalError =
        "let value = \"unterminated\n";

    const swanc::CompilationResult invalidLexical =
        compiler.compile(lexicalError, "invalid-lexical.swan");

    assert(!invalidLexical.ok());
    assert(!invalidLexical.diagnostics.empty());
    // CMM runs before the regular lexer and owns malformed quoted spans
    // encountered while scanning raw source.
    assert(invalidLexical.diagnostics.front().stage ==
           swanc::CompilationStage::CMMPreprocessing);
    assert(invalidLexical.diagnostics.front().location.line == 1);
    assert(invalidLexical.diagnostics.front().location.column == 13);

    const std::string multilineLexicalError =
        "let first = 1\r\nlet broken = \"unterminated\n";
    const auto invalidMultiline =
        compiler.compile(multilineLexicalError, "invalid-multiline.swan");
    assert(!invalidMultiline.ok());
    assert(invalidMultiline.diagnostics.front().stage ==
           swanc::CompilationStage::CMMPreprocessing);
    assert(invalidMultiline.diagnostics.front().location.line == 2);
    assert(invalidMultiline.diagnostics.front().location.column == 14);

    const std::string semanticError =
        "let value MissingType = 1\n";

    const swanc::CompilationResult invalidSemantic =
        compiler.compile(semanticError, "invalid-semantic.swan");

    assert(!invalidSemantic.ok());
    assert(!invalidSemantic.diagnostics.empty());
    assert(invalidSemantic.diagnostics.front().stage ==
           swanc::CompilationStage::SemanticAnalysis);

    const std::string macroSource =
        "macro identity($value)\n"
        "    $value\n"
        "fn main() -> int\n"
        "    return identity!(42)\n";
    const auto macroResult = compiler.compile(macroSource, "macro.swan");
    assert(macroResult.ok());
    assert(macroResult.statistics.functionCount == 1);

    const std::string invalidMacroSource =
        "macro identity($value)\n"
        "    $value\n"
        "fn main() -> int\n"
        "    return identity!()\n";
    const auto invalidMacroResult =
        compiler.compile(invalidMacroSource, "invalid-macro.swan");
    assert(!invalidMacroResult.ok());
    assert(invalidMacroResult.diagnostics.front().stage ==
           swanc::CompilationStage::MacroExpansion);

    swanc::CompilerOptions noOptimizationOptions;
    noOptimizationOptions.optimizationLevel =
        swanc::ir::OptimizationLevel::None;

    swanc::Compiler noOptimizationCompiler(noOptimizationOptions);
    const swanc::CompilationResult unoptimized =
        noOptimizationCompiler.compile(validSource, "unoptimized.swan");

    assert(unoptimized.ok());
    assert(unoptimized.statistics.optimization.instructionsRemoved == 0);

    // With the legacy IR optimizer disabled, SIL constant CSE must still
    // be reflected in the IR consumed by MIR construction.
    const std::string repeatedLiteralSource =
        "fn main()\n"
        "    print(1)\n"
        "    print(1)\n";
    const auto silMaterialized =
        noOptimizationCompiler.compile(repeatedLiteralSource, "sil-materialization.swan");
    if (!silMaterialized.ok()) {
        for (const auto& diagnostic : silMaterialized.diagnostics)
            std::cerr << diagnostic.message << "\n";
    }
    assert(silMaterialized.ok());
    std::size_t silLiteralCount = 0;
    for (const auto& function : silMaterialized.silModule.functions) {
        if (function.name != "main") continue;
        for (const auto& block : function.blocks)
            for (const auto& instruction : block.instructions)
                if (instruction.opcode == swanc::sil::Opcode::Constant &&
                    instruction.literal == "1") ++silLiteralCount;
    }
    std::size_t materializedIRLiteralCount = 0;
    for (const auto& function : silMaterialized.module.functions) {
        if (function.name != "main") continue;
        for (const auto& block : function.blocks)
            for (const auto& instruction : block.instructions)
                if (instruction.opcode == swanc::ir::Opcode::Constant &&
                    instruction.text == "1") ++materializedIRLiteralCount;
    }
    assert(silLiteralCount == 1);
    assert(materializedIRLiteralCount == silLiteralCount);
    assert(swanc::ir::Verifier{}.verify(silMaterialized.module).empty());


    // IR monomorphization must canonicalize substitution order while
    // keeping delimiter-containing type spellings collision-safe.
    {
        swanc::ir::Module module;
        swanc::ir::Function generic;
        generic.symbol = 1;
        generic.name = "pair";
        generic.isGenericTemplate = true;
        generic.genericParameters = {"T", "U"};
        module.functions.push_back(std::move(generic));

        swanc::ir::Function caller;
        caller.symbol = 2;
        caller.name = "main";
        swanc::ir::BasicBlock entry;
        entry.id = 1;
        const auto addGenericCall = [&](std::vector<std::pair<std::string, std::string>> arguments) {
            swanc::ir::Instruction call;
            call.opcode = swanc::ir::Opcode::Call;
            call.symbol = 1;
            call.genericTypeArguments = std::move(arguments);
            entry.instructions.push_back(std::move(call));
        };
        addGenericCall({{"T", "A"}, {"U", "B|U=C"}});
        addGenericCall({{"T", "A|U=B"}, {"U", "C"}});
        addGenericCall({{"U", "B|U=C"}, {"T", "A"}});
        entry.terminator.kind = swanc::ir::Terminator::Kind::Return;
        caller.blocks.push_back(std::move(entry));
        module.functions.push_back(std::move(caller));

        const auto specialized = swanc::monomorphization::Specializer::run(module);
        assert(specialized.state == swanc::pipeline::StageState::Implemented);
        std::vector<swanc::ir::SymbolId> specializedSymbols;
        for (const auto& function : module.functions) {
            if (function.genericSpecializationOf != swanc::ir::InvalidSymbol)
                specializedSymbols.push_back(function.symbol);
        }
        assert(specializedSymbols.size() == 2);
        const auto& calls = module.functions[1].blocks.front().instructions;
        assert(calls.size() == 3);
        assert(calls[0].symbol == calls[2].symbol);
        assert(calls[0].symbol != calls[1].symbol);
    }

    // THIR may fold reflexive integer/boolean comparisons of the same
    // stable variable, but must not fold floating-point self-comparisons.
    {
        const std::string reflexiveComparisonSource =
            "fn floatSelf(value f64) -> bool\n"
            "    return value == value\n"
            "fn boolSelf(value bool) -> bool\n"
            "    return value == value\n"
            "fn main() -> int\n"
            "    let value int = 7\n"
            "    if value == value\n"
            "        return 1\n"
            "    else\n"
            "        return 0\n";
        const auto comparisonResult =
            compiler.compile(reflexiveComparisonSource, "thir-reflexive-comparison.swan");
        if (!comparisonResult.ok()) {
            for (const auto& diagnostic : comparisonResult.diagnostics)
                std::cerr << diagnostic.message << "\n";
        }
        assert(comparisonResult.ok());
        bool sawFoldedIntegerComparison = false;
        bool sawFoldedBooleanComparison = false;
        bool sawConstantTrueBranch = false;
        bool sawUnfoldedFloatingComparison = false;
        for (std::size_t index = 0;
             index < comparisonResult.thirModule.nodes.size(); ++index) {
            const auto& source = comparisonResult.thirModule.source.nodes[index];
            const auto& typed = comparisonResult.thirModule.nodes[index];
            if (source.kind == swanc::hir::NodeKind::Binary &&
                source.value == "==" && typed.hasType &&
                typed.type.category == swanc::thir::TypeCategory::Boolean) {
                if (typed.hasConstantValue && typed.constantValue == "true" &&
                    source.location.line == 7)
                    sawFoldedIntegerComparison = true;
                if (typed.hasConstantValue && typed.constantValue == "true" &&
                    source.location.line == 4)
                    sawFoldedBooleanComparison = true;
                if (!typed.hasConstantValue &&
                    source.location.line == 2)
                    sawUnfoldedFloatingComparison = true;
            }
            if (source.kind == swanc::hir::NodeKind::If &&
                typed.hasConstantBranch && typed.constantBranchTaken)
                sawConstantTrueBranch = true;
        }
        assert(sawFoldedIntegerComparison);
        assert(sawFoldedBooleanComparison);
        assert(sawConstantTrueBranch);
        assert(sawUnfoldedFloatingComparison);
    }

    // Generic substitutions must retain every fixed-width scalar
    // category instead of degrading narrower integers or f32 into aggregates.
    {
        swanc::ir::Module module;
        swanc::ir::Function generic;
        generic.symbol = 10;
        generic.name = "identity";
        generic.isGenericTemplate = true;
        generic.genericParameters = {"T"};
        generic.returnType = {swanc::ir::TypeKind::Unknown, "T"};
        generic.parameters.push_back({
            swanc::ir::InvalidValue, swanc::ir::InvalidSymbol, "value",
            {swanc::ir::TypeKind::Unknown, "T"}
        });
        module.functions.push_back(std::move(generic));

        swanc::ir::Function caller;
        caller.symbol = 11;
        caller.name = "main";
        swanc::ir::BasicBlock entry;
        entry.id = 1;
        for (const std::string& type : {"i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64", "f32", "f64"}) {
            swanc::ir::Instruction call;
            call.opcode = swanc::ir::Opcode::Call;
            call.symbol = 10;
            call.type = {swanc::ir::TypeKind::Unknown, "T"};
            call.genericTypeArguments = {{"T", type}};
            entry.instructions.push_back(std::move(call));
        }
        entry.terminator.kind = swanc::ir::Terminator::Kind::Return;
        caller.blocks.push_back(std::move(entry));
        module.functions.push_back(std::move(caller));

        const auto specialized = swanc::monomorphization::Specializer::run(module);
        assert(specialized.state == swanc::pipeline::StageState::Implemented);
        std::size_t fixedWidthSpecializations = 0;
        for (const auto& function : module.functions) {
            if (function.genericSpecializationOf != 10) continue;
            ++fixedWidthSpecializations;
            assert(function.parameters.size() == 1);
            assert(function.returnType.name == function.parameters.front().type.name);
            if (function.returnType.name == "f32" ||
                function.returnType.name == "f64")
                assert(function.returnType.kind == swanc::ir::TypeKind::Float);
            else
                assert(function.returnType.kind == swanc::ir::TypeKind::Int);
        }
        assert(fixedWidthSpecializations == 10);
    }

    // Source-level CMM must keep a value live across suspension in an async
    // frame, while ordinary non-escaping locals remain stack allocated.
    {
        const std::string asyncLifetimeSource =
            "async fn task()\n"
            "    let payload = 1\n"
            "    await pause()\n"
            "    let result = payload + 1\n";
        const auto plan =
            swanc::cmm::source::Pipeline::run(asyncLifetimeSource);
        assert(plan.ok());
        const auto payload = std::find_if(
            plan.lifetimes.begin(), plan.lifetimes.end(),
            [](const auto& lifetime) { return lifetime.name == "payload"; });
        const auto result = std::find_if(
            plan.lifetimes.begin(), plan.lifetimes.end(),
            [](const auto& lifetime) { return lifetime.name == "result"; });
        assert(payload != plan.lifetimes.end());
        assert(result != plan.lifetimes.end());
        assert(payload->lastUseOffset > asyncLifetimeSource.find("await"));
        assert(payload->storageClass ==
               swanc::cmm::source::StorageClass::AsyncFrame);
        assert(result->storageClass ==
               swanc::cmm::source::StorageClass::Stack);
    }

    // Escape propagation must follow aggregate containment transitively:
    // returning the aggregate promotes its contained local as well.
    {
        const std::string aggregateEscapeSource =
            "fn makeResult()\n"
            "    let payload = 1\n"
            "    let wrapper = [payload]\n"
            "    let alias = ((wrapper))\n"
            "    return alias\n";
        const auto plan =
            swanc::cmm::source::Pipeline::run(aggregateEscapeSource);
        assert(plan.ok());
        const auto payload = std::find_if(
            plan.lifetimes.begin(), plan.lifetimes.end(),
            [](const auto& lifetime) { return lifetime.name == "payload"; });
        const auto wrapper = std::find_if(
            plan.lifetimes.begin(), plan.lifetimes.end(),
            [](const auto& lifetime) { return lifetime.name == "wrapper"; });
        const auto alias = std::find_if(
            plan.lifetimes.begin(), plan.lifetimes.end(),
            [](const auto& lifetime) { return lifetime.name == "alias"; });
        assert(payload != plan.lifetimes.end());
        assert(wrapper != plan.lifetimes.end());
        assert(alias != plan.lifetimes.end());
        assert(alias->escapes);
        assert(wrapper->escapes);
        assert(payload->escapes);
        assert(alias->storageClass ==
               swanc::cmm::source::StorageClass::Heap);
        assert(wrapper->storageClass ==
               swanc::cmm::source::StorageClass::Heap);
        assert(payload->storageClass ==
               swanc::cmm::source::StorageClass::Heap);
    }

    // Contracts must survive the full compiler pipeline, and a while-then
    // block must be lowered onto the loop's normal exit edge.
    {
        const auto contractCompilation = compiler.compile(
            "fn count(limit Int) -> Int\n"
            "    requires limit >= 0\n"
            "    ensures result == limit\n"
            "    var index Int = 0\n"
            "    while index < limit\n"
            "        index += 1\n"
            "    then\n"
            "        print(index)\n"
            "    return index\n",
            "contracts-and-then.swan");
        assert(contractCompilation.ok());
        assert(swanc::hir::Verifier::verify(contractCompilation.hirModule).empty());
        assert(swanc::mir::Verifier::verify(contractCompilation.mirModule).empty());
        assert(swanc::ir::Verifier{}.verify(contractCompilation.module).empty());

        bool sawContractAbort = false;
        bool sawLoopExitPrint = false;
        for (const auto& function : contractCompilation.module.functions) {
            for (const auto& block : function.blocks) {
                for (const auto& instruction : block.instructions) {
                    if (instruction.opcode == swanc::ir::Opcode::Call &&
                        instruction.text.find("abort") != std::string::npos)
                        sawContractAbort = true;
                }
            }
        }
        // The loop's post-termination statements are stored on its
        // alternative edge and emitted into a THIR flow block.
        for (const auto& node : contractCompilation.thirModule.source.nodes) {
            if (node.kind != swanc::hir::NodeKind::While) continue;
            for (const auto thenStatement : node.alternative) {
                for (const auto& function : contractCompilation.thirModule.functions) {
                    for (const auto& block : function.blocks) {
                        if (std::find(block.statements.begin(), block.statements.end(),
                                      thenStatement) != block.statements.end())
                            sawLoopExitPrint = true;
                    }
                }
            }
        }
        assert(sawContractAbort);
        assert(sawLoopExitPrint);
    }

    return 0;
}

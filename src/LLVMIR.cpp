#include "swanc/llvm/LLVMIR.hpp"
#include "swanc/pipeline/Stages.hpp"
#include <llvm/ADT/SmallVector.h>
#include <llvm/IR/Attributes.h>
#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/raw_ostream.h>
#if __has_include(<llvm/TargetParser/Host.h>)
#include <llvm/TargetParser/Host.h>
#else
#include <llvm/Support/Host.h>
#endif
#if __has_include(<llvm/TargetParser/Triple.h>)
#include <llvm/TargetParser/Triple.h>
#else
#include <llvm/ADT/Triple.h>
#endif
#include <cerrno>
#include <cstdlib>
#include <limits>
#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace swanc::llvm_backend {
namespace {
using VM=std::unordered_map<ir::ValueId,llvm::Value*>;
using BM=std::unordered_map<ir::BlockId,llvm::BasicBlock*>;
void fail(std::vector<ir::Diagnostic>& d,const std::string& s,SourceLocation l={}){d.push_back({s,l});}
ir::Type namedType(const std::string& n){
 ir::Type t;
 if(n=="Void"||n=="void")t.kind=ir::TypeKind::Void;
 else if(n=="Bool"||n=="Boolean"||n=="bool")t.kind=ir::TypeKind::Bool;
 else if(n=="Int"||n=="Integer"||n=="int"||n=="i64"||n=="i8"||n=="i16"||n=="i32"||n=="u8"||n=="u16"||n=="u32"||n=="u64")t.kind=ir::TypeKind::Int;
 else if(n=="Float"||n=="Double"||n=="float"||n=="f64"||n=="f32")t.kind=ir::TypeKind::Float;
 else if(n=="String"||n=="Str"||n=="string"||n=="str")t.kind=ir::TypeKind::String;
 else if(n=="Null"||n=="null")t.kind=ir::TypeKind::Null;
 else if(n.rfind("Array<",0)==0)t.kind=ir::TypeKind::Array;
 else if(n.rfind("Task<",0)==0)t.kind=ir::TypeKind::Task;
 else t.kind=ir::TypeKind::Pointer;
 t.name=n;return t;
}
llvm::Type* ty(llvm::LLVMContext& c,const ir::Type& t){
 switch(t.kind){
 case ir::TypeKind::Void:return llvm::Type::getVoidTy(c);
 case ir::TypeKind::Bool:return llvm::Type::getInt1Ty(c);
 case ir::TypeKind::Int:{
  unsigned width=64;
  if(t.name=="i8"||t.name=="u8")width=8;
  else if(t.name=="i16"||t.name=="u16")width=16;
  else if(t.name=="i32"||t.name=="u32")width=32;
  return llvm::IntegerType::get(c,width);
 }
 case ir::TypeKind::Float:
  return t.name=="f32"?llvm::Type::getFloatTy(c):llvm::Type::getDoubleTy(c);
 case ir::TypeKind::Enum:return llvm::Type::getInt32Ty(c);
 case ir::TypeKind::String:case ir::TypeKind::Pointer:case ir::TypeKind::Array:
 case ir::TypeKind::Null:case ir::TypeKind::Iterator:case ir::TypeKind::Task:
 case ir::TypeKind::Aggregate:return llvm::PointerType::getUnqual(c);
 case ir::TypeKind::Unknown:return nullptr;
 } return nullptr;
}
llvm::Value* bin(llvm::IRBuilder<>& b,const std::string& op,llvm::Value* x,llvm::Value* y,bool isUnsigned,std::vector<ir::Diagnostic>& d,SourceLocation l){
 if(!x||!y||x->getType()!=y->getType()){fail(d,"LLVM binary operands have incompatible types",l);return nullptr;}
 bool f=x->getType()->isFloatingPointTy();
 bool integer=x->getType()->isIntegerTy()&&!x->getType()->isIntegerTy(1);
 bool boolean=x->getType()->isIntegerTy(1);
 const bool arithmetic=op=="+"||op=="-"||op=="*"||op=="/"||op=="//"||op=="%";
 const bool shift=op=="<<"||op==">>"||op==">>>";
 const bool logical=op=="&&"||op=="and"||op=="||"||op=="or"||op=="^^";
 const bool ordering=op=="<"||op=="<="||op==">"||op==">=";
 const bool equality=op=="=="||op=="!=";
 if((arithmetic&&!(f||integer))||
    (shift&&!integer)||
    (logical&&!boolean)||
    (ordering&&!(f||integer))||
    (equality&&!(f||integer||boolean))){
  fail(d,"LLVM operator '"+op+"' is invalid for this operand type",l);return nullptr;
 }
 if(op=="+")return f?b.CreateFAdd(x,y):b.CreateAdd(x,y);
 if(op=="-")return f?b.CreateFSub(x,y):b.CreateSub(x,y);
 if(op=="*")return f?b.CreateFMul(x,y):b.CreateMul(x,y);
 if(op=="/")return f?b.CreateFDiv(x,y):(isUnsigned?b.CreateUDiv(x,y):b.CreateSDiv(x,y));
 if(op=="//")return isUnsigned?b.CreateUDiv(x,y):b.CreateSDiv(x,y);
 if(op=="%")return f?b.CreateFRem(x,y):(isUnsigned?b.CreateURem(x,y):b.CreateSRem(x,y));
 if(op=="<<")return b.CreateShl(x,y);
 if(op==">>")return isUnsigned?b.CreateLShr(x,y):b.CreateAShr(x,y);
 if(op==">>>")return b.CreateLShr(x,y);
 if(op=="&&"||op=="and")return b.CreateAnd(x,y);
 if(op=="||"||op=="or")return b.CreateOr(x,y);
 if(op=="^^")return b.CreateXor(x,y);
 if(op=="==")return f?b.CreateFCmpOEQ(x,y):b.CreateICmpEQ(x,y);
 if(op=="!=")return f?b.CreateFCmpONE(x,y):b.CreateICmpNE(x,y);
 if(op=="<")return f?b.CreateFCmpOLT(x,y):(isUnsigned?b.CreateICmpULT(x,y):b.CreateICmpSLT(x,y));
 if(op=="<=")return f?b.CreateFCmpOLE(x,y):(isUnsigned?b.CreateICmpULE(x,y):b.CreateICmpSLE(x,y));
 if(op==">")return f?b.CreateFCmpOGT(x,y):(isUnsigned?b.CreateICmpUGT(x,y):b.CreateICmpSGT(x,y));
 if(op==">=")return f?b.CreateFCmpOGE(x,y):(isUnsigned?b.CreateICmpUGE(x,y):b.CreateICmpSGE(x,y));
 fail(d,"Unsupported LLVM binary operator '"+op+"'",l);return nullptr;
}
llvm::Value* constant(llvm::IRBuilder<>& b,llvm::LLVMContext& c,const ir::Instruction& i,std::vector<ir::Diagnostic>& d){
 auto* t=ty(c,i.type); if(!t){fail(d,"Unknown LLVM constant type",i.location);return nullptr;}
 if(i.type.kind==ir::TypeKind::Int||i.type.kind==ir::TypeKind::Enum){
  const bool isUnsigned=i.type.kind==ir::TypeKind::Int&&
      !i.type.name.empty()&&i.type.name.front()=='u';
  char* end=nullptr;errno=0;
  const unsigned width=llvm::cast<llvm::IntegerType>(t)->getBitWidth();
  std::uint64_t bits=0;
  if(isUnsigned){
   if(i.text.empty()||i.text.front()=='-'){
    fail(d,"Invalid unsigned integer literal '"+i.text+"'",i.location);return nullptr;
   }
   const auto value=std::strtoull(i.text.c_str(),&end,10);
   if(errno||end==i.text.c_str()||*end||
      (width<64&&value>=(std::uint64_t{1}<<width))){
    fail(d,"Unsigned integer literal '"+i.text+"' is out of range for "+i.type.name,i.location);return nullptr;
   }
   bits=static_cast<std::uint64_t>(value);
  }else{
   const auto value=std::strtoll(i.text.c_str(),&end,10);
   if(errno||end==i.text.c_str()||*end){
    fail(d,"Invalid integer literal '"+i.text+"'",i.location);return nullptr;
   }
   if(width<64){
    const auto minimum=-(std::int64_t{1}<<(width-1));
    const auto maximum=(std::int64_t{1}<<(width-1))-1;
    if(value<minimum||value>maximum){
     fail(d,"Integer literal '"+i.text+"' is out of range for "+i.type.name,i.location);return nullptr;
    }
   }
   bits=static_cast<std::uint64_t>(value);
  }
  return llvm::ConstantInt::get(t,bits,!isUnsigned);
 }
 if(i.type.kind==ir::TypeKind::Bool){if(i.text=="true"||i.text=="1")return llvm::ConstantInt::getTrue(c);if(i.text=="false"||i.text=="0")return llvm::ConstantInt::getFalse(c);fail(d,"Invalid boolean literal",i.location);return nullptr;}
 if(i.type.kind==ir::TypeKind::Float){char* e=nullptr;errno=0;double n=std::strtod(i.text.c_str(),&e);if(errno||e==i.text.c_str()||*e){fail(d,"Invalid float literal '"+i.text+"'",i.location);return nullptr;}return llvm::ConstantFP::get(t,n);}
 if(i.type.kind==ir::TypeKind::Null)return llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(t));
 if(i.type.kind==ir::TypeKind::String)return b.CreateGlobalStringPtr(i.text);
 fail(d,"Unsupported LLVM constant kind",i.location);return nullptr;
}
}
LLVMModuleResult IRGenerator::generate(const ir::Module& src) const {
 LLVMModuleResult r;r.context=std::make_unique<llvm::LLVMContext>();r.module=std::make_unique<llvm::Module>(src.name,*r.context);
 auto& c=*r.context;auto& m=*r.module;
 std::unordered_map<ir::SymbolId, const semantic::SymbolInfo*> symbolInfos;
 symbolInfos.reserve(src.symbols.size());
 for (const auto& symbol : src.symbols)
  symbolInfos.emplace(symbol.id, &symbol);
 std::unordered_map<std::string,llvm::StructType*> aggregateTypes;
 for(const auto& declaration:src.types) {
  if(declaration.kind=="struct") {
   if(declaration.name.empty()||aggregateTypes.count(declaration.name)) {
    fail(r.diagnostics,"Invalid or duplicate aggregate type declaration '"+declaration.name+"'");
    continue;
   }
   aggregateTypes.emplace(declaration.name,llvm::StructType::create(c,"swan."+declaration.name));
  }
 }
 auto lowerType=[&](const ir::Type& sourceType)->llvm::Type* {
  ir::Type resolved=sourceType;
  if(resolved.kind==ir::TypeKind::Pointer||resolved.kind==ir::TypeKind::Aggregate) {
   for(const auto& declaration:src.types) {
    if(declaration.name!=resolved.name)continue;
    if(declaration.kind=="enum") {
     const bool hasPayload=std::any_of(declaration.members.begin(),declaration.members.end(),
      [](const ir::TypeMember& member){return !member.payloadTypes.empty();});
     resolved.kind=hasPayload?ir::TypeKind::Aggregate:ir::TypeKind::Enum;
    } else resolved.kind=ir::TypeKind::Aggregate;
    break;
   }
  }
  return ty(c,resolved);
 };
 auto runtimeFunction = [&](const std::string& name, llvm::Type* returnType,
                            llvm::ArrayRef<llvm::Type*> parameters,
                            SourceLocation location) -> llvm::Function* {
  auto* functionType = llvm::FunctionType::get(returnType, parameters, false);
  auto* function = m.getFunction(name);
  if (function) {
   if (function->getFunctionType() != functionType) {
    fail(r.diagnostics, "Runtime symbol has an incompatible LLVM signature: " + name, location);
    return nullptr;
   }
   return function;
  }
  return llvm::Function::Create(
   functionType, llvm::GlobalValue::ExternalLinkage, name, m
  );
 };
 // Keep this layout synchronized with runtime/src/Runtime.cpp's SwanArray.
 // Primitive element access is emitted directly into the caller: no runtime
 // call, registry lookup, lock, or temporary copy buffer on the hot path.
 auto* i64Type = llvm::Type::getInt64Ty(c);
 auto* bytePointerType = llvm::PointerType::getUnqual(c);
 auto* i32RuntimeType = llvm::Type::getInt32Ty(c);
 llvm::SmallVector<llvm::Type*, 5> generatedEnterParameters{
  bytePointerType, bytePointerType, bytePointerType, i32RuntimeType, i32RuntimeType
 };
 llvm::SmallVector<llvm::Type*, 2> generatedStepParameters{
  bytePointerType, i64Type
 };
 auto* runtimeCurrentFunction = runtimeFunction(
  "swan_runtime_current", bytePointerType, {}, {});
 const bool requiresUiCapability =
  std::find(src.imports.begin(), src.imports.end(), "swanui") != src.imports.end();
 const std::uint64_t defaultRuntimeCapabilities =
  requiresUiCapability ? 16ULL : 0ULL;
 auto* runtimeGeneratedMainEnterFunction = runtimeFunction(
  "swan_runtime_generated_main_enter_with_capabilities", bytePointerType,
  {i64Type}, {});
 auto* runtimeGeneratedMainLeaveFunction = runtimeFunction(
  "swan_runtime_generated_main_leave", llvm::Type::getVoidTy(c),
  {bytePointerType}, {});
 auto* runtimeGeneratedEnterFunction = runtimeFunction(
  "swan_runtime_generated_enter", i32RuntimeType, generatedEnterParameters, {});
 auto* runtimeGeneratedLeaveFunction = runtimeFunction(
  "swan_runtime_generated_leave", llvm::Type::getVoidTy(c), {bytePointerType}, {});
 auto* runtimeGeneratedSafepointFunction = runtimeFunction(
  "swan_runtime_generated_safepoint", i32RuntimeType, {bytePointerType}, {});
 auto* runtimeUpdateFrameLocationFunction = runtimeFunction(
  "swan_runtime_generated_update_frame_location", i32RuntimeType,
  {bytePointerType, bytePointerType, i32RuntimeType, i32RuntimeType}, {});
 auto* runtimeGeneratedConsumeStepsFunction = runtimeFunction(
  "swan_runtime_generated_consume_steps", i32RuntimeType, generatedStepParameters, {});
 if (!runtimeCurrentFunction || !runtimeGeneratedMainEnterFunction ||
     !runtimeGeneratedMainLeaveFunction || !runtimeGeneratedEnterFunction ||
     !runtimeGeneratedLeaveFunction || !runtimeGeneratedSafepointFunction ||
     !runtimeUpdateFrameLocationFunction || !runtimeGeneratedConsumeStepsFunction) {
  r.module.reset();
  return r;
 }
 auto* arrayLayout = llvm::StructType::create(
  c, {i64Type, i64Type, bytePointerType, bytePointerType, bytePointerType},
  "swan.runtime.array"
 );
 auto inlineArrayElementAddress = [&](llvm::IRBuilder<>& builder,
                                      llvm::Value* index,
                                      llvm::Type* elementType,
                                      llvm::Value* length,
                                      llvm::Value* elements,
                                      SourceLocation location) -> llvm::Value* {
  if (!index || !index->getType()->isIntegerTy() || !elementType ||
      elementType->isVoidTy() || !length || !elements) {
   fail(r.diagnostics, "Invalid inline array element address operands", location);
   return nullptr;
  }
  auto* function = builder.GetInsertBlock()->getParent();
  auto* normalizedIndex = builder.CreateIntCast(index, i64Type, true, "array.index");
  auto* inBounds = builder.CreateICmpULT(normalizedIndex, length, "array.in.bounds");
  auto* accessBlock = llvm::BasicBlock::Create(c, "array.access", function);
  auto* failureBlock = llvm::BasicBlock::Create(c, "array.bounds.failure", function);
  builder.CreateCondBr(inBounds, accessBlock, failureBlock);
  builder.SetInsertPoint(failureBlock);
  auto* trap = llvm::Intrinsic::getDeclaration(&m, llvm::Intrinsic::trap);
  builder.CreateCall(trap);
  builder.CreateUnreachable();
  builder.SetInsertPoint(accessBlock);
  auto* typedElements = builder.CreateBitCast(
   elements, llvm::PointerType::getUnqual(elementType), "array.typed.data");
  return builder.CreateInBoundsGEP(elementType, typedElements, normalizedIndex,
                                   "array.element.address");
 };
 auto elementTypeForArray = [&](const ir::Type& arrayType) -> ir::Type {
  std::string name = arrayType.name;
  if (name.rfind("Array<", 0) == 0 && name.size() > 7 && name.back() == '>')
   name = name.substr(6, name.size() - 7);
  return namedType(name);
 };
 // Build each function's value-type table once. The previous implementation
 // rescanned every block and instruction for every indexed/member/call use,
 // making code generation quadratic for large functions.
 std::unordered_map<const ir::Function*,
  std::unordered_map<ir::ValueId, ir::Type>> sourceTypeCache;
 std::unordered_set<const ir::Function*> sourceTypeCacheBuilt;
 auto sourceValueType = [&](const ir::Function& function, ir::ValueId value) -> ir::Type {
  auto& cache = sourceTypeCache[&function];
  if (sourceTypeCacheBuilt.insert(&function).second) {
   std::size_t definitionCount = function.parameters.size();
   for (const auto& sourceBlock : function.blocks)
    definitionCount += sourceBlock.instructions.size();
   cache.reserve(definitionCount);
   for (const auto& parameter : function.parameters)
    if (parameter.value) cache.emplace(parameter.value, parameter.type);
   for (const auto& block : function.blocks) {
    for (const auto& instruction : block.instructions) {
     if (!instruction.result) continue;
     ir::Type resolved = instruction.type;
     const ir::SymbolId storageSymbol =
      instruction.storageSymbol != ir::InvalidSymbol
       ? instruction.storageSymbol : instruction.symbol;
     if (resolved.kind == ir::TypeKind::Unknown ||
         instruction.opcode == ir::Opcode::Allocate ||
         instruction.opcode == ir::Opcode::Load ||
         (instruction.opcode == ir::Opcode::Call &&
          instruction.text == "__swan_allocate")) {
      auto symbol = symbolInfos.find(storageSymbol);
      if (symbol != symbolInfos.end() && !symbol->second->declaredType.empty())
       resolved = namedType(symbol->second->declaredType);
     }
     cache.emplace(instruction.result, std::move(resolved));
    }
   }
  }
  auto found = cache.find(value);
  return found == cache.end() ? ir::Type{} : found->second;
 };
 for(const auto& declaration:src.types) {
  auto found=aggregateTypes.find(declaration.name);
  if(found==aggregateTypes.end())continue;
  llvm::SmallVector<llvm::Type*,8> fields;
  std::unordered_map<std::string,bool> memberNames;
  for(const auto& member:declaration.members) {
   if(member.name.empty()||memberNames.count(member.name)) {
    fail(r.diagnostics,"Struct '"+declaration.name+"' has an empty or duplicate field name");
    continue;
   }
   memberNames.emplace(member.name,true);
   auto* fieldType=lowerType(member.type);
   if(!fieldType||fieldType->isVoidTy()) {
    fail(r.diagnostics,"Struct field '"+declaration.name+"."+member.name+"' has an unsupported type");
    continue;
   }
   fields.push_back(fieldType);
  }
  if(fields.size()==declaration.members.size())found->second->setBody(fields,false);
 }
#if LLVM_VERSION_MAJOR >= 21
 m.setTargetTriple(llvm::Triple(llvm::sys::getDefaultTargetTriple()));
#else
 m.setTargetTriple(llvm::sys::getDefaultTargetTriple());
#endif
 auto ve=ir::Verifier{}.verify(src);if(!ve.empty()){r.diagnostics=ve;r.module.reset();return r;}
 std::unordered_map<std::string, std::size_t> overloadCounts;
 for (const auto& function : src.functions)
  if (!function.isGenericTemplate) ++overloadCounts[function.name];
 std::unordered_map<ir::SymbolId,llvm::Function*> fs;
 std::unordered_map<const ir::Function*,llvm::Function*> generatedFunctions;
 for (std::size_t functionIndex = 0; functionIndex < src.functions.size(); ++functionIndex) {
  const auto& f = src.functions[functionIndex];
  if(f.isGenericTemplate){fail(r.diagnostics,"Unmonomorphized generic function '"+f.name+"'");continue;}
  if(!f.captures.empty()){fail(r.diagnostics,"Closure capture lowering is not implemented for function '"+f.name+"'");continue;}

  llvm::SmallVector<llvm::Type*,8> ps;bool valid=true;
  for(const auto& p:f.parameters){auto* t=lowerType(p.type);if(!t||t->isVoidTy()){valid=false;break;}ps.push_back(t);}
  auto* ret=f.isAsync ? static_cast<llvm::Type*>(llvm::PointerType::getUnqual(c)) : lowerType(f.returnType);
  if (f.name == "main" && f.isAsync) {
   fail(r.diagnostics, "Async main entry points are not supported");
   continue;
  }
  if (f.name == "main" && overloadCounts[f.name] > 1) {
   fail(r.diagnostics, "The main entry point cannot be overloaded");
   continue;
  }
  if (f.name == "main" &&
      (f.returnType.kind == ir::TypeKind::Void ||
       f.returnType.kind == ir::TypeKind::Int))
   ret = llvm::Type::getInt32Ty(c);
  if (!valid || !ret) { fail(r.diagnostics, "Unsupported signature for '" + f.name + "'"); continue; }
  if (f.name == "main" && f.returnType.kind != ir::TypeKind::Void &&
      f.returnType.kind != ir::TypeKind::Int) {
   fail(r.diagnostics, "Swan main must return void or int");
   continue;
  }
  if (f.name == "main" && !f.parameters.empty()) {
   fail(r.diagnostics, "Swan main currently cannot declare parameters");
   continue;
  }
  std::string llvmName = f.name;
  if (overloadCounts[f.name] > 1) {
   const std::string discriminator = f.symbol == ir::InvalidSymbol
    ? std::to_string(functionIndex) : std::to_string(f.symbol);
   llvmName += "$overload$" + discriminator;
  }
  const bool exported=std::find(src.exports.begin(),src.exports.end(),f.name)!=src.exports.end();
  const auto linkage=(f.external||f.name=="main"||exported)?llvm::GlobalValue::ExternalLinkage:llvm::GlobalValue::InternalLinkage;
  if(m.getFunction(llvmName)){fail(r.diagnostics,"Duplicate LLVM function symbol '"+llvmName+"'");continue;}
  auto* fn=llvm::Function::Create(llvm::FunctionType::get(ret,ps,false),linkage,llvmName,m);
  generatedFunctions.emplace(&f, fn);
  if(f.symbol!=ir::InvalidSymbol) {
   if (!fs.emplace(f.symbol, fn).second)
    fail(r.diagnostics, "Duplicate semantic function symbol while lowering '" + f.name + "'");
  }
  auto a=fn->arg_begin();for(const auto& p:f.parameters){if(a==fn->arg_end())break;a->setName(p.name);++a;}
 }
 for (const auto& symbol : src.symbols) {
  if (symbol.kind != semantic::SymbolKind::Builtin) continue;
  auto* bytePointer = llvm::PointerType::getUnqual(c);
  llvm::SmallVector<llvm::Type*, 1> parameters{bytePointer};
  llvm::Type* returnType = llvm::Type::getVoidTy(c);
  std::string runtimeName;
  if (symbol.name == "print") runtimeName = "__swan_print";
  else if (symbol.name == "log") runtimeName = "__swan_log";
  else if (symbol.name == "len") {
   runtimeName = "__swan_array_length";
   returnType = llvm::Type::getInt64Ty(c);
  } else if (symbol.name == "abort") {
   runtimeName = "__swan_panic_at";
   parameters.push_back(llvm::Type::getInt32Ty(c));
   parameters.push_back(llvm::Type::getInt32Ty(c));
  } else {
   fail(r.diagnostics, "No LLVM runtime ABI is registered for builtin '" + symbol.name + "'");
   continue;
  }
  auto* function = runtimeFunction(runtimeName, returnType, parameters, {});
  if (function) {
   fs[symbol.id] = function;
  }
 }
 for(const auto& f:src.functions){
  auto generated = generatedFunctions.find(&f);
  llvm::Function* fi = generated == generatedFunctions.end() ? nullptr : generated->second;
  if(!fi||f.external)continue;
  auto symbolInfo=[&](ir::SymbolId id)->const semantic::SymbolInfo*{
   auto found=symbolInfos.find(id);
   return found==symbolInfos.end()?nullptr:found->second;
  };
  VM vals;BM blocks;std::unordered_map<llvm::Value*,llvm::Type*> storageTypes;
  std::unordered_map<ir::ValueId,llvm::FunctionType*> callableTypes;
  std::unordered_map<ir::SymbolId,llvm::FunctionType*> storageCallableTypes;for(const auto& block:f.blocks)blocks[block.id]=llvm::BasicBlock::Create(c,block.name,fi);
  auto a=fi->arg_begin();for(const auto& p:f.parameters){if(a==fi->arg_end())break;if(p.value)vals[p.value]=&*a;++a;}
  llvm::IRBuilder<> b(c);
  auto* sourceEntryBlock = blocks[f.blocks.front().id];
  auto* runtimeEntryBlock = llvm::BasicBlock::Create(
   c, "swan.runtime.entry", fi, sourceEntryBlock);
  auto* runtimeFailureBlock = llvm::BasicBlock::Create(
   c, "swan.runtime.failure", fi);
  auto* runtimeEntryFailureBlock = llvm::BasicBlock::Create(
   c, "swan.runtime.entry.failure", fi);
  llvm::BasicBlock* runtimeContextReadyBlock = nullptr;
  llvm::BasicBlock* runtimeCreateFailureBlock = nullptr;
  llvm::Value* runtimeContext = nullptr;
  b.SetInsertPoint(runtimeEntryBlock);
  if (f.name == "main") {
   runtimeContext = b.CreateCall(runtimeGeneratedMainEnterFunction, {
    llvm::ConstantInt::get(i64Type, defaultRuntimeCapabilities)
   }, "swan.runtime.context");
   runtimeContextReadyBlock = llvm::BasicBlock::Create(
    c, "swan.runtime.context.ready", fi);
   runtimeCreateFailureBlock = llvm::BasicBlock::Create(
    c, "swan.runtime.context.failure", fi);
   auto* contextCreated = b.CreateICmpNE(
    runtimeContext, llvm::ConstantPointerNull::get(bytePointerType));
   b.CreateCondBr(contextCreated, runtimeContextReadyBlock,
                  runtimeCreateFailureBlock);
   b.SetInsertPoint(runtimeCreateFailureBlock);
   b.CreateRet(llvm::ConstantInt::get(i32RuntimeType, 70));
   b.SetInsertPoint(runtimeContextReadyBlock);
  } else {
   runtimeContext = b.CreateCall(runtimeCurrentFunction, {},
                                 "swan.runtime.context");
  }
  SourceLocation runtimeFrameLocation{};
  for (const auto& sourceBlock : f.blocks) {
   if (!sourceBlock.instructions.empty()) {
    runtimeFrameLocation = sourceBlock.instructions.front().location;
    break;
   }
  }
  auto* runtimeFunctionName = b.CreateGlobalStringPtr(
   f.name, "swan.runtime.function");
  llvm::Value* runtimeFrameFileName = f.sourceFile.empty()
   ? static_cast<llvm::Value*>(llvm::ConstantPointerNull::get(bytePointerType))
   : static_cast<llvm::Value*>(b.CreateGlobalStringPtr(
      f.sourceFile, "swan.runtime.file"));
  auto* runtimeFrameEntered = b.CreateCall(runtimeGeneratedEnterFunction, {
   runtimeContext, runtimeFunctionName, runtimeFrameFileName,
   llvm::ConstantInt::get(i32RuntimeType,
    static_cast<uint32_t>(runtimeFrameLocation.line)),
   llvm::ConstantInt::get(i32RuntimeType,
    static_cast<uint32_t>(runtimeFrameLocation.column))
  }, "swan.runtime.frame.entered");
  auto* runtimeEntrySucceeded = b.CreateICmpNE(
   runtimeFrameEntered, llvm::ConstantInt::get(i32RuntimeType, 0));
  b.CreateCondBr(runtimeEntrySucceeded, sourceEntryBlock,
                 runtimeEntryFailureBlock);

  b.SetInsertPoint(runtimeEntryFailureBlock);
  if (f.name == "main")
   b.CreateCall(runtimeGeneratedMainLeaveFunction, {runtimeContext});
  if (fi->getReturnType()->isVoidTy()) b.CreateRetVoid();
  else if (f.name == "main")
   b.CreateRet(llvm::ConstantInt::get(i32RuntimeType, 70));
  else b.CreateRet(llvm::Constant::getNullValue(fi->getReturnType()));

  b.SetInsertPoint(runtimeFailureBlock);
  b.CreateCall(runtimeGeneratedLeaveFunction, {runtimeContext});
  if (f.name == "main")
   b.CreateCall(runtimeGeneratedMainLeaveFunction, {runtimeContext});
  if (fi->getReturnType()->isVoidTy()) b.CreateRetVoid();
  else if (f.name == "main") b.CreateRet(llvm::ConstantInt::get(i32RuntimeType, 70));
  else b.CreateRet(llvm::Constant::getNullValue(fi->getReturnType()));

  // Fixed-size stack slots must live in the function entry block. Allocating
  // them at the current insertion point inside loops grows the stack on every
  // iteration and eventually corrupts array access output buffers.
  auto entryAlloca = [&](llvm::Type* type, const std::string& name) {
   llvm::IRBuilder<> entryBuilder(&fi->getEntryBlock(), fi->getEntryBlock().begin());
   return entryBuilder.CreateAlloca(type, nullptr, name);
  };

  // Prove a narrow but valuable stack-allocation case: primitive arrays whose
  // only uses are indexing and local-variable loads/stores. Any return, call,
  // capture, iterator, aggregate store, or other escape keeps heap allocation.
  std::unordered_map<ir::ValueId, const ir::Instruction*> definitions;
  std::unordered_map<ir::ValueId,
      std::vector<std::pair<const ir::Instruction*, std::size_t>>> uses;
  for (const auto& sourceBlock : f.blocks) {
   for (const auto& instruction : sourceBlock.instructions) {
    if (instruction.result) definitions[instruction.result] = &instruction;
    for (std::size_t operand = 0; operand < instruction.operands.size(); ++operand)
     uses[instruction.operands[operand]].push_back({&instruction, operand});
   }
  }
  struct StackArrayInfo {
   llvm::Value* elements{nullptr};
   llvm::Type* elementType{nullptr};
   std::uint64_t length{0};
  };
  std::unordered_set<ir::ValueId> stackArrayConstructs;
  std::unordered_set<ir::ValueId> stackArrayStorageSlots;
  std::unordered_set<ir::ValueId> stackArrayValues;
  std::unordered_map<ir::ValueId, ir::ValueId> stackArrayLoadOwners;
  auto isNullConstant = [&](ir::ValueId value) {
   auto found = definitions.find(value);
   return found != definitions.end() &&
          found->second->opcode == ir::Opcode::Constant &&
          found->second->type.kind == ir::TypeKind::Null;
  };
  auto hasTerminatorUse = [&](ir::ValueId value) {
   for (const auto& sourceBlock : f.blocks) {
    if (sourceBlock.terminator.value == value ||
        sourceBlock.terminator.condition == value) return true;
   }
   return false;
  };
  for (const auto& sourceBlock : f.blocks) {
   for (const auto& instruction : sourceBlock.instructions) {
    if (instruction.opcode != ir::Opcode::ArrayConstruct || !instruction.result) continue;
    const auto elementIR = elementTypeForArray(instruction.type);
    auto* elementLLVM = lowerType(elementIR);
    if (!elementLLVM || !(elementLLVM->isIntegerTy() || elementLLVM->isFloatingPointTy()))
     continue;
    const auto stackElementSize = r.module->getDataLayout().getTypeAllocSize(elementLLVM);
    if (stackElementSize.isScalable() || !stackElementSize.getFixedValue() ||
        instruction.operands.size() > 4096 / stackElementSize.getFixedValue())
     continue;

    bool safe = !hasTerminatorUse(instruction.result);
    bool observedUse = false;
    std::unordered_set<ir::ValueId> candidateSlots;
    for (const auto& use : uses[instruction.result]) {
     const auto* user = use.first;
     const std::size_t operand = use.second;
     if ((user->opcode == ir::Opcode::GetIndex ||
          user->opcode == ir::Opcode::SetIndex) && operand == 0) {
      observedUse = true;
     } else if (user->opcode == ir::Opcode::Call && operand == 0 &&
                user->text == "len") {
      observedUse = true;
     } else if (user->opcode == ir::Opcode::Store && operand == 1 &&
                user->operands.size() == 2) {
      auto slot = definitions.find(user->operands[0]);
      if (slot == definitions.end() || slot->second->opcode != ir::Opcode::Allocate) {
       safe = false;
       break;
      }
      candidateSlots.insert(user->operands[0]);
      observedUse = true;
     } else if (user->opcode == ir::Opcode::Call && operand == 0 &&
                (user->text == "__swan_release" || user->text == "__swan_retain")) {
      // CMM ownership bookkeeping is elided for this proven stack value.
     } else {
      safe = false;
      break;
     }
    }
    if (!safe || !observedUse) continue;

    std::unordered_set<ir::ValueId> candidateLoads;
    for (auto slot : candidateSlots) {
     if (hasTerminatorUse(slot)) { safe = false; break; }
     std::unordered_set<ir::ValueId> storedConstructors;
     for (const auto& use : uses[slot]) {
      const auto* user = use.first;
      const std::size_t operand = use.second;
      if (user->opcode == ir::Opcode::Load && operand == 0 && user->result) {
       candidateLoads.insert(user->result);
      } else if (user->opcode == ir::Opcode::Store && operand == 0 &&
                 user->operands.size() == 2) {
       const auto valueDefinition = definitions.find(user->operands[1]);
       if (valueDefinition != definitions.end() &&
           valueDefinition->second->opcode == ir::Opcode::ArrayConstruct)
        storedConstructors.insert(user->operands[1]);
       else if (!isNullConstant(user->operands[1]))
        safe = false;
      } else {
       safe = false;
      }
      if (!safe) break;
     }
     // Mixed heap/stack assignments to one variable are deliberately not
     // optimized; otherwise a heap value could be mistaken for stack storage.
     if (storedConstructors.size() != 1 ||
         *storedConstructors.begin() != instruction.result)
      safe = false;
     if (!safe) break;
    }
    for (auto loaded : candidateLoads) {
     if (hasTerminatorUse(loaded)) { safe = false; break; }
     for (const auto& use : uses[loaded]) {
      const auto* user = use.first;
      const std::size_t operand = use.second;
      const bool indexed = operand == 0 &&
          (user->opcode == ir::Opcode::GetIndex ||
           user->opcode == ir::Opcode::SetIndex);
      const bool lengthRead = operand == 0 && user->opcode == ir::Opcode::Call &&
                              user->text == "len";
      const bool ownershipBookkeeping = operand == 0 &&
          user->opcode == ir::Opcode::Call &&
          (user->text == "__swan_release" || user->text == "__swan_retain");
      if (!indexed && !lengthRead && !ownershipBookkeeping) { safe = false; break; }
     }
     if (!safe) break;
    }
    if (!safe) continue;
    stackArrayConstructs.insert(instruction.result);
    stackArrayValues.insert(instruction.result);
    for (auto slot : candidateSlots) {
     stackArrayStorageSlots.insert(slot);
     for (const auto& use : uses[slot]) {
      if (use.first->opcode != ir::Opcode::Load || !use.first->result) continue;
      stackArrayValues.insert(use.first->result);
      stackArrayLoadOwners.emplace(use.first->result, instruction.result);
     }
    }
   }
  }
  std::unordered_map<ir::ValueId, StackArrayInfo> stackArrayInfoByValue;

  // Reuse a checked element address when the same array/index pair is accessed
  // repeatedly in one source basic block. Repeated variable loads are
  // canonicalized by storage symbol; stores and calls invalidate affected
  // entries so the cached pointer can never outlive the value it describes.
  struct CheckedArrayAddress {
   llvm::Value* address{nullptr};
   ir::SymbolId arraySymbol{ir::InvalidSymbol};
   ir::SymbolId indexSymbol{ir::InvalidSymbol};
  };
  std::unordered_map<std::string, CheckedArrayAddress> checkedArrayAddresses;
  struct HeapArrayLayout {
   llvm::Value* length{nullptr};
   llvm::Value* elements{nullptr};
   ir::SymbolId arraySymbol{ir::InvalidSymbol};
  };
  // Cache immutable array header fields within a basic block. The first access
  // checks null before dereferencing the header; later accesses reuse the
  // validated length/data pair until a store or call can invalidate it.
  std::unordered_map<std::string, HeapArrayLayout> heapArrayLayouts;
  // A stack-array bounds check depends only on index and length, not on the
  // identity of the backing array. This lets parallel scratch arrays share
  // one dominating range check.
  std::unordered_map<std::string, ir::SymbolId> checkedStackArrayIndices;
  auto sourceStorageSymbol = [&](ir::ValueId value) {
   auto definition = definitions.find(value);
   if (definition == definitions.end() ||
       definition->second->opcode != ir::Opcode::Load)
    return ir::InvalidSymbol;
   return definition->second->symbol != ir::InvalidSymbol
    ? definition->second->symbol : definition->second->storageSymbol;
  };
  auto canonicalArrayValueKey = [&](ir::ValueId arrayValue) {
   auto owner = stackArrayLoadOwners.find(arrayValue);
   if (owner != stackArrayLoadOwners.end())
    return "stack:" + std::to_string(owner->second);
   if (stackArrayConstructs.count(arrayValue))
    return "stack:" + std::to_string(arrayValue);
   const auto symbol = sourceStorageSymbol(arrayValue);
   return symbol != ir::InvalidSymbol
    ? "symbol:" + std::to_string(symbol)
    : "value:" + std::to_string(arrayValue);
  };
  auto canonicalIndexKey = [&](ir::ValueId indexValue) {
   const auto symbol = sourceStorageSymbol(indexValue);
   return symbol != ir::InvalidSymbol
    ? "symbol:" + std::to_string(symbol)
    : "value:" + std::to_string(indexValue);
  };
  auto canonicalArrayAccessKey = [&](ir::ValueId arrayValue, ir::ValueId indexValue) {
   return canonicalArrayValueKey(arrayValue) + "/" + canonicalIndexKey(indexValue);
  };
  auto invalidateArrayAccesses = [&](ir::SymbolId symbol) {
   if (symbol == ir::InvalidSymbol) {
    checkedArrayAddresses.clear();
    heapArrayLayouts.clear();
    checkedStackArrayIndices.clear();
    return;
   }
   for (auto entry = checkedArrayAddresses.begin();
        entry != checkedArrayAddresses.end();) {
    if (entry->second.arraySymbol == symbol ||
        entry->second.indexSymbol == symbol)
     entry = checkedArrayAddresses.erase(entry);
    else
     ++entry;
   }
   for (auto entry = heapArrayLayouts.begin();
        entry != heapArrayLayouts.end();) {
    if (entry->second.arraySymbol == symbol)
     entry = heapArrayLayouts.erase(entry);
    else
     ++entry;
   }
   for (auto entry = checkedStackArrayIndices.begin();
        entry != checkedStackArrayIndices.end();) {
    if (entry->second == symbol)
     entry = checkedStackArrayIndices.erase(entry);
    else
     ++entry;
   }
  };

  auto inlineStackArrayElementAddress = [&](llvm::IRBuilder<>& builder,
                                             const StackArrayInfo& info,
                                             llvm::Value* index,
                                             bool boundsAlreadyChecked,
                                             SourceLocation location) -> llvm::Value* {
   if (!info.elements || !info.elementType || !index || !index->getType()->isIntegerTy()) {
    fail(r.diagnostics, "Invalid stack array element address operands", location);
    return nullptr;
   }
   auto* normalizedIndex = builder.CreateIntCast(
    index, i64Type, true, "stack.array.index");
   if (!boundsAlreadyChecked) {
    auto* function = builder.GetInsertBlock()->getParent();
    auto* length = llvm::ConstantInt::get(i64Type, info.length);
    auto* inBounds = builder.CreateICmpULT(
     normalizedIndex, length, "stack.array.in.bounds");
    auto* accessBlock = llvm::BasicBlock::Create(c, "stack.array.access", function);
    auto* failureBlock = llvm::BasicBlock::Create(c, "stack.array.bounds.failure", function);
    builder.CreateCondBr(inBounds, accessBlock, failureBlock);
    builder.SetInsertPoint(failureBlock);
    auto* trap = llvm::Intrinsic::getDeclaration(&m, llvm::Intrinsic::trap);
    builder.CreateCall(trap);
    builder.CreateUnreachable();
    builder.SetInsertPoint(accessBlock);
   }
   // The index check (possibly shared with an equal-length stack array)
   // proves the element pointer remains inside this fixed stack allocation.
   return builder.CreateInBoundsGEP(info.elementType, info.elements, normalizedIndex,
                                    "stack.array.element.address");
  };

  for(const auto& bb:f.blocks){if(!blocks.count(bb.id))continue;
   checkedArrayAddresses.clear();
   heapArrayLayouts.clear();
   checkedStackArrayIndices.clear();
   b.SetInsertPoint(blocks[bb.id]);
   auto* safepointResult = b.CreateCall(
    runtimeGeneratedSafepointFunction, {runtimeContext}, "swan.runtime.safepoint");
   auto* safepointSucceeded = b.CreateICmpNE(
    safepointResult, llvm::ConstantInt::get(i32RuntimeType, 0));
   auto* sourceBodyBlock = llvm::BasicBlock::Create(
    c, bb.name + ".runtime.body", fi);
   b.CreateCondBr(safepointSucceeded, sourceBodyBlock, runtimeFailureBlock);
   b.SetInsertPoint(sourceBodyBlock);
   for(std::size_t instructionIndex=0; instructionIndex<bb.instructions.size(); ++instructionIndex){
    const auto& i=bb.instructions[instructionIndex];

    // A basic-block entry establishes the current source location. Refresh it
    // before calls as well, since calls are the common source of runtime
    // failures. Updating the mutex-protected frame for every lowered arithmetic
    // or temporary instruction made loop bodies pay several runtime operations
    // per source statement without improving diagnostic precision.
    if(instructionIndex==0 || i.opcode==ir::Opcode::Call ||
       i.opcode==ir::Opcode::IndirectCall){
     llvm::Value* sourceFile = f.sourceFile.empty()
      ? static_cast<llvm::Value*>(llvm::ConstantPointerNull::get(bytePointerType))
      : b.CreateGlobalStringPtr(f.sourceFile, "swan.source.file");
     auto* locationResult = b.CreateCall(runtimeUpdateFrameLocationFunction, {
      runtimeContext, sourceFile,
      llvm::ConstantInt::get(i32RuntimeType, i.location.line),
      llvm::ConstantInt::get(i32RuntimeType, i.location.column)
     }, "swan.runtime.source.location");
     auto* locationSucceeded = b.CreateICmpNE(
      locationResult, llvm::ConstantInt::get(i32RuntimeType, 0));
     auto* locationBlock = llvm::BasicBlock::Create(
      c, bb.name + ".runtime.location." + std::to_string(instructionIndex), fi);
     b.CreateCondBr(locationSucceeded, locationBlock, runtimeFailureBlock);
     b.SetInsertPoint(locationBlock);
    }

    auto* stepResult = b.CreateCall(runtimeGeneratedConsumeStepsFunction, {
     runtimeContext, llvm::ConstantInt::get(i64Type, 1)
    }, "swan.runtime.step");
    auto* stepSucceeded = b.CreateICmpNE(
     stepResult, llvm::ConstantInt::get(i32RuntimeType, 0));
    auto* instructionBlock = llvm::BasicBlock::Create(
     c, bb.name + ".runtime.instruction." + std::to_string(instructionIndex), fi);
    b.CreateCondBr(stepSucceeded, instructionBlock, runtimeFailureBlock);
    b.SetInsertPoint(instructionBlock);
    auto op=[&](std::size_t n)->llvm::Value*{if(n>=i.operands.size()||!vals.count(i.operands[n]))return nullptr;return vals[i.operands[n]];};
    llvm::Value* v=nullptr;
    switch(i.opcode){
    case ir::Opcode::Constant:v=constant(b,c,i,r.diagnostics);break;
    case ir::Opcode::Allocate:{const auto* info=symbolInfo(i.symbol);ir::Type t=info?namedType(info->declaredType):ir::Type{};auto* at=lowerType(t);if(!info||!at||at->isVoidTy())fail(r.diagnostics,"Cannot determine declared storage type for '"+i.text+"'",i.location);else {
      v=entryAlloca(at,i.text);
      storageTypes[v]=at;
      b.CreateStore(llvm::Constant::getNullValue(at), v);
     }break;}
    case ir::Opcode::Load:{
     auto* p=op(0);
     ir::Type loadType=i.type;
     if(loadType.kind==ir::TypeKind::Unknown){
      const auto* info=symbolInfo(i.symbol);
      if(info)loadType=namedType(info->declaredType);
     }
     auto* t=lowerType(loadType);
     if(!p||!p->getType()->isPointerTy()||!t||t->isVoidTy())
      fail(r.diagnostics,"Invalid load or unresolved loaded type",i.location);
     else if(storageTypes.count(p)&&storageTypes[p]!=t &&
             !(storageTypes[p]->isPointerTy() && t->isPointerTy()))
      fail(r.diagnostics,"Load type does not match allocated storage type",i.location);
     else {
      llvm::Value* address=p;
      auto* expectedPointer=llvm::PointerType::getUnqual(t);
      if(address->getType()!=expectedPointer)
       address=b.CreateBitCast(address,expectedPointer,"load.address");
      v=b.CreateLoad(t,address);
      if (stackArrayStorageSlots.count(i.operands.front()))
       stackArrayValues.insert(i.result);
      auto stackOwner = stackArrayLoadOwners.find(i.result);
      if (stackOwner != stackArrayLoadOwners.end()) {
       auto info = stackArrayInfoByValue.find(stackOwner->second);
       if (info != stackArrayInfoByValue.end())
        stackArrayInfoByValue.emplace(i.result, info->second);
      }
      if (i.symbol != ir::InvalidSymbol && storageCallableTypes.count(i.symbol))
       callableTypes[i.result] = storageCallableTypes[i.symbol];
     }
     break;
    }
    case ir::Opcode::Store:{
     invalidateArrayAccesses(i.symbol);
     if (i.storageSymbol != ir::InvalidSymbol && i.storageSymbol != i.symbol)
      invalidateArrayAccesses(i.storageSymbol);
     auto* p=op(0);
     auto* x=op(1);
     if(!p||!x||!p->getType()->isPointerTy())
      fail(r.diagnostics,"Invalid store",i.location);
     else if(storageTypes.count(p)&&storageTypes[p]!=x->getType() &&
             !(storageTypes[p]->isPointerTy() && x->getType()->isPointerTy()))
      fail(r.diagnostics,"Stored value type does not match allocated storage type",i.location);
     else {
      auto* expectedPointer=llvm::PointerType::getUnqual(x->getType());
      llvm::Value* address=p;
      if(address->getType()!=expectedPointer)
       address=b.CreateBitCast(address,expectedPointer,"store.address");
      if (storageTypes.count(p) && x->getType()->isPointerTy() &&
          !stackArrayStorageSlots.count(i.operands[0])) {
       auto* previous = b.CreateLoad(x->getType(), address, "store.previous");
       auto* bytePointer = llvm::PointerType::getUnqual(c);
       auto* release = runtimeFunction("__swan_release", llvm::Type::getVoidTy(c),
                                        {bytePointer}, i.location);
       if (release)
        b.CreateCall(release, {b.CreateBitCast(previous, bytePointer)});
      }
      b.CreateStore(x,address);
      if (i.symbol != ir::InvalidSymbol && i.operands.size() > 1 &&
          callableTypes.count(i.operands[1]))
       storageCallableTypes[i.symbol] = callableTypes[i.operands[1]];
     }
     break;
    }
    case ir::Opcode::Unary:{auto* x=op(0);if(!x)fail(r.diagnostics,"Missing unary operand",i.location);else if(i.text=="-"&&(x->getType()->isFloatingPointTy()||x->getType()->isIntegerTy()))v=x->getType()->isFloatingPointTy()?b.CreateFNeg(x):b.CreateNeg(x);else if(i.text=="!"&&x->getType()->isIntegerTy(1))v=b.CreateNot(x);else fail(r.diagnostics,"Unsupported unary operator '"+i.text+"'",i.location);break;}
    case ir::Opcode::Binary: {
     auto* left = op(0);
     auto* right = op(1);
     const ir::Type leftIR = i.operands.size() > 0
      ? sourceValueType(f, i.operands[0]) : ir::Type{};
     const ir::Type rightIR = i.operands.size() > 1
      ? sourceValueType(f, i.operands[1]) : ir::Type{};
     const auto isPayloadEnum = [&](const ir::Type& type) {
      if (type.kind != ir::TypeKind::Aggregate) return false;
      return std::any_of(src.types.begin(), src.types.end(), [&](const ir::TypeDeclaration& item) {
       return item.kind == "enum" && item.name == type.name;
      });
     };
     if (left && right && isPayloadEnum(leftIR) && isPayloadEnum(rightIR) &&
         left->getType()->isPointerTy() && right->getType()->isPointerTy() &&
         (i.text == "==" || i.text == "!=")) {
      auto* bytePointer = llvm::PointerType::getUnqual(c);
      auto* compare = runtimeFunction("__swan_enum_equal", llvm::Type::getInt32Ty(c),
                                       {bytePointer, bytePointer}, i.location);
      if (compare) {
       auto* equal = b.CreateCall(compare, {left, right}, "enum.equal");
       auto* zero = llvm::ConstantInt::get(llvm::Type::getInt32Ty(c), 0);
       v = i.text == "==" ? b.CreateICmpNE(equal, zero) : b.CreateICmpEQ(equal, zero);
      }
     } else if (left && right && leftIR.kind == ir::TypeKind::String &&
         rightIR.kind == ir::TypeKind::String) {
      auto* bytePointer = llvm::PointerType::getUnqual(c);
      llvm::SmallVector<llvm::Type*, 2> parameters{bytePointer, bytePointer};
      if (i.text == "+") {
       auto* concatenate = runtimeFunction("__swan_string_concat", bytePointer,
                                            parameters, i.location);
       if (concatenate) v = b.CreateCall(concatenate, {left, right}, "string.concat");
      } else {
       auto* compare = runtimeFunction("__swan_string_compare",
                                       llvm::Type::getInt32Ty(c), parameters, i.location);
       if (!compare) break;
       auto* result = b.CreateCall(compare, {left, right}, "string.compare");
       auto* zero = llvm::ConstantInt::get(llvm::Type::getInt32Ty(c), 0);
       if (i.text == "==") v = b.CreateICmpEQ(result, zero);
       else if (i.text == "!=") v = b.CreateICmpNE(result, zero);
       else if (i.text == "<") v = b.CreateICmpSLT(result, zero);
       else if (i.text == "<=") v = b.CreateICmpSLE(result, zero);
       else if (i.text == ">") v = b.CreateICmpSGT(result, zero);
       else if (i.text == ">=") v = b.CreateICmpSGE(result, zero);
       else fail(r.diagnostics, "Unsupported string operator '" + i.text + "'", i.location);
      }
     } else {
      // Comparisons produce bool, so signedness must come from the
      // operand type rather than the instruction result type.
      const bool unsignedInteger = leftIR.kind == ir::TypeKind::Int &&
          !leftIR.name.empty() && leftIR.name.front() == 'u';
      v = bin(b, i.text, left, right, unsignedInteger, r.diagnostics, i.location);
     }
     break;
    }
    case ir::Opcode::Call:{
     invalidateArrayAccesses(ir::InvalidSymbol);
     if ((i.text == "__swan_release" || i.text == "__swan_retain") &&
         !i.operands.empty() && stackArrayValues.count(i.operands.front()))
      break;
     llvm::Function* callee=nullptr;
     if (i.text == "len" && i.operands.size() == 1) {
      auto stackArray = stackArrayInfoByValue.find(i.operands.front());
      if (stackArray != stackArrayInfoByValue.end()) {
       v = llvm::ConstantInt::get(llvm::Type::getInt64Ty(c), stackArray->second.length);
       break;
      }
      const ir::Type argumentType = sourceValueType(f, i.operands.front());
      const std::string runtimeName = argumentType.kind == ir::TypeKind::String
       ? "__swan_string_length" : "__swan_array_length";
      llvm::SmallVector<llvm::Type*, 1> parameters{llvm::PointerType::getUnqual(c)};
      callee = runtimeFunction(runtimeName, llvm::Type::getInt64Ty(c),
                               parameters, i.location);
     } else {
      auto ftarget=fs.find(i.symbol);
      if(ftarget!=fs.end())callee=ftarget->second;
      if(!callee&&!i.text.empty())callee=m.getFunction(i.text);
     }
     if(!callee){fail(r.diagnostics,"Unresolved function call '"+i.text+"'",i.location);break;}
     llvm::SmallVector<llvm::Value*,8> as;
     for(std::size_t n=0;n<i.operands.size();++n){
      auto* x=op(n);
      if(!x)fail(r.diagnostics,"Undefined call argument",i.location);
      else as.push_back(x);
     }
     if (i.text == "abort") {
      as.push_back(llvm::ConstantInt::get(
       llvm::Type::getInt32Ty(c), i.location.line));
      as.push_back(llvm::ConstantInt::get(
       llvm::Type::getInt32Ty(c), i.location.column));
     }
     if(as.size()==callee->getFunctionType()->getNumParams()){
      auto* signature=callee->getFunctionType();
      bool matches=as.size()==signature->getNumParams();
      for(std::size_t n=0;matches&&n<as.size();++n) {
       auto* expected=signature->getParamType(static_cast<unsigned>(n));
       if(as[n]->getType()!=expected && as[n]->getType()->isPointerTy() &&
          expected->isPointerTy())
        as[n]=b.CreateBitCast(as[n],expected,"call.pointer.argument");
       matches=as[n]->getType()==expected;
      }
      if(!matches)fail(r.diagnostics,"Call argument count or types do not match '"+i.text+"'",i.location);
      else {
       v=b.CreateCall(callee,as,callee->getReturnType()->isVoidTy()?"":"call");
       if(v && i.opcode==ir::Opcode::Call && i.text=="__swan_allocate" &&
          i.storageSymbol!=ir::InvalidSymbol) {
        const auto* info=symbolInfo(i.storageSymbol);
        if(info) {
         auto* allocatedType=lowerType(namedType(info->declaredType));
         if(allocatedType)storageTypes[v]=allocatedType;
        }
       }
      }
     }
     break;
    }
    case ir::Opcode::FunctionReference:{
     auto ftarget=fs.find(i.symbol);
     if(ftarget==fs.end()) fail(r.diagnostics,"Unresolved function reference",i.location);
     else {
      v=ftarget->second;
      if(i.result) callableTypes[i.result]=ftarget->second->getFunctionType();
     }
     break;
    }
    case ir::Opcode::GetMember:{
     auto* base=op(0);
     const ir::Type baseType = i.operands.empty()
      ? ir::Type{} : sourceValueType(f, i.operands[0]);
     const ir::TypeDeclaration* aggregate=nullptr;
     auto aggregateFound=std::find_if(src.types.begin(),src.types.end(),
      [&](const ir::TypeDeclaration& item) {
       return item.name==baseType.name && item.kind=="struct";
      });
     if(aggregateFound!=src.types.end())aggregate=&*aggregateFound;
     if(!base||!base->getType()->isPointerTy()||!aggregate||!aggregateTypes.count(aggregate->name)) {
      fail(r.diagnostics,"Member access requires a pointer to a declared struct",i.location);break;
     }
     auto member=std::find_if(aggregate->members.begin(),aggregate->members.end(),[&](const ir::TypeMember& item){return item.name==i.text;});
     if(member==aggregate->members.end()) {fail(r.diagnostics,"Unknown struct member '"+i.text+"'",i.location);break;}
     const auto index=static_cast<unsigned>(std::distance(aggregate->members.begin(),member));
     auto* structPointer=b.CreateBitCast(base,llvm::PointerType::getUnqual(aggregateTypes.at(aggregate->name)),i.text+".base");
     auto* address=b.CreateStructGEP(aggregateTypes.at(aggregate->name),structPointer,index,i.text+".addr");
     auto* fieldType=lowerType(member->type);
     if(!fieldType) {fail(r.diagnostics,"Unsupported struct member type",i.location);break;}
     v=b.CreateLoad(fieldType,address,i.text);break;
    }
    case ir::Opcode::SetMember:{
     auto* base=op(0);auto* value=op(1);
     const ir::Type* baseType=nullptr;
     ir::Type inferredBaseType;
     if(!i.operands.empty()) {
      for(const auto& candidate:f.blocks)for(const auto& instruction:candidate.instructions)
       if(instruction.result==i.operands[0]) {
        baseType=&instruction.type;
        if(instruction.opcode==ir::Opcode::Allocate ||
           instruction.opcode==ir::Opcode::Load ||
           (instruction.opcode==ir::Opcode::Call &&
            instruction.text=="__swan_allocate")) {
         const ir::SymbolId typeSymbol = instruction.storageSymbol != ir::InvalidSymbol
             ? instruction.storageSymbol : instruction.symbol;
         const auto* info=symbolInfo(typeSymbol);
         if(info && !info->declaredType.empty()) {
          inferredBaseType=namedType(info->declaredType);
          baseType=&inferredBaseType;
         }
        }
       }
      for(const auto& parameter:f.parameters)if(parameter.value==i.operands[0])baseType=&parameter.type;
     }
     const ir::TypeDeclaration* aggregate=nullptr;
     if(baseType) {
      auto found=std::find_if(src.types.begin(),src.types.end(),[&](const ir::TypeDeclaration& item){return item.name==baseType->name&&item.kind=="struct";});
      if(found!=src.types.end())aggregate=&*found;
     }
     if(!base||!value||!base->getType()->isPointerTy()||!aggregate||!aggregateTypes.count(aggregate->name)) {
      fail(r.diagnostics,"Member assignment requires a pointer to a declared struct",i.location);break;
     }
     auto member=std::find_if(aggregate->members.begin(),aggregate->members.end(),[&](const ir::TypeMember& item){return item.name==i.text;});
     if(member==aggregate->members.end()) {fail(r.diagnostics,"Unknown struct member '"+i.text+"'",i.location);break;}
     auto* fieldType=lowerType(member->type);
     if(!fieldType||fieldType!=value->getType()) {fail(r.diagnostics,"Assigned value type does not match struct member '"+i.text+"'",i.location);break;}
     const auto index=static_cast<unsigned>(std::distance(aggregate->members.begin(),member));
     auto* structPointer=b.CreateBitCast(
      base,llvm::PointerType::getUnqual(aggregateTypes.at(aggregate->name)),i.text+".base"
     );
     auto* address=b.CreateStructGEP(aggregateTypes.at(aggregate->name),structPointer,index,i.text+".addr");
     if (storageTypes.count(base) && fieldType->isPointerTy()) {
      auto* previous = b.CreateLoad(fieldType, address, i.text + ".previous");
      auto* bytePointer = llvm::PointerType::getUnqual(c);
      auto* release = runtimeFunction("__swan_release", llvm::Type::getVoidTy(c),
                                      {bytePointer}, i.location);
      if (release) b.CreateCall(release, {b.CreateBitCast(previous, bytePointer)});
     }
     b.CreateStore(value,address);break;
    }
    case ir::Opcode::ArrayConstruct: {
     ir::Type elementIR = elementTypeForArray(i.type);
     auto* elementLLVM = lowerType(elementIR);
     if (!elementLLVM || elementLLVM->isVoidTy()) {
      fail(r.diagnostics, "Array element type is unsupported", i.location);
      break;
     }
     auto* bytePointer = llvm::PointerType::getUnqual(c);
     auto* i64 = llvm::Type::getInt64Ty(c);
     const bool primitiveElement =
      elementLLVM->isIntegerTy() || elementLLVM->isFloatingPointTy();
     const bool stackArray = stackArrayConstructs.count(i.result) != 0;
     llvm::SmallVector<llvm::Type*, 1> callbackParameters{bytePointer};
     auto* callbackType = llvm::FunctionType::get(
      llvm::Type::getVoidTy(c), callbackParameters, false
     );
     auto* callbackPointerType = llvm::PointerType::getUnqual(callbackType);
     llvm::SmallVector<llvm::Type*, 4> newParameters{
      i64, i64, callbackPointerType, callbackPointerType
     };
     llvm::Function* createArray = nullptr;
     const bool managedElement = elementLLVM->isPointerTy();
     llvm::Function* setElement = nullptr;
     if (!stackArray) {
      createArray = runtimeFunction("__swan_array_new", bytePointer,
                                     newParameters, i.location);
      if (managedElement) {
       llvm::SmallVector<llvm::Type*, 3> accessParameters{bytePointer, i64, bytePointer};
       setElement = runtimeFunction("__swan_array_set",
                                     llvm::Type::getVoidTy(c),
                                     accessParameters, i.location);
      }
      if (!createArray || (managedElement && !setElement)) break;
     }

     llvm::Value* retainCallback =
      llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(callbackPointerType));
     llvm::Value* releaseCallback =
      llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(callbackPointerType));
     if (managedElement && !stackArray) {
      auto* retainFunction = runtimeFunction("__swan_retain",
       llvm::Type::getVoidTy(c), callbackParameters, i.location);
      auto* releaseFunction = runtimeFunction("__swan_release",
       llvm::Type::getVoidTy(c), callbackParameters, i.location);
      if (!retainFunction || !releaseFunction) break;
      retainCallback = retainFunction;
      releaseCallback = releaseFunction;
     }
     llvm::Value* count = llvm::ConstantInt::get(i64, i.operands.size());
     const llvm::TypeSize elementSize =
         r.module->getDataLayout().getTypeAllocSize(elementLLVM);
     if (elementSize.isScalable()) {
      fail(r.diagnostics, "Scalable array element types are not supported by the runtime ABI", i.location);
      break;
     }
     llvm::Value* stride = llvm::ConstantInt::get(i64, elementSize.getFixedValue());

     llvm::Value* primitiveElements = nullptr;
     if (stackArray) {
      // CMM's escape proof permits an unboxed fixed-size stack data buffer.
      // entryAlloca makes the storage reusable across loop iterations.
      const std::size_t capacity = std::max<std::size_t>(i.operands.size(), 1);
      auto* dataType = llvm::ArrayType::get(elementLLVM, capacity);
      auto* dataStorage = entryAlloca(dataType, "array.stack.elements");
      llvm::Value* zero = llvm::ConstantInt::get(i64, 0);
      auto* firstElement = b.CreateInBoundsGEP(dataType, dataStorage, {zero, zero});
      // The escape proof guarantees that no runtime API observes this value;
      // represent it directly as an element pointer and avoid a heap-style header.
      v = firstElement;
      primitiveElements = firstElement;
      stackArrayInfoByValue[i.result] = {
       firstElement, elementLLVM, static_cast<std::uint64_t>(i.operands.size())
      };
     } else {
      v = b.CreateCall(createArray,
       {count, stride, retainCallback, releaseCallback}, "array");
      if (primitiveElement) {
       auto* dataAddress = b.CreateStructGEP(arrayLayout, v, 2, "array.init.data.addr");
       auto* data = b.CreateLoad(bytePointer, dataAddress, "array.init.data");
       primitiveElements = b.CreateBitCast(
        data, llvm::PointerType::getUnqual(elementLLVM));
      }
     }

     for (std::size_t n = 0; n < i.operands.size(); ++n) {
      auto* value = op(n);
      if (!value || value->getType() != elementLLVM) {
       fail(r.diagnostics, "Array element type does not match its declared element type", i.location);
       v = nullptr;
       break;
      }
      auto* index = llvm::ConstantInt::get(i64, n);
      if (primitiveElement) {
       auto* typedAddress = b.CreateGEP(
        elementLLVM, primitiveElements, index, "array.init.element.address");
       b.CreateStore(value, typedAddress);
      } else {
       auto* slot = entryAlloca(elementLLVM, "array.element");
       b.CreateStore(value, slot);
       auto* bytes = b.CreateBitCast(slot, bytePointer, "array.element.bytes");
       b.CreateCall(setElement, {v, index, bytes});
      }
     }
     break;
    }
    case ir::Opcode::GetIndex: {
     auto* array = op(0);
     auto* index = op(1);
     auto* elementLLVM = lowerType(i.type);
     if (!array || !index || !array->getType()->isPointerTy() ||
         !index->getType()->isIntegerTy() || !elementLLVM || elementLLVM->isVoidTy()) {
      fail(r.diagnostics, "Invalid array index operation", i.location);
      break;
     }
     const ir::Type arrayIRType = sourceValueType(f, i.operands[0]);
     if (arrayIRType.kind != ir::TypeKind::Array) {
      fail(r.diagnostics, "Indexing requires an array-typed value", i.location);
      break;
     }
     auto* expectedElement = lowerType(elementTypeForArray(arrayIRType));
     if (expectedElement && expectedElement != elementLLVM) {
      fail(r.diagnostics, "Array index result type does not match the array element type", i.location);
      break;
     }
     auto* bytePointer = llvm::PointerType::getUnqual(c);
     auto* i64 = llvm::Type::getInt64Ty(c);
     auto* normalizedIndex = b.CreateIntCast(index, i64, true);
     const bool primitiveElement = elementLLVM->isIntegerTy() || elementLLVM->isFloatingPointTy();
     if (primitiveElement) {
      llvm::Value* rawAddress = nullptr;
      auto stackArray = stackArrayInfoByValue.find(i.operands[0]);
      const std::string accessKey =
       canonicalArrayAccessKey(i.operands[0], i.operands[1]);
      auto cachedAddress = checkedArrayAddresses.find(accessKey);
      if (cachedAddress != checkedArrayAddresses.end()) {
       rawAddress = cachedAddress->second.address;
      } else {
       if (stackArray != stackArrayInfoByValue.end()) {
        const std::string boundsKey = canonicalIndexKey(i.operands[1]) +
         "/length:" + std::to_string(stackArray->second.length);
        const bool boundsAlreadyChecked =
         checkedStackArrayIndices.find(boundsKey) != checkedStackArrayIndices.end();
        rawAddress = inlineStackArrayElementAddress(
         b, stackArray->second, index, boundsAlreadyChecked, i.location);
        if (rawAddress)
         checkedStackArrayIndices.emplace(boundsKey, sourceStorageSymbol(i.operands[1]));
       } else {
        const std::string arrayKey = canonicalArrayValueKey(i.operands[0]);
        auto layout = heapArrayLayouts.find(arrayKey);
        if (layout == heapArrayLayouts.end()) {
         auto* function = b.GetInsertBlock()->getParent();
         auto* nonNull = b.CreateICmpNE(
          array, llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(array->getType())),
          "array.nonnull");
         auto* headerBlock = llvm::BasicBlock::Create(c, "array.header.valid", function);
         auto* failureBlock = llvm::BasicBlock::Create(c, "array.null.failure", function);
         b.CreateCondBr(nonNull, headerBlock, failureBlock);
         b.SetInsertPoint(failureBlock);
         auto* trap = llvm::Intrinsic::getDeclaration(&m, llvm::Intrinsic::trap);
         b.CreateCall(trap);
         b.CreateUnreachable();
         b.SetInsertPoint(headerBlock);
         auto* lengthAddress = b.CreateStructGEP(arrayLayout, array, 0, "array.length.addr");
         auto* elementsAddress = b.CreateStructGEP(arrayLayout, array, 2, "array.data.addr");
         auto* length = b.CreateLoad(i64Type, lengthAddress, "array.length");
         auto* elements = b.CreateLoad(bytePointerType, elementsAddress, "array.data");
         layout = heapArrayLayouts.emplace(arrayKey, HeapArrayLayout{
          length, elements, sourceStorageSymbol(i.operands[0])
         }).first;
        }
        rawAddress = inlineArrayElementAddress(
         b, index, elementLLVM, layout->second.length, layout->second.elements, i.location);
       }
       if (rawAddress) {
        checkedArrayAddresses.emplace(accessKey, CheckedArrayAddress{
         rawAddress, sourceStorageSymbol(i.operands[0]),
         sourceStorageSymbol(i.operands[1])
        });
       }
      }
      if (!rawAddress) break;
      v = b.CreateLoad(elementLLVM, rawAddress, "array.element");
     } else {
      llvm::SmallVector<llvm::Type*, 3> parameters{bytePointer, i64, bytePointer};
      auto* getElement = runtimeFunction("__swan_array_get",
                                         llvm::Type::getVoidTy(c), parameters, i.location);
      if (!getElement) break;
      auto* slot = entryAlloca(elementLLVM, "array.element.out");
      auto* bytes = b.CreateBitCast(slot, bytePointer, "array.element.out.bytes");
      b.CreateCall(getElement, {array, normalizedIndex, bytes});
      v = b.CreateLoad(elementLLVM, slot);
     }
     break;
    }
    case ir::Opcode::SetIndex: {
     auto* array = op(0);
     auto* index = op(1);
     auto* value = op(2);
     if (!array || !index || !value || !array->getType()->isPointerTy() ||
         !index->getType()->isIntegerTy()) {
      fail(r.diagnostics, "Invalid array element assignment", i.location);
      break;
     }
     if (!i.operands.empty()) {
      const ir::Type arrayIRType = sourceValueType(f, i.operands[0]);
      if (arrayIRType.kind == ir::TypeKind::Array) {
       auto* expectedElement = lowerType(elementTypeForArray(arrayIRType));
       if (expectedElement && expectedElement != value->getType()) {
        fail(r.diagnostics, "Array assignment value does not match the array element type", i.location);
        break;
       }
      }
     }
     auto* bytePointer = llvm::PointerType::getUnqual(c);
     auto* i64 = llvm::Type::getInt64Ty(c);
     auto* normalizedIndex = b.CreateIntCast(index, i64, true);
     const bool primitiveElement = value->getType()->isIntegerTy() || value->getType()->isFloatingPointTy();
     if (primitiveElement) {
      llvm::Value* rawAddress = nullptr;
      auto stackArray = stackArrayInfoByValue.find(i.operands[0]);
      const std::string accessKey =
       canonicalArrayAccessKey(i.operands[0], i.operands[1]);
      auto cachedAddress = checkedArrayAddresses.find(accessKey);
      if (cachedAddress != checkedArrayAddresses.end()) {
       rawAddress = cachedAddress->second.address;
      } else {
       if (stackArray != stackArrayInfoByValue.end()) {
        const std::string boundsKey = canonicalIndexKey(i.operands[1]) +
         "/length:" + std::to_string(stackArray->second.length);
        const bool boundsAlreadyChecked =
         checkedStackArrayIndices.find(boundsKey) != checkedStackArrayIndices.end();
        rawAddress = inlineStackArrayElementAddress(
         b, stackArray->second, index, boundsAlreadyChecked, i.location);
        if (rawAddress)
         checkedStackArrayIndices.emplace(boundsKey, sourceStorageSymbol(i.operands[1]));
       } else {
        const std::string arrayKey = canonicalArrayValueKey(i.operands[0]);
        auto layout = heapArrayLayouts.find(arrayKey);
        if (layout == heapArrayLayouts.end()) {
         auto* function = b.GetInsertBlock()->getParent();
         auto* nonNull = b.CreateICmpNE(
          array, llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(array->getType())),
          "array.nonnull");
         auto* headerBlock = llvm::BasicBlock::Create(c, "array.header.valid", function);
         auto* failureBlock = llvm::BasicBlock::Create(c, "array.null.failure", function);
         b.CreateCondBr(nonNull, headerBlock, failureBlock);
         b.SetInsertPoint(failureBlock);
         auto* trap = llvm::Intrinsic::getDeclaration(&m, llvm::Intrinsic::trap);
         b.CreateCall(trap);
         b.CreateUnreachable();
         b.SetInsertPoint(headerBlock);
         auto* lengthAddress = b.CreateStructGEP(arrayLayout, array, 0, "array.length.addr");
         auto* elementsAddress = b.CreateStructGEP(arrayLayout, array, 2, "array.data.addr");
         auto* length = b.CreateLoad(i64Type, lengthAddress, "array.length");
         auto* elements = b.CreateLoad(bytePointerType, elementsAddress, "array.data");
         layout = heapArrayLayouts.emplace(arrayKey, HeapArrayLayout{
          length, elements, sourceStorageSymbol(i.operands[0])
         }).first;
        }
        rawAddress = inlineArrayElementAddress(
         b, index, value->getType(), layout->second.length, layout->second.elements, i.location);
       }
       if (rawAddress) {
        checkedArrayAddresses.emplace(accessKey, CheckedArrayAddress{
         rawAddress, sourceStorageSymbol(i.operands[0]),
         sourceStorageSymbol(i.operands[1])
        });
       }
      }
      if (!rawAddress) break;
      b.CreateStore(value, rawAddress);
     } else {
      llvm::SmallVector<llvm::Type*, 3> parameters{bytePointer, i64, bytePointer};
      auto* setElement = runtimeFunction("__swan_array_set",
                                          llvm::Type::getVoidTy(c), parameters, i.location);
      if (!setElement) break;
      auto* slot = entryAlloca(value->getType(), "array.element.in");
      b.CreateStore(value, slot);
      auto* bytes = b.CreateBitCast(slot, bytePointer, "array.element.in.bytes");
      b.CreateCall(setElement, {array, normalizedIndex, bytes});
     }
     break;
    }
    case ir::Opcode::IteratorBegin: {
     auto* array = op(0);
     if (!array || !array->getType()->isPointerTy()) {
      fail(r.diagnostics, "Iterator source is not an array value", i.location);
      break;
     }
     const ir::Type arrayIRType = sourceValueType(f, i.operands[0]);
     if (arrayIRType.kind != ir::TypeKind::Array) {
      fail(r.diagnostics, "Iterator source must have an array type", i.location);
      break;
     }
     auto* bytePointer = llvm::PointerType::getUnqual(c);
     llvm::SmallVector<llvm::Type*, 1> parameters{bytePointer};
     auto* begin = runtimeFunction("__swan_iterator_begin", bytePointer,
                                   parameters, i.location);
     if (begin) v = b.CreateCall(begin, {array}, "iterator");
     break;
    }
    case ir::Opcode::IteratorHasNext: {
     auto* iterator = op(0);
     if (!iterator || !iterator->getType()->isPointerTy()) {
      fail(r.diagnostics, "Iterator validity check requires an iterator value", i.location);
      break;
     }
     auto* bytePointer = llvm::PointerType::getUnqual(c);
     llvm::SmallVector<llvm::Type*, 1> parameters{bytePointer};
     auto* i32 = llvm::Type::getInt32Ty(c);
     auto* hasNext = runtimeFunction("__swan_iterator_has_next",
                                     i32, parameters, i.location);
     if (hasNext) {
      auto* rawResult = b.CreateCall(hasNext, {iterator}, "iterator.has.next.raw");
      v = b.CreateICmpNE(rawResult, llvm::ConstantInt::get(i32, 0), "iterator.has.next");
     }
     break;
    }
    case ir::Opcode::IteratorNext: {
     auto* iterator = op(0);
     auto* elementLLVM = lowerType(i.type);
     if (!iterator || !iterator->getType()->isPointerTy() ||
         !elementLLVM || elementLLVM->isVoidTy()) {
      fail(r.diagnostics, "Invalid iterator next operation", i.location);
      break;
     }
     const ir::Type iteratorIRType = sourceValueType(f, i.operands[0]);
     if (iteratorIRType.kind != ir::TypeKind::Iterator ||
         lowerType(namedType(iteratorIRType.name)) != elementLLVM) {
      fail(r.diagnostics, "Iterator next type does not match its iterator element type", i.location);
      break;
     }
     auto* bytePointer = llvm::PointerType::getUnqual(c);
     llvm::SmallVector<llvm::Type*, 2> parameters{bytePointer, bytePointer};
     auto* next = runtimeFunction("__swan_iterator_next",
                                  llvm::Type::getVoidTy(c), parameters, i.location);
     if (!next) break;
     auto* slot = entryAlloca(elementLLVM, "iterator.element.out");
     auto* bytes = b.CreateBitCast(slot, bytePointer, "iterator.element.out.bytes");
     b.CreateCall(next, {iterator, bytes});
     v = b.CreateLoad(elementLLVM, slot);
     break;
    }
    case ir::Opcode::IndirectCall: {
     invalidateArrayAccesses(ir::InvalidSymbol);
     auto* calleeValue = op(0);
     if (!calleeValue || i.operands.empty()) {
      fail(r.diagnostics, "Indirect call has no callable value", i.location);
      break;
     }
     llvm::FunctionType* signature = nullptr;
     if (!i.operands.empty() && callableTypes.count(i.operands[0]))
      signature = callableTypes[i.operands[0]];
     if (!signature) {
      if (auto* directFunction = llvm::dyn_cast<llvm::Function>(calleeValue))
       signature = directFunction->getFunctionType();
     }
     if (!signature) {
      fail(r.diagnostics,
           "Indirect calls currently require a direct function reference; closure calls need closure ABI lowering",
           i.location);
      break;
     }
     llvm::SmallVector<llvm::Value*, 8> arguments;
     for (std::size_t n = 1; n < i.operands.size(); ++n) {
      auto* argument = op(n);
      if (!argument) fail(r.diagnostics, "Indirect call has an undefined argument", i.location);
      else {
       const unsigned parameterIndex = static_cast<unsigned>(n - 1);
       if (parameterIndex < signature->getNumParams()) {
        auto* expected = signature->getParamType(parameterIndex);
        if (argument->getType() != expected && argument->getType()->isPointerTy() &&
            expected->isPointerTy())
         argument = b.CreateBitCast(argument, expected, "indirect.pointer.argument");
       }
       arguments.push_back(argument);
      }
     }
     if (arguments.size() != i.operands.size() - 1) break;
     bool matches = arguments.size() == signature->getNumParams();
     for (std::size_t n = 0; matches && n < arguments.size(); ++n)
      matches = arguments[n]->getType() == signature->getParamType(static_cast<unsigned>(n));
     auto* expectedReturn = lowerType(i.type);
     if (i.type.kind == ir::TypeKind::Void) expectedReturn = llvm::Type::getVoidTy(c);
     if (!matches || signature->getReturnType() != expectedReturn) {
      fail(r.diagnostics, "Indirect call arguments or return type do not match the function signature",
           i.location);
      break;
     }
     auto* expectedCalleeType = llvm::PointerType::getUnqual(signature);
     if (calleeValue->getType() != expectedCalleeType)
      calleeValue = b.CreateBitCast(calleeValue, expectedCalleeType, "indirect.callee");
     v = b.CreateCall(signature, calleeValue, arguments,
                      signature->getReturnType()->isVoidTy() ? "" : "indirect.call");
     break;
    }
    case ir::Opcode::TaskConstruct: {
     auto* bytePointer = llvm::PointerType::getUnqual(c);
     auto* i64 = llvm::Type::getInt64Ty(c);
     auto* callbackType = llvm::FunctionType::get(llvm::Type::getVoidTy(c), {bytePointer}, false);
     auto* callbackPointer = llvm::PointerType::getUnqual(callbackType);
     llvm::SmallVector<llvm::Type*, 4> parameters{bytePointer, i64, callbackPointer, callbackPointer};
     auto* createTask = runtimeFunction("__swan_task_new", bytePointer, parameters, i.location);
     if (!createTask) break;
     llvm::Value* data = llvm::ConstantPointerNull::get(bytePointer);
     llvm::Value* size = llvm::ConstantInt::get(i64, 0);
     llvm::Value* retainCallback = llvm::ConstantPointerNull::get(callbackPointer);
     llvm::Value* releaseCallback = llvm::ConstantPointerNull::get(callbackPointer);
     if (!i.operands.empty()) {
      auto* value = op(0);
      if (!value) { fail(r.diagnostics, "Task construction has an undefined result value", i.location); break; }
      auto* slot = entryAlloca(value->getType(), "task.result");
      b.CreateStore(value, slot);
      data = b.CreateBitCast(slot, bytePointer, "task.result.bytes");
      const llvm::TypeSize valueSize = m.getDataLayout().getTypeAllocSize(value->getType());
      if (valueSize.isScalable()) { fail(r.diagnostics, "Scalable task result types are not supported", i.location); break; }
      size = llvm::ConstantInt::get(i64, valueSize.getFixedValue());
      const ir::Type valueType = sourceValueType(f, i.operands.front());
      const bool managed = valueType.kind == ir::TypeKind::String ||
       valueType.kind == ir::TypeKind::Array || valueType.kind == ir::TypeKind::Task ||
       valueType.kind == ir::TypeKind::Iterator || valueType.kind == ir::TypeKind::Aggregate ||
       valueType.kind == ir::TypeKind::Enum;
      if (managed && value->getType()->isPointerTy()) {
       auto* retain = runtimeFunction("__swan_retain", llvm::Type::getVoidTy(c), {bytePointer}, i.location);
       auto* release = runtimeFunction("__swan_release", llvm::Type::getVoidTy(c), {bytePointer}, i.location);
       if (!retain || !release) break;
       retainCallback = retain;
       releaseCallback = release;
      }
     }
     v = b.CreateCall(createTask, {data, size, retainCallback, releaseCallback}, "task");
     break;
    }
    case ir::Opcode::TaskGet: {
     auto* task = op(0);
     auto* bytePointer = llvm::PointerType::getUnqual(c);
     auto* i64 = llvm::Type::getInt64Ty(c);
     if (!task || !task->getType()->isPointerTy()) { fail(r.diagnostics, "Await requires a valid task value", i.location); break; }
     auto* resultType = lowerType(i.type);
     if (!resultType) { fail(r.diagnostics, "Await result type is unsupported", i.location); break; }
     llvm::Value* output = llvm::ConstantPointerNull::get(bytePointer);
     llvm::Value* size = llvm::ConstantInt::get(i64, 0);
     llvm::AllocaInst* slot = nullptr;
     if (!resultType->isVoidTy()) {
      slot = entryAlloca(resultType, "task.await.result");
      output = b.CreateBitCast(slot, bytePointer, "task.await.bytes");
      const llvm::TypeSize resultSize = m.getDataLayout().getTypeAllocSize(resultType);
      if (resultSize.isScalable()) { fail(r.diagnostics, "Scalable await result types are not supported", i.location); break; }
      size = llvm::ConstantInt::get(i64, resultSize.getFixedValue());
     }
     auto* getTask = runtimeFunction("__swan_task_get", llvm::Type::getVoidTy(c), {bytePointer, bytePointer, i64}, i.location);
     if (!getTask) break;
     b.CreateCall(getTask, {b.CreateBitCast(task, bytePointer), output, size});
     if (slot) v = b.CreateLoad(resultType, slot, "await.value");
     break;
    }
    case ir::Opcode::EnumConstruct: {
     auto declaration = std::find_if(src.types.begin(), src.types.end(),
      [&](const ir::TypeDeclaration& item) {
       return item.kind == "enum" && item.name == i.type.name;
      });
     if (declaration == src.types.end()) {
      fail(r.diagnostics, "Enum construction references an unknown payload enum", i.location);
      break;
     }
     auto variant = std::find_if(declaration->members.begin(), declaration->members.end(),
      [&](const ir::TypeMember& item) {
       return (i.symbol != ir::InvalidSymbol && item.symbol == i.symbol) || item.name == i.text;
      });
     if (variant == declaration->members.end()) {
      fail(r.diagnostics, "Unknown enum variant '" + i.text + "'", i.location);
      break;
     }
     if (!i.operands.empty() && variant->payloadTypes.size() != i.operands.size()) {
      fail(r.diagnostics, "Enum variant payload count does not match its declaration", i.location);
      break;
     }
     auto* i64 = llvm::Type::getInt64Ty(c);
     auto* i8 = llvm::Type::getInt8Ty(c);
     auto* bytePointer = llvm::PointerType::getUnqual(c);
     llvm::Value* payloadPointer = llvm::ConstantPointerNull::get(bytePointer);
     llvm::Value* managedPointer = llvm::ConstantPointerNull::get(bytePointer);
     llvm::AllocaInst* payloadStorage = nullptr;
     llvm::AllocaInst* managedStorage = nullptr;
     if (!i.operands.empty()) {
      auto* payloadArray = llvm::ArrayType::get(i64, i.operands.size());
      auto* managedArray = llvm::ArrayType::get(i8, i.operands.size());
      payloadStorage = entryAlloca(payloadArray, "enum.payload");
      managedStorage = entryAlloca(managedArray, "enum.managed");
      for (std::size_t index = 0; index < i.operands.size(); ++index) {
       auto* value = op(index);
       if (!value) { fail(r.diagnostics, "Enum payload references an undefined value", i.location); break; }
       llvm::Value* packed = nullptr;
       if (value->getType()->isIntegerTy())
        packed = b.CreateIntCast(value, i64, true, "enum.payload.integer");
       else if (value->getType()->isFloatingPointTy())
        packed = b.CreateBitCast(value, i64, "enum.payload.float");
       else if (value->getType()->isPointerTy())
        packed = b.CreatePtrToInt(value, i64, "enum.payload.pointer");
       else {
        fail(r.diagnostics, "Unsupported enum payload LLVM type", i.location);
        break;
       }
       auto* zero = llvm::ConstantInt::get(llvm::Type::getInt32Ty(c), 0);
       auto* position = llvm::ConstantInt::get(llvm::Type::getInt32Ty(c), index);
       auto* payloadSlot = b.CreateInBoundsGEP(payloadArray, payloadStorage, {zero, position});
       auto* managedSlot = b.CreateInBoundsGEP(managedArray, managedStorage, {zero, position});
       b.CreateStore(packed, payloadSlot);
       const ir::Type payloadType = index < variant->payloadTypes.size()
        ? variant->payloadTypes[index] : sourceValueType(f, i.operands[index]);
       const bool managed = value->getType()->isPointerTy() &&
        (payloadType.kind == ir::TypeKind::String || payloadType.kind == ir::TypeKind::Array ||
         payloadType.kind == ir::TypeKind::Task || payloadType.kind == ir::TypeKind::Iterator ||
         payloadType.kind == ir::TypeKind::Aggregate || payloadType.kind == ir::TypeKind::Enum);
       b.CreateStore(llvm::ConstantInt::get(i8, managed ? 1 : 0), managedSlot);
      }
      payloadPointer = b.CreateBitCast(payloadStorage, bytePointer);
      managedPointer = b.CreateBitCast(managedStorage, bytePointer);
     }
     if (!r.diagnostics.empty()) break;
     auto* enumCreate = runtimeFunction("__swan_enum_new", bytePointer,
      {i64, i64, bytePointer, bytePointer}, i.location);
     if (!enumCreate) break;
     const auto tag = static_cast<std::uint64_t>(std::distance(declaration->members.begin(), variant));
     v = b.CreateCall(enumCreate, {
      llvm::ConstantInt::get(i64, tag),
      llvm::ConstantInt::get(i64, i.operands.size()),
      payloadPointer, managedPointer
     }, "enum");
     break;
    }
    default:fail(r.diagnostics,std::string("Opcode requires aggregate/runtime lowering: ")+ir::opcodeName(i.opcode),i.location);break;
    }
    if(i.result!=ir::InvalidValue&&v){
     auto* expected=i.opcode==ir::Opcode::TaskConstruct ? static_cast<llvm::Type*>(llvm::PointerType::getUnqual(c)) : lowerType(i.type);
     const bool pointerCompatible=expected&&expected->isPointerTy()&&v->getType()->isPointerTy();
     if(expected&&expected!=v->getType()&&!pointerCompatible)fail(r.diagnostics,"Lowered instruction result type does not match its declared IR type",i.location);
     else vals[i.result]=v;
    }
   }
   const auto& t=bb.terminator;
   switch(t.kind){
   case ir::Terminator::Kind::Branch:if(blocks.count(t.first))b.CreateBr(blocks[t.first]);else fail(r.diagnostics,"Missing branch target",t.location);break;
   case ir::Terminator::Kind::ConditionalBranch:if(vals.count(t.condition)&&blocks.count(t.first)&&blocks.count(t.second)&&vals[t.condition]->getType()->isIntegerTy(1))b.CreateCondBr(vals[t.condition],blocks[t.first],blocks[t.second]);else fail(r.diagnostics,"Malformed conditional branch (condition must be bool and targets must exist)",t.location);break;
   case ir::Terminator::Kind::Return: {
    // A nested call can fail on its final instruction. Poll once more before
    // returning so the caller cannot accidentally publish a success value.
    auto* returnGuard = b.CreateCall(
     runtimeGeneratedSafepointFunction, {runtimeContext}, "swan.runtime.return.guard");
    auto* returnAccepted = b.CreateICmpNE(
     returnGuard, llvm::ConstantInt::get(i32RuntimeType, 0));
    auto* returnBlock = llvm::BasicBlock::Create(
     c, bb.name + ".runtime.return", fi);
    b.CreateCondBr(returnAccepted, returnBlock, runtimeFailureBlock);
    b.SetInsertPoint(returnBlock);
    b.CreateCall(runtimeGeneratedLeaveFunction, {runtimeContext});
    if (f.name == "main")
     b.CreateCall(runtimeGeneratedMainLeaveFunction, {runtimeContext});
    if (t.value == ir::InvalidValue) {
     if (f.name == "main" && f.returnType.kind == ir::TypeKind::Void)
      b.CreateRet(llvm::ConstantInt::get(llvm::Type::getInt32Ty(c), 0));
     else if (!fi->getReturnType()->isVoidTy())
      fail(r.diagnostics, "Void return in non-void function", t.location);
     else b.CreateRetVoid();
    } else if (vals.count(t.value)) {
     llvm::Value* returnValue = vals[t.value];
     if (f.name == "main" && f.returnType.kind == ir::TypeKind::Int &&
         returnValue->getType()->isIntegerTy() &&
         fi->getReturnType()->isIntegerTy(32))
      returnValue = b.CreateIntCast(returnValue, fi->getReturnType(), true, "main.exit.code");
     if (fi->getReturnType() != returnValue->getType())
      fail(r.diagnostics, "Return value type does not match function signature", t.location);
     else b.CreateRet(returnValue);
    } else fail(r.diagnostics, "Undefined return value", t.location);
    break;
   }
   case ir::Terminator::Kind::Unreachable:
    b.CreateCall(runtimeGeneratedLeaveFunction, {runtimeContext});
    if (f.name == "main")
     b.CreateCall(runtimeGeneratedMainLeaveFunction, {runtimeContext});
    b.CreateUnreachable();break;
   case ir::Terminator::Kind::None:fail(r.diagnostics,"Unterminated block '"+bb.name+"'");break;
   }
  }
 }
 if(!r.diagnostics.empty()){r.module.reset();return r;}
 std::string message;llvm::raw_string_ostream os(message);if(llvm::verifyModule(m,&os)){os.flush();fail(r.diagnostics,"LLVM verification failed: "+message);r.module.reset();}
 return r;
}
pipeline::StageResult Generator::run(){return pipeline::scaffolded("LLVM IR generation requires an input Swan IR module");}
pipeline::StageResult Generator::run(const ir::Module& source, LLVMModuleResult& output){
 output=IRGenerator{}.generate(source);
 pipeline::StageResult stage;stage.stage="LLVM IR generation";
 if(!output.ok()){stage.state=pipeline::StageState::Failed;for(const auto& d:output.diagnostics)stage.diagnostics.push_back(d.message);return stage;}
 stage.state=pipeline::StageState::Implemented;return stage;
}
pipeline::StageResult Verifier::run(){return pipeline::scaffolded("LLVM verification requires a generated LLVM module");}
pipeline::StageResult Verifier::run(const LLVMModuleResult& result){
 pipeline::StageResult stage;stage.stage="LLVM IR verification";
 if(!result.context||!result.module){stage.state=pipeline::StageState::Failed;stage.diagnostics.push_back("LLVM module or context is missing");return stage;}
 std::string message;llvm::raw_string_ostream stream(message);
 if(llvm::verifyModule(*result.module,&stream)){stream.flush();stage.state=pipeline::StageState::Failed;stage.diagnostics.push_back(message);return stage;}
 stage.state=pipeline::StageState::Implemented;return stage;
}
} // namespace swanc::llvm_backend

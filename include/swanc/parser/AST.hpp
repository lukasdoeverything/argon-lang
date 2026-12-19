#pragma once

#include "swanc/Token.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <string>
#include <vector>

namespace swanc::ast {

class Arena {
public:
    Arena() = default;
    Arena(const Arena&) = delete;
    Arena& operator=(const Arena&) = delete;

    ~Arena() {
        while (blocks_) {
            Block* next = blocks_->next;
            ::operator delete(blocks_);
            blocks_ = next;
        }
    }

    void* allocate(std::size_t bytes, std::size_t alignment) {
        if (void* result = tryAllocate(inlineStorage_, InlineCapacity,
                                       inlineUsed_, bytes, alignment))
            return result;

        const std::size_t capacity = bytes + alignment > InlineCapacity
            ? bytes + alignment : InlineCapacity;
        const std::size_t allocationSize = offsetof(Block, storage) + capacity;
        auto* block = static_cast<Block*>(::operator new(allocationSize));
        block->next = blocks_;
        block->capacity = capacity;
        block->used = 0;
        blocks_ = block;
        return tryAllocate(block->storage, block->capacity, block->used,
                           bytes, alignment);
    }

    bool owns(const void* pointer) const noexcept {
        const auto address = reinterpret_cast<std::uintptr_t>(pointer);
        const auto inlineBegin = reinterpret_cast<std::uintptr_t>(inlineStorage_);
        if (address >= inlineBegin && address < inlineBegin + InlineCapacity)
            return true;
        for (const Block* block = blocks_; block; block = block->next) {
            const auto begin = reinterpret_cast<std::uintptr_t>(block->storage);
            if (address >= begin && address < begin + block->capacity) return true;
        }
        return false;
    }

private:
    static constexpr std::size_t InlineCapacity = 32 * 1024;
    struct Block {
        Block* next;
        std::size_t capacity;
        std::size_t used;
        alignas(std::max_align_t) std::byte storage[1];
    };

    static void* tryAllocate(std::byte* storage, std::size_t capacity,
                             std::size_t& used, std::size_t bytes,
                             std::size_t alignment) noexcept {
        const auto begin = reinterpret_cast<std::uintptr_t>(storage);
        const auto current = begin + used;
        const auto aligned = (current + alignment - 1) & ~(alignment - 1);
        const std::size_t next = static_cast<std::size_t>(aligned - begin) + bytes;
        if (next > capacity) return nullptr;
        used = next;
        return reinterpret_cast<void*>(aligned);
    }

    alignas(std::max_align_t) std::byte inlineStorage_[InlineCapacity]{};
    std::size_t inlineUsed_{0};
    Block* blocks_{nullptr};
};

inline thread_local Arena* activeArena = nullptr;

class ArenaScope {
public:
    explicit ArenaScope(Arena& arena) noexcept
        : previous_(activeArena) { activeArena = &arena; }
    ~ArenaScope() { activeArena = previous_; }
    ArenaScope(const ArenaScope&) = delete;
    ArenaScope& operator=(const ArenaScope&) = delete;
private:
    Arena* previous_;
};

struct Stmt;

struct Expr {
    static void* operator new(std::size_t size) {
        return activeArena
            ? activeArena->allocate(size, alignof(std::max_align_t))
            : ::operator new(size);
    }
    static void operator delete(void* pointer) noexcept {
        if (!pointer) return;
        if (activeArena && activeArena->owns(pointer)) return;
        ::operator delete(pointer);
    }
    static void operator delete(void* pointer, std::size_t) noexcept {
        if (!pointer) return;
        if (activeArena && activeArena->owns(pointer)) return;
        ::operator delete(pointer);
    }

    enum class Kind {
        Identifier,
        Integer,
        Float,
        String,
        Boolean,
        Null,
        Array,
        Tuple,
        Unary,
        Binary,
        Assignment,
        Call,
        Member,
        Index,
        Group,
        Lambda
    };

    Kind kind{Kind::Null};
    SourceLocation location{};
    std::string value;
    bool isOptionalAccess{false};

    std::unique_ptr<Expr> left;
    std::unique_ptr<Expr> right;
    std::vector<std::unique_ptr<Expr>> arguments;
    std::vector<std::unique_ptr<Stmt>> body;
    // Explicit generic arguments on a call, in source order.
    std::vector<std::string> typeArguments;
    std::vector<std::string> parameters;
};

struct Stmt {
    static void* operator new(std::size_t size) {
        return activeArena
            ? activeArena->allocate(size, alignof(std::max_align_t))
            : ::operator new(size);
    }
    static void operator delete(void* pointer) noexcept {
        if (!pointer) return;
        if (activeArena && activeArena->owns(pointer)) return;
        ::operator delete(pointer);
    }
    static void operator delete(void* pointer, std::size_t) noexcept {
        if (!pointer) return;
        if (activeArena && activeArena->owns(pointer)) return;
        ::operator delete(pointer);
    }

    struct GenericParameter {
        std::string name;
        std::vector<std::string> constraints;
    };

    enum class Visibility {
        Default,
        Public,
        Internal,
        Protected,
        Private
    };

    enum class BindingKind {
        Let,
        Var,
        Const
    };

    enum class Kind {
        Variable,
        Expression,
        If,
        Guard,
        While,
        Loop,
        Block,
        For,
        Function,
        Return,
        Import,
        Export,
        Type,
        Struct,
        Enum,
        Field,
        Variant,
        Match,
        MatchArm,
        Namespace,
        Trait,
        Impl,
        Try,
        Catch,
        Requires,
        Ensures
    };

    Kind kind{Kind::Expression};
    SourceLocation location{};
    std::string sourceFile;
    std::string name;
    std::string annotation;
    std::string operatorSymbol;
    std::vector<std::string> modifiers;

    bool isExtern{false};
    bool isAsync{false};
    bool isThread{false};
    bool isOperator{false};

    BindingKind bindingKind{BindingKind::Let};
    Visibility visibility{Visibility::Default};

    std::unique_ptr<Expr> expression;
    std::unique_ptr<Expr> condition;
    std::unique_ptr<Expr> pattern;

    std::vector<std::unique_ptr<Stmt>> body;
    std::vector<std::unique_ptr<Stmt>> alternative;
    std::vector<GenericParameter> genericParameters;
    std::vector<std::string> parameters;
    // Aligned with parameters; null entries mean no default was declared.
    std::vector<std::unique_ptr<Expr>> parameterDefaults;
};

struct Program {
    std::vector<std::unique_ptr<Stmt>> statements;
};

} // namespace swanc::ast

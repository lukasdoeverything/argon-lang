#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace swanc {

enum class TokenKind {
    EndOfFile,
    Error,
    Newline,
    Indent,
    Dedent,

    Identifier,
    Integer,
    Float,
    String,

    KwFn,
    KwFnThread,
    KwImport,
    KwStruct,
    KwEnum,
    KwType,
    KwExport,
    KwLet,
    KwVar,
    KwConst,
    KwExtern,
    KwIf,
    KwElse,
    KwWhile,
    KwFor,
    KwIn,
    KwLoop,
    KwBlock,
    KwGuard,
    KwMatch,
    KwReturn,
    KwBreak,
    KwContinue,
    KwNull,
    KwSelf,
    KwTrue,
    KwFalse,
    KwFrom,
    KwUpto,
    KwRequires,
    KwEnsures,
    KwThen,
    KwReserved,

    Colon,
    Comma,
    Dot,
    LeftParen,
    RightParen,
    LeftBracket,
    RightBracket,
    LeftBrace,
    RightBrace,

    Plus,
    Minus,
    Star,
    Slash,
    Percent,
    Power,
    IntegerDivide,
    PlusPlus,
    MinusMinus,
    Equal,
    EqualEqual,
    Bang,
    BangEqual,
    Less,
    LessEqual,
    Greater,
    GreaterEqual,
    AndAnd,
    OrOr,
    LogicalXor,
    ShiftRightUnsigned,
    ShiftRightUnsignedEqual,
    At,
    Dollar,
    Arrow,
    PlusEqual,
    MinusEqual,
    StarEqual,
    SlashEqual,
    PercentEqual,
    PowerEqual,
    IntegerDivideEqual,
    Ampersand,
    Pipe,
    Caret,
    Tilde,
    AmpersandEqual,
    PipeEqual,
    CaretEqual,
    ShiftLeft,
    ShiftRight,
    ShiftLeftEqual,
    ShiftRightEqual,
    Question,
    QuestionQuestion,
    QuestionDot,
    DoubleColon,
    Semicolon,
    FatArrow,
    Range,
    RangeInclusive,
    Ellipsis,
    Spaceship,
    DotStar,
    ArrowStar,
    CustomOperator,
    RangeExclusive,
    QuestionLeftBracket,
    NullCoalescingEqual
};

struct SourceLocation {
    std::size_t offset = 0;
    std::size_t line = 1;
    std::size_t column = 1;
};

struct Token {
    TokenKind kind = TokenKind::Error;
    std::string lexeme;
    SourceLocation location;
    SourceLocation endLocation;
};

std::string_view tokenKindName(TokenKind kind) noexcept;

} // namespace swanc

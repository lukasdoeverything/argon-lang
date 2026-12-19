#include "swanc/Lexer.hpp"
#include <cstdint>
#include <algorithm>
#include <string_view>
#include <stdexcept>
#include <string>
#include <utility>

namespace swanc {
namespace {
std::uint64_t fingerprintSource(const std::string& source) noexcept {
    // FNV-1a: checkpoints are tied to source contents, not merely source length.
    std::uint64_t hash = 14695981039346656037ULL;
    for (const unsigned char byte : source) {
        hash ^= byte;
        hash *= 1099511628211ULL;
    }
    return hash;
}

struct Utf8Scalar {
    std::uint32_t value = 0;
    std::size_t width = 0;
    bool valid = false;
};

Utf8Scalar decodeUtf8(const std::string& source, std::size_t offset) noexcept {
    if (offset >= source.size()) return {};
    const auto byte = [&source](std::size_t index) {
        return static_cast<unsigned char>(source[index]);
    };
    const unsigned char first = byte(offset);
    if (first <= 0x7F) return {first, 1, true};

    std::size_t width = 0;
    std::uint32_t value = 0;
    if (first >= 0xC2 && first <= 0xDF) {
        width = 2;
        value = first & 0x1F;
    } else if (first >= 0xE0 && first <= 0xEF) {
        width = 3;
        value = first & 0x0F;
    } else if (first >= 0xF0 && first <= 0xF4) {
        width = 4;
        value = first & 0x07;
    } else {
        return {0, 1, false};
    }
    if (offset + width > source.size()) return {0, 1, false};
    for (std::size_t i = 1; i < width; ++i) {
        const unsigned char continuation = byte(offset + i);
        if ((continuation & 0xC0) != 0x80) return {0, 1, false};
        value = (value << 6) | (continuation & 0x3F);
    }
    if ((width == 3 && value < 0x800) ||
        (width == 4 && value < 0x10000) ||
        value > 0x10FFFF ||
        (value >= 0xD800 && value <= 0xDFFF)) return {0, 1, false};
    return {value, width, true};
}

bool isUnicodeIdentifierStart(std::uint32_t value) noexcept {
    return (value >= 0x00C0 && value <= 0x02AF && value != 0x00D7 && value != 0x00F7) ||
           (value >= 0x1E00 && value <= 0x1EFF) ||
           (value >= 0x0370 && value <= 0x03FF) ||
           (value >= 0x0400 && value <= 0x052F) ||
           (value >= 0x0531 && value <= 0x0588) ||
           (value >= 0x05D0 && value <= 0x05EA) ||
           (value >= 0x0620 && value <= 0x064A) ||
           (value >= 0x066E && value <= 0x06D3) ||
           (value >= 0x06FA && value <= 0x06FC) ||
           (value >= 0x0710 && value <= 0x072F) ||
           (value >= 0x0780 && value <= 0x07A5) ||
           (value >= 0x0904 && value <= 0x0939) ||
           (value >= 0x0958 && value <= 0x0961) ||
           (value >= 0x0985 && value <= 0x09B9) ||
           (value >= 0x0A05 && value <= 0x0A39) ||
           (value >= 0x0A85 && value <= 0x0AB9) ||
           (value >= 0x0B05 && value <= 0x0B39) ||
           (value >= 0x0B85 && value <= 0x0BB9) ||
           (value >= 0x0C05 && value <= 0x0C39) ||
           (value >= 0x0C85 && value <= 0x0CB9) ||
           (value >= 0x0D05 && value <= 0x0D3A) ||
           (value >= 0x0E01 && value <= 0x0E30) ||
           (value >= 0x0E81 && value <= 0x0EB0) ||
           (value >= 0x10A0 && value <= 0x10FF) ||
           (value >= 0x1200 && value <= 0x137F) ||
           (value >= 0x13A0 && value <= 0x13F5) ||
           (value >= 0x1401 && value <= 0x167F) ||
           (value >= 0x16A0 && value <= 0x16EA) ||
           (value >= 0x1780 && value <= 0x17B3) ||
           (value >= 0x3041 && value <= 0x30FF) ||
           (value >= 0x3105 && value <= 0x312F) ||
           (value >= 0x3131 && value <= 0x318E) ||
           (value >= 0x3400 && value <= 0x4DBF) ||
           (value >= 0x4E00 && value <= 0x9FFF) ||
           (value >= 0xA000 && value <= 0xA48C) ||
           (value >= 0xAC00 && value <= 0xD7A3) ||
           (value >= 0xF900 && value <= 0xFAFF) ||
           (value >= 0xFF21 && value <= 0xFF3A) ||
           (value >= 0xFF41 && value <= 0xFF5A) ||
           (value >= 0x10400 && value <= 0x1044F) ||
           (value >= 0x20000 && value <= 0x3134F);
}

bool isUnicodeIdentifierContinue(std::uint32_t value) noexcept {
    return isUnicodeIdentifierStart(value) ||
           (value >= 0x0300 && value <= 0x036F) ||
           (value >= 0x0483 && value <= 0x0489) ||
           (value >= 0x0591 && value <= 0x05BD) ||
           (value >= 0x0610 && value <= 0x061A) ||
           (value >= 0x064B && value <= 0x0669) ||
           (value >= 0x06D6 && value <= 0x06ED) ||
           (value >= 0x0900 && value <= 0x0903) ||
           (value >= 0x093A && value <= 0x094F) ||
           (value >= 0x1AB0 && value <= 0x1AFF) ||
           (value >= 0x1DC0 && value <= 0x1DFF) ||
           (value >= 0x20D0 && value <= 0x20FF) ||
           (value >= 0xFE20 && value <= 0xFE2F) ||
           (value >= 0x0660 && value <= 0x0669) ||
           (value >= 0x06F0 && value <= 0x06F9) ||
           (value >= 0x0966 && value <= 0x096F) ||
           (value >= 0xFF10 && value <= 0xFF19);
}

TokenKind keywordKind(std::string_view text) noexcept {
    // FNV-1a hashes the view in place: unlike unordered_map<string>, this
    // performs no temporary string construction or allocation. The equality
    // guard also makes hash collisions harmless for non-keyword identifiers.
    std::uint32_t hash = 2166136261u;
    for (const unsigned char byte : text) {
        hash ^= byte;
        hash *= 16777619u;
    }
    switch (hash) {
    case 973910158u: return text == "?" ? TokenKind::KwFalse : TokenKind::Identifier;
    case 1579491469u: return text == "as" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 2717370895u: return text == "async" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 3691757453u: return text == "await" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 3943480674u: return text == "block" ? TokenKind::KwBlock : TokenKind::Identifier;
    case 3365180733u: return text == "bool" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 3378807160u: return text == "break" ? TokenKind::KwBreak : TokenKind::Identifier;
    case 2602907825u: return text == "case" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 2854572110u: return text == "cast" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 1116268876u: return text == "catch" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 2872970239u: return text == "class" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 1716507092u: return text == "const" ? TokenKind::KwConst : TokenKind::Identifier;
    case 2977070660u: return text == "continue" ? TokenKind::KwContinue : TokenKind::Identifier;
    case 3183434736u: return text == "else" ? TokenKind::KwElse : TokenKind::Identifier;
    case 2171383808u: return text == "enum" ? TokenKind::KwEnum : TokenKind::Identifier;
    case 4211608755u: return text == "export" ? TokenKind::KwExport : TokenKind::Identifier;
    case 2424823223u: return text == "extern" ? TokenKind::KwExtern : TokenKind::Identifier;
    case 184981848u: return text == "false" ? TokenKind::KwFalse : TokenKind::Identifier;
    case 362463927u: return text == "final" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 2797886853u: return text == "float" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 1663232469u: return text == "fn" ? TokenKind::KwFn : TokenKind::Identifier;
    case 2291886408u: return text == "fn-thread" ? TokenKind::KwFnThread : TokenKind::Identifier;
    case 2901640080u: return text == "for" ? TokenKind::KwFor : TokenKind::Identifier;
    case 2513272949u: return text == "from" ? TokenKind::KwFrom : TokenKind::Identifier;
    case 735142254u: return text == "guard" ? TokenKind::KwGuard : TokenKind::Identifier;
    case 959999494u: return text == "if" ? TokenKind::KwIf : TokenKind::Identifier;
    case 2718217911u: return text == "impl" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 288002260u: return text == "import" ? TokenKind::KwImport : TokenKind::Identifier;
    case 1094220446u: return text == "in" ? TokenKind::KwIn : TokenKind::Identifier;
    case 380752755u: return text == "init" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 3268104244u: return text == "inline" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 2515107422u: return text == "int" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 2591649024u: return text == "internal" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 1312329493u: return text == "is" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 1349190650u: return text == "let" ? TokenKind::KwLet : TokenKind::Identifier;
    case 3723446379u: return text == "loop" ? TokenKind::KwLoop : TokenKind::Identifier;
    case 2116038550u: return text == "match" ? TokenKind::KwMatch : TokenKind::Identifier;
    case 3402529440u: return text == "namespace" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 2913447899u: return text == "none" ? TokenKind::KwFalse : TokenKind::Identifier;
    case 699505802u: return text == "not" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 1996966820u: return text == "null" ? TokenKind::KwNull : TokenKind::Identifier;
    case 4225036029u: return text == "operator" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 2071622424u: return text == "pass" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 2313681479u: return text == "post" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 1249556454u: return text == "pre" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 1657474316u: return text == "private" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 508850813u: return text == "protected" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 3432027008u: return text == "public" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 2832448840u: return text == "rethrow" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 2246981567u: return text == "return" ? TokenKind::KwReturn : TokenKind::Identifier;
    case 553455173u: return text == "root" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 1683726967u: return text == "self" ? TokenKind::KwSelf : TokenKind::Identifier;
    case 3532702267u: return text == "static" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 2462236192u: return text == "struct" ? TokenKind::KwStruct : TokenKind::Identifier;
    case 2480955249u: return text == "switch" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 3844270454u: return text == "then" ? TokenKind::KwThen : TokenKind::Identifier;
    case 2609687125u: return text == "requires" ? TokenKind::KwRequires : TokenKind::Identifier;
    case 1933226828u: return text == "ensures" ? TokenKind::KwEnsures : TokenKind::Identifier;
    case 3331365182u: return text == "thread_fn" ? TokenKind::KwFnThread : TokenKind::Identifier;
    case 2054714927u: return text == "throw" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 1851088043u: return text == "trait" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 1303515621u: return text == "true" ? TokenKind::KwTrue : TokenKind::Identifier;
    case 2887626766u: return text == "try" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 1361572173u: return text == "type" ? TokenKind::KwType : TokenKind::Identifier;
    case 3688814324u: return text == "union" ? TokenKind::KwReserved : TokenKind::Identifier;
    case 797823401u: return text == "upto" ? TokenKind::KwUpto : TokenKind::Identifier;
    case 2317739966u: return text == "var" ? TokenKind::KwVar : TokenKind::Identifier;
    case 231090382u: return text == "while" ? TokenKind::KwWhile : TokenKind::Identifier;
    default: return TokenKind::Identifier;
    }
}
}

Lexer::Lexer(std::string source,std::string filename)
    :source_(std::move(source)),filename_(std::move(filename)){reset();}
Lexer::Lexer(const std::string& source, std::string filename, BorrowedSourceTag)
    :filename_(std::move(filename)),borrowedSource_(&source){reset();}
void Lexer::reset(){
    offset_=0;line_=1;column_=1;atLineStart_=true;finished_=false;
    lastTokenKind_=TokenKind::EndOfFile;indentation_.assign(1,0);
    pending_.clear();lookahead_.reset();errors_.clear();delimiters_.clear();
}
bool Lexer::atEnd()const noexcept{return offset_>=sourceBuffer().size();}
char Lexer::peek()const noexcept{return atEnd()?'\0':sourceBuffer()[offset_];}
char Lexer::peekNext()const noexcept{return offset_+1>=sourceBuffer().size()?'\0':sourceBuffer()[offset_+1];}
SourceLocation Lexer::location()const noexcept{return{offset_,line_,column_};}
char Lexer::advance(){if(atEnd())return'\0';++column_;return sourceBuffer()[offset_++];}
bool Lexer::match(char c){if(atEnd()||peek()!=c)return false;advance();return true;}
bool Lexer::isAsciiAlpha(char c)noexcept{return(c>='a'&&c<='z')||(c>='A'&&c<='Z');}
bool Lexer::isAsciiDigit(char c)noexcept{return c>='0'&&c<='9';}
bool Lexer::isIdentifierStart(char c)noexcept{return isAsciiAlpha(c)||c=='_';}
bool Lexer::isIdentifierPart(char c)noexcept{return isIdentifierStart(c)||isAsciiDigit(c);}
bool Lexer::startsSwiftRawString() const noexcept {
    if (peek() != '#') return false;
    std::size_t cursor = offset_;
    while (cursor < sourceBuffer().size() && sourceBuffer()[cursor] == '#') ++cursor;
    return cursor < sourceBuffer().size() && sourceBuffer()[cursor] == '"';
}
bool Lexer::startsComment() const noexcept {
    if (peek() == '#') return !startsSwiftRawString();
    return peek() == '/' && (peekNext() == '/' || peekNext() == '*');
}
void Lexer::enqueue(TokenKind k,std::string s,SourceLocation p){pending_.push_back({k,std::move(s),p,location()});lastTokenKind_=k;}
void Lexer::error(const std::string&m,SourceLocation p){errors_.push_back({m,p,filename_,location()});}
void Lexer::enqueueError(const std::string&m,SourceLocation p,std::string s){error(m,p);enqueue(TokenKind::Error,std::move(s),p);}

void Lexer::scanIndentation(){
    const auto start=location();std::size_t width=0;bool spaces=false,tabs=false;
    while(!atEnd()&&(peek()==' '||peek()=='\t')){
        if(peek()==' '){spaces=true;++width;}else{tabs=true;width+=4-(width%4);}advance();
    }
    if(atEnd()||peek()=='\n'||peek()=='\r'||startsComment())return;
    if (std::any_of(delimiters_.begin(), delimiters_.end(), [](const LexDelimiter& d) {
            return d.opening == TokenKind::LeftParen || d.opening == TokenKind::LeftBracket;
        })) return;
    if(spaces&&tabs)error("do not mix tabs and spaces in indentation",start);
    if(width>indentation_.back()){indentation_.push_back(width);enqueue(TokenKind::Indent,"",start);}
    else if(width<indentation_.back()){
        while(indentation_.size()>1&&width<indentation_.back()){
            indentation_.pop_back();enqueue(TokenKind::Dedent,"",start);
        }
        if(width!=indentation_.back())error("indentation does not match an earlier indentation level",start);
    }
}
void Lexer::consumeNewline(){
    const auto start=location();
    if(peek()=='\r'){advance();if(peek()=='\n')advance();}else advance();
    if (std::none_of(delimiters_.begin(), delimiters_.end(), [](const LexDelimiter& d) { return d.opening == TokenKind::LeftParen || d.opening == TokenKind::LeftBracket; })) enqueue(TokenKind::Newline,"",start);
    ++line_;column_=1;atLineStart_=true;
}
void Lexer::skipComment(){
    if (peek() == '/' && peekNext() == '*') {
        skipBlockComment();
        return;
    }
    while (!atEnd() && peek() != '\n' && peek() != '\r') advance();
}

void Lexer::skipBlockComment() {
    const auto start = location();
    advance();
    advance();
    std::size_t depth = 1;

    while (!atEnd() && depth > 0) {
        if (peek() == '/' && peekNext() == '*') {
            advance();
            advance();
            ++depth;
            continue;
        }
        if (peek() == '*' && peekNext() == '/') {
            advance();
            advance();
            --depth;
            continue;
        }
        if (peek() == '\r' || peek() == '\n') {
            const auto newlineLocation = location();
            if (peek() == '\r') {
                advance();
                if (peek() == '\n') advance();
            } else {
                advance();
            }
            if (std::none_of(delimiters_.begin(), delimiters_.end(), [](const LexDelimiter& d) { return d.opening == TokenKind::LeftParen || d.opening == TokenKind::LeftBracket; })) enqueue(TokenKind::Newline, "", newlineLocation);
            ++line_;
            column_ = 1;
            atLineStart_ = true;
            continue;
        }
        advance();
    }

    if (depth == 0) atLineStart_ = false;
    if (depth != 0) {
        const std::string comment = sourceBuffer().substr(start.offset, offset_ - start.offset);
        // Newline tokens inside the comment have already been queued. Keep
        // token offsets monotonic by placing the error token at EOF while
        // retaining the diagnostic's range from the comment opener.
        error("unterminated block comment", start);
        enqueue(TokenKind::Error, comment, location());
    }
}
void Lexer::scanIdentifier() {
    const auto start = location();
    const std::string& source = sourceBuffer();
    const std::size_t begin = offset_;

    // Identifiers are overwhelmingly ASCII. Scan that path with direct
    // offset/column updates instead of repeatedly calling advance(), which
    // performs an end check and resolves the owned/borrowed source on every
    // byte. Keep the validated UTF-8 path for non-ASCII identifiers.
    while (offset_ < source.size()) {
        const unsigned char first = static_cast<unsigned char>(source[offset_]);
        if (first < 0x80) {
            if (!isIdentifierPart(static_cast<char>(first))) break;
            ++offset_;
            ++column_;
            continue;
        }

        const auto scalar = decodeUtf8(source, offset_);
        if (!scalar.valid || !isUnicodeIdentifierContinue(scalar.value)) break;
        offset_ += scalar.width;
        column_ += scalar.width;
    }

    constexpr std::size_t threadKeywordLength = 9;
    if (source.compare(begin, threadKeywordLength, "fn-thread") == 0) {
        const std::size_t boundary = begin + threadKeywordLength;
        const auto next = decodeUtf8(source, boundary);
        const bool continuesIdentifier = next.valid &&
            (next.value < 0x80
                ? isIdentifierPart(static_cast<char>(next.value))
                : isUnicodeIdentifierContinue(next.value));
        if (!continuesIdentifier) {
            while (offset_ < boundary) {
                ++offset_;
                ++column_;
            }
        }
    }

    const std::string_view textView(source.data() + begin, offset_ - begin);
    const TokenKind kind = keywordKind(textView);

    // Materialize the token lexeme once, after classification.
    enqueue(kind, source.substr(begin, offset_ - begin), start);
}

void Lexer::scanNumber(){
    const auto start = location();
    const auto begin = offset_;
    bool valid = true;
    bool floating = false;

    const auto digitValue = [](char ch) -> int {
        if (ch >= '0' && ch <= '9') return ch - '0';
        if (ch >= 'a' && ch <= 'f') return 10 + ch - 'a';
        if (ch >= 'A' && ch <= 'F') return 10 + ch - 'A';
        return -1;
    };

    const auto consumeDigits = [&](unsigned base, bool requireDigits = true) {
        bool sawDigit = false;
        bool previousSeparator = false;
        while (!atEnd()) {
            const char ch = peek();
            if (ch == '_') {
                if (!sawDigit || previousSeparator) valid = false;
                previousSeparator = true;
                advance();
                continue;
            }
            const int value = digitValue(ch);
            if (value < 0 || static_cast<unsigned>(value) >= base) break;
            sawDigit = true;
            previousSeparator = false;
            advance();
        }
        if (!sawDigit && requireDigits) valid = false;
        if (previousSeparator) valid = false;
        return sawDigit;
    };

    if (peek() == '0' && (peekNext() == 'x' || peekNext() == 'X' ||
                          peekNext() == 'b' || peekNext() == 'B' ||
                          peekNext() == 'o' || peekNext() == 'O')) {
        advance();
        const char prefix = advance();
        const unsigned base = (prefix == 'x' || prefix == 'X') ? 16U :
                              (prefix == 'b' || prefix == 'B') ? 2U : 8U;
        const bool hasWholeDigits = consumeDigits(base, base != 16U);

        if (base == 16U) {
            bool hasFractionDigits = false;
            if (peek() == '.' && peekNext() != '.') {
                floating = true;
                advance();
                if (!atEnd() && digitValue(peek()) >= 0 &&
                    static_cast<unsigned>(digitValue(peek())) < 16U) {
                    hasFractionDigits = consumeDigits(16);
                }
            }
            if (peek() == 'p' || peek() == 'P') {
                floating = true;
                advance();
                if (peek() == '+' || peek() == '-') advance();
                consumeDigits(10);
            } else if (floating) {
                valid = false;
            }
            if (!hasWholeDigits && !hasFractionDigits) valid = false;
        }

        if (!atEnd() && (isAsciiAlpha(peek()) || isAsciiDigit(peek()) || peek() == '_')) {
            valid = false;
            while (!atEnd() && (isAsciiAlpha(peek()) || isAsciiDigit(peek()) || peek() == '_')) advance();
        }
    } else {
        if (peek() == '.') {
            floating = true;
            advance();
            consumeDigits(10);
        } else {
            consumeDigits(10);
            if (peek() == '.' && peekNext() != '.') {
                floating = true;
                advance();
                if (isAsciiDigit(peek()) || peek() == '_') consumeDigits(10);
            }
        }

        if (peek() == 'e' || peek() == 'E') {
            floating = true;
            advance();
            if (peek() == '+' || peek() == '-') advance();
            consumeDigits(10);
        }

        if (isIdentifierStart(peek())) {
            valid = false;
            while (!atEnd() && isIdentifierPart(peek())) advance();
        }
    }

    std::string spelling = sourceBuffer().substr(begin, offset_ - begin);
    if (!valid) {
        enqueueError("malformed numeric literal '" + spelling + "'", start, std::move(spelling));
        return;
    }
    enqueue(floating ? TokenKind::Float : TokenKind::Integer, std::move(spelling), start);
}
void Lexer::scanString(){
    const auto start = location();
    const auto begin = offset_;
    const char quote = advance();
    const bool multiline = quote == '"' && peek() == '"' && peekNext() == '"';
    if (multiline) {
        advance();
        advance();
    }

    std::string value;
    bool closed = false;
    const auto appendUnicodeScalar = [&value](std::uint32_t scalar) {
        if (scalar <= 0x7F) {
            value.push_back(static_cast<char>(scalar));
        } else if (scalar <= 0x7FF) {
            value.push_back(static_cast<char>(0xC0 | (scalar >> 6)));
            value.push_back(static_cast<char>(0x80 | (scalar & 0x3F)));
        } else if (scalar <= 0xFFFF) {
            value.push_back(static_cast<char>(0xE0 | (scalar >> 12)));
            value.push_back(static_cast<char>(0x80 | ((scalar >> 6) & 0x3F)));
            value.push_back(static_cast<char>(0x80 | (scalar & 0x3F)));
        } else {
            value.push_back(static_cast<char>(0xF0 | (scalar >> 18)));
            value.push_back(static_cast<char>(0x80 | ((scalar >> 12) & 0x3F)));
            value.push_back(static_cast<char>(0x80 | ((scalar >> 6) & 0x3F)));
            value.push_back(static_cast<char>(0x80 | (scalar & 0x3F)));
        }
    };
    while (!atEnd()) {
        if (multiline && peek() == '"' && peekNext() == '"' &&
            offset_ + 2 < sourceBuffer().size() && sourceBuffer()[offset_ + 2] == '"') {
            advance();
            advance();
            advance();
            closed = true;
            break;
        }
        if (!multiline && peek() == quote) {
            advance();
            closed = true;
            break;
        }
        if (!multiline && (peek() == '\n' || peek() == '\r')) break;

        if (peek() == '\r' || peek() == '\n') {
            const char newline = advance();
            if (newline == '\r' && peek() == '\n') advance();
            value.push_back('\n');
            ++line_;
            column_ = 1;
            atLineStart_ = true;
            continue;
        }

        const auto characterLocation = location();
        const char ch = advance();
        if (ch != '\\') {
            value.push_back(ch);
            atLineStart_ = false;
            continue;
        }
        if (atEnd() || peek() == '\n' || peek() == '\r') break;

        const char escaped = advance();
        switch (escaped) {
            case 'n': value.push_back('\n'); break;
            case 'r': value.push_back('\r'); break;
            case 't': value.push_back('\t'); break;
            case '0': value.push_back('\0'); break;
            case '\\': value.push_back('\\'); break;
            case '"': value.push_back('"'); break;
            case '\'': value.push_back('\''); break;
            case 'u':
            case 'U': {
                const bool braced = escaped == 'u' && peek() == '{';
                if (braced) advance();
                const std::size_t requiredDigits = escaped == 'U' ? 8 : 4;
                std::size_t digits = 0;
                std::uint32_t scalar = 0;
                bool validEscape = true;
                while (!atEnd()) {
                    const char digit = peek();
                    int valueDigit = -1;
                    if (digit >= '0' && digit <= '9') valueDigit = digit - '0';
                    else if (digit >= 'a' && digit <= 'f') valueDigit = 10 + digit - 'a';
                    else if (digit >= 'A' && digit <= 'F') valueDigit = 10 + digit - 'A';
                    if (valueDigit < 0 || (!braced && digits == requiredDigits)) break;
                    if (digits >= 8) validEscape = false;
                    else scalar = (scalar << 4) | static_cast<std::uint32_t>(valueDigit);
                    ++digits;
                    advance();
                }
                if (braced) {
                    if (peek() == '}') advance();
                    else validEscape = false;
                    if (digits == 0 || digits > 6) validEscape = false;
                } else if (digits != requiredDigits) {
                    validEscape = false;
                }
                if (scalar > 0x10FFFF || (scalar >= 0xD800 && scalar <= 0xDFFF)) {
                    validEscape = false;
                }
                if (validEscape) appendUnicodeScalar(scalar);
                else error("invalid Unicode escape sequence", characterLocation);
                break;
            }
            default:
                error("unknown string escape sequence", characterLocation);
                value.push_back(escaped);
                break;
        }
    }

    if (!closed) {
        enqueueError("unterminated string literal", start,
                     sourceBuffer().substr(begin, offset_ - begin));
        return;
    }
    atLineStart_ = false;
    enqueue(TokenKind::String, std::move(value), start);
}

void Lexer::scanRawString() {
    const auto start = location();
    std::string value;
    bool closed = false;

    if (peek() == 'R' && peekNext() == '"') {
        advance();
        advance();

        std::string delimiter;
        while (!atEnd() && peek() != '(') {
            const char ch = peek();
            if (delimiter.size() == 16 || ch == ' ' || ch == '\t' ||
                ch == '\r' || ch == '\n' || ch == '\\' || ch == ')') {
                enqueueError("invalid C++ raw string delimiter", start,
                             sourceBuffer().substr(start.offset, offset_ - start.offset));
                return;
            }
            delimiter.push_back(advance());
        }

        if (atEnd()) {
            enqueueError("unterminated C++ raw string delimiter", start,
                         sourceBuffer().substr(start.offset, offset_ - start.offset));
            return;
        }

        advance();
        const std::string terminator = ")" + delimiter + "\"";
        while (!atEnd()) {
            if (sourceBuffer().compare(offset_, terminator.size(), terminator) == 0) {
                for (std::size_t i = 0; i < terminator.size(); ++i) advance();
                closed = true;
                break;
            }
            if (peek() == '\r' || peek() == '\n') {
                const char newline = advance();
                if (newline == '\r' && peek() == '\n') advance();
                value.push_back('\n');
                ++line_;
                column_ = 1;
                atLineStart_ = true;
                continue;
            }
            value.push_back(advance());
            atLineStart_ = false;
        }
    } else {
        std::size_t hashCount = 0;
        if (peek() == 'r') {
            advance();
            while (!atEnd() && peek() == '#') {
                advance();
                ++hashCount;
            }
        } else {
            while (!atEnd() && peek() == '#') {
                advance();
                ++hashCount;
            }
        }

        if (atEnd() || peek() != '"') {
            enqueueError("malformed raw string delimiter", start,
                         sourceBuffer().substr(start.offset, offset_ - start.offset));
            return;
        }

        advance();
        const bool multiline = peek() == '"' && peekNext() == '"';
        if (multiline) {
            advance();
            advance();
        }

        const std::string quotes = multiline ? "\"\"\"" : "\"";
        const std::string terminator = quotes + std::string(hashCount, '#');
        while (!atEnd()) {
            if (sourceBuffer().compare(offset_, terminator.size(), terminator) == 0) {
                for (std::size_t i = 0; i < terminator.size(); ++i) advance();
                closed = true;
                break;
            }
            if (peek() == '\r' || peek() == '\n') {
                const char newline = advance();
                if (newline == '\r' && peek() == '\n') advance();
                value.push_back('\n');
                ++line_;
                column_ = 1;
                atLineStart_ = true;
                continue;
            }
            value.push_back(advance());
            atLineStart_ = false;
        }
    }

    if (!closed) {
        enqueueError("unterminated raw string literal", start,
                     sourceBuffer().substr(start.offset, offset_ - start.offset));
        return;
    }

    atLineStart_ = false;
    enqueue(TokenKind::String, std::move(value), start);
}
void Lexer::scanOperator(char first, SourceLocation start) {
    struct OperatorEntry { std::string_view spelling; TokenKind kind; };
    static constexpr OperatorEntry operators_3e[] = {
        {">>>=", TokenKind::ShiftRightUnsignedEqual},
        {">>=", TokenKind::ShiftRightEqual},
        {">>>", TokenKind::ShiftRightUnsigned},
        {">>", TokenKind::ShiftRight},
        {">=", TokenKind::GreaterEqual},
        {">", TokenKind::Greater},
    };
    static constexpr OperatorEntry operators_2a[] = {
        {"**=", TokenKind::PowerEqual},
        {"**", TokenKind::Power},
        {"*=", TokenKind::StarEqual},
        {"*", TokenKind::Star},
    };
    static constexpr OperatorEntry operators_2f[] = {
        {"//=", TokenKind::IntegerDivideEqual},
        {"//", TokenKind::IntegerDivide},
        {"/=", TokenKind::SlashEqual},
        {"/", TokenKind::Slash},
    };
    static constexpr OperatorEntry operators_3c[] = {
        {"<<=", TokenKind::ShiftLeftEqual},
        {"<=>", TokenKind::Spaceship},
        {"<<", TokenKind::ShiftLeft},
        {"<=", TokenKind::LessEqual},
        {"<", TokenKind::Less},
    };
    static constexpr OperatorEntry operators_3f[] = {
        {"??=", TokenKind::NullCoalescingEqual},
        {"??", TokenKind::QuestionQuestion},
        {"?.", TokenKind::QuestionDot},
        {"?[", TokenKind::QuestionLeftBracket},
        {"?", TokenKind::Question},
    };
    static constexpr OperatorEntry operators_2d[] = {
        {"->*", TokenKind::ArrowStar},
        {"--", TokenKind::MinusMinus},
        {"->", TokenKind::Arrow},
        {"-=", TokenKind::MinusEqual},
        {"-", TokenKind::Minus},
    };
    static constexpr OperatorEntry operators_2b[] = {
        {"++", TokenKind::PlusPlus},
        {"+=", TokenKind::PlusEqual},
        {"+", TokenKind::Plus},
    };
    static constexpr OperatorEntry operators_26[] = {
        {"&&", TokenKind::AndAnd},
        {"&=", TokenKind::AmpersandEqual},
        {"&", TokenKind::Ampersand},
    };
    static constexpr OperatorEntry operators_7c[] = {
        {"||", TokenKind::OrOr},
        {"|=", TokenKind::PipeEqual},
        {"|", TokenKind::Pipe},
    };
    static constexpr OperatorEntry operators_5e[] = {
        {"^^", TokenKind::LogicalXor},
        {"^=", TokenKind::CaretEqual},
        {"^", TokenKind::Caret},
    };
    static constexpr OperatorEntry operators_25[] = {
        {"%=", TokenKind::PercentEqual},
        {"%", TokenKind::Percent},
    };
    static constexpr OperatorEntry operators_3d[] = {
        {"=>", TokenKind::FatArrow},
        {"==", TokenKind::EqualEqual},
        {"=", TokenKind::Equal},
    };
    static constexpr OperatorEntry operators_21[] = {
        {"!=", TokenKind::BangEqual},
        {"!", TokenKind::Bang},
    };
    static constexpr OperatorEntry operators_7e[] = {
        {"~", TokenKind::Tilde},
    };
    const OperatorEntry* candidates = nullptr;
    std::size_t candidateCount = 0;
    switch (first) {
    case '>': candidates = operators_3e; candidateCount = 6; break;
    case '*': candidates = operators_2a; candidateCount = 4; break;
    case '/': candidates = operators_2f; candidateCount = 4; break;
    case '<': candidates = operators_3c; candidateCount = 5; break;
    case '?': candidates = operators_3f; candidateCount = 5; break;
    case '-': candidates = operators_2d; candidateCount = 5; break;
    case '+': candidates = operators_2b; candidateCount = 3; break;
    case '&': candidates = operators_26; candidateCount = 3; break;
    case '|': candidates = operators_7c; candidateCount = 3; break;
    case '^': candidates = operators_5e; candidateCount = 3; break;
    case '%': candidates = operators_25; candidateCount = 2; break;
    case '=': candidates = operators_3d; candidateCount = 3; break;
    case '!': candidates = operators_21; candidateCount = 2; break;
    case '~': candidates = operators_7e; candidateCount = 1; break;
    default: break;
    }


    for (std::size_t index = 0; index < candidateCount; ++index) {
        const auto& candidate = candidates[index];
        if (candidate.spelling.front() != first ||
            sourceBuffer().compare(start.offset, candidate.spelling.size(), candidate.spelling) != 0) {
            continue;
        }
        while (offset_ < start.offset + candidate.spelling.size()) advance();
        if (candidate.kind == TokenKind::QuestionLeftBracket) {
            delimiters_.push_back({TokenKind::LeftBracket, start});
        }
        enqueue(candidate.kind, std::string(candidate.spelling), start);
        return;
    }

    enqueueError(std::string("unsupported operator '") + first + "'", start,
                 std::string(1, first));
}

void Lexer::scanPunctuation(){
    const auto start = location();
    const char ch = advance();
    if (ch == '+' || ch == '-' || ch == '*' || ch == '/' || ch == '%' ||
        ch == '=' || ch == '!' || ch == '<' || ch == '>' || ch == '&' ||
        ch == '|' || ch == '^' || ch == '~' || ch == '?') {
        scanOperator(ch, start);
        return;
    }
    switch (ch) {
        case '@': enqueue(TokenKind::At, "@", start); break;
        case 0x24: enqueue(TokenKind::Dollar, std::string(1, static_cast<char>(0x24)), start); break;
        case ':': enqueueError("':' is not part of Swan syntax", start, ":");
            break;
        case ',':
            enqueue(TokenKind::Comma, ",", start);
            break;
        case ';':
            enqueue(TokenKind::Semicolon, ";", start);
            break;
        case '.':
            if (match('*')) enqueue(TokenKind::DotStar, ".*", start);
            else if (match('.')) {
                if (match('.')) enqueue(TokenKind::Ellipsis, "...", start);
                else if (match('=')) enqueue(TokenKind::RangeInclusive, "..=", start);
                else if (match('<')) enqueue(TokenKind::RangeExclusive, "..<", start);
                else enqueue(TokenKind::Range, "..", start);
            } else {
                enqueue(TokenKind::Dot, ".", start);
            }
            break;
        case '(':
            delimiters_.push_back({TokenKind::LeftParen, start});
            enqueue(TokenKind::LeftParen, "(", start);
            break;
        case ')':
            if (delimiters_.empty() || delimiters_.back().opening != TokenKind::LeftParen)
                enqueueError("unmatched closing parenthesis ')'", start, ")");
            else {
                delimiters_.pop_back();
                enqueue(TokenKind::RightParen, ")", start);
            }
            break;
        case '[':
            delimiters_.push_back({TokenKind::LeftBracket, start});
            enqueue(TokenKind::LeftBracket, "[", start);
            break;
        case ']':
            if (delimiters_.empty() || delimiters_.back().opening != TokenKind::LeftBracket)
                enqueueError("unmatched closing bracket ']'", start, "]");
            else {
                delimiters_.pop_back();
                enqueue(TokenKind::RightBracket, "]", start);
            }
            break;
        case '{':
        case '}':
            enqueueError("brace-delimited blocks are not part of Swan syntax", start,
                         std::string(1, ch));
            break;
        default:
            enqueueError(std::string("unexpected character '") + ch + "'", start,
                         std::string(1, ch));
            break;
    }
}
void Lexer::finish(){
    if(finished_)return;
    for (auto it = delimiters_.rbegin(); it != delimiters_.rend(); ++it) {
        const char* name = it->opening == TokenKind::LeftParen ? "parenthesis" :
                           it->opening == TokenKind::LeftBracket ? "bracket" : "brace";
        error(std::string("unclosed opening ") + name, it->location);
    }
    delimiters_.clear();
    if (lastTokenKind_ != TokenKind::Newline &&
        lastTokenKind_ != TokenKind::Indent &&
        lastTokenKind_ != TokenKind::Dedent &&
        lastTokenKind_ != TokenKind::EndOfFile) {
        enqueue(TokenKind::Newline, "", location());
    }
    while (indentation_.size() > 1) {
        indentation_.pop_back();
        enqueue(TokenKind::Dedent, "", location());
    }
    enqueue(TokenKind::EndOfFile, "", location());
    finished_ = true;
}
void Lexer::scanUntilToken() {
    while (pending_.empty() && !finished_) {
        if (atEnd()) {
            finish();
            break;
        }

        if (atLineStart_) {
            const auto before = offset_;
            scanIndentation();
            atLineStart_ = false;
            if (!pending_.empty()) break;
            if (atEnd()) continue;
            if (peek() == '\n' || peek() == '\r') {
                consumeNewline();
                continue;
            }
            if (startsComment()) {
                skipComment();
                continue;
            }
            (void)before;
        }

        const char c = peek();
        if (c == ' ' || c == '\t') {
            advance();
        } else if (c == '\n' || c == '\r') {
            consumeNewline();
        } else if (startsComment()) {
            skipComment();
        } else if ((c == 'r' && (peekNext() == '"' || peekNext() == '#')) ||
                   (c == 'R' && peekNext() == '"') ||
                   (c == '#' && startsSwiftRawString())) {
            scanRawString();
        } else if (isIdentifierStart(c)) {
            scanIdentifier();
        } else if (static_cast<unsigned char>(c) >= 0x80) {
            const auto scalar = decodeUtf8(sourceBuffer(), offset_);
            if (!scalar.valid) {
                enqueueError("invalid UTF-8 sequence", location(), std::string(1, c));
                advance();
            } else if (isUnicodeIdentifierStart(scalar.value)) {
                scanIdentifier();
            } else {
                const auto start = location();
                std::string spelling;
                for (std::size_t i = 0; i < scalar.width; ++i) spelling.push_back(advance());
                enqueueError("Unicode character is not valid at the start of an identifier", start, std::move(spelling));
            }
        } else if (isAsciiDigit(c) || (c == '.' && isAsciiDigit(peekNext()))) {
            scanNumber();
        } else if (c == '"' || c == '\'') {
            scanString();
        } else {
            scanPunctuation();
        }
    }
}
Token Lexer::nextToken(){
    if(lookahead_){Token t=std::move(*lookahead_);lookahead_.reset();return t;}
    scanUntilToken();
    if(pending_.empty())return{TokenKind::EndOfFile,"",location(),location()};
    Token t=std::move(pending_.front());pending_.pop_front();return t;
}
const Token& Lexer::peekNextToken(){if(!lookahead_)lookahead_=nextToken();return*lookahead_;}
LexerState Lexer::saveState()const{
    // Batch lexing never uses checkpoints. Defer the O(source-size) fingerprint
    // until a caller explicitly requests one, avoiding a redundant full-source
    // pass on every ordinary compilation.
    if (!sourceFingerprintReady_) {
        sourceFingerprint_ = fingerprintSource(sourceBuffer());
        sourceFingerprintReady_ = true;
    }
    return{offset_,line_,column_,atLineStart_,finished_,lastTokenKind_,indentation_,delimiters_,pending_,lookahead_,errors_,sourceFingerprint_};
}
void Lexer::restoreState(const LexerState&s){
    if (!sourceFingerprintReady_) {
        sourceFingerprint_ = fingerprintSource(sourceBuffer());
        sourceFingerprintReady_ = true;
    }
    if (s.sourceFingerprint != sourceFingerprint_ ||
        s.offset > sourceBuffer().size() ||
        s.line == 0 ||
        s.column == 0 ||
        s.indentation.empty() ||
        s.indentation.front() != 0) {
        throw std::invalid_argument("invalid lexer checkpoint for this source");
    }

    for (const auto& delimiter : s.delimiters) {
        if (delimiter.location.offset > sourceBuffer().size() || delimiter.location.line == 0 || delimiter.location.column == 0 ||
            (delimiter.opening != TokenKind::LeftParen && delimiter.opening != TokenKind::LeftBracket && delimiter.opening != TokenKind::LeftBrace)) {
            throw std::invalid_argument("invalid delimiter stack in lexer checkpoint");
        }
    }

    for (std::size_t i = 1; i < s.indentation.size(); ++i) {
        if (s.indentation[i] <= s.indentation[i - 1]) {
            throw std::invalid_argument("invalid indentation stack in lexer checkpoint");
        }
    }

    const auto validTokenLocation = [this](const Token& token) {
        return token.location.offset <= sourceBuffer().size() &&
               token.location.line > 0 &&
               token.location.column > 0 &&
               token.endLocation.offset <= sourceBuffer().size() &&
               token.endLocation.line > 0 &&
               token.endLocation.column > 0 &&
               token.endLocation.offset >= token.location.offset;
    };

    for (const auto& token : s.pending) {
        if (!validTokenLocation(token)) {
            throw std::invalid_argument("invalid pending token in lexer checkpoint");
        }
    }

    for (const auto& diagnostic : s.errors) {
        if (diagnostic.location.offset > sourceBuffer().size() ||
            diagnostic.endLocation.offset > sourceBuffer().size() ||
            diagnostic.location.line == 0 || diagnostic.location.column == 0 ||
            diagnostic.endLocation.line == 0 || diagnostic.endLocation.column == 0 ||
            diagnostic.endLocation.offset < diagnostic.location.offset) {
            throw std::invalid_argument("invalid diagnostic in lexer checkpoint");
        }
    }

    if (s.lookahead && !validTokenLocation(*s.lookahead)) {
        throw std::invalid_argument("invalid lookahead token in lexer checkpoint");
    }
    offset_=s.offset;line_=s.line;column_=s.column;atLineStart_=s.atLineStart;
    finished_=s.finished;lastTokenKind_=s.lastTokenKind;indentation_=s.indentation;delimiters_=s.delimiters;
    pending_=s.pending;lookahead_=s.lookahead;errors_=s.errors;
}
LexResult Lexer::tokenize(){
    reset();LexResult result;
    for(;;){Token t=nextToken();const bool done=t.kind==TokenKind::EndOfFile;result.tokens.push_back(std::move(t));if(done)break;}
    result.errors=errors_;return result;
}

std::string_view tokenKindName(TokenKind kind) noexcept {
    switch (kind) {
#define SWAN_TOKEN(name) case TokenKind::name: return #name
        SWAN_TOKEN(EndOfFile);
        SWAN_TOKEN(Error);
        SWAN_TOKEN(Newline);
        SWAN_TOKEN(Indent);
        SWAN_TOKEN(Dedent);
        SWAN_TOKEN(Identifier);
        SWAN_TOKEN(Integer);
        SWAN_TOKEN(Float);
        SWAN_TOKEN(String);
        SWAN_TOKEN(KwFn);
        SWAN_TOKEN(KwFnThread);
        SWAN_TOKEN(KwImport);
        SWAN_TOKEN(KwStruct);
        SWAN_TOKEN(KwEnum);
        SWAN_TOKEN(KwType);
        SWAN_TOKEN(KwExport);
        SWAN_TOKEN(KwLet);
        SWAN_TOKEN(KwVar);
        SWAN_TOKEN(KwConst);
        SWAN_TOKEN(KwExtern);
        SWAN_TOKEN(KwIf);
        SWAN_TOKEN(KwElse);
        SWAN_TOKEN(KwWhile);
        SWAN_TOKEN(KwFor);
        SWAN_TOKEN(KwIn);
        SWAN_TOKEN(KwLoop);
        SWAN_TOKEN(KwBlock);
        SWAN_TOKEN(KwGuard);
        SWAN_TOKEN(KwMatch);
        SWAN_TOKEN(KwReturn);
        SWAN_TOKEN(KwBreak);
        SWAN_TOKEN(KwContinue);
        SWAN_TOKEN(KwNull);
        SWAN_TOKEN(KwSelf);
        SWAN_TOKEN(KwTrue);
        SWAN_TOKEN(KwFalse);
        SWAN_TOKEN(KwFrom);
        SWAN_TOKEN(KwUpto);
        SWAN_TOKEN(KwRequires);
        SWAN_TOKEN(KwEnsures);
        SWAN_TOKEN(KwThen);
        SWAN_TOKEN(KwReserved);
        SWAN_TOKEN(Power);
        SWAN_TOKEN(IntegerDivide);
        SWAN_TOKEN(PlusPlus);
        SWAN_TOKEN(MinusMinus);
        SWAN_TOKEN(PowerEqual);
        SWAN_TOKEN(IntegerDivideEqual);
        SWAN_TOKEN(LogicalXor);
        SWAN_TOKEN(ShiftRightUnsigned);
        SWAN_TOKEN(ShiftRightUnsignedEqual);
        SWAN_TOKEN(At);
        SWAN_TOKEN(Dollar);
        SWAN_TOKEN(Colon);
        SWAN_TOKEN(Comma);
        SWAN_TOKEN(Dot);
        SWAN_TOKEN(LeftParen);
        SWAN_TOKEN(RightParen);
        SWAN_TOKEN(LeftBracket);
        SWAN_TOKEN(RightBracket);
        SWAN_TOKEN(LeftBrace);
        SWAN_TOKEN(RightBrace);
        SWAN_TOKEN(Plus);
        SWAN_TOKEN(Minus);
        SWAN_TOKEN(Star);
        SWAN_TOKEN(Slash);
        SWAN_TOKEN(Percent);
        SWAN_TOKEN(Equal);
        SWAN_TOKEN(EqualEqual);
        SWAN_TOKEN(Bang);
        SWAN_TOKEN(BangEqual);
        SWAN_TOKEN(Less);
        SWAN_TOKEN(LessEqual);
        SWAN_TOKEN(Greater);
        SWAN_TOKEN(GreaterEqual);
        SWAN_TOKEN(AndAnd);
        SWAN_TOKEN(OrOr);
        SWAN_TOKEN(Arrow);
        SWAN_TOKEN(PlusEqual);
        SWAN_TOKEN(MinusEqual);
        SWAN_TOKEN(StarEqual);
        SWAN_TOKEN(SlashEqual);
        SWAN_TOKEN(PercentEqual);
        SWAN_TOKEN(Ampersand);
        SWAN_TOKEN(Pipe);
        SWAN_TOKEN(Caret);
        SWAN_TOKEN(Tilde);
        SWAN_TOKEN(AmpersandEqual);
        SWAN_TOKEN(PipeEqual);
        SWAN_TOKEN(CaretEqual);
        SWAN_TOKEN(ShiftLeft);
        SWAN_TOKEN(ShiftRight);
        SWAN_TOKEN(ShiftLeftEqual);
        SWAN_TOKEN(ShiftRightEqual);
        SWAN_TOKEN(Question);
        SWAN_TOKEN(QuestionQuestion);
        SWAN_TOKEN(QuestionDot);
        SWAN_TOKEN(DoubleColon);
        SWAN_TOKEN(Semicolon);
        SWAN_TOKEN(FatArrow);
        SWAN_TOKEN(Range);
        SWAN_TOKEN(RangeInclusive);
        SWAN_TOKEN(Ellipsis);
        SWAN_TOKEN(Spaceship);
        SWAN_TOKEN(DotStar);
        SWAN_TOKEN(ArrowStar);
        SWAN_TOKEN(CustomOperator);
        SWAN_TOKEN(RangeExclusive);
        SWAN_TOKEN(QuestionLeftBracket);
        SWAN_TOKEN(NullCoalescingEqual);
#undef SWAN_TOKEN
    }
    return "Unknown";
}

} // namespace swanc

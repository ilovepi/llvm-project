//===-- llvm/Markdown/Markdown.h - Markdown AST & Parser --------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
///
/// \file
/// High-performance, spec-compliant Markdown parser and AST library for LLVM.
///
/// Architecture:
/// - Single-threaded, zero-copy Markdown parsing in portable Standard C++17.
/// - Flat stream AST representation with contiguous token entries.
/// - Single-pass combined line scanner for high throughput on diverse corpora.
/// - Standard LLVM SmallVector typed side-tables for headings, lists, code, and
/// links.
///
//===----------------------------------------------------------------------===//

#ifndef LLVM_MARKDOWN_MARKDOWN_H
#define LLVM_MARKDOWN_MARKDOWN_H

#include "llvm/ADT/BitmaskEnum.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Compiler.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/raw_ostream.h"

#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>

#if defined(__has_cpp_attribute)
#if __has_cpp_attribute(clang::musttail)
#define LLVM_MD_MUSTTAIL [[clang::musttail]]
#elif __has_cpp_attribute(gnu::musttail)
#define LLVM_MD_MUSTTAIL [[gnu::musttail]]
#endif
#endif
#if !defined(LLVM_MD_MUSTTAIL) && defined(__has_attribute)
#if __has_attribute(musttail)
#define LLVM_MD_MUSTTAIL __attribute__((musttail))
#endif
#endif
#if defined(_MSC_VER) || defined(__powerpc__) || !defined(LLVM_MD_MUSTTAIL) || \
    defined(__i386__) || defined(__sparc__)
#undef LLVM_MD_MUSTTAIL
#define LLVM_MD_MUSTTAIL
#endif

#if defined(__has_cpp_attribute)
#if __has_cpp_attribute(clang::code_align)
#define LLVM_MD_CODE_ALIGN(N) [[clang::code_align(N)]]
#endif
#endif
#ifndef LLVM_MD_CODE_ALIGN
#define LLVM_MD_CODE_ALIGN(N)
#endif

namespace llvm {
namespace markdown {

LLVM_ENABLE_BITMASK_ENUMS_IN_NAMESPACE();

/// Flags describing list item properties.
enum ListItemFlags : uint8_t {
  LIF_None = 0,
  LIF_Ordered = 1 << 0,
  LIF_Loose = 1 << 1,
  LIF_Task = 1 << 2,
  LIF_TaskChecked = 1 << 3,
  LLVM_MARK_AS_BITMASK_ENUM(LIF_TaskChecked)
};

namespace scanner {

/// Locates character \p C in [\p P, \p End).
LLVM_ATTRIBUTE_ALWAYS_INLINE const char *findChar(const char *P,
                                                  const char *End, char C) {
  if (P >= End)
    return End;
  const char *M = static_cast<const char *>(std::memchr(P, C, End - P));
  return M ? M : End;
}

/// Locates character \p C in \p S.
LLVM_ATTRIBUTE_ALWAYS_INLINE const char *findChar(StringRef S, char C) {
  // TODO: We should be able to to do all of this with StringRef::find()
  // auto Idx = S.find(C);
  // return Idx == StringRef::npos ? S.end() : S.begin() + Idx;
  const char *P = static_cast<const char *>(std::memchr(S.data(), C, S.size()));
  return P ? P : S.end();
}

static constexpr uint8_t BlockAlign = 32;

/// A 256-bit (32-byte) word block for fast SIMD operations.
struct alignas(BlockAlign) Block256 {
  static constexpr size_t Size = 32;
  static constexpr size_t WordCount = Size / sizeof(uint64_t);
  static constexpr uint8_t MatchByte = 0x80;

  alignas(BlockAlign) std::array<uint64_t, WordCount> Words;

  LLVM_ATTRIBUTE_ALWAYS_INLINE Block256() : Words{} {}

  template <typename Predicate>
  LLVM_ATTRIBUTE_ALWAYS_INLINE static Block256
  createMask(const char *__restrict P, Predicate Pred) {
    Block256 B;
    uint8_t *Mask = reinterpret_cast<uint8_t *>(B.Words.data());
    for (size_t Idx = 0; Idx < Size; ++Idx)
      Mask[Idx] = Pred(P[Idx]) ? MatchByte : 0;
    return B;
  }

  LLVM_ATTRIBUTE_ALWAYS_INLINE uint32_t toBitmask() const {
    const uint8_t *Mask = reinterpret_cast<const uint8_t *>(Words.data());
    uint32_t Bits = 0;
    for (size_t Idx = 0; Idx < Size; ++Idx)
      Bits |= static_cast<uint32_t>(Mask[Idx] != 0) << Idx;
    return Bits;
  }

  LLVM_ATTRIBUTE_ALWAYS_INLINE bool any() const {
    return ((Words[0] | Words[1]) | (Words[2] | Words[3])) != 0;
  }

  LLVM_ATTRIBUTE_ALWAYS_INLINE explicit operator bool() const { return any(); }

  LLVM_ATTRIBUTE_ALWAYS_INLINE size_t findFirstByte() const {
    for (size_t I = 0; I < WordCount; ++I) {
      if (Words[I])
        return (I << 3) + (llvm::countr_zero(Words[I]) >> 3);
    }
    return 0;
  }
};

/// Locates newline ('\n') in [\p P, \p End).
LLVM_ATTRIBUTE_ALWAYS_INLINE const char *findNewline(const char *P,
                                                     const char *End) {
  return findChar(P, End, '\n');
}

/// Locates newline ('\n') in \p S.
LLVM_ATTRIBUTE_ALWAYS_INLINE const char *findNewline(StringRef S) {
  return findChar(S, '\n');
}

/// Character property flags for fast O(1) table lookups.
enum CharProp : uint8_t {
  PropNone = 0,
  PropWhitespace = 1 << 0,
  PropPunctuation = 1 << 1,
  PropInlineDelim = 1 << 2,
  PropCanStartBlock = 1 << 3,
  PropNewline = 1 << 4,
  PropInterruptsPara = 1 << 5,
  LLVM_MARK_AS_BITMASK_ENUM(PropInterruptsPara)
};

namespace detail {

/// 256-byte lookup table classifying all ASCII character properties.
alignas(64) inline constexpr std::array<CharProp, 256> CharPropTable = []() {
  std::array<CharProp, 256> T{};
  // Whitespace
  T[' '] = T[' '] | (PropWhitespace | PropCanStartBlock);
  T['\t'] = T['\t'] | (PropWhitespace | PropCanStartBlock);
  T['\n'] = T['\n'] | (PropWhitespace | PropNewline | PropInterruptsPara);
  T['\r'] = T['\r'] | (PropWhitespace | PropNewline | PropInterruptsPara);
  T['\v'] = T['\v'] | (PropWhitespace | PropCanStartBlock);
  T['\f'] = T['\f'] | (PropWhitespace | PropCanStartBlock);

  // Punctuation: '!' to '/', ':' to '@', '[' to '`', '{' to '~'
  for (unsigned C = 0; C < 256; ++C) {
    if ((C >= '!' && C <= '/') || (C >= ':' && C <= '@') ||
        (C >= '[' && C <= '`') || (C >= '{' && C <= '~')) {
      T[C] = T[C] | PropPunctuation;
    }
  }

  // Inline Delimiters (*, _, `, [, <, \, ~)
  T['*'] = T['*'] | PropInlineDelim;
  T['_'] = T['_'] | PropInlineDelim;
  T['`'] = T['`'] | PropInlineDelim;
  T['['] = T['['] | PropInlineDelim;
  T['<'] = T['<'] | PropInlineDelim;
  T['\\'] = T['\\'] | PropInlineDelim;
  T['~'] = T['~'] | PropInlineDelim;

  // Block Starters (#, >, `, ~, -, *, _, +, =, 0-9)
  T['#'] = T['#'] | (PropCanStartBlock | PropInterruptsPara);
  T['>'] = T['>'] | (PropCanStartBlock | PropInterruptsPara);
  T['`'] = T['`'] | (PropCanStartBlock | PropInterruptsPara);
  T['~'] = T['~'] | (PropCanStartBlock | PropInterruptsPara);
  T['-'] = T['-'] | (PropCanStartBlock | PropInterruptsPara);
  T['*'] = T['*'] | (PropCanStartBlock | PropInterruptsPara);
  T['_'] = T['_'] | (PropCanStartBlock | PropInterruptsPara);
  T['+'] = T['+'] | (PropCanStartBlock | PropInterruptsPara);
  T['='] = T['='] | (PropCanStartBlock | PropInterruptsPara);
  for (unsigned C = '0'; C <= '9'; ++C) {
    T[C] = T[C] | (PropCanStartBlock | PropInterruptsPara);
  }

  return T;
}();

/// Dedicated 256-byte inline delimiter lookup table with 1-byte entries.
alignas(64) inline constexpr std::array<bool, 256> DelimByteTable = []() {
  std::array<bool, 256> T{};
  T['*'] = true;
  T['_'] = true;
  T['`'] = true;
  T['['] = true;
  T['<'] = true;
  T['\\'] = true;
  T['~'] = true;
  return T;
}();

} // namespace detail

/// Returns character property flags for \p C.
LLVM_ATTRIBUTE_ALWAYS_INLINE constexpr CharProp getCharProp(char C) {
  return detail::CharPropTable[static_cast<uint8_t>(C)];
}

/// Checks if character \p C is an ASCII whitespace character.
LLVM_ATTRIBUTE_ALWAYS_INLINE constexpr bool isWhitespace(char C) {
  return any(getCharProp(C) & PropWhitespace);
}

/// Checks if character \p C is an ASCII punctuation character.
LLVM_ATTRIBUTE_ALWAYS_INLINE constexpr bool isPunctuation(char C) {
  return any(getCharProp(C) & PropPunctuation);
}

// FIXME: constexpr and always inlined conditions fail to optimize correctly,
// and prevent vectorization in hot scanning code. We can use an API like macro
// to achieve a similar result, despite being very unsatisfactory.
#define IS_SPECIAL(C)                                                          \
  (((C) == '`') | ((C) == '*') | ((C) == '_') | ((C) == '[') | ((C) == '<') |  \
   ((C) == '\\') | ((C) == '~'))

#define IS_SPECIAL_OR_NL(C) (IS_SPECIAL(C) | ((C) == '\n'))

#define IS_WHITESPACE(C)                                                       \
  ((C) == ' ' || (C) == '\t' || (C) == '\r' || (C) == '\n')

/// Checks if character \p C is an inline delimiter (*, _, `, [, <, \, ~).
LLVM_ATTRIBUTE_ALWAYS_INLINE constexpr bool isInlineDelim(char C) {
  return detail::DelimByteTable[static_cast<uint8_t>(C)];
}

/// Checks if character \p C can start a block structure.
LLVM_ATTRIBUTE_ALWAYS_INLINE constexpr bool canStartBlock(char C) {
  return any(getCharProp(C) & PropCanStartBlock);
}

/// Checks if character \p C is a newline character ('\n' or '\r').
LLVM_ATTRIBUTE_ALWAYS_INLINE constexpr bool isNewline(char C) {
  return any(getCharProp(C) & PropNewline);
}

/// Checks if character \p C can interrupt a running paragraph.
LLVM_ATTRIBUTE_ALWAYS_INLINE constexpr bool canInterruptParagraph(char C) {
  return any(getCharProp(C) & PropInterruptsPara);
}

/// Trims leading ASCII whitespace from \p S.
LLVM_ATTRIBUTE_ALWAYS_INLINE StringRef ltrimWhitespace(StringRef S) {
  const char *P = S.begin();
  const char *End = S.end();
  while (P < End && (IS_WHITESPACE(*P)))
    ++P;
  return StringRef(P, End - P);
}

/// Trims trailing space and tab characters from pointer range [\p P, \p End).
LLVM_ATTRIBUTE_ALWAYS_INLINE static const char *
rtrimTrailingSpaces(const char *P, const char *End) {
  while (End > P && (*(End - 1) == ' ' || *(End - 1) == '\t'))
    --End;
  return End;
}

/// Trims trailing space and tab characters from \p S.
LLVM_ATTRIBUTE_ALWAYS_INLINE StringRef rtrimTrailingSpaces(StringRef S) {
  const char *End = rtrimTrailingSpaces(S.begin(), S.end());
  return StringRef(S.begin(), End - S.begin());
}

/// Trims trailing ASCII whitespace from \p S.
LLVM_ATTRIBUTE_ALWAYS_INLINE StringRef rtrimWhitespace(StringRef S) {
  const char *P = S.begin();
  const char *End = S.end();
  while (End > P && (IS_WHITESPACE(*(End - 1))))
    --End;
  return StringRef(P, End - P);
}

/// Trims leading and trailing ASCII whitespace from \p S.
LLVM_ATTRIBUTE_ALWAYS_INLINE StringRef trimWhitespace(StringRef S) {
  return rtrimWhitespace(ltrimWhitespace(S));
}

/// Locates character \p C in [\p P, \p End) using 32-byte SIMD chunks.
LLVM_ATTRIBUTE_ALWAYS_INLINE static const char *
findCharBulk(const char *P, const char *End, char C) {
  while (P + Block256::Size <= End) {
    uint32_t Mask =
        Block256::createMask(P, [C](char Ch) { return Ch == C; }).toBitmask();
    if (LLVM_UNLIKELY(Mask))
      return P + llvm::countr_zero(Mask);
    P += Block256::Size;
  }
  while (P < End && *P != C)
    ++P;
  return P;
}

/// Scans delimiters in 32-byte SIMD chunks for buffers >= Block256::Size.
const char *scanDelimBulk(const char *P, const char *End);

/// Scans delimiters in [\p P, \p End) where [\p BufStart, \p End) is at least
/// Block256::Size bytes, using an overlapping 32-byte read for the tail.
LLVM_ATTRIBUTE_ALWAYS_INLINE static const char *
scanDelimInBuffer(const char *BufStart, const char *P, const char *End) {
  if (LLVM_UNLIKELY(P + Block256::Size <= End))
    return scanDelimBulk(P, End);
  if (LLVM_LIKELY(static_cast<size_t>(End - BufStart) >= Block256::Size)) {
    const char *Tail = End - Block256::Size;
    uint32_t Skip = static_cast<uint32_t>(P - Tail);
    uint32_t Mask =
        Block256::createMask(Tail, [](char C) { return IS_SPECIAL(C); })
            .toBitmask() >>
        Skip;
    if (Mask)
      return P + llvm::countr_zero(Mask);
    return End;
  }
  while (P < End && !isInlineDelim(*P))
    ++P;
  return P;
}

/// Scans delimiters directly returning pointer using fast SIMD skipping.
LLVM_ATTRIBUTE_ALWAYS_INLINE static const char *scanDelim(const char *P,
                                                          const char *End) {
  if (LLVM_UNLIKELY(P + Block256::Size <= End))
    return scanDelimBulk(P, End);
  while (P < End && !isInlineDelim(*P))
    ++P;
  return P;
}

/// Scans delimiters directly returning pointer using fast SIMD skipping.
LLVM_ATTRIBUTE_ALWAYS_INLINE static const char *scanDelim(StringRef S) {
  return scanDelim(S.begin(), S.end());
}

/// Scans plaintext using 32-byte autovectorizable chunks.
LLVM_ATTRIBUTE_ALWAYS_INLINE size_t scanPlaintext(StringRef Text,
                                                  size_t From = 0) {
  if (From >= Text.size())
    return 0;
  const char *Start = Text.begin() + From;
  return scanDelim(Start, Text.end()) - Start;
}

/// Result of combined single-pass line and delimiter scanning.
struct CombinedLineResult {
  const char *LineEnd;
  const char *NextLine;
  size_t FirstDelim; // Offset from LineStart or StringRef::npos
};

LLVM_ATTRIBUTE_ALWAYS_INLINE
CombinedLineResult advanceLine(const char *Ptr, const char *LineStart,
                               uint32_t Rem, size_t FirstDelim) {
  const char *LineEnd = Ptr + Rem;
  const char *NextLine = LineEnd + 1;
  if (LineEnd > LineStart && *(LineEnd - 1) == '\r')
    --LineEnd;
  return CombinedLineResult{LineEnd, NextLine, FirstDelim};
}

/// Combined single-pass scanner that detects newline and first delimiter in
/// 32-byte autovectorizable chunks.
LLVM_ATTRIBUTE_ALWAYS_INLINE static CombinedLineResult
scanLineCombined(const char *LineStart, const char *BufEnd) {
  const char *P = LineStart;
  size_t FirstDelim = StringRef::npos;

  LLVM_MD_CODE_ALIGN(32)
  while (P + Block256::Size <= BufEnd) {
    uint32_t Mask =
        Block256::createMask(P, [](char C) { return IS_SPECIAL_OR_NL(C); })
            .toBitmask();
    if (LLVM_UNLIKELY(Mask)) {
      do {
        uint32_t MatchIdx = llvm::countr_zero(Mask);
        if (P[MatchIdx] == '\n')
          return advanceLine(P, LineStart, MatchIdx, FirstDelim);

        if (FirstDelim == StringRef::npos)
          FirstDelim = (P - LineStart) + MatchIdx;

        Mask &= (Mask - 1);
      } while (Mask);
    }
    P += Block256::Size;
  }

  for (; P < BufEnd; ++P) {
    char C = *P;
    if (C == '\n') {
      const char *LineEnd = P;
      const char *NextLine = LineEnd + 1;
      if (LineEnd > LineStart && *(LineEnd - 1) == '\r')
        --LineEnd;
      if (FirstDelim != StringRef::npos &&
          FirstDelim >= static_cast<size_t>(LineEnd - LineStart))
        FirstDelim = StringRef::npos;
      return CombinedLineResult{LineEnd, NextLine, FirstDelim};
    }
    if (LLVM_UNLIKELY(FirstDelim == StringRef::npos && (IS_SPECIAL(C)))) {
      FirstDelim = P - LineStart;
    }
  }

  return CombinedLineResult{BufEnd, BufEnd, FirstDelim};
}

/// Combined single-pass scanner overload accepting StringRef.
LLVM_ATTRIBUTE_ALWAYS_INLINE static CombinedLineResult
scanLineCombined(StringRef Buffer) {
  return scanLineCombined(Buffer.begin(), Buffer.end());
}

/// Information extracted from a parsed ATX heading line.
struct HeadingInfo {
  uint32_t Level;
  StringRef Content;
};

/// Advances pointer while predicate \p Pred returns true, returning the
/// pointer to the first non-matching character (or \p End).
template <typename Predicate>
LLVM_ATTRIBUTE_ALWAYS_INLINE static const char *
findFirstNot(const char *P, const char *End, Predicate Pred) {
  while (P < End && Pred(*P))
    ++P;
  return P;
}

/// Advances pointer while character equals \p C, returning the pointer to the
/// first non-matching character (or \p End).
LLVM_ATTRIBUTE_ALWAYS_INLINE static const char *
findFirstNot(const char *P, const char *End, char C) {
  while (P < End && *P == C)
    ++P;
  return P;
}

/// Finds the first non-whitespace character (space or tab) in [\p P, \p End).
LLVM_ATTRIBUTE_ALWAYS_INLINE static const char *
findFirstNonWhitespace(const char *P, const char *End) {
  return findFirstNot(P, End, [](char C) { return C == ' ' || C == '\t'; });
}

/// Strips optional trailing closing hashes (e.g. "### Heading ###").
LLVM_ATTRIBUTE_ALWAYS_INLINE static StringRef
stripTrailingHashes(StringRef Text) {
  if (Text.empty() || !Text.ends_with('#'))
    return Text;
  const char *Trailing = Text.end();
  while (Trailing > Text.begin() && *(Trailing - 1) == '#')
    --Trailing;
  if (Trailing == Text.begin() || *(Trailing - 1) == ' ' ||
      *(Trailing - 1) == '\t')
    return trimWhitespace(StringRef(Text.begin(), Trailing - Text.begin()));
  return Text;
}

/// Parses an ATX heading line (1-6 '#').
LLVM_ATTRIBUTE_ALWAYS_INLINE static std::optional<HeadingInfo>
parseHeading(StringRef Line) {
  const char *P = Line.data();
  const char *End = P + Line.size();
  if (P >= End || *P != '#')
    return std::nullopt;

  const char *HashEnd = findFirstNot(P + 1, End, '#');
  size_t HashCount = HashEnd - P;
  if (HashCount > 6)
    return std::nullopt;

  if (HashEnd < End && *HashEnd != ' ' && *HashEnd != '\t')
    return std::nullopt;

  StringRef Rest = trimWhitespace(StringRef(HashEnd, End - HashEnd));
  Rest = stripTrailingHashes(Rest);
  return HeadingInfo{static_cast<uint32_t>(HashCount), Rest};
}

/// Information extracted from a parsed code fence line.
struct CodeFenceInfo {
  char FenceChar;
  uint32_t FenceLength;
  StringRef Language;
};

/// Parses an opening or closing code fence line.
LLVM_ATTRIBUTE_ALWAYS_INLINE static std::optional<CodeFenceInfo>
parseCodeFence(StringRef Line) {
  const char *P = Line.data();
  const char *End = P + Line.size();
  if (End - P < 3 || (*P != '`' && *P != '~'))
    return std::nullopt;

  char FenceChar = *P;
  const char *FenceEnd = findFirstNot(P + 1, End, FenceChar);
  size_t FenceCount = FenceEnd - P;
  if (FenceCount < 3)
    return std::nullopt;

  StringRef Rest = trimWhitespace(StringRef(FenceEnd, End - FenceEnd));
  return CodeFenceInfo{FenceChar, static_cast<uint32_t>(FenceCount), Rest};
}

/// Information extracted from a parsed blockquote line.
struct BlockQuoteInfo {
  uint32_t Depth;
  StringRef Content;
};

/// Parses a blockquote line.
LLVM_ATTRIBUTE_ALWAYS_INLINE static std::optional<BlockQuoteInfo>
parseBlockQuote(StringRef Line) {
  const char *P = Line.data();
  const char *End = P + Line.size();
  if (P >= End || *P != '>')
    return std::nullopt;

  uint32_t Depth = 0;
  while (P < End) {
    P = findFirstNonWhitespace(P, End);
    if (P < End && *P == '>') {
      ++Depth;
      ++P;
    } else {
      break;
    }
  }

  if (Depth == 0)
    return std::nullopt;

  if (P < End && (*P == ' ' || *P == '\t'))
    ++P;

  return BlockQuoteInfo{Depth, StringRef(P, End - P)};
}

/// Information extracted from a parsed list item line.
struct ListItemInfo {
  uint32_t Indent;
  ListItemFlags Flags;
  StringRef Content;
};

/// Parses an ordered or unordered list item line.
LLVM_ATTRIBUTE_ALWAYS_INLINE static std::optional<ListItemInfo>
parseListItem(StringRef Line, uint32_t Indent = 0) {
  const char *P = Line.data();
  const char *End = P + Line.size();
  if (P >= End)
    return std::nullopt;

  char C = *P;
  ListItemFlags Flags = LIF_None;
  const char *ContentStart = nullptr;

  if (C == '-' || C == '*' || C == '+') {
    if (LLVM_LIKELY(P + 1 < End && (*(P + 1) == ' ' || *(P + 1) == '\t'))) {
      ContentStart = findFirstNonWhitespace(P + 2, End);
    } else {
      return std::nullopt;
    }
  } else if (C >= '0' && C <= '9') {
    const char *DigitsEnd =
        findFirstNot(P + 1, End, [](char Ch) { return Ch >= '0' && Ch <= '9'; });
    if (DigitsEnd + 1 < End && (*DigitsEnd == '.' || *DigitsEnd == ')') &&
        (*(DigitsEnd + 1) == ' ' || *(DigitsEnd + 1) == '\t')) {
      Flags |= LIF_Ordered;
      ContentStart = findFirstNonWhitespace(DigitsEnd + 2, End);
    } else {
      return std::nullopt;
    }
  } else {
    return std::nullopt;
  }

  StringRef Content(ContentStart, End - ContentStart);
  if (LLVM_UNLIKELY(Content.size() >= 4 && Content[0] == '[' &&
                    Content[2] == ']' &&
                    (Content[3] == ' ' || Content[3] == '\t'))) {
    char Mark = Content[1];
    if (Mark == ' ' || Mark == '\t')
      Flags |= LIF_Task;
    else if (Mark == 'x' || Mark == 'X')
      Flags |= (LIF_Task | LIF_TaskChecked);

    if (any(Flags & LIF_Task))
      Content = trimWhitespace(Content.drop_front(4));
  }

  return ListItemInfo{Indent, Flags, Content};
}

/// Parses a thematic break line (---, ***, ___).
LLVM_ATTRIBUTE_ALWAYS_INLINE static bool parseThematicBreak(StringRef Line) {
  const char *P = Line.data();
  const char *End = P + Line.size();
  if (End - P < 3)
    return false;

  char Delim = *P;
  if (Delim != '-' && Delim != '*' && Delim != '_')
    return false;

  char SecondChar = *(P + 1);
  if (SecondChar != Delim && SecondChar != ' ' && SecondChar != '\t')
    return false;

  size_t Count = (SecondChar == Delim) ? 2 : 1;
  P += 2;
  for (; P < End; ++P) {
    char C = *P;
    if (C == Delim) {
      ++Count;
    } else if (C != ' ' && C != '\t') {
      return false;
    }
  }

  return Count >= 3;
}

/// Parses a Setext heading underline (=== for H1, --- for H2).
LLVM_ATTRIBUTE_ALWAYS_INLINE static std::optional<uint32_t>
parseSetextUnderline(StringRef Line) {
  const char *P = Line.data();
  const char *End = P + Line.size();
  P = findFirstNonWhitespace(P, End);
  if (P >= End || (*P != '=' && *P != '-'))
    return std::nullopt;

  char C = *P;
  P = findFirstNot(P, End, C);
  P = findFirstNonWhitespace(P, End);
  if (P != End)
    return std::nullopt;

  return (C == '=') ? 1u : 2u;
}

} // namespace scanner

enum class EntryKind : uint8_t {
  Document,
  Heading,
  Paragraph,
  BlockQuote,
  CodeBlock,
  List,
  ListItem,
  ThematicBreak,
  Text,
  Emphasis,
  Strong,
  Strikethrough,
  Code,
  Link,
};

using Kind = EntryKind;

struct Span {
  uint32_t Offset;
  uint32_t Length;

  constexpr bool empty() const { return Length == 0; }
  constexpr size_t size() const { return Length; }
};

struct Heading {
  Span Text{};
  uint8_t Level = 1;

  constexpr Heading() = default;
  constexpr Heading(Span S, uint8_t L) : Text(S), Level(L) {}
};

struct CodeBlock {
  Span Code{};
  StringRef Language;

  CodeBlock() = default;
  CodeBlock(Span C, StringRef L = StringRef()) : Code(C), Language(L) {}
};

struct ListItem {
  Span Text{};
  ListItemFlags Flags = LIF_None;

  constexpr ListItem() = default;
  constexpr ListItem(Span T, ListItemFlags F = LIF_None) : Text(T), Flags(F) {}

  bool isOrdered() const { return any(Flags & LIF_Ordered); }
  bool isLoose() const { return any(Flags & LIF_Loose); }
  bool isTask() const { return any(Flags & LIF_Task); }
  bool isChecked() const { return any(Flags & LIF_TaskChecked); }
};

struct Link {
  Span Text{};
  Span Url{};

  constexpr Link() = default;
  constexpr Link(Span T, Span U) : Text(T), Url(U) {}
};

/// 12-byte stream entry.
struct Entry {
  EntryKind Kind;
  union {
    // For Paragraph, BlockQuote, Text, Emphasis, Strong, Code, etc.
    Span TextSpan;
    // For Heading, CodeBlock, ListItem, Link
    uint32_t Index;
    // For ThematicBreak
    uint32_t Offset;
  };

  constexpr Entry() : Kind(EntryKind::Text), TextSpan{0, 0} {}
  constexpr Entry(EntryKind K, Span S) : Kind(K), TextSpan(S) {}
  constexpr Entry(EntryKind K, uint32_t Off, uint32_t Len)
      : Kind(K), TextSpan{Off, Len} {}
  constexpr Entry(EntryKind K, uint32_t Idx) : Kind(K), Index(Idx) {}

  EntryKind getKind() const { return Kind; }
  Span getSpan() const { return TextSpan; }
  uint32_t getIndex() const { return Index; }
  uint32_t getOffset() const { return Offset; }

  template <EntryKind... Kinds> LLVM_ATTRIBUTE_ALWAYS_INLINE bool isa() const {
    return ((Kind == Kinds) || ...);
  }
};

template <EntryKind... Kinds>
LLVM_ATTRIBUTE_ALWAYS_INLINE bool isa(const Entry &E) {
  return ((E.Kind == Kinds) || ...);
}

template <EntryKind... Kinds>
LLVM_ATTRIBUTE_ALWAYS_INLINE bool isa(const Entry *E) {
  return E && ((E->Kind == Kinds) || ...);
}

class Document {
public:
  SmallVector<Entry, 0> Entries;
  SmallVector<Heading, 0> Headings;
  SmallVector<CodeBlock, 0> CodeBlocks;
  SmallVector<ListItem, 0> ListItems;
  SmallVector<Link, 0> Links;

  StringRef Source;

public:
  Document() = default;
  explicit Document(StringRef Src) : Source(Src) {}

  size_t size() const { return Entries.size(); }
  bool empty() const { return Entries.empty(); }
  StringRef getSource() const { return Source; }
  ArrayRef<Entry> entries() const { return Entries; }

  const Entry &operator[](size_t Idx) const { return Entries[Idx]; }
  Entry &operator[](size_t Idx) { return Entries[Idx]; }

  const Heading &getHeading(const Entry &E) const {
    assert(isa<Kind::Heading>(E));
    return Headings[E.Index];
  }
  const CodeBlock &getCodeBlock(const Entry &E) const {
    assert(isa<Kind::CodeBlock>(E));
    return CodeBlocks[E.Index];
  }
  const ListItem &getListItem(const Entry &E) const {
    assert(isa<Kind::ListItem>(E));
    return ListItems[E.Index];
  }
  const Link &getLink(const Entry &E) const {
    assert(isa<Kind::Link>(E));
    return Links[E.Index];
  }

  StringRef getText(Span S) const { return Source.substr(S.Offset, S.Length); }

  StringRef getText(const Entry &E) const {
    switch (E.Kind) {
    case Kind::Heading:
      return getText(getHeading(E).Text);
    case Kind::CodeBlock:
      return getText(getCodeBlock(E).Code);
    case Kind::ListItem:
      return getText(getListItem(E).Text);
    case Kind::Link:
      return getText(getLink(E).Text);
    case Kind::ThematicBreak:
    case Kind::List:
    case Kind::Document:
      return StringRef();
    default:
      return getText(E.TextSpan);
    }
  }

  const Entry *begin() const { return Entries.begin(); }
  const Entry *end() const { return Entries.end(); }
  void print(raw_ostream &OS) const;
  void dump() const;
};

namespace detail {

// FIXME: This helper only exists to try and work around the failure to inline
// emplace_back(). Since clang is a bottom up inliner, this somehow works
// surprisingly well, and is about a 10% performance win on a 1GB MD file.
template <typename T, typename... Args>
LLVM_ATTRIBUTE_ALWAYS_INLINE static void emplaceBack(SmallVectorImpl<T> &Vec,
                                                     Args... As) {
  Vec.emplace_back(As...);
}
} // namespace detail

/// High-performance Markdown parser engine.
class Parser {
private:
  Document Doc;
  const char *SourceBase = nullptr;

  LLVM_ATTRIBUTE_ALWAYS_INLINE Span makeSpan(StringRef Text) const {
    if (Text.empty())
      return {0, 0};
    return {static_cast<uint32_t>(Text.begin() - SourceBase),
            static_cast<uint32_t>(Text.size())};
  }

  LLVM_ATTRIBUTE_ALWAYS_INLINE void addHeading(StringRef Text, uint8_t Level) {
    uint32_t Idx = static_cast<uint32_t>(Doc.Headings.size());
    detail::emplaceBack(Doc.Headings, makeSpan(Text), Level);
    detail::emplaceBack(Doc.Entries, Kind::Heading, Idx);
  }

  LLVM_ATTRIBUTE_ALWAYS_INLINE void addCodeBlock(StringRef Code,
                                                 StringRef Language) {
    uint32_t Idx = static_cast<uint32_t>(Doc.CodeBlocks.size());
    detail::emplaceBack(Doc.CodeBlocks, makeSpan(Code), Language);
    detail::emplaceBack(Doc.Entries, Kind::CodeBlock, Idx);
  }

  LLVM_ATTRIBUTE_ALWAYS_INLINE void addListItem(StringRef Text,
                                                ListItemFlags Flags) {
    uint32_t Idx = static_cast<uint32_t>(Doc.ListItems.size());
    detail::emplaceBack(Doc.ListItems, makeSpan(Text), Flags);
    detail::emplaceBack(Doc.Entries, Kind::ListItem, Idx);
  }

  LLVM_ATTRIBUTE_ALWAYS_INLINE void addLink(StringRef Text, StringRef Url) {
    uint32_t Idx = static_cast<uint32_t>(Doc.Links.size());
    detail::emplaceBack(Doc.Links, makeSpan(Text), makeSpan(Url));
    detail::emplaceBack(Doc.Entries, Kind::Link, Idx);
  }

  LLVM_ATTRIBUTE_ALWAYS_INLINE void addSpanEntryDirect(Kind K, uint32_t Offset,
                                                       uint32_t Length) {
    detail::emplaceBack(Doc.Entries, K, Offset, Length);
  }

  LLVM_ATTRIBUTE_ALWAYS_INLINE void addSpanEntry(Kind K, StringRef Text) {
    if (Text.empty())
      return addSpanEntryDirect(K, 0, 0);
    addSpanEntryDirect(K, static_cast<uint32_t>(Text.begin() - SourceBase),
                       static_cast<uint32_t>(Text.size()));
  }

  LLVM_ATTRIBUTE_ALWAYS_INLINE void addThematicBreak(const char *LineStart) {
    detail::emplaceBack(Doc.Entries, Kind::ThematicBreak,
                        static_cast<uint32_t>(LineStart - SourceBase));
  }

  struct FlankingResult {
    bool CanOpen = false;
    bool CanClose = false;
  };

  /// Evaluates CommonMark delimiter flanking rules for emphasis and strong
  /// markers.
  LLVM_ATTRIBUTE_ALWAYS_INLINE static FlankingResult
  evaluateFlanking(StringRef Text, size_t Start, size_t Length,
                   char DelimChar) {
    scanner::CharProp Prev = Start > 0 ? scanner::getCharProp(Text[Start - 1])
                                       : scanner::PropWhitespace;
    scanner::CharProp Next = (Start + Length < Text.size())
                                 ? scanner::getCharProp(Text[Start + Length])
                                 : scanner::PropWhitespace;

    bool PrevWhitespace = any(Prev & scanner::PropWhitespace);
    bool NextWhitespace = any(Next & scanner::PropWhitespace);
    bool PrevPunct = any(Prev & scanner::PropPunctuation);
    bool NextPunct = any(Next & scanner::PropPunctuation);

    bool LeftFlanking =
        !NextWhitespace && (!NextPunct || PrevWhitespace || PrevPunct);
    bool RightFlanking =
        !PrevWhitespace && (!PrevPunct || NextWhitespace || NextPunct);

    if (DelimChar == '_') {
      bool CanOpen = LeftFlanking && (!RightFlanking || PrevPunct);
      bool CanClose = RightFlanking && (!LeftFlanking || NextPunct);
      return {CanOpen, CanClose};
    }
    return {LeftFlanking, RightFlanking};
  }

  LLVM_ATTRIBUTE_ALWAYS_INLINE void parseInlineIfPresent(StringRef Content,
                                                         const char *LineStart,
                                                         size_t FirstDelim) {
    if (FirstDelim == StringRef::npos)
      return;
    size_t ContentOffset = Content.begin() - LineStart;
    if (FirstDelim >= ContentOffset) {
      size_t Rel = FirstDelim - ContentOffset;
      if (Rel < Content.size())
        parseInlineElements(Content, Rel);
    } else {
      size_t Delim = scanner::scanPlaintext(Content, 0);
      if (Delim < Content.size())
        parseInlineElements(Content, Delim);
    }
  }

  LLVM_ATTRIBUTE_ALWAYS_INLINE void emitDirectChunk(uint32_t BaseOffset,
                                                    size_t Start, size_t End) {
    if (End > Start)
      addSpanEntryDirect(Kind::Text, BaseOffset + Start, End - Start);
  }

  LLVM_ATTRIBUTE_ALWAYS_INLINE void
  parseOrEmitNested(StringRef Inner, uint32_t Offset, uint32_t Length) {
    size_t InnerDelim = scanner::scanPlaintext(Inner, 0);
    if (InnerDelim >= Inner.size())
      addSpanEntryDirect(Kind::Text, Offset, Length);
    else
      parseInlineElements(Inner, InnerDelim);
  }

  static void inlineDispatch(Parser *Self, const char *Data, size_t Size,
                             uint32_t BaseOffset, size_t Pos,
                             size_t ChunkStart) {
    switch (Data[Pos]) {
    case '`':
      LLVM_MD_MUSTTAIL return inlineCode(Self, Data, Size, BaseOffset, Pos,
                                         ChunkStart);
    case '~':
      LLVM_MD_MUSTTAIL return inlineStrike(Self, Data, Size, BaseOffset, Pos,
                                           ChunkStart);
    case '[':
      LLVM_MD_MUSTTAIL return inlineLink(Self, Data, Size, BaseOffset, Pos,
                                         ChunkStart);
    case '<':
      LLVM_MD_MUSTTAIL return inlineAutoLink(Self, Data, Size, BaseOffset, Pos,
                                             ChunkStart);
    case '\\':
      LLVM_MD_MUSTTAIL return inlineEscape(Self, Data, Size, BaseOffset, Pos,
                                           ChunkStart);
    case '*':
    case '_':
      LLVM_MD_MUSTTAIL return inlineEmphasis(Self, Data, Size, BaseOffset, Pos,
                                             ChunkStart);
    default:
      LLVM_MD_MUSTTAIL return inlineAdvance(Self, Data, Size, BaseOffset,
                                            Pos + 1, ChunkStart);
    }
  }

  static void inlineAdvance(Parser *Self, const char *Data, size_t Size,
                            uint32_t BaseOffset, size_t Pos,
                            size_t ChunkStart) {
    if (Pos < Size) {
      Pos = scanner::scanDelimInBuffer(Data, Data + Pos, Data + Size) - Data;
      if (Pos < Size) {
        LLVM_MD_MUSTTAIL return inlineDispatch(Self, Data, Size, BaseOffset,
                                               Pos, ChunkStart);
      }
    }
    if (ChunkStart < Size && ChunkStart > 0)
      Self->emitDirectChunk(BaseOffset, ChunkStart, Size);
  }

  static void inlineCode(Parser *Self, const char *Data, size_t Size,
                         uint32_t BaseOffset, size_t Pos, size_t ChunkStart) {
    size_t BacktickCount = 1;
    while (Pos + BacktickCount < Size && Data[Pos + BacktickCount] == '`')
      ++BacktickCount;

    size_t Scan = Pos + BacktickCount;
    size_t MatchPos = StringRef::npos;

    if (BacktickCount == 1) {
      const char *MatchPtr = scanner::findChar(Data + Scan, Data + Size, '`');
      if (MatchPtr < Data + Size)
        MatchPos = MatchPtr - Data;
    } else {
      while (Scan + BacktickCount <= Size) {
        const char *MatchPtr = scanner::findChar(Data + Scan, Data + Size, '`');
        if (MatchPtr >= Data + Size)
          break;
        size_t FoundIdx = MatchPtr - Data;
        size_t CloseCount = 0;
        while (FoundIdx + CloseCount < Size &&
               Data[FoundIdx + CloseCount] == '`')
          ++CloseCount;
        if (CloseCount == BacktickCount) {
          MatchPos = FoundIdx;
          break;
        }
        Scan = FoundIdx + CloseCount;
      }
    }

    if (MatchPos != StringRef::npos) {
      Self->emitDirectChunk(BaseOffset, ChunkStart, Pos);
      Self->addSpanEntryDirect(Kind::Code, BaseOffset + Pos + BacktickCount,
                               MatchPos - (Pos + BacktickCount));
      Pos = MatchPos + BacktickCount;
      ChunkStart = Pos;
    } else {
      Pos += BacktickCount;
    }
    LLVM_MD_MUSTTAIL return inlineAdvance(Self, Data, Size, BaseOffset, Pos,
                                          ChunkStart);
  }

  static void inlineStrike(Parser *Self, const char *Data, size_t Size,
                           uint32_t BaseOffset, size_t Pos, size_t ChunkStart) {
    if (Pos + 1 < Size && Data[Pos + 1] == '~') {
      size_t Scan = Pos + 2;
      size_t MatchPos = StringRef::npos;

      while (Scan + 1 < Size) {
        const char *MatchPtr = scanner::findChar(Data + Scan, Data + Size, '~');
        if (MatchPtr >= Data + Size)
          break;
        size_t FoundIdx = MatchPtr - Data;
        if (FoundIdx + 1 < Size && Data[FoundIdx + 1] == '~') {
          MatchPos = FoundIdx;
          break;
        }
        Scan = FoundIdx + 1;
      }

      if (MatchPos != StringRef::npos) {
        Self->emitDirectChunk(BaseOffset, ChunkStart, Pos);
        StringRef InnerSpan(Data + Pos + 2, MatchPos - (Pos + 2));
        uint32_t InnerOffset = BaseOffset + Pos + 2;
        uint32_t InnerLength = MatchPos - (Pos + 2);
        Self->addSpanEntryDirect(Kind::Strikethrough, InnerOffset, InnerLength);
        Self->parseOrEmitNested(InnerSpan, InnerOffset, InnerLength);

        Pos = MatchPos + 2;
        ChunkStart = Pos;
        LLVM_MD_MUSTTAIL return inlineAdvance(Self, Data, Size, BaseOffset, Pos,
                                              ChunkStart);
      }
    }
    LLVM_MD_MUSTTAIL return inlineAdvance(Self, Data, Size, BaseOffset, Pos + 2,
                                          ChunkStart);
  }

  LLVM_ATTRIBUTE_ALWAYS_INLINE static size_t
  findUnescaped(const char *Data, size_t Scan, size_t Size, char Target) {
    while (Scan < Size) {
      const char *MatchPtr =
          scanner::findChar(Data + Scan, Data + Size, Target);
      if (MatchPtr >= Data + Size)
        return StringRef::npos;
      size_t FoundIdx = MatchPtr - Data;
      if (LLVM_UNLIKELY(FoundIdx > 0 && Data[FoundIdx - 1] == '\\')) {
        Scan = FoundIdx + 1;
        continue;
      }
      return FoundIdx;
    }
    return StringRef::npos;
  }

  static void inlineLink(Parser *Self, const char *Data, size_t Size,
                         uint32_t BaseOffset, size_t Pos, size_t ChunkStart) {
    size_t ClosingBracket = findUnescaped(Data, Pos + 1, Size, ']');

    if (ClosingBracket != StringRef::npos && ClosingBracket + 1 < Size &&
        Data[ClosingBracket + 1] == '(') {
      size_t ClosingParen = findUnescaped(Data, ClosingBracket + 2, Size, ')');

      if (ClosingParen != StringRef::npos) {
        Self->emitDirectChunk(BaseOffset, ChunkStart, Pos);
        StringRef LinkText(Data + Pos + 1, ClosingBracket - (Pos + 1));
        StringRef LinkUrl(Data + ClosingBracket + 2,
                          ClosingParen - (ClosingBracket + 2));
        Self->addLink(LinkText, LinkUrl);

        Pos = ClosingParen + 1;
        ChunkStart = Pos;
        LLVM_MD_MUSTTAIL return inlineAdvance(Self, Data, Size, BaseOffset, Pos,
                                              ChunkStart);
      }
    }
    LLVM_MD_MUSTTAIL return inlineAdvance(Self, Data, Size, BaseOffset, Pos + 1,
                                          ChunkStart);
  }

  static void inlineAutoLink(Parser *Self, const char *Data, size_t Size,
                             uint32_t BaseOffset, size_t Pos,
                             size_t ChunkStart) {
    size_t Scan = Pos + 1;
    const char *MatchPtr = scanner::findChar(Data + Scan, Data + Size, '>');
    if (MatchPtr < Data + Size) {
      size_t ClosingAngle = MatchPtr - Data;
      StringRef TargetText(Data + Pos + 1, ClosingAngle - (Pos + 1));
      if (!llvm::any_of(TargetText, scanner::isWhitespace) &&
          (TargetText.starts_with("http://") ||
           TargetText.starts_with("https://") ||
           TargetText.starts_with("mailto:"))) {
        Self->emitDirectChunk(BaseOffset, ChunkStart, Pos);
        Self->addLink(TargetText, TargetText);

        Pos = ClosingAngle + 1;
        ChunkStart = Pos;
        LLVM_MD_MUSTTAIL return inlineAdvance(Self, Data, Size, BaseOffset, Pos,
                                              ChunkStart);
      }
    }
    LLVM_MD_MUSTTAIL return inlineAdvance(Self, Data, Size, BaseOffset, Pos + 1,
                                          ChunkStart);
  }

  static void inlineEscape(Parser *Self, const char *Data, size_t Size,
                           uint32_t BaseOffset, size_t Pos, size_t ChunkStart) {
    if (Pos + 1 < Size) {
      Self->emitDirectChunk(BaseOffset, ChunkStart, Pos);
      Self->addSpanEntryDirect(Kind::Text, BaseOffset + Pos + 1, 1);
      Pos += 2;
      ChunkStart = Pos;
    } else {
      ++Pos;
    }
    LLVM_MD_MUSTTAIL return inlineAdvance(Self, Data, Size, BaseOffset, Pos,
                                          ChunkStart);
  }

  static void inlineEmphasis(Parser *Self, const char *Data, size_t Size,
                             uint32_t BaseOffset, size_t Pos,
                             size_t ChunkStart) {
    char C = Data[Pos];
    StringRef Text(Data, Size);
    size_t DelimLen = 0;
    while (Pos + DelimLen < Size && Data[Pos + DelimLen] == C)
      ++DelimLen;

    FlankingResult Flank = evaluateFlanking(Text, Pos, DelimLen, C);

    if (Flank.CanOpen) {
      size_t Scan = Pos + DelimLen;
      size_t MatchPos = StringRef::npos;
      size_t MatchLen = 0;

      while (Scan < Size) {
        const char *M = scanner::findChar(Data + Scan, Data + Size, C);
        if (M >= Data + Size)
          break;
        size_t FoundIdx = M - Data;
        if (FoundIdx > 0 && Data[FoundIdx - 1] == '\\') {
          Scan = FoundIdx + 1;
          continue;
        }

        size_t Run = 0;
        while (FoundIdx + Run < Size && Data[FoundIdx + Run] == C)
          ++Run;

        FlankingResult CloseFlank = evaluateFlanking(Text, FoundIdx, Run, C);

        if (CloseFlank.CanClose) {
          if (DelimLen >= 3 && Run >= 3) {
            MatchPos = FoundIdx;
            MatchLen = 3;
            break;
            // FIXME: We normally mandate no else after return/break, but
            // this actually generates significantly worse code with clang
            // and we fail to vectorize, so leave it for now and revisit if
            // that is addressed.
          } else if (DelimLen == 2 && Run >= 2) {
            MatchPos = FoundIdx;
            MatchLen = 2;
            break;
          } else if (DelimLen == 1 && Run >= 1) {
            MatchPos = FoundIdx;
            MatchLen = 1;
            break;
          }
        }
        Scan = FoundIdx + Run;
      }

      if (MatchPos != StringRef::npos) {
        Self->emitDirectChunk(BaseOffset, ChunkStart, Pos);
        StringRef InnerSpan(Data + Pos + MatchLen, MatchPos - (Pos + MatchLen));
        uint32_t InnerOffset = BaseOffset + Pos + MatchLen;
        uint32_t InnerLength = MatchPos - (Pos + MatchLen);

        if (MatchLen == 3) {
          Self->addSpanEntryDirect(Kind::Strong, InnerOffset, InnerLength);
          Self->addSpanEntryDirect(Kind::Emphasis, InnerOffset, InnerLength);
          Self->addSpanEntryDirect(Kind::Text, InnerOffset, InnerLength);
        } else if (MatchLen == 2) {
          Self->addSpanEntryDirect(Kind::Strong, InnerOffset, InnerLength);
          Self->parseOrEmitNested(InnerSpan, InnerOffset, InnerLength);
        } else {
          Self->addSpanEntryDirect(Kind::Emphasis, InnerOffset, InnerLength);
          Self->parseOrEmitNested(InnerSpan, InnerOffset, InnerLength);
        }

        Pos = MatchPos + MatchLen;
        ChunkStart = Pos;
        LLVM_MD_MUSTTAIL return inlineAdvance(Self, Data, Size, BaseOffset, Pos,
                                              ChunkStart);
      }
    }

    LLVM_MD_MUSTTAIL return inlineAdvance(Self, Data, Size, BaseOffset,
                                          Pos + DelimLen, ChunkStart);
  }

  void parseInlineElements(StringRef Text,
                           size_t FirstDelim = StringRef::npos) {
    if (Text.empty())
      return;

    size_t Size = Text.size();
    size_t Pos =
        (FirstDelim < Size) ? FirstDelim : scanner::scanPlaintext(Text, 0);
    if (Pos >= Size)
      return;

    uint32_t BaseOffset = static_cast<uint32_t>(Text.begin() - SourceBase);
    inlineDispatch(this, Text.begin(), Size, BaseOffset, Pos, 0);
  }

  const char *parseCodeBlock(const char *BlockStart, const char *BufEnd,
                             const scanner::CodeFenceInfo &Fence) {
    StringRef Rem(BlockStart, BufEnd - BlockStart);
    const char *P = Rem.begin();
    const char *End = Rem.end();
    char FC = Fence.FenceChar;

    while (P < End) {
      const char *FoundFence = scanner::findCharBulk(P, End, FC);
      if (FoundFence >= End)
        break;

      // Check if FoundFence is preceded only by leading whitespace on its line
      const char *LineStart = FoundFence;
      while (LineStart > Rem.begin() && *(LineStart - 1) != '\n')
        --LineStart;

      const char *Scan = scanner::findFirstNonWhitespace(LineStart, FoundFence);
      const char *LineEnd = scanner::findFirstNot(
          FoundFence, End, [](char Ch) { return Ch != '\n'; });
      if (Scan == FoundFence) {
        StringRef FenceLine(FoundFence, LineEnd - FoundFence);
        if (auto ClosingFence = scanner::parseCodeFence(FenceLine)) {
          if (ClosingFence->FenceLength >= Fence.FenceLength) {
            StringRef CodeContent = Rem.take_front(LineStart - Rem.begin());
            addCodeBlock(CodeContent, Fence.Language);
            return (LineEnd < End) ? LineEnd + 1 : End;
          }
        }
      }
      P = (LineEnd < End) ? LineEnd + 1 : End;
    }

    addCodeBlock(Rem, Fence.Language);
    return End;
  }

  const char *parseIndentedCodeBlock(const char *Start, const char *BufEnd) {
    const char *P = Start;
    const char *LastContentEnd = Start;

    while (P < BufEnd) {
      const char *LineStart = P;
      const char *LineEnd = scanner::findNewline(P, BufEnd);
      const char *NextLine = (LineEnd < BufEnd) ? LineEnd + 1 : BufEnd;

      const char *TrimEnd = LineEnd;
      if (TrimEnd > LineStart && *(TrimEnd - 1) == '\r')
        --TrimEnd;

      StringRef Line(LineStart, TrimEnd - LineStart);
      if (Line.starts_with("    ") || Line.starts_with('\t')) {
        P = NextLine;
        LastContentEnd = P;
        continue;
      }
      if (scanner::trimWhitespace(Line).empty()) {
        P = NextLine;
        continue;
      }
      break;
    }

    StringRef CodeContent(Start, LastContentEnd - Start);
    addCodeBlock(CodeContent, "");
    return (LastContentEnd > Start) ? LastContentEnd : P;
  }

  LLVM_ATTRIBUTE_NOINLINE const char *
  tryParseSetextHeading(const char *Ptr, const char *BufEnd,
                        const char *ParaStart, const char *ParaEnd,
                        size_t ParaFirstDelim) {
    scanner::CombinedLineResult UnderScan =
        scanner::scanLineCombined(Ptr, BufEnd);
    StringRef SubLine(Ptr, UnderScan.LineEnd - Ptr);
    if (auto SetextLevel = scanner::parseSetextUnderline(SubLine)) {
      StringRef RawTitle(ParaStart, ParaEnd - ParaStart);
      StringRef CleanTitle = scanner::trimWhitespace(RawTitle);
      addHeading(CleanTitle, *SetextLevel);
      if (ParaFirstDelim != StringRef::npos) {
        size_t TrimOffset = CleanTitle.data() - ParaStart;
        if (ParaFirstDelim >= TrimOffset &&
            ParaFirstDelim - TrimOffset < CleanTitle.size())
          parseInlineElements(CleanTitle, ParaFirstDelim - TrimOffset);
      }
      return UnderScan.NextLine;
    }
    return nullptr;
  }

  LLVM_ATTRIBUTE_NOINLINE void reserveForInput(size_t BufSize) {
    Doc.Entries.reserve(PowerOf2Ceil(BufSize / 48));
    Doc.Headings.reserve(PowerOf2Ceil(BufSize / 512));
    Doc.CodeBlocks.reserve(PowerOf2Ceil(BufSize / 1024));
    Doc.ListItems.reserve(PowerOf2Ceil(BufSize / 256));
    Doc.Links.reserve(PowerOf2Ceil(BufSize / 1024));
  }

public:
  Parser() = default;

  Document parse(StringRef Buffer) {
    Doc = Document(Buffer);
    if (Buffer.empty())
      return std::move(Doc);

    // Pre-size vectors to powers of 2 for large inputs.
    if (Buffer.size() >= 4096)
      reserveForInput(Buffer.size());

    SourceBase = Buffer.data();
    addSpanEntry(Kind::Document, Buffer);

    const char *BufStart = Buffer.data();
    const char *BufEnd = Buffer.data() + Buffer.size();
    const char *Ptr = BufStart;
    bool SawBlankLine = false;

    while (Ptr < BufEnd) {
      char C = *Ptr;
      if (C == '\n') {
        SawBlankLine = true;
        do {
          ++Ptr;
        } while (Ptr < BufEnd && *Ptr == '\n');
        continue;
      }
      if (C == '\r' && Ptr + 1 < BufEnd && *(Ptr + 1) == '\n') {
        SawBlankLine = true;
        Ptr += 2;
        continue;
      }

      const char *LineStart = Ptr;
      size_t Indent = 0;
      if (LLVM_UNLIKELY(C == ' ' || C == '\t')) {
        Ptr = scanner::findFirstNonWhitespace(Ptr, BufEnd);
        Indent = Ptr - LineStart;

        if (Ptr >= BufEnd || *Ptr == '\n' ||
            (*Ptr == '\r' && (Ptr + 1 >= BufEnd || *(Ptr + 1) == '\n'))) {
          SawBlankLine = true;
          if (Ptr < BufEnd && *Ptr == '\r')
            ++Ptr;
          if (Ptr < BufEnd && *Ptr == '\n')
            ++Ptr;
          continue;
        }

        if (Indent >= 4 || (Indent >= 1 && *LineStart == '\t')) {
          Ptr = parseIndentedCodeBlock(LineStart, BufEnd);
          SawBlankLine = false;
          continue;
        }
        C = *Ptr;
      }

      scanner::CombinedLineResult LineScan =
          scanner::scanLineCombined(Ptr, BufEnd);
      const char *LineEnd = LineScan.LineEnd;
      const char *NextLine = LineScan.NextLine;

      if (scanner::canStartBlock(C)) {
        StringRef CurLine(Ptr, LineEnd - Ptr);
        switch (C) {
        case '#': {
          if (auto Heading = scanner::parseHeading(CurLine)) {
            addHeading(Heading->Content, Heading->Level);
            parseInlineIfPresent(Heading->Content, Ptr, LineScan.FirstDelim);
            SawBlankLine = false;
            Ptr = NextLine;
            continue;
          }
          break;
        }
        case '`':
        case '~': {
          if (CurLine.size() >= 3) {
            if (auto Fence = scanner::parseCodeFence(CurLine)) {
              Ptr = parseCodeBlock(NextLine, BufEnd, *Fence);
              SawBlankLine = false;
              continue;
            }
          }
          break;
        }
        case '>': {
          if (auto Quote = scanner::parseBlockQuote(CurLine)) {
            for (unsigned D = 0; D < Quote->Depth; ++D) {
              addSpanEntry(Kind::BlockQuote, Quote->Content);
            }
            parseInlineIfPresent(Quote->Content, Ptr, LineScan.FirstDelim);
            SawBlankLine = false;
            Ptr = NextLine;
            continue;
          }
          break;
        }
        case '-':
        case '*':
          if (auto Item = scanner::parseListItem(CurLine, Indent)) {
            if (LLVM_LIKELY(Item->Content.size() < 2 || Item->Content[0] != C ||
                            !scanner::parseThematicBreak(CurLine))) {
              ListItemFlags Flags = Item->Flags;
              if (SawBlankLine)
                Flags |= LIF_Loose;
              addListItem(Item->Content, Flags);
              parseInlineIfPresent(Item->Content, Ptr, LineScan.FirstDelim);
              SawBlankLine = false;
              Ptr = NextLine;
              continue;
            }
          }
          [[fallthrough]];
        case '_': {
          if (scanner::parseThematicBreak(CurLine)) {
            addThematicBreak(Ptr);
            SawBlankLine = false;
            Ptr = NextLine;
            continue;
          }
          break;
        }
        case '+':
        case '0':
        case '1':
        case '2':
        case '3':
        case '4':
        case '5':
        case '6':
        case '7':
        case '8':
        case '9': {
          if (auto Item = scanner::parseListItem(CurLine, Indent)) {
            ListItemFlags Flags = Item->Flags;
            if (SawBlankLine)
              Flags |= LIF_Loose;
            addListItem(Item->Content, Flags);
            parseInlineIfPresent(Item->Content, Ptr, LineScan.FirstDelim);
            SawBlankLine = false;
            Ptr = NextLine;
            continue;
          }
          break;
        }
        default:
          break;
        }
      }

      // Paragraph line
      const char *ParaStart = Ptr;
      const char *ParaEnd = LineEnd;
      size_t ParaFirstDelim = LineScan.FirstDelim;
      Ptr = NextLine;

      if (LLVM_UNLIKELY(Ptr < BufEnd &&
                        (*Ptr == '=' || (*Ptr == '-' && Ptr + 1 < BufEnd &&
                                         *(Ptr + 1) == '-')))) {
        if (const char *AfterSetext = tryParseSetextHeading(
                Ptr, BufEnd, ParaStart, ParaEnd, ParaFirstDelim)) {
          Ptr = AfterSetext;
          SawBlankLine = false;
          continue;
        }
      }

      while (Ptr < BufEnd) {
        if (LLVM_UNLIKELY(scanner::canInterruptParagraph(*Ptr)))
          break;

        scanner::CombinedLineResult SubScan =
            scanner::scanLineCombined(Ptr, BufEnd);
        if (SubScan.FirstDelim != StringRef::npos &&
            ParaFirstDelim == StringRef::npos) {
          ParaFirstDelim = (Ptr - ParaStart) + SubScan.FirstDelim;
        }
        ParaEnd = SubScan.LineEnd;
        Ptr = SubScan.NextLine;
      }

      ParaEnd = scanner::rtrimTrailingSpaces(ParaStart, ParaEnd);
      uint32_t ParaOffset = static_cast<uint32_t>(ParaStart - SourceBase);
      uint32_t ParaLen = static_cast<uint32_t>(ParaEnd - ParaStart);
      addSpanEntryDirect(Kind::Paragraph, ParaOffset, ParaLen);
      if (ParaFirstDelim != StringRef::npos && ParaFirstDelim < ParaLen) {
        StringRef CleanPara(ParaStart, ParaLen);
        parseInlineElements(CleanPara, ParaFirstDelim);
      }
      SawBlankLine = false;
    }

    return std::move(Doc);
  }
};

inline Document parseMarkdown(StringRef Buffer) {
  Parser P;
  return P.parse(Buffer);
}

} // namespace markdown
} // namespace llvm

#undef LLVM_MD_CODE_ALIGN
#undef LLVM_MD_MUSTTAIL

#endif // LLVM_MARKDOWN_MARKDOWN_H

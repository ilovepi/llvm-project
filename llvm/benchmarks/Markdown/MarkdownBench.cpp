//===-- MarkdownBench.cpp - Markdown benchmarks ---------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Comprehensive Google Benchmark suite for the LLVM Markdown library.
///
/// Benchmarks:
/// - Fine-grained microbenchmarks for each isolated lexical and AST operation.
/// - End-to-end multi-scale document parsing benchmarks.
/// - Traversal and enumeration benchmarks.
///
//===----------------------------------------------------------------------===//

#include "benchmark/benchmark.h"
#include "llvm/Markdown/Markdown.h"
#include "llvm/Markdown/SWAR.h"
#include <string>
#include <vector>

using namespace llvm;
using namespace llvm::markdown;
using namespace llvm::markdown::scanner;

//===----------------------------------------------------------------------===//
// Isolated Microbenchmarks
//===----------------------------------------------------------------------===//

static void BM_MicroFindNewline(benchmark::State &State) {
  std::string Line =
      "The LLVM Project is a collection of modular and reusable compiler and "
      "toolchain technologies.\n";
  std::string Buffer;
  for (int i = 0; i < 1000; ++i)
    Buffer += Line;
  StringRef Ref(Buffer);

  for (auto _ : State) {
    const char *P = Ref.begin();
    const char *End = Ref.end();
    size_t Count = 0;
    while (P < End) {
      const char *Next = scanner::findNewline(P, End);
      if (Next >= End)
        break;
      P = Next + 1;
      ++Count;
    }
    benchmark::DoNotOptimize(Count);
  }
  State.SetBytesProcessed(State.iterations() * Ref.size());
}
BENCHMARK(BM_MicroFindNewline);

LLVM_ATTRIBUTE_ALWAYS_INLINE static const char *findNewlineSWAR(const char *P,
                                                                size_t Len) {
  const char *End = P + Len;
  while (P + 8 <= End) {
    uint64_t W;
    std::memcpy(&W, P, 8);
    uint64_t HasMatch = swar::matchBytes(W, swar::RepeatedNewline);
    if (HasMatch != 0) {
      return P + (__builtin_ctzll(HasMatch) >> 3);
    }
    P += 8;
  }
  while (P < End) {
    if (*P == '\n')
      return P;
    ++P;
  }
  return nullptr;
}

LLVM_ATTRIBUTE_ALWAYS_INLINE static const char *
findNewlineInline64(const char *P, const char *End) {
  const char *Start = P;
  while (P + 8 <= End) {
    uint64_t W;
    std::memcpy(&W, P, 8);
    uint64_t x = W ^ 0x0A0A0A0A0A0A0A0AULL;
    uint64_t m = (x - 0x0101010101010101ULL) & ~x & 0x8080808080808080ULL;
    if (LLVM_UNLIKELY(m != 0)) {
      return P + (__builtin_ctzll(m) >> 3);
    }
    P += 8;
    if (P - Start >= 64)
      break;
  }
  const void *M = ::memchr(P, '\n', End - P);
  return M ? static_cast<const char *>(M) : End;
}

static void BM_MicroFindNewline_Inline64(benchmark::State &State) {
  std::string Line =
      "The LLVM Project is a collection of modular and reusable compiler and "
      "toolchain technologies.\n";
  const char *Start = Line.data();
  const char *End = Line.data() + Line.size();
  for (auto _ : State) {
    const char *M = findNewlineInline64(Start, End);
    benchmark::DoNotOptimize(M);
  }
  State.SetBytesProcessed(State.iterations() * Line.size());
}
BENCHMARK(BM_MicroFindNewline_Inline64);

static void BM_MicroFindNewline_Memchr(benchmark::State &State) {
  std::string Line =
      "The LLVM Project is a collection of modular and reusable\n";
  for (auto _ : State) {
    const void *M = ::memchr(Line.data(), '\n', Line.size());
    benchmark::DoNotOptimize(M);
  }
}
BENCHMARK(BM_MicroFindNewline_Memchr);

static void BM_MicroFindNewline_SWAR(benchmark::State &State) {
  std::string Line =
      "The LLVM Project is a collection of modular and reusable\n";
  for (auto _ : State) {
    const char *M = findNewlineSWAR(Line.data(), Line.size());
    benchmark::DoNotOptimize(M);
  }
}
BENCHMARK(BM_MicroFindNewline_SWAR);

static void BM_MicroScanLineAndDelims(benchmark::State &State) {
  std::string Buffer;
  for (int i = 0; i < 1000; ++i) {
    Buffer +=
        "The LLVM Project is a collection of modular and reusable compiler and "
        "toolchain technologies. This document specifies the AST layout.\n";
  }

  for (auto _ : State) {
    const char *P = Buffer.data();
    const char *End = Buffer.data() + Buffer.size();
    size_t Lines = 0;
    while (P < End) {
      auto Res = scanner::scanLineCombined(P, End);
      Lines += (Res.FirstDelim != static_cast<size_t>(-1)) ? 1 : 0;
      P = Res.NextLine;
    }
    benchmark::DoNotOptimize(Lines);
  }
  State.SetBytesProcessed(State.iterations() * Buffer.size());
}
BENCHMARK(BM_MicroScanLineAndDelims);

static void BM_MicroScanDelim(benchmark::State &State) {
  std::string Text =
      "The LLVM Project is a collection of modular and reusable compiler and "
      "toolchain technologies. This document specifies the AST memory layout, "
      "intrusive list traversal semantics, and parser throughput metrics.";
  const char *Start = Text.data();
  const char *End = Text.data() + Text.size();
  for (auto _ : State) {
    const char *M = scanner::scanDelim(Start, End);
    benchmark::DoNotOptimize(M);
  }
  State.SetBytesProcessed(State.iterations() * Text.size());
}
BENCHMARK(BM_MicroScanDelim);

LLVM_ATTRIBUTE_ALWAYS_INLINE static size_t
scanPlaintext_ALU_SWAR(StringRef Text, size_t From) {
  if (From >= Text.size())
    return 0;
  const uint8_t *Start = reinterpret_cast<const uint8_t *>(Text.data()) + From;
  const uint8_t *Ptr = Start;
  const uint8_t *End =
      reinterpret_cast<const uint8_t *>(Text.data()) + Text.size();

  while (Ptr + 8 <= End) {
    uint64_t W;
    std::memcpy(&W, Ptr, 8);

    uint64_t low = W | 0x2020202020202020ULL;
    uint64_t sub_a = low - 0x6161616161616161ULL;
    uint64_t sub_z = low - 0x7B7B7B7B7B7B7B7BULL;
    uint64_t is_letter = (sub_a ^ sub_z) & 0x8080808080808080ULL;

    uint64_t xor_space = W ^ 0x2020202020202020ULL;
    uint64_t is_space = (~xor_space & (xor_space - 0x0101010101010101ULL)) &
                        0x8080808080808080ULL;

    uint64_t safe = is_letter | is_space;
    if (LLVM_LIKELY(safe == 0x8080808080808080ULL)) {
      Ptr += 8;
      continue;
    }

    // Fallback: check 8 bytes individually
    for (size_t i = 0; i < 8; ++i) {
      if (scanner::isInlineDelim(Ptr[i]))
        return (Ptr - Start) + i;
    }
    Ptr += 8;
  }

  while (Ptr < End && !scanner::isInlineDelim(*Ptr))
    ++Ptr;
  return Ptr - Start;
}

static void BM_MicroScanPlaintext_ALU_SWAR(benchmark::State &State) {
  std::string Text =
      "The LLVM Project is a collection of modular and reusable compiler and "
      "toolchain technologies This document specifies the AST memory layout "
      "intrusive list traversal semantics and parser throughput metrics";
  StringRef Ref(Text);
  for (auto _ : State) {
    size_t Len = scanPlaintext_ALU_SWAR(Ref, 0);
    benchmark::DoNotOptimize(Len);
  }
  State.SetBytesProcessed(State.iterations() * Ref.size());
}
BENCHMARK(BM_MicroScanPlaintext_ALU_SWAR);

static inline size_t scanPlaintext_ORCombined32(StringRef Text, size_t From) {
  if (From >= Text.size())
    return 0;
  const uint8_t *Start = reinterpret_cast<const uint8_t *>(Text.data()) + From;
  const uint8_t *Ptr = Start;
  const uint8_t *End =
      reinterpret_cast<const uint8_t *>(Text.data()) + Text.size();

  while (Ptr + 32 <= End) {
    uint8_t flags0 = scanner::detail::CharPropTable[Ptr[0]] |
                     scanner::detail::CharPropTable[Ptr[1]] |
                     scanner::detail::CharPropTable[Ptr[2]] |
                     scanner::detail::CharPropTable[Ptr[3]] |
                     scanner::detail::CharPropTable[Ptr[4]] |
                     scanner::detail::CharPropTable[Ptr[5]] |
                     scanner::detail::CharPropTable[Ptr[6]] |
                     scanner::detail::CharPropTable[Ptr[7]] |
                     scanner::detail::CharPropTable[Ptr[8]] |
                     scanner::detail::CharPropTable[Ptr[9]] |
                     scanner::detail::CharPropTable[Ptr[10]] |
                     scanner::detail::CharPropTable[Ptr[11]] |
                     scanner::detail::CharPropTable[Ptr[12]] |
                     scanner::detail::CharPropTable[Ptr[13]] |
                     scanner::detail::CharPropTable[Ptr[14]] |
                     scanner::detail::CharPropTable[Ptr[15]];
    uint8_t flags1 = scanner::detail::CharPropTable[Ptr[16]] |
                     scanner::detail::CharPropTable[Ptr[17]] |
                     scanner::detail::CharPropTable[Ptr[18]] |
                     scanner::detail::CharPropTable[Ptr[19]] |
                     scanner::detail::CharPropTable[Ptr[20]] |
                     scanner::detail::CharPropTable[Ptr[21]] |
                     scanner::detail::CharPropTable[Ptr[22]] |
                     scanner::detail::CharPropTable[Ptr[23]] |
                     scanner::detail::CharPropTable[Ptr[24]] |
                     scanner::detail::CharPropTable[Ptr[25]] |
                     scanner::detail::CharPropTable[Ptr[26]] |
                     scanner::detail::CharPropTable[Ptr[27]] |
                     scanner::detail::CharPropTable[Ptr[28]] |
                     scanner::detail::CharPropTable[Ptr[29]] |
                     scanner::detail::CharPropTable[Ptr[30]] |
                     scanner::detail::CharPropTable[Ptr[31]];
    if (LLVM_UNLIKELY(((flags0 | flags1) & scanner::PropInlineDelim) != 0)) {
      for (size_t i = 0; i < 32; ++i) {
        if (scanner::detail::CharPropTable[Ptr[i]] & scanner::PropInlineDelim)
          return (Ptr - Start) + i;
      }
    }
    Ptr += 32;
  }
  while (Ptr < End &&
         !(scanner::detail::CharPropTable[*Ptr] & scanner::PropInlineDelim))
    ++Ptr;
  return Ptr - Start;
}

static void BM_MicroScanPlaintext_ORCombined32(benchmark::State &State) {
  std::string Text =
      "The LLVM Project is a collection of modular and reusable compiler and "
      "toolchain technologies. This document specifies the AST memory layout, "
      "intrusive list traversal semantics, and parser throughput metrics.";
  StringRef Ref(Text);
  for (auto _ : State) {
    size_t Len = scanPlaintext_ORCombined32(Ref, 0);
    benchmark::DoNotOptimize(Len);
  }
  State.SetBytesProcessed(State.iterations() * Ref.size());
}
BENCHMARK(BM_MicroScanPlaintext_ORCombined32);

LLVM_ATTRIBUTE_ALWAYS_INLINE static const char *
findCharShort(const char *P, char C, size_t MaxLen) {
  if (MaxLen == 0)
    return nullptr;
  size_t N = std::min(MaxLen, size_t(8));
  for (size_t i = 0; i < N; ++i) {
    if (P[i] == C)
      return P + i;
  }
  if (MaxLen <= 8)
    return nullptr;
  const void *M = ::memchr(P + 8, C, MaxLen - 8);
  return static_cast<const char *>(M);
}

static void BM_MicroFindChar_Memchr(benchmark::State &State) {
  std::string Span = "StringRef spans in memory";
  for (auto _ : State) {
    const void *M = ::memchr(Span.data(), '`', Span.size());
    benchmark::DoNotOptimize(M);
  }
}
BENCHMARK(BM_MicroFindChar_Memchr);

static void BM_MicroFindChar_Short(benchmark::State &State) {
  std::string Span = "StringRef spans in memory";
  for (auto _ : State) {
    const char *M = findCharShort(Span.data(), '`', Span.size());
    benchmark::DoNotOptimize(M);
  }
}
BENCHMARK(BM_MicroFindChar_Short);

static inline bool hasInlineDelimSWAR(uint64_t v, uint64_t &match) {
  uint64_t m_star = v ^ 0x2A2A2A2A2A2A2A2AULL;
  uint64_t m_under = v ^ 0x5F5F5F5F5F5F5F5FULL;
  uint64_t m_tick = v ^ 0x6060606060606060ULL;
  uint64_t m_brack = v ^ 0x5B5B5B5B5B5B5B5BULL;
  uint64_t m_less = v ^ 0x3C3C3C3C3C3C3C3CULL;
  uint64_t m_slash = v ^ 0x5C5C5C5C5C5C5C5CULL;
  uint64_t m_tilde = v ^ 0x7E7E7E7E7E7E7E7EULL;

  uint64_t z_star = (m_star - 0x0101010101010101ULL) & ~m_star;
  uint64_t z_under = (m_under - 0x0101010101010101ULL) & ~m_under;
  uint64_t z_tick = (m_tick - 0x0101010101010101ULL) & ~m_tick;
  uint64_t z_brack = (m_brack - 0x0101010101010101ULL) & ~m_brack;
  uint64_t z_less = (m_less - 0x0101010101010101ULL) & ~m_less;
  uint64_t z_slash = (m_slash - 0x0101010101010101ULL) & ~m_slash;
  uint64_t z_tilde = (m_tilde - 0x0101010101010101ULL) & ~m_tilde;

  match = (z_star | z_under | z_tick | z_brack | z_less | z_slash | z_tilde) &
          0x8080808080808080ULL;
  return match != 0;
}

static inline size_t scanPlaintext_SWAR(StringRef Text, size_t From) {
  if (From >= Text.size())
    return 0;
  const char *Start = Text.data() + From;
  const char *Ptr = Start;
  const char *End = Text.data() + Text.size();

  while (Ptr + 8 <= End) {
    uint64_t v;
    std::memcpy(&v, Ptr, sizeof(uint64_t));
    uint64_t match = 0;
    if (hasInlineDelimSWAR(v, match)) {
      unsigned bit = __builtin_ctzll(match);
      return (Ptr - Start) + (bit / 8);
    }
    Ptr += 8;
  }
  while (Ptr < End && !scanner::isInlineDelim(*Ptr))
    ++Ptr;
  return Ptr - Start;
}

static void BM_MicroScanPlaintext_SWAR(benchmark::State &State) {
  std::string Text =
      "The LLVM Project is a collection of modular and reusable compiler and "
      "toolchain technologies. This document specifies the AST memory layout, "
      "intrusive list traversal semantics, and parser throughput metrics.";
  StringRef Ref(Text);
  for (auto _ : State) {
    size_t Len = scanPlaintext_SWAR(Ref, 0);
    benchmark::DoNotOptimize(Len);
  }
  State.SetBytesProcessed(State.iterations() * Ref.size());
}
BENCHMARK(BM_MicroScanPlaintext_SWAR);

static void BM_MicroTrimWhitespace(benchmark::State &State) {
  std::string Line =
      "    \t  # Section Header with Leading and Trailing Whitespace \t  \r\n";
  StringRef Ref(Line);

  for (auto _ : State) {
    StringRef Trimmed = scanner::trimWhitespace(Ref);
    benchmark::DoNotOptimize(Trimmed);
  }
  State.SetBytesProcessed(State.iterations() * Ref.size());
}
BENCHMARK(BM_MicroTrimWhitespace);

static void BM_MicroParseHeading(benchmark::State &State) {
  std::string Line =
      "### LLVM Compiler Architecture and Markdown AST Design ###\n";
  StringRef Ref(Line);

  for (auto _ : State) {
    auto Res = scanner::parseHeading(Ref);
    benchmark::DoNotOptimize(Res);
  }
  State.SetBytesProcessed(State.iterations() * Ref.size());
}
BENCHMARK(BM_MicroParseHeading);

static void BM_MicroParseCodeFence(benchmark::State &State) {
  std::string Line = "```cpp\n";
  StringRef Ref(Line);

  for (auto _ : State) {
    auto Res = scanner::parseCodeFence(Ref);
    benchmark::DoNotOptimize(Res);
  }
  State.SetBytesProcessed(State.iterations() * Ref.size());
}
BENCHMARK(BM_MicroParseCodeFence);

static void BM_MicroParseBlockQuote(benchmark::State &State) {
  std::string Line = ">>> Nested blockquote level three note\n";
  StringRef Ref(Line);

  for (auto _ : State) {
    auto Res = scanner::parseBlockQuote(Ref);
    benchmark::DoNotOptimize(Res);
  }
  State.SetBytesProcessed(State.iterations() * Ref.size());
}
BENCHMARK(BM_MicroParseBlockQuote);

static void BM_MicroParseListItem(benchmark::State &State) {
  std::string Line =
      "  - [x] GFM Task list item with verified checkbox state\n";
  StringRef Ref(Line);

  for (auto _ : State) {
    auto Res = scanner::parseListItem(Ref);
    benchmark::DoNotOptimize(Res);
  }
  State.SetBytesProcessed(State.iterations() * Ref.size());
}
BENCHMARK(BM_MicroParseListItem);

static void BM_MicroParseThematicBreak(benchmark::State &State) {
  std::string Line = " - - - \n";
  StringRef Ref(Line);

  for (auto _ : State) {
    bool Res = scanner::parseThematicBreak(Ref);
    benchmark::DoNotOptimize(Res);
  }
  State.SetBytesProcessed(State.iterations() * Ref.size());
}
BENCHMARK(BM_MicroParseThematicBreak);

static void BM_MicroEntryAllocationAndAppend(benchmark::State &State) {
  for (auto _ : State) {
    Document Doc;
    for (int i = 0; i < 1000; ++i) {
      Doc.Entries.emplace_back(Kind::Paragraph, Span{0, 24});
    }
    benchmark::DoNotOptimize(Doc.size());
  }
  State.SetItemsProcessed(State.iterations() * 1000);
}
BENCHMARK(BM_MicroEntryAllocationAndAppend);

//===----------------------------------------------------------------------===//
//===----------------------------------------------------------------------===//
// Multi-Corpus Workload Generators
//===----------------------------------------------------------------------===//

static std::string generateDenseListDocument(size_t TargetSizeBytes) {
  static const char *const Items[] = {
      "- Item detailing memory representations and slabs\n",
      "- [x] Completed task item with `code` token\n",
      "- [ ] Open task with [link target](https://llvm.org/)\n",
      "- Another list element with *emphasis* text\n",
      "1. Ordered item one in sequence\n",
      "2. Ordered item two checking `Parser` stream\n",
      "3. Ordered item three validating table lookup\n",
      "- Short list line item\n",
  };
  std::string Doc;
  Doc.reserve(TargetSizeBytes + 4096);
  size_t Step = 0;
  while (Doc.size() < TargetSizeBytes) {
    Doc += Items[Step % 8];
    if ((Step % 16) == 15)
      Doc += "\n";
    ++Step;
  }
  return Doc;
}

static std::string generateInlineDenseDocument(size_t TargetSizeBytes) {
  static const char *const Paragraphs[] = {
      "Text with `code span`, **strong bold text**, *italic text*, and [link "
      "target](https://llvm.org/docs).\n\n",
      "Another paragraph featuring `inline_symbol()`, `Value*`, "
      "~~strikethrough~~, and `llvm::StringRef`.\n\n",
      "Line containing *italic*, **bold**, `code`, "
      "[documentation](http://example.com/api), and `Type`.\n\n",
      "Dense inline tokens: `AST`, `Node`, `Entry`, **`Kind`**, and *`Span`* "
      "metadata fields.\n\n",
  };
  std::string Doc;
  Doc.reserve(TargetSizeBytes + 4096);
  size_t Step = 0;
  while (Doc.size() < TargetSizeBytes) {
    Doc += Paragraphs[Step % 4];
    ++Step;
  }
  return Doc;
}

static std::string generateTechnicalDocDocument(size_t TargetSizeBytes) {
  static const char *const ParagraphTemplates[] = {
      "The LLVM Project is a collection of modular and reusable compiler and "
      "toolchain technologies. This document specifies the AST layout and "
      "scanner pipeline design for high throughput Markdown processing.\n\n",

      "Each parser pass processes input buffers in linear time without AST "
      "tree allocations or virtual dispatch, streaming `Entry` records into "
      "contiguous vector buffers.\n\n",
  };

  static const char *const HeadingTemplates[] = {
      "# LLVM Compiler Infrastructure Architecture\n\n",
      "## Data-Oriented AST Stream Representation\n\n",
      "### High Throughput AVX2 Line Scanning\n\n",
      "#### Subsystem Configuration and Benchmarks\n\n",
  };

  static const char *const CodeBlockTemplates[] = {
      "```cpp\n"
      "namespace llvm {\n"
      "class PassManager {\n"
      "public:\n"
      "  void runPasses(Module &M) {\n"
      "    for (auto &P : Passes) P->run(M);\n"
      "  }\n"
      "};\n"
      "}\n"
      "```\n\n",

      "```llvm\n"
      "define i32 @compute(i32 %a, i32 %b) {\n"
      "entry:\n"
      "  %sum = add i32 %a, %b\n"
      "  ret i32 %sum\n"
      "}\n"
      "```\n\n",
  };

  static const char *const ListTemplates[] = {
      "- Item one describing AST node allocation patterns\n"
      "- Item two detailing contiguous stream layout\n"
      "- Item three with [embedded link target](https://llvm.org/docs/)\n\n",

      "1. First step in compiler toolchain verification\n"
      "2. Second step configuring standalone release builds\n"
      "3. Third step executing Google Benchmark matrix\n\n",
  };

  static const char *const BlockQuoteTemplates[] = {
      "> Blockquote note: LLVM conventions forbid C++ exceptions and RTTI.\n"
      "> All data structures use contiguous data-oriented streams.\n\n",
  };

  std::string Doc;
  Doc.reserve(TargetSizeBytes + 4096);
  size_t Step = 0;
  while (Doc.size() < TargetSizeBytes) {
    Doc += HeadingTemplates[Step % 4];
    Doc += ParagraphTemplates[Step % 2];
    if ((Step % 3) == 0)
      Doc += CodeBlockTemplates[Step % 2];
    if ((Step % 2) == 0)
      Doc += ListTemplates[Step % 2];
    if ((Step % 5) == 0)
      Doc += BlockQuoteTemplates[0];
    ++Step;
  }
  return Doc;
}

static std::string generateProseDocument(size_t TargetSizeBytes) {
  static const char *const ProseTemplates[] = {
      "Lorem ipsum dolor sit amet, consectetur adipiscing elit, sed do eiusmod "
      "tempor incididunt ut labore et dolore magna aliqua. Ut enim ad minim "
      "veniam, quis nostrud exercitation ullamco laboris nisi ut aliquip ex ea "
      "commodo consequat. Duis aute irure dolor in reprehenderit in voluptate "
      "velit esse cillum dolore eu fugiat nulla pariatur. Excepteur sint "
      "occaecat cupidatat non proident, sunt in culpa qui officia deserunt "
      "mollit anim id est laborum.\n\n",

      "Sed ut perspiciatis unde omnis iste natus error sit voluptatem "
      "accusantium doloremque laudantium, totam rem aperiam, eaque ipsa quae "
      "ab "
      "illo inventore veritatis et quasi architecto beatae vitae dicta sunt "
      "explicabo. Nemo enim ipsam voluptatem quia voluptas sit aspernatur aut "
      "odit aut fugit, sed quia consequuntur magni dolores eos qui ratione "
      "voluptatem sequi nesciunt.\n\n",
  };
  std::string Doc;
  Doc.reserve(TargetSizeBytes + 4096);
  size_t Step = 0;
  while (Doc.size() < TargetSizeBytes) {
    Doc += ProseTemplates[Step % 2];
    ++Step;
  }
  return Doc;
}

//===----------------------------------------------------------------------===//
// Parameterized Workload Benchmarks
//===----------------------------------------------------------------------===//

static void BM_Parse_DenseLists(benchmark::State &State) {
  size_t SizeBytes = State.range(0);
  std::string DocText = generateDenseListDocument(SizeBytes);
  StringRef Buffer(DocText);
  for (auto _ : State) {
    Document Doc = parseMarkdown(Buffer);
    benchmark::DoNotOptimize(Doc.size());
  }
  State.SetBytesProcessed(State.iterations() * Buffer.size());
}
BENCHMARK(BM_Parse_DenseLists)
    ->Arg(64 * 1024)
    ->Arg(1024 * 1024)
    ->Arg(10 * 1024 * 1024)
    ->Arg(50 * 1024 * 1024);

static void BM_Parse_InlineDense(benchmark::State &State) {
  size_t SizeBytes = State.range(0);
  std::string DocText = generateInlineDenseDocument(SizeBytes);
  StringRef Buffer(DocText);
  for (auto _ : State) {
    Document Doc = parseMarkdown(Buffer);
    benchmark::DoNotOptimize(Doc.size());
  }
  State.SetBytesProcessed(State.iterations() * Buffer.size());
}
BENCHMARK(BM_Parse_InlineDense)
    ->Arg(64 * 1024)
    ->Arg(1024 * 1024)
    ->Arg(10 * 1024 * 1024)
    ->Arg(50 * 1024 * 1024);

static void BM_Parse_TechnicalDoc(benchmark::State &State) {
  size_t SizeBytes = State.range(0);
  std::string DocText = generateTechnicalDocDocument(SizeBytes);
  StringRef Buffer(DocText);
  for (auto _ : State) {
    Document Doc = parseMarkdown(Buffer);
    benchmark::DoNotOptimize(Doc.size());
  }
  State.SetBytesProcessed(State.iterations() * Buffer.size());
}
BENCHMARK(BM_Parse_TechnicalDoc)
    ->Arg(64 * 1024)
    ->Arg(1024 * 1024)
    ->Arg(10 * 1024 * 1024)
    ->Arg(50 * 1024 * 1024);

static void BM_Parse_Prose(benchmark::State &State) {
  size_t SizeBytes = State.range(0);
  std::string DocText = generateProseDocument(SizeBytes);
  StringRef Buffer(DocText);
  for (auto _ : State) {
    Document Doc = parseMarkdown(Buffer);
    benchmark::DoNotOptimize(Doc.size());
  }
  State.SetBytesProcessed(State.iterations() * Buffer.size());
}
BENCHMARK(BM_Parse_Prose)
    ->Arg(64 * 1024)
    ->Arg(1024 * 1024)
    ->Arg(10 * 1024 * 1024)
    ->Arg(50 * 1024 * 1024);

static void BM_PreorderIteratorTraversal(benchmark::State &State) {
  std::string DocText = generateTechnicalDocDocument(1024 * 1024);
  StringRef Buffer(DocText);
  Document Doc = parseMarkdown(Buffer);

  for (auto _ : State) {
    size_t NodeCount = 0;
    for (const Entry &E : Doc) {
      EntryKind K = E.Kind;
      benchmark::DoNotOptimize(K);
      ++NodeCount;
    }
    benchmark::DoNotOptimize(NodeCount);
  }
  State.SetBytesProcessed(State.iterations() * Buffer.size());
}
BENCHMARK(BM_PreorderIteratorTraversal);

BENCHMARK_MAIN();

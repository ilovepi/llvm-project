//===-- MarkdownTest.cpp - Markdown unit tests ------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/Markdown/Markdown.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/raw_ostream.h"
#include "gtest/gtest.h"
#include <string>
#include <vector>

using namespace llvm;
using namespace llvm::markdown;

namespace {

//==============================================================================
// Tier 1: Public API Surface & Container Semantics
//==============================================================================

TEST(MarkdownAPITest, DocumentMoveSemantics) {
  Document Doc1 = parseMarkdown("# Title\n\nParagraph text.\n");
  ASSERT_FALSE(Doc1.empty());
  size_t Size1 = Doc1.size();

  Document Doc2 = std::move(Doc1);
  EXPECT_EQ(Doc2.size(), Size1);
  EXPECT_FALSE(Doc2.empty());
}

TEST(MarkdownAPITest, StreamEnumeration) {
  StringRef Input = "# Main Heading\n\n"
                    "Paragraph containing *emphasis* and `code`.\n\n"
                    "- List item one\n"
                    "- List item two\n";

  Document Doc = parseMarkdown(Input);
  ASSERT_FALSE(Doc.empty());

  std::vector<Kind> VisitedKinds;
  for (const Entry &E : Doc) {
    VisitedKinds.push_back(E.Kind);
  }

  ASSERT_FALSE(VisitedKinds.empty());
  EXPECT_EQ(VisitedKinds.front(), Kind::Document);

  auto HasKind = [&](Kind K) {
    return std::find(VisitedKinds.begin(), VisitedKinds.end(), K) !=
           VisitedKinds.end();
  };

  EXPECT_TRUE(HasKind(Kind::Heading));
  EXPECT_TRUE(HasKind(Kind::Paragraph));
  EXPECT_TRUE(HasKind(Kind::Emphasis));
  EXPECT_TRUE(HasKind(Kind::Code));
  EXPECT_TRUE(HasKind(Kind::ListItem));
}

TEST(MarkdownAPITest, NodeAccessorInvariants) {
  StringRef Input = "# Heading Level 3 ###\n\n```cpp\nint x = 42;\n```\n";
  Document Doc = parseMarkdown(Input);

  EXPECT_EQ(Doc.getSource(), Input);
  EXPECT_EQ(Doc.entries().size(), Doc.size());

  ASSERT_GE(Doc.size(), 3u);
  EXPECT_TRUE(isa<Kind::Document>(Doc[0]));

  const Entry &H = Doc[1];
  EXPECT_TRUE(isa<Kind::Heading>(H));
  EXPECT_EQ(Doc.getHeading(H).Level, 1u);
  EXPECT_EQ(Doc.getText(Doc.getHeading(H).Text), "Heading Level 3");
  EXPECT_FALSE(Doc.getHeading(H).Text.empty());
  EXPECT_EQ(Doc.getHeading(H).Text.size(),
            Doc.getText(Doc.getHeading(H).Text).size());

  const Entry &CodeB = Doc[2];
  EXPECT_TRUE(isa<Kind::CodeBlock>(CodeB));
  EXPECT_EQ(Doc.getCodeBlock(CodeB).Language, "cpp");
  EXPECT_EQ(Doc.getText(Doc.getCodeBlock(CodeB).Code), "int x = 42;\n");
}

TEST(MarkdownAPITest, IsaKindChecks) {
  StringRef Input = "# Heading\n\nParagraph\n\n- List item\n";
  Document Doc = parseMarkdown(Input);

  ASSERT_GE(Doc.size(), 4u);
  EXPECT_TRUE(isa<Kind::Heading>(Doc[1]));
  EXPECT_FALSE(isa<Kind::Paragraph>(Doc[1]));
  EXPECT_TRUE((isa<Kind::Heading, Kind::Paragraph>(Doc[1])));

  EXPECT_TRUE(isa<Kind::Paragraph>(Doc[2]));
  EXPECT_FALSE(isa<Kind::Heading>(Doc[2]));

  EXPECT_TRUE(isa<Kind::ListItem>(Doc[3]));
  EXPECT_FALSE(isa<Kind::Heading>(Doc[3]));

  // Pointer overloads
  EXPECT_TRUE(isa<Kind::Heading>(&Doc[1]));
  EXPECT_FALSE(isa<Kind::Paragraph>(&Doc[1]));

  // Member helper
  EXPECT_TRUE(Doc[1].isa<Kind::Heading>());
  EXPECT_TRUE((Doc[1].isa<Kind::Heading, Kind::Paragraph>()));
}

TEST(MarkdownAPITest, ListItemIteration) {
  StringRef Input = "- Item A\n"
                    "- Item B\n"
                    "- Item C\n";
  Document Doc = parseMarkdown(Input);

  std::vector<std::string> Items;
  for (const Entry &E : Doc) {
    if (isa<Kind::ListItem>(E)) {
      Items.push_back(Doc.getText(Doc.getListItem(E).Text).str());
    }
  }

  ASSERT_EQ(Items.size(), 3u);
  EXPECT_EQ(Items[0], "Item A");
  EXPECT_EQ(Items[1], "Item B");
  EXPECT_EQ(Items[2], "Item C");
}

//==============================================================================
// Tier 2: Block Containers & Structural Syntax
//==============================================================================

TEST(MarkdownBlockTest, MultiLevelHeadingsH1ThroughH6) {
  StringRef Input = "# H1 Title\n\n"
                    "## H2 Title\n\n"
                    "### H3 Title\n\n"
                    "#### H4 Title\n\n"
                    "##### H5 Title\n\n"
                    "###### H6 Title\n";
  Document Doc = parseMarkdown(Input);

  unsigned Level = 1;
  for (const Entry &E : Doc) {
    if (isa<Kind::Heading>(E)) {
      EXPECT_EQ(Doc.getHeading(E).Level, Level);
      std::string ExpectedTitle = ("H" + Twine(Level) + " Title").str();
      EXPECT_EQ(Doc.getText(Doc.getHeading(E).Text), ExpectedTitle);
      ++Level;
    }
  }
  EXPECT_EQ(Level, 7u);
}

TEST(MarkdownBlockTest, InvalidHeadingLevelH7Rejection) {
  StringRef Input = "####### Seven Hashes Is Paragraph\n";
  Document Doc = parseMarkdown(Input);

  ASSERT_GE(Doc.size(), 2u);
  EXPECT_TRUE(isa<Kind::Paragraph>(Doc[1]));
  EXPECT_EQ(Doc.getText(Doc[1].TextSpan), "####### Seven Hashes Is Paragraph");
}

TEST(MarkdownBlockTest, HeadingsWithTrailingClosingHashes) {
  StringRef Input = "## Heading With Closing Hashes ####\n\n"
                    "### Heading With Suffix Spaces ###   \n";
  Document Doc = parseMarkdown(Input);

  std::vector<std::pair<unsigned, std::string>> Headings;
  for (const Entry &E : Doc) {
    if (isa<Kind::Heading>(E)) {
      Headings.push_back(
          {Doc.getHeading(E).Level, Doc.getText(Doc.getHeading(E).Text).str()});
    }
  }

  ASSERT_EQ(Headings.size(), 2u);
  EXPECT_EQ(Headings[0].first, 2u);
  EXPECT_EQ(Headings[0].second, "Heading With Closing Hashes");
  EXPECT_EQ(Headings[1].first, 3u);
  EXPECT_EQ(Headings[1].second, "Heading With Suffix Spaces");
}

TEST(MarkdownBlockTest, HeadingWithoutSpaceAfterHashTreatedAsParagraph) {
  StringRef Input = "#NoSpaceHeading\n";
  Document Doc = parseMarkdown(Input);

  ASSERT_GE(Doc.size(), 2u);
  EXPECT_TRUE(isa<Kind::Paragraph>(Doc[1]));
  EXPECT_EQ(Doc.getText(Doc[1].TextSpan), "#NoSpaceHeading");
}

TEST(MarkdownBlockTest, CodeFencesBacktickAndTilde) {
  StringRef Input = "```cpp\n"
                    "void foo() {}\n"
                    "```\n\n"
                    "~~~python\n"
                    "def bar(): pass\n"
                    "~~~\n";
  Document Doc = parseMarkdown(Input);

  std::vector<std::pair<std::string, std::string>> Blocks;
  for (const Entry &E : Doc) {
    if (isa<Kind::CodeBlock>(E)) {
      Blocks.push_back({Doc.getCodeBlock(E).Language.str(),
                        Doc.getText(Doc.getCodeBlock(E).Code).str()});
    }
  }

  ASSERT_EQ(Blocks.size(), 2u);
  EXPECT_EQ(Blocks[0].first, "cpp");
  EXPECT_EQ(Blocks[0].second, "void foo() {}\n");
  EXPECT_EQ(Blocks[1].first, "python");
  EXPECT_EQ(Blocks[1].second, "def bar(): pass\n");
}

TEST(MarkdownBlockTest, CodeBlockProtectsMarkdownTokens) {
  StringRef Input = "```markdown\n"
                    "# Not A Heading\n"
                    "*not emphasis*\n"
                    "[not a link](http://fake.url)\n"
                    "```\n";
  Document Doc = parseMarkdown(Input);

  ASSERT_EQ(Doc.CodeBlocks.size(), 1u);
  EXPECT_EQ(Doc.getText(Doc.CodeBlocks[0].Code),
            "# Not A Heading\n*not emphasis*\n[not a link](http://fake.url)\n");
}

TEST(MarkdownBlockTest, BlockQuotesSingleAndMultiLine) {
  StringRef Input = "> Line 1 quote\n"
                    "> Line 2 quote\n";
  Document Doc = parseMarkdown(Input);

  std::vector<std::string> Quotes;
  for (const Entry &E : Doc) {
    if (isa<Kind::BlockQuote>(E)) {
      Quotes.push_back(Doc.getText(E.TextSpan).str());
    }
  }
  ASSERT_EQ(Quotes.size(), 2u);
  EXPECT_EQ(Quotes[0], "Line 1 quote");
  EXPECT_EQ(Quotes[1], "Line 2 quote");
}

TEST(MarkdownBlockTest, NestedBlockQuotesMultiLevel) {
  StringRef Input = ">>> Deeply nested quote\n";
  Document Doc = parseMarkdown(Input);

  size_t QuoteCount = 0;
  for (const Entry &E : Doc) {
    if (isa<Kind::BlockQuote>(E)) {
      ++QuoteCount;
      EXPECT_EQ(Doc.getText(E.TextSpan), "Deeply nested quote");
    }
  }
  EXPECT_EQ(QuoteCount, 3u);
}

TEST(MarkdownBlockTest, MixedOrderedAndUnorderedLists) {
  StringRef Input = "- Bullet item 1\n"
                    "- Bullet item 2\n\n"
                    "1. Ordered item 1\n"
                    "2. Ordered item 2\n";
  Document Doc = parseMarkdown(Input);

  std::vector<std::pair<bool, std::string>> Items;
  for (const Entry &E : Doc) {
    if (isa<Kind::ListItem>(E)) {
      Items.push_back({Doc.getListItem(E).isOrdered(),
                       Doc.getText(Doc.getListItem(E).Text).str()});
    }
  }

  ASSERT_EQ(Items.size(), 4u);
  EXPECT_FALSE(Items[0].first);
  EXPECT_EQ(Items[0].second, "Bullet item 1");
  EXPECT_FALSE(Items[1].first);
  EXPECT_EQ(Items[1].second, "Bullet item 2");
  EXPECT_TRUE(Items[2].first);
  EXPECT_EQ(Items[2].second, "Ordered item 1");
  EXPECT_TRUE(Items[3].first);
  EXPECT_EQ(Items[3].second, "Ordered item 2");
}

TEST(MarkdownBlockTest, ParagraphMergingAndInterruption) {
  StringRef Input = "First line of paragraph.\n"
                    "Second line of same paragraph.\n\n"
                    "Third line after blank is new paragraph.\n";
  Document Doc = parseMarkdown(Input);

  std::vector<std::string> Paras;
  for (const Entry &E : Doc) {
    if (isa<Kind::Paragraph>(E)) {
      Paras.push_back(Doc.getText(E.TextSpan).str());
    }
  }

  ASSERT_EQ(Paras.size(), 2u);
  EXPECT_EQ(Paras[0],
            "First line of paragraph.\nSecond line of same paragraph.");
  EXPECT_EQ(Paras[1], "Third line after blank is new paragraph.");
}

//==============================================================================
// Tier 3: Additional Non-HTML Block Syntax (Thematic Breaks, Setext, Lists)
//==============================================================================

TEST(MarkdownExtendedBlockTest, ThematicBreakVariations) {
  StringRef Input = "---\n\n"
                    "***\n\n"
                    "___\n\n"
                    "- - -\n\n"
                    "*  *  *\n";
  Document Doc = parseMarkdown(Input);

  size_t BreakCount = 0;
  for (const Entry &E : Doc) {
    if (isa<Kind::ThematicBreak>(E))
      ++BreakCount;
  }
  EXPECT_EQ(BreakCount, 5u);
}

TEST(MarkdownExtendedBlockTest, SetextHeadingsLevel1And2) {
  StringRef Input = "Setext Heading Level 1\n"
                    "======================\n\n"
                    "Setext Heading Level 2\n"
                    "----------------------\n";
  Document Doc = parseMarkdown(Input);

  std::vector<std::pair<unsigned, std::string>> Headings;
  for (const Entry &E : Doc) {
    if (isa<Kind::Heading>(E)) {
      Headings.push_back(
          {Doc.getHeading(E).Level, Doc.getText(Doc.getHeading(E).Text).str()});
    }
  }

  ASSERT_EQ(Headings.size(), 2u);
  EXPECT_EQ(Headings[0].first, 1u);
  EXPECT_EQ(Headings[0].second, "Setext Heading Level 1");
  EXPECT_EQ(Headings[1].first, 2u);
  EXPECT_EQ(Headings[1].second, "Setext Heading Level 2");
}

TEST(MarkdownExtendedBlockTest, IndentedCodeBlocks) {
  StringRef Input = "Paragraph\n\n"
                    "    int x = 10;\n"
                    "    int y = 20;\n\n"
                    "After code\n";
  Document Doc = parseMarkdown(Input);

  ASSERT_EQ(Doc.CodeBlocks.size(), 1u);
  EXPECT_EQ(Doc.getText(Doc.CodeBlocks[0].Code),
            "    int x = 10;\n    int y = 20;\n");
}

TEST(MarkdownExtendedBlockTest, TightVsLooseLists) {
  StringRef TightInput = "- Item 1\n- Item 2\n";
  Document DocTight = parseMarkdown(TightInput);
  ASSERT_EQ(DocTight.ListItems.size(), 2u);
  EXPECT_FALSE(DocTight.ListItems[0].isLoose());
  EXPECT_FALSE(DocTight.ListItems[1].isLoose());

  StringRef LooseInput = "- Item 1\n\n- Item 2\n";
  Document DocLoose = parseMarkdown(LooseInput);
  ASSERT_EQ(DocLoose.ListItems.size(), 2u);
  EXPECT_TRUE(DocLoose.ListItems[1].isLoose());
}

TEST(MarkdownExtendedBlockTest, GFMTaskListItems) {
  StringRef Input = "- [ ] Incomplete task\n"
                    "- [x] Completed task\n";
  Document Doc = parseMarkdown(Input);

  ASSERT_EQ(Doc.ListItems.size(), 2u);
  EXPECT_TRUE(Doc.ListItems[0].isTask());
  EXPECT_FALSE(Doc.ListItems[0].isChecked());
  EXPECT_EQ(Doc.getText(Doc.ListItems[0].Text), "Incomplete task");

  EXPECT_TRUE(Doc.ListItems[1].isTask());
  EXPECT_TRUE(Doc.ListItems[1].isChecked());
  EXPECT_EQ(Doc.getText(Doc.ListItems[1].Text), "Completed task");
}

//==============================================================================
// Tier 4: CommonMark Specification Flanking & Delimiter Rules
//==============================================================================

TEST(MarkdownSpecFlankingTest, IntraWordUnderscoresIgnored) {
  StringRef Input = "foo_bar_baz is not emphasis\n";
  Document Doc = parseMarkdown(Input);

  for (const Entry &E : Doc) {
    EXPECT_FALSE((isa<Kind::Emphasis, Kind::Strong>(E)));
  }
}

TEST(MarkdownSpecFlankingTest, WordBoundaryUnderscoresFormEmphasis) {
  StringRef Input = "hello _world_ test\n";
  Document Doc = parseMarkdown(Input);

  bool FoundEm = false;
  for (const Entry &E : Doc) {
    if (isa<Kind::Emphasis>(E)) {
      FoundEm = true;
      EXPECT_EQ(Doc.getText(E.TextSpan), "world");
    }
  }
  EXPECT_TRUE(FoundEm);
}

TEST(MarkdownSpecDelimiterRunTest, CombinedBoldAndItalicRuleOfThree) {
  StringRef Input = "***bold and italic***\n";
  Document Doc = parseMarkdown(Input);

  bool FoundStrong = false;
  bool FoundEm = false;
  for (const Entry &E : Doc) {
    if (isa<Kind::Strong>(E))
      FoundStrong = true;
    if (isa<Kind::Emphasis>(E))
      FoundEm = true;
  }
  EXPECT_TRUE(FoundStrong);
  EXPECT_TRUE(FoundEm);
}

TEST(MarkdownSpecDelimiterRunTest, NestedItalicInsideBold) {
  StringRef Input = "**bold and *italic* text**\n";
  Document Doc = parseMarkdown(Input);

  bool HasStrong = false;
  bool HasItalic = false;
  for (const Entry &E : Doc) {
    if (isa<Kind::Strong>(E)) {
      HasStrong = true;
      EXPECT_EQ(Doc.getText(E.TextSpan), "bold and *italic* text");
    }
    if (isa<Kind::Emphasis>(E)) {
      HasItalic = true;
      EXPECT_EQ(Doc.getText(E.TextSpan), "italic");
    }
  }
  EXPECT_TRUE(HasStrong);
  EXPECT_TRUE(HasItalic);
}

TEST(MarkdownSpecDelimiterRunTest, GFMStrikethrough) {
  StringRef Input = "This is ~~strikethrough text~~ here\n";
  Document Doc = parseMarkdown(Input);

  bool FoundStrike = false;
  for (const Entry &E : Doc) {
    if (isa<Kind::Strikethrough>(E)) {
      FoundStrike = true;
      EXPECT_EQ(Doc.getText(E.TextSpan), "strikethrough text");
    }
  }
  EXPECT_TRUE(FoundStrike);
}

TEST(MarkdownSpecPrecedenceTest, CodeSpansProtectAllMarkdownTokens) {
  StringRef Input = "`*not em* and [not link](url)`\n";
  Document Doc = parseMarkdown(Input);

  bool FoundCode = false;
  for (const Entry &E : Doc) {
    if (isa<Kind::Code>(E)) {
      FoundCode = true;
      EXPECT_EQ(Doc.getText(E.TextSpan), "*not em* and [not link](url)");
    }
  }
  EXPECT_TRUE(FoundCode);
}

TEST(MarkdownSpecPrecedenceTest, BackslashEscapesProtectDelimiters) {
  StringRef Input = "\\*not emphasis\\* and \\[not link\\]\n";
  Document Doc = parseMarkdown(Input);

  for (const Entry &E : Doc) {
    EXPECT_FALSE((isa<Kind::Emphasis, Kind::Link>(E)));
  }
}

TEST(MarkdownSpecPrecedenceTest, UnclosedDelimitersTreatedAsPlaintext) {
  StringRef Input = "This *unclosed delimiter should not crash\n";
  Document Doc = parseMarkdown(Input);

  for (const Entry &E : Doc) {
    EXPECT_FALSE(isa<Kind::Emphasis>(E));
  }
}

//==============================================================================
// Tier 5: Compiler Workflows & Traversal
//==============================================================================

TEST(MarkdownWorkflowTest, TableOfContentsExtractor) {
  StringRef Input = "# Introduction\n\n"
                    "## Architecture Overview\n\n"
                    "### Memory Model\n\n"
                    "## Benchmark Results\n";
  Document Doc = parseMarkdown(Input);

  struct TOCEntry {
    unsigned Level;
    std::string Title;
  };
  std::vector<TOCEntry> TOC;

  for (const Entry &E : Doc) {
    if (isa<Kind::Heading>(E)) {
      TOC.push_back(
          {Doc.getHeading(E).Level, Doc.getText(Doc.getHeading(E).Text).str()});
    }
  }

  ASSERT_EQ(TOC.size(), 4u);
  EXPECT_EQ(TOC[0].Level, 1u);
  EXPECT_EQ(TOC[0].Title, "Introduction");
  EXPECT_EQ(TOC[1].Level, 2u);
  EXPECT_EQ(TOC[1].Title, "Architecture Overview");
  EXPECT_EQ(TOC[2].Level, 3u);
  EXPECT_EQ(TOC[2].Title, "Memory Model");
  EXPECT_EQ(TOC[3].Level, 2u);
  EXPECT_EQ(TOC[3].Title, "Benchmark Results");
}

TEST(MarkdownWorkflowTest, CodeFenceLanguageHarvester) {
  StringRef Input = "```cpp\n"
                    "int a = 1;\n"
                    "```\n\n"
                    "```python\n"
                    "b = 2\n"
                    "```\n\n"
                    "```rust\n"
                    "let c = 3;\n"
                    "```\n";
  Document Doc = parseMarkdown(Input);

  std::vector<std::string> Languages;
  for (const Entry &E : Doc) {
    if (isa<Kind::CodeBlock>(E)) {
      Languages.push_back(Doc.getCodeBlock(E).Language.str());
    }
  }

  ASSERT_EQ(Languages.size(), 3u);
  EXPECT_EQ(Languages[0], "cpp");
  EXPECT_EQ(Languages[1], "python");
  EXPECT_EQ(Languages[2], "rust");
}

TEST(MarkdownWorkflowTest, HyperlinkTargetHarvester) {
  StringRef Input =
      "Check [LLVM](https://llvm.org) and <https://clang.llvm.org>\n";
  Document Doc = parseMarkdown(Input);

  std::vector<std::string> URLs;
  for (const Entry &E : Doc) {
    if (isa<Kind::Link>(E)) {
      URLs.push_back(Doc.getText(Doc.getLink(E).Url).str());
    }
  }

  ASSERT_EQ(URLs.size(), 2u);
  EXPECT_EQ(URLs[0], "https://llvm.org");
  EXPECT_EQ(URLs[1], "https://clang.llvm.org");
}

TEST(MarkdownWorkflowTest, CustomPlaintextFlattener) {
  StringRef Input = "Paragraph with `code` and **strong** formatting.\n";
  Document Doc = parseMarkdown(Input);

  std::string Flat;
  for (const Entry &E : Doc) {
    if (isa<Kind::Text, Kind::Code>(E)) {
      Flat += Doc.getText(E.TextSpan).str();
    }
  }

  EXPECT_FALSE(Flat.empty());
}

//==============================================================================
// Tier 6: Format & Diagnostics Fidelity
//==============================================================================

TEST(MarkdownFunctionalTest, ComplexMultiSectionDocument) {
  StringRef Input = "# LLVM Compiler\n\n"
                    "Introductory paragraph with *italic* text.\n\n"
                    "## Components\n\n"
                    "- Clang C++ frontend\n"
                    "- LLD high-speed linker\n\n"
                    "```llvm\ndefine i32 @main() { ret i32 0 }\n```\n";
  Document Doc = parseMarkdown(Input);
  EXPECT_FALSE(Doc.empty());
}

TEST(MarkdownFunctionalTest, EmptyAndMalformedInputs) {
  Document DocEmpty = parseMarkdown("");
  EXPECT_TRUE(DocEmpty.empty());

  Document DocSpaces = parseMarkdown("   \n\n\t\t\n");
  EXPECT_EQ(DocSpaces.size(), 1u); // Document entry only
}

TEST(MarkdownFunctionalTest, CRLFWindowsLineEndings) {
  StringRef Input = "# Heading\r\n\r\nLine 1\r\nLine 2\r\n";
  Document Doc = parseMarkdown(Input);

  ASSERT_GE(Doc.size(), 3u);
  EXPECT_TRUE(isa<Kind::Heading>(Doc[1]));
  EXPECT_EQ(Doc.getText(Doc.getHeading(Doc[1]).Text), "Heading");

  EXPECT_TRUE(isa<Kind::Paragraph>(Doc[2]));
  EXPECT_EQ(Doc.getText(Doc[2].TextSpan), "Line 1\r\nLine 2");
}

TEST(MarkdownFunctionalTest, LeadingAndTrailingWhitespaceResilience) {
  StringRef Input =
      "   # Indented Heading   \n\n   Paragraph with spaces.   \n";
  Document Doc = parseMarkdown(Input);

  ASSERT_GE(Doc.size(), 3u);
  EXPECT_TRUE(isa<Kind::Heading>(Doc[1]));
  EXPECT_EQ(Doc.getText(Doc.getHeading(Doc[1]).Text), "Indented Heading");

  EXPECT_TRUE(isa<Kind::Paragraph>(Doc[2]));
  EXPECT_EQ(Doc.getText(Doc[2].TextSpan), "Paragraph with spaces.");
}

TEST(MarkdownFunctionalTest, IndentedBlockInlineElementsAndUTF8) {
  StringRef Input = "   # Heading `code`\n"
                    "  - List *em* café\n"
                    "  > Quote [link](https://llvm.org/)\n";
  Document Doc = parseMarkdown(Input);

  std::vector<std::string> Codes, Emphases, Links;
  for (const auto &E : Doc.entries()) {
    if (isa<Kind::Code>(E))
      Codes.push_back(Doc.getText(E).str());
    else if (isa<Kind::Emphasis>(E))
      Emphases.push_back(Doc.getText(E).str());
    else if (isa<Kind::Link>(E))
      Links.push_back(Doc.getText(Doc.getLink(E).Url).str());
  }

  ASSERT_EQ(Codes.size(), 1u);
  EXPECT_EQ(Codes[0], "code");
  ASSERT_EQ(Emphases.size(), 1u);
  EXPECT_EQ(Emphases[0], "em");
  ASSERT_EQ(Links.size(), 1u);
  EXPECT_EQ(Links[0], "https://llvm.org/");
}

//==============================================================================
// Tier 7: Stress & Boundary Tests
//==============================================================================

TEST(MarkdownStressTest, DeepDocumentTenThousandLines) {
  std::string BigInput;
  BigInput.reserve(10000 * 40);
  for (int i = 0; i < 10000; ++i) {
    BigInput +=
        "- List item with `inline code` index " + std::to_string(i) + "\n";
  }

  Document Doc = parseMarkdown(BigInput);
  EXPECT_FALSE(Doc.empty());
  EXPECT_GT(Doc.size(), 10000u);
}

TEST(MarkdownStressTest, DeepDocumentOneHundredThousandLines) {
  std::string BigInput;
  BigInput.reserve(100000 * 20);
  for (int i = 0; i < 100000; ++i) {
    BigInput += "Line " + std::to_string(i) + "\n";
  }

  Document Doc = parseMarkdown(BigInput);
  EXPECT_FALSE(Doc.empty());
}

TEST(MarkdownStressTest, SingleCharacterDocumentPermutations) {
  const char *Permutations[] = {"#", "`", "~",  ">",  "-",  "*", "+",
                                "[", "<", "\\", "\n", "\r", " "};
  for (const char *P : Permutations) {
    Document Doc = parseMarkdown(P);
    (void)Doc;
  }
}

} // namespace

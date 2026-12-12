//===-- Markdown.cpp - Markdown library implementation -------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Implementation of the Markdown lexical scanner and AST visitor utilities.
///
//===----------------------------------------------------------------------===//

#include "llvm/Markdown/Markdown.h"
#include "llvm/ADT/StringExtras.h"

namespace llvm {
namespace markdown {

namespace scanner {

const char *scanDelimBulk(const char *P, const char *End) {
  while (P + Block256::Size <= End) {
    uint32_t Mask =
        Block256::createMask(P, [](char C) { return LLVM_MD_IS_SPECIAL(C); })
            .toBitmask();
    if (LLVM_UNLIKELY(Mask))
      return P + llvm::countr_zero(Mask);
    P += Block256::Size;
  }
  while (P < End && !isInlineDelim(*P))
    ++P;
  return P;
}

} // namespace scanner

void Document::print(raw_ostream &OS) const {
  if (Entries.empty()) {
    OS << "Empty Document\n";
    return;
  }

  for (const Entry &E : Entries) {
    switch (E.Kind) {
    case Kind::Document:
      OS << "Document\n";
      break;
    case Kind::Heading: {
      const Heading &H = getHeading(E);
      OS << "Heading (Level " << static_cast<unsigned>(H.Level) << ") \""
         << getText(H.Text) << "\"\n";
      break;
    }
    case Kind::Paragraph:
      OS << "Paragraph \"" << getText(E.TextSpan) << "\"\n";
      break;
    case Kind::BlockQuote:
      OS << "BlockQuote \"" << getText(E.TextSpan) << "\"\n";
      break;
    case Kind::CodeBlock: {
      const CodeBlock &CB = getCodeBlock(E);
      OS << "CodeBlock";
      if (!CB.Language.empty())
        OS << " Language: " << CB.Language;
      OS << "\n";
      break;
    }
    case Kind::List:
      OS << "List\n";
      break;
    case Kind::ListItem: {
      const ListItem &LI = getListItem(E);
      OS << "ListItem";
      if (LI.isTask())
        OS << (LI.isChecked() ? " [x]" : " [ ]");
      OS << " \"" << getText(LI.Text) << "\"\n";
      break;
    }
    case Kind::ThematicBreak:
      OS << "ThematicBreak\n";
      break;
    case Kind::Text:
      OS << "Text \"" << getText(E.TextSpan) << "\"\n";
      break;
    case Kind::Emphasis:
      OS << "Emphasis \"" << getText(E.TextSpan) << "\"\n";
      break;
    case Kind::Strong:
      OS << "Strong \"" << getText(E.TextSpan) << "\"\n";
      break;
    case Kind::Strikethrough:
      OS << "Strikethrough \"" << getText(E.TextSpan) << "\"\n";
      break;
    case Kind::Code:
      OS << "Code \"" << getText(E.TextSpan) << "\"\n";
      break;
    case Kind::Link: {
      const Link &L = getLink(E);
      OS << "Link \"" << getText(L.Text) << "\" -> \"" << getText(L.Url)
         << "\"\n";
      break;
    }
    }
  }
}

void Document::dump() const { print(errs()); }

} // namespace markdown
} // namespace llvm

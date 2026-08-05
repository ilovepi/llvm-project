//===-- llvm/Markdown/Markdown.h - Markdown library ------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
///
/// \file
/// This file declares the basic placeholder API for the Markdown library.
///
//===----------------------------------------------------------------------===//

#ifndef LLVM_MARKDOWN_MARKDOWN_H
#define LLVM_MARKDOWN_MARKDOWN_H

#include "llvm/ADT/StringRef.h"

namespace llvm {
class raw_ostream;

namespace markdown {

/// Placeholder API for rendering Markdown content.
void renderMarkdown(StringRef Input, raw_ostream &OS);

} // namespace markdown
} // namespace llvm

#endif // LLVM_MARKDOWN_MARKDOWN_H

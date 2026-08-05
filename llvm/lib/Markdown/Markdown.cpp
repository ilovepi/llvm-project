//===-- Markdown.cpp - Markdown implementation ----------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
///
/// \file
/// This file provides the implementation for the Markdown library.
///
//===----------------------------------------------------------------------===//

#include "llvm/Markdown/Markdown.h"
#include "llvm/Support/raw_ostream.h"

namespace llvm {
namespace markdown {

void renderMarkdown(StringRef Input, raw_ostream &OS) { OS << Input; }

} // namespace markdown
} // namespace llvm

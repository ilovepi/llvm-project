//===-- MarkdownTest.cpp - Markdown unit tests ----------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/Markdown/Markdown.h"
#include "llvm/Support/raw_ostream.h"
#include "gtest/gtest.h"
#include <string>

using namespace llvm;
using namespace llvm::markdown;

namespace {

TEST(MarkdownTest, BasicRender) {
  std::string Output;
  raw_string_ostream OS(Output);
  renderMarkdown("hello markdown", OS);
  EXPECT_EQ(Output, "hello markdown");
}

} // namespace

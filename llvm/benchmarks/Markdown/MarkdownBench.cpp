//===-- MarkdownBench.cpp - Markdown benchmarks ---------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "benchmark/benchmark.h"
#include "llvm/Markdown/Markdown.h"
#include "llvm/Support/raw_ostream.h"
#include <string>

using namespace llvm;
using namespace llvm::markdown;

static void BM_RenderMarkdown(benchmark::State &state) {
  std::string Input = "# Header\n\nSome paragraph text.";
  for (auto _ : state) {
    std::string Output;
    raw_string_ostream OS(Output);
    renderMarkdown(Input, OS);
  }
}
BENCHMARK(BM_RenderMarkdown);

BENCHMARK_MAIN();

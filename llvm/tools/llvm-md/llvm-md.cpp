//===-- llvm-md.cpp - LLVM Markdown Command-Line Utility -----------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Standalone single-threaded command-line utility for parsing Markdown
/// documents, measuring real file parse latency and throughput, and dumping
/// Clang-style ASTs.
///
//===----------------------------------------------------------------------===//

#include "llvm/Markdown/Markdown.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"
#include <chrono>

using namespace llvm;
using namespace llvm::markdown;

static cl::opt<std::string> InputFilename(cl::Positional,
                                          cl::desc("<input markdown file>"),
                                          cl::init("-"));

static cl::opt<bool> DumpAST("dump-ast",
                             cl::desc("Print the Clang-style AST dump"),
                             cl::init(false));

static cl::opt<bool>
    BenchMode("bench", cl::desc("Measure exact parse latency and throughput"),
              cl::init(true));

static cl::opt<unsigned> GenerateMB(
    "generate-mb",
    cl::desc("Generate a realistic markdown file of N megabytes to --output"),
    cl::init(0));

static cl::opt<std::string>
    OutputFilename("o", cl::desc("Output file path for generated document"),
                   cl::value_desc("filename"), cl::init(""));

static void generateRealisticDocumentFile(StringRef Path, size_t TargetBytes) {
  static const char *const Templates[] = {
      "# Section Overview and Compiler Architecture\n\n"
      "The LLVM Project is a collection of modular and reusable compiler and "
      "toolchain technologies. This document specifies the AST memory layout, "
      "intrusive list traversal semantics, and parser throughput metrics.\n\n"
      "## Core Subsystem Requirements\n\n"
      "- Zero-copy memory references using `StringRef` spans\n"
      "- Arena allocated AST nodes with intrusive parent/sibling pointers\n"
      "- Stackless depth-first preorder tree traversal in O(1) space\n"
      "- Direct Clang AST dump formatting for diagnostic fidelity\n\n"
      "```cpp\n"
      "namespace llvm {\n"
      "void executePipeline(Module &M) {\n"
      "  PassManager PM;\n"
      "  PM.run(M);\n"
      "}\n"
      "}\n"
      "```\n\n"
      "> Important Note: All data structures strictly follow LLVM "
      "conventions.\n"
      "> C++ exceptions and RTTI are completely disabled across all "
      "translation units.\n\n"
      "Refer to [LLVM Documentation](https://llvm.org/docs/) for complete API "
      "references.\n\n"};

  std::error_code EC;
  raw_fd_ostream OS(Path, EC, sys::fs::OF_None);
  if (EC) {
    errs() << "Error opening " << Path << ": " << EC.message() << "\n";
    return;
  }

  size_t Written = 0;
  size_t TemplateLen = strlen(Templates[0]);
  while (Written < TargetBytes) {
    OS << Templates[0];
    Written += TemplateLen;
  }
  OS.flush();
  outs() << "Generated " << (Written / (1024 * 1024)) << " MB markdown file at "
         << Path << "\n";
}

int main(int argc, char **argv) {
  InitLLVM X(argc, argv);
  cl::ParseCommandLineOptions(
      argc, argv, "LLVM Markdown Parser and Performance Measurement Utility\n");

  if (GenerateMB > 0) {
    if (OutputFilename.empty()) {
      errs() << "Error: --generate-mb requires -o <filename>\n";
      return 1;
    }
    generateRealisticDocumentFile(OutputFilename,
                                  size_t(GenerateMB) * 1024 * 1024);
    return 0;
  }

  auto BufferOrErr = MemoryBuffer::getFileOrSTDIN(InputFilename);
  if (!BufferOrErr) {
    errs() << "Error reading " << InputFilename << ": "
           << BufferOrErr.getError().message() << "\n";
    return 1;
  }

  std::unique_ptr<MemoryBuffer> MB = std::move(*BufferOrErr);
  StringRef Content = MB->getBuffer();
  size_t SizeBytes = Content.size();

  outs() << "Input: " << InputFilename << " ("
         << (double(SizeBytes) / (1024.0 * 1024.0)) << " MB, " << SizeBytes
         << " bytes)\n";

  auto Start = std::chrono::high_resolution_clock::now();
  Document Doc = parseMarkdown(Content);
  auto End = std::chrono::high_resolution_clock::now();

  std::chrono::duration<double, std::milli> ElapsedMs = End - Start;
  double BestTimeMs = ElapsedMs.count();
  size_t TotalNodes = Doc.size();

  if (DumpAST) {
    Doc.print(outs());
  }

  if (BenchMode) {
    double BestTimeSec = BestTimeMs / 1000.0;
    double ThroughputGBs =
        (double(SizeBytes) / (1024.0 * 1024.0 * 1024.0)) / BestTimeSec;
    double ThroughputMBs =
        (double(SizeBytes) / (1024.0 * 1024.0)) / BestTimeSec;

    outs() << "--------------------------------------------------------\n";
    outs() << "Parse Latency (Single-Threaded): " << format("%.2f", BestTimeMs)
           << " ms\n";
    outs() << "Throughput: " << format("%.2f", ThroughputGBs) << " GB/s ("
           << format("%.2f", ThroughputMBs) << " MB/s)\n";
    outs() << "AST Nodes Created: " << TotalNodes << " nodes\n";
    outs() << "Document Buffer Memory: "
           << ((Doc.Entries.capacity() * sizeof(markdown::Entry)) /
               (1024 * 1024))
           << " MB\n";
    outs() << "--------------------------------------------------------\n";
  }

  return 0;
}

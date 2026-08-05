set(LLVM_LINK_COMPONENTS
  Markdown
  Support
  )

add_benchmark(MarkdownBench
  MarkdownBench.cpp
  )

set(LLVM_LINK_COMPONENTS
  Markdown
  Support
  )

add_llvm_unittest(MarkdownTests
  MarkdownTest.cpp
  )

add_llvm_component_library(LLVMMarkdown
  Markdown.cpp

  ADDITIONAL_HEADER_DIRS
  "${LLVM_MAIN_INCLUDE_DIR}/llvm/Markdown"

  LINK_COMPONENTS
    Support
)

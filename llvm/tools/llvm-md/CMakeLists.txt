set(LLVM_LINK_COMPONENTS
  Markdown
  Support
  )

add_llvm_tool(llvm-md
  llvm-md.cpp
  )

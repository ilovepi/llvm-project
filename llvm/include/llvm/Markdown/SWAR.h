//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Defines portable SIMD-Within-A-Register (SWAR) bit-manipulation routines and
/// byte broadcasting constants for fast text scanning.
///
//===----------------------------------------------------------------------===//

#ifndef LLVM_MARKDOWN_SWAR_H
#define LLVM_MARKDOWN_SWAR_H

#include "llvm/Support/Compiler.h"

#include <cstddef>
#include <cstdint>

namespace llvm {
namespace markdown {
namespace swar {

/// Mask value set in each matching byte (bit 7 set) for autovectorization.
inline constexpr uint8_t MatchByte = 0x80;

/// Repeated 8-bit broadcast pattern helper.
inline constexpr uint64_t broadcast(uint8_t B) {
  return 0x0101010101010101ULL * B;
}

/// Mask containing MSB (bit 7) set in each of the 8 bytes (0x8080808080808080).
inline constexpr uint64_t HighBits = 0x8080808080808080ULL;

/// Mask containing LSB (bit 0) set in each of the 8 bytes (0x0101010101010101).
inline constexpr uint64_t LowBits = 0x0101010101010101ULL;

/// Repeated newline character ('\n') across 8 bytes.
inline constexpr uint64_t RepeatedNewline = broadcast('\n');

/// Repeated ASCII lowercase conversion / space mask (0x2020202020202020).
inline constexpr uint64_t AsciiCaseBit = broadcast(0x20);

/// Repeated ASCII 'a' (0x6161616161616161).
inline constexpr uint64_t RepeatedCharA = broadcast('a');

/// Repeated ASCII ('z' + 1) (0x7B7B7B7B7B7B7B7B).
inline constexpr uint64_t RepeatedCharZPast = broadcast('z' + 1);

/// Detects if any byte in \p Word is equal to zero (Standard SWAR zero-byte
/// test). For each byte that was 0x00, bit 7 of that byte in the result is 1.
LLVM_ATTRIBUTE_ALWAYS_INLINE constexpr uint64_t hasZeroByte(uint64_t Word) {
  return (Word - LowBits) & ~Word & HighBits;
}

/// Detects if any byte in \p Word matches the target byte broadcast \p
/// TargetMask. Returns a mask with bit 7 set for each matching byte position.
LLVM_ATTRIBUTE_ALWAYS_INLINE constexpr uint64_t
matchBytes(uint64_t Word, uint64_t TargetMask) {
  return hasZeroByte(Word ^ TargetMask);
}

/// Detects if all 8 bytes in \p Word are ASCII letters ([a-zA-Z]) or
/// spaces (' ').
LLVM_ATTRIBUTE_ALWAYS_INLINE constexpr bool
isAllLettersOrSpaces(uint64_t Word) {
  if ((Word & HighBits) == 0) {
    uint64_t Lower = Word | AsciiCaseBit;
    uint64_t SubA = Lower - RepeatedCharA;
    uint64_t SubZ = Lower - RepeatedCharZPast;
    uint64_t IsLetter = (SubA ^ SubZ) & HighBits;

    uint64_t XorSpace = Word ^ AsciiCaseBit;
    uint64_t IsSpace = (~XorSpace & (XorSpace - LowBits)) & HighBits;

    return (IsLetter | IsSpace) == HighBits;
  }
  return false;
}

} // namespace swar
} // namespace markdown
} // namespace llvm

#endif // LLVM_MARKDOWN_SWAR_H

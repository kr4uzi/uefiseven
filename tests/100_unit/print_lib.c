// EDK II's own formatting functions, so that the host tests see the text that
// a user sees. Below is what these functions need from other libraries.
#define _PCD_GET_MODE_32_PcdMaximumUnicodeStringLength 1000000
#define _PCD_GET_MODE_32_PcdMaximumAsciiStringLength 1000000
#include "Library/BasePrintLib/PrintLib.c"
#include "Library/BasePrintLib/PrintLibInternal.c"

BOOLEAN EFIAPI DebugAssertEnabled(VOID) { return TRUE; }
VOID EFIAPI DebugAssert(CONST CHAR8 *file, UINTN line, CONST CHAR8 *text) { __builtin_trap(); }
UINT64 EFIAPI DivU64x32Remainder(UINT64 a, UINT32 b, UINT32 *rest) {
  if (rest) *rest = (UINT32)(a % b);
  return a / b;
}
UINT16 EFIAPI ReadUnaligned16(CONST UINT16 *p) { return *(const UINT8 *)p | ((const UINT8 *)p)[1] << 8; }
UINT32 EFIAPI ReadUnaligned32(CONST UINT32 *p) { return ReadUnaligned16((UINT16 *)p) | (UINT32)ReadUnaligned16((UINT16 *)p + 1) << 16; }
UINTN EFIAPI AsciiStrnLenS(CONST CHAR8 *s, UINTN max) {
  UINTN n = 0;
  while (n < max && s[n]) n++;
  return n;
}
UINTN EFIAPI StrnLenS(CONST CHAR16 *s, UINTN max) {
  UINTN n = 0;
  while (n < max && s[n]) n++;
  return n;
}

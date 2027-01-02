/** @file

  The part of the EFI_MEMORY_ATTRIBUTE_PROTOCOL that UefiSeven uses. The
  protocol is defined since UEFI 2.10, edk2-stable202108 does not have it yet.
  Newer EDK II has a complete header of the same name in MdePkg, which comes
  first on the include path. This one can go as soon as that is the minimum.

**/

#ifndef __MEMORY_ATTRIBUTE_H__
#define __MEMORY_ATTRIBUTE_H__

typedef struct _EFI_MEMORY_ATTRIBUTE_PROTOCOL  EFI_MEMORY_ATTRIBUTE_PROTOCOL;

typedef
EFI_STATUS
(EFIAPI *EFI_GET_MEMORY_ATTRIBUTES)(
  IN  EFI_MEMORY_ATTRIBUTE_PROTOCOL  *This,
  IN  EFI_PHYSICAL_ADDRESS           BaseAddress,
  IN  UINT64                         Length,
  OUT UINT64                         *Attributes
  );

struct _EFI_MEMORY_ATTRIBUTE_PROTOCOL {
  EFI_GET_MEMORY_ATTRIBUTES  GetMemoryAttributes;
  VOID                       *SetMemoryAttributes;    // not used here
  VOID                       *ClearMemoryAttributes;  // not used here
};

extern EFI_GUID  gEfiMemoryAttributeProtocolGuid;

#endif

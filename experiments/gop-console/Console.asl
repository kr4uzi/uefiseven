// The EFI application validates and fills one native GOP surface.
// No method accepts a physical address supplied by the caller.
DefinitionBlock ("", "SSDT", 2, "UEFI7", "U7CONS", 2)
{
    Scope (\_SB)
    {
        Device (UGP7)
        {
            Name (_HID, "PNP0C14")
            Name (_UID, "UEFI7")
            Name (_WDG, Buffer () {
                // 73b3a54e-5973-4647-bc0e-921feb4206de, GC, one instance, methods
                0x4e,0xa5,0xb3,0x73,0x73,0x59,0x47,0x46,0xbc,0x0e,0x92,0x1f,0xeb,0x42,0x06,0xde,
                0x47,0x43,0x01,0x02
            })
            // Private descriptor, not _CRS: PCI already owns this BAR.
            Name (FBRS, ResourceTemplate () {
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    0xBAD0FD0000000000, 0xBAD0FD00002FFFFF,
                    0, 0x300000, ,, FBAR, AddressRangeMemory, TypeStatic)
            })
            // Versioned layout: magic, width, height, stride in pixels,
            // GOP pixel format (0=RGB32, 1=BGR32), all little endian.
            Name (GCFG, Buffer () {
                0x55,0x37,0x46,0x42,0x76,0x32,0,0,
                0xAA,0xAA,0xAA,0xAA,0xBB,0xBB,0xBB,0xBB,
                0xCC,0xCC,0xCC,0xCC,0xDD,0xDD,0xDD,0xDD
            })
            // Read the descriptor bytes directly. The DSDT (not this
            // SSDT) controls the AML interpreter's integer width.
            Method (FBAS, 0, NotSerialized)
            {
                Return (ToInteger (Mid (FBRS, 14, 8)))
            }
            Method (FBSZ, 0, NotSerialized)
            {
                Return (ToInteger (Mid (FBRS, 38, 8)))
            }

            Method (WMGC, 3, Serialized)
            {
                If (LNotEqual (Arg0, Zero)) { Return (Zero) }
                If (LNotEqual (ObjectType (Arg2), 0x03)) { Return (Zero) }
                // Method 1 was the fixed-resolution ABI; never interpret
                // its row index as an offset.
                If (LEqual (Arg1, 2)) {
                    If (LNotEqual (SizeOf (Arg2), 4)) { Return (Zero) }
                    Return (GCFG)
                }
                If (LAnd (LNotEqual (Arg1, 3), LNotEqual (Arg1, 4))) { Return (Zero) }
                If (LLess (SizeOf (Arg2), 4)) { Return (Zero) }
                CreateDWordField (Arg2, Zero, OFFS)
                Store (OFFS, Local0)
                Store (FBSZ (), Local1)

                // Full 4 KiB blocks. These can cross scanlines and include
                // stride padding, but can never extend beyond the surface.
                If (LEqual (Arg1, 3)) {
                    If (LNotEqual (SizeOf (Arg2), 4100)) { Return (Zero) }
                    If (LOr (LLess (Local1, 4096), And (Local0, 4095))) { Return (Zero) }
                    If (LGreater (Local0, Subtract (Local1, 4096))) { Return (Zero) }
                    CreateField (Arg2, 32, 32768, DATA)
                    OperationRegion (VBLK, SystemMemory, Add (FBAS (), Local0), 4096)
                    Field (VBLK, DWordAcc, NoLock, WriteAsZeros) { LINE, 32768 }
                    Store (DATA, LINE)
                    Return (0x7155)
                }
                // Non-page-aligned surface end: only aligned DWORDs in
                // the final partial block, with no rounding up of MMIO.
                If (LNotEqual (SizeOf (Arg2), 8)) { Return (Zero) }
                If (LOr (LLess (Local1, 4), And (Local0, 3))) { Return (Zero) }
                If (LOr (LLess (Local0, And (Local1, Not (4095))),
                         LGreater (Local0, Subtract (Local1, 4)))) { Return (Zero) }
                CreateDWordField (Arg2, 4, WORD)
                OperationRegion (VEND, SystemMemory, Add (FBAS (), Local0), 4)
                Field (VEND, DWordAcc, NoLock, WriteAsZeros) { LAST, 32 }
                Store (WORD, LAST)
                Return (0x7155)
            }
        }
    }
}

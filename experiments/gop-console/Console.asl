// WinPE guest display. The only operation is writing one bounded scanline.
// The installer fills in the physical GOP base from the selected mode.
DefinitionBlock ("", "SSDT", 2, "UEFI7", "U7CONS", 1)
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
            Method (WMGC, 3, Serialized)
            {
                If (LOr (LNotEqual (Arg0, Zero), LNotEqual (Arg1, One))) { Return (Zero) }
                If (LNotEqual (ObjectType (Arg2), 0x03)) { Return (Zero) }
                If (LNotEqual (SizeOf (Arg2), 4100)) { Return (Zero) }
                CreateDWordField (Arg2, Zero, YPOS)
                Store (YPOS, Local0)
                If (LGreaterEqual (Local0, 768)) { Return (Zero) }

                CreateField (Arg2, 32, 32768, DATA)
                OperationRegion (VLIN, SystemMemory, Add (0xBAD0FD00, ShiftLeft (Local0, 12)), 4096)
                Field (VLIN, DWordAcc, NoLock, WriteAsZeros) { LINE, 32768 }
                Store (DATA, LINE)
                Return (0x7155)
            }
        }
    }
}

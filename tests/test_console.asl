// Load only in acpiexec, with its default simulated operation regions.
DefinitionBlock ("", "SSDT", 2, "UEFI7", "U7TEST", 2)
{
    External (\_SB.UGP7.WMGC, MethodObj)
    External (\_SB.UGP7.FBAS, MethodObj)
    External (\_SB.UGP7.FBSZ, MethodObj)
    Method (MAIN, 5, Serialized)
    {
        If (LNotEqual (\_SB.UGP7.FBAS (), Arg0)) { Return (10) }
        Store (Multiply (Multiply (Arg2, Arg3), 4), Local1)
        If (LNotEqual (\_SB.UGP7.FBSZ (), Local1)) { Return (11) }

        Store (\_SB.UGP7.WMGC (Zero, 2, Buffer (4) {}), Local2)
        If (LNotEqual (ObjectType (Local2), 3)) { Return (12) }
        If (LNotEqual (SizeOf (Local2), 24)) { Return (13) }
        CreateDWordField (Local2, 8, WDTH)
        CreateDWordField (Local2, 12, HGHT)
        CreateDWordField (Local2, 16, STRD)
        CreateDWordField (Local2, 20, PFMT)
        If (LOr (LNotEqual (WDTH, Arg1), LNotEqual (HGHT, Arg2))) { Return (14) }
        If (LOr (LNotEqual (STRD, Arg3), LNotEqual (PFMT, Arg4))) { Return (15) }
        Store (Buffer (4100) {}, Local0)
        CreateDWordField (Local0, Zero, OFFS)
        If (\_SB.UGP7.WMGC (One, 3, Local0)) { Return (One) }
        If (\_SB.UGP7.WMGC (Zero, One, Local0)) { Return (2) }
        If (\_SB.UGP7.WMGC (Zero, 3, Zero)) { Return (3) }
        If (\_SB.UGP7.WMGC (Zero, 3, Buffer (4099) {})) { Return (4) }
        If (\_SB.UGP7.WMGC (Zero, 3, Buffer (4101) {})) { Return (5) }
        Store (Local1, OFFS)
        If (\_SB.UGP7.WMGC (Zero, 3, Local0)) { Return (6) }
        Store (0xFFFFFFFF, OFFS)
        If (\_SB.UGP7.WMGC (Zero, 3, Local0)) { Return (7) }
        Store (Zero, OFFS)
        If (LNotEqual (\_SB.UGP7.WMGC (Zero, 3, Local0), 0x7155)) { Return (8) }
        Store (And (Subtract (Local1, 4096), Not (4095)), OFFS)
        If (LNotEqual (\_SB.UGP7.WMGC (Zero, 3, Local0), 0x7155)) { Return (9) }
        Store (4, OFFS)
        If (\_SB.UGP7.WMGC (Zero, 3, Local0)) { Return (16) }

        Store (Buffer (8) {}, Local3)
        CreateDWordField (Local3, Zero, TOFF)
        Store (Zero, TOFF)
        If (\_SB.UGP7.WMGC (Zero, 4, Local3)) { Return (17) }
        Store (Local1, TOFF)
        If (\_SB.UGP7.WMGC (Zero, 4, Local3)) { Return (18) }
        If (And (Local1, 4095)) {
            Store (And (Local1, Not (4095)), TOFF)
            If (LNotEqual (\_SB.UGP7.WMGC (Zero, 4, Local3), 0x7155)) { Return (19) }
            Store (Subtract (Local1, 4), TOFF)
            If (LNotEqual (\_SB.UGP7.WMGC (Zero, 4, Local3), 0x7155)) { Return (20) }
            Increment (TOFF)
            If (\_SB.UGP7.WMGC (Zero, 4, Local3)) { Return (21) }
        } Else {
            Store (Subtract (Local1, 4), TOFF)
            If (\_SB.UGP7.WMGC (Zero, 4, Local3)) { Return (22) }
        }
        Return (0x600D)
    }
}

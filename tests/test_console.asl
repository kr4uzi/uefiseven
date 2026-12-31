// Load only in acpiexec, with its default simulated operation regions.
DefinitionBlock ("", "SSDT", 2, "UEFI7", "U7TEST", 1)
{
    External (\_SB.UGP7.WMGC, MethodObj)
    External (\_SB.UGP7.FBAS, MethodObj)
    Method (MAIN, 1, Serialized)
    {
        If (LNotEqual (\_SB.UGP7.FBAS (), Arg0)) { Return (10) }
        Store (Buffer (4100) {}, Local0)
        CreateDWordField (Local0, Zero, YPOS)
        If (\_SB.UGP7.WMGC (One, One, Local0)) { Return (One) }
        If (\_SB.UGP7.WMGC (Zero, 2, Local0)) { Return (2) }
        If (\_SB.UGP7.WMGC (Zero, One, Zero)) { Return (3) }
        If (\_SB.UGP7.WMGC (Zero, One, Buffer (4099) {})) { Return (4) }
        If (\_SB.UGP7.WMGC (Zero, One, Buffer (4101) {})) { Return (5) }
        Store (768, YPOS)
        If (\_SB.UGP7.WMGC (Zero, One, Local0)) { Return (6) }
        Store (0xFFFFFFFF, YPOS)
        If (\_SB.UGP7.WMGC (Zero, One, Local0)) { Return (7) }
        Store (Zero, YPOS)
        If (LNotEqual (\_SB.UGP7.WMGC (Zero, One, Local0), 0x7155)) { Return (8) }
        Store (767, YPOS)
        If (LNotEqual (\_SB.UGP7.WMGC (Zero, One, Local0), 0x7155)) { Return (9) }
        Return (0x600D)
    }
}

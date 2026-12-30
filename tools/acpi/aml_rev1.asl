/* A DSDT of revision 1: integers have 32 bits. */
DefinitionBlock ("", "DSDT", 1, "SYTEM", "AMLREV1", 1)
{
    Method (R001)
    {
        Local0 = 0xFFFFFFFF
        Local0++
        Local1 = ToBuffer (1)
        If ((Ones == 0xFFFFFFFF) && (Local0 == 0) && (SizeOf (Local1) == 4))
        {
            Return (0x600D)
        }
        Return (0xBAD)
    }
}

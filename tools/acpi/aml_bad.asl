/* AML that iasl rejects and SYtem must refuse at run time; compiled with iasl -f. */
DefinitionBlock ("", "SSDT", 2, "SYTEM", "AMLBAD", 1)
{
    OperationRegion (SHRT, SystemMemory, 0x1000, 2)
    Field (SHRT, ByteAcc, NoLock, Preserve)
    {
        WIDE, 32
    }
    Method (B001)
    {
        Return (WIDE)
    }
    Method (B002)
    {
        Name (TWIC, 1)
        Name (TWIC, 2)
        Return (TWIC)
    }
    /* Ten index fields, each one's index register a field of the one before: each access
       goes through all of them, more than SYtem follows */
    OperationRegion (LOOP, SystemMemory, 0x1000, 4)
    Field (LOOP, ByteAcc, NoLock, Preserve)
    {
        IDXB, 8,
        DATB, 8
    }
    IndexField (IDXB, DATB, ByteAcc, NoLock, Preserve)
    {
        CHN0, 8
    }
    IndexField (CHN0, DATB, ByteAcc, NoLock, Preserve)
    {
        CHN1, 8
    }
    IndexField (CHN1, DATB, ByteAcc, NoLock, Preserve)
    {
        CHN2, 8
    }
    IndexField (CHN2, DATB, ByteAcc, NoLock, Preserve)
    {
        CHN3, 8
    }
    IndexField (CHN3, DATB, ByteAcc, NoLock, Preserve)
    {
        CHN4, 8
    }
    IndexField (CHN4, DATB, ByteAcc, NoLock, Preserve)
    {
        CHN5, 8
    }
    IndexField (CHN5, DATB, ByteAcc, NoLock, Preserve)
    {
        CHN6, 8
    }
    IndexField (CHN6, DATB, ByteAcc, NoLock, Preserve)
    {
        CHN7, 8
    }
    IndexField (CHN7, DATB, ByteAcc, NoLock, Preserve)
    {
        CHN8, 8
    }
    IndexField (CHN8, DATB, ByteAcc, NoLock, Preserve)
    {
        CHN9, 8
    }
    Method (B003)
    {
        Return (CHN9)
    }
}

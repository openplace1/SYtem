/* Tests of the AML interpreter (src/drivers/aml.c) for tools/tests/test_aml.c. Each method TNNN
   returns 0x600D when the interpreter got it right; the regions are memory, I/O ports, the
   embedded controller and PCI configuration that test_aml.c simulates. */
DefinitionBlock ("", "DSDT", 2, "SYTEM", "AMLTEST", 1)
{
    Name (INT1, 0x1234)
    Name (STR1, "Hello")
    Name (BUF1, Buffer (4) {1, 2, 3, 4})
    Name (PKG1, Package () {1, "two", Buffer () {3}, Package () {4, 5}})
    Name (CNT1, 0)
    Mutex (MUT1, 0)
    Event (EVT1)

    /* memory at 0x1000, 48 bytes */
    OperationRegion (MEM1, SystemMemory, 0x1000, 0x30)
    Field (MEM1, AnyAcc, NoLock, Preserve)
    {
        MB0, 8,
        MB1, 8,
        MW1, 16,
        MD1, 32,
        Offset (8),
        , 4,
        MN1, 4,
        MN2, 12,
        Offset (16),
        MQ1, 64,
        MBIG, 128
    }
    Field (MEM1, ByteAcc, NoLock, WriteAsOnes)
    {
        Offset (12),
        OB1, 3
    }

    /* I/O ports 0x80-0x83 and an index/data pair at 0x70 */
    OperationRegion (IO1, SystemIO, 0x80, 4)
    Field (IO1, ByteAcc, NoLock, Preserve)
    {
        P80, 8,
        P81, 8,
        P82, 16
    }
    OperationRegion (IDX1, SystemIO, 0x70, 2)
    Field (IDX1, ByteAcc, NoLock, Preserve)
    {
        INDX, 8,
        DATA, 8
    }
    IndexField (INDX, DATA, ByteAcc, NoLock, Preserve)
    {
        Offset (0x10),
        IF10, 8,
        IF11, 16
    }
    /* a bank selected by the port 0x84 */
    OperationRegion (BSEL, SystemIO, 0x84, 1)
    Field (BSEL, ByteAcc, NoLock, Preserve)
    {
        BNK, 8
    }
    OperationRegion (BREG, SystemIO, 0x90, 2)
    BankField (BREG, BNK, 2, ByteAcc, NoLock, Preserve)
    {
        BK2, 8
    }

    Scope (\_SB)
    {
        Device (PCI0)
        {
            Name (_HID, EisaId ("PNP0A08"))
            Name (_CID, EisaId ("PNP0A03"))
            Name (_BBN, 0)
            Device (HB)
            {
                Name (_ADR, 0x00030001)
                OperationRegion (CFG, PCI_Config, 0, 0x100)
                Field (CFG, DWordAcc, NoLock, Preserve)
                {
                    VID, 16,
                    DID, 16
                }
            }
        }

        Device (EC0)
        {
            Name (_HID, EisaId ("PNP0C09"))
            Name (REGD, 0)
            OperationRegion (ECR, EmbeddedControl, 0, 0x100)
            Field (ECR, ByteAcc, Lock, Preserve)
            {
                Offset (0x20),
                ECB0, 8,
                ECW1, 16,
                Offset (0x30),
                ECS, 32,
                Offset (0xF0),
                ECX, 8 /* the simulated controller does not answer here */
            }
            Method (_REG, 2)
            {
                If (LEqual (Arg0, 3))
                {
                    Store (Arg1, REGD)
                }
            }
        }

        Device (DEV1)
        {
            Name (_HID, "SYT0001")
            Name (INIC, 0)
            Method (_STA, 0)
            {
                Return (0x0F)
            }
            Method (_INI, 0)
            {
                Increment (INIC)
            }
            Device (CHLD)
            {
                Name (_ADR, 0)
                Name (INIC, 0)
                Method (_INI, 0)
                {
                    Increment (INIC)
                }
            }
        }

        Device (DEV2) /* absent: neither its _INI nor its child's runs */
        {
            Name (_HID, EisaId ("PNP0C0A"))
            Name (INIC, 0)
            Method (_STA, 0)
            {
                Return (0)
            }
            Method (_INI, 0)
            {
                Increment (INIC)
            }
            Device (CHLD)
            {
                Name (_ADR, 0)
                Name (INIC, 0)
                Method (_INI, 0)
                {
                    Increment (INIC)
                }
            }
        }
    }

    Method (GOOD, 1)
    {
        If (Arg0)
        {
            Return (0x600D)
        }
        Return (0xBAD)
    }

    /* Integers and arithmetic */
    Method (T001)
    {
        Local0 = 7
        Local1 = (Local0 * 6) + 0x10 - 2
        Local2 = Local1 / 5
        Local3 = Local1 % 5
        Divide (100, 7, Local4, Local5)
        Local6 = (0xF0 & 0x3C) | (1 << 8) ^ 0x0F
        Local7 = ~0
        Return (GOOD ((Local1 == 56) && (Local2 == 11) && (Local3 == 1) && (Local4 == 2) && (Local5 == 14) &&
                      (Local6 == 0x13F) && (Local7 == 0xFFFFFFFFFFFFFFFF) && ((Local7 >> 60) == 0xF) &&
                      (FindSetLeftBit (0x80) == 8) && (FindSetRightBit (0x80) == 8) && (FindSetLeftBit (0) == 0) &&
                      (NAnd (0xFF, 0x0F) == 0xFFFFFFFFFFFFFFF0) && (NOr (0, 0) == Ones) && (Mod (17, 5) == 2) &&
                      (FromBCD (0x1234) == 1234) && (ToBCD (1234) == 0x1234)))
    }

    /* Strings, buffers and conversions */
    Method (T002)
    {
        Local0 = Concatenate (STR1, " world")
        Local1 = SizeOf (Local0)
        Local2 = Concatenate (BUF1, Buffer () {5})
        Local3 = ToInteger ("0x1F") + ToInteger ("42")
        Local4 = ToBuffer (0x0102)
        Local5 = ToString (Buffer () {0x41, 0x42, 0x00, 0x43}, Ones)
        Local6 = Mid ("abcdef", 2, 3)
        Local7 = ToHexString (0x1F)
        Return (GOOD ((Local0 == "Hello world") && (Local1 == 11) && (SizeOf (Local2) == 5) &&
                      (DerefOf (Local2[4]) == 5) && (Local3 == 73) && (DerefOf (Local4[1]) == 1) &&
                      (Local5 == "AB") && (Local6 == "cde") && (ToDecimalString (305) == "305") &&
                      ("abc" < "abd") && ("b" > "abc") && (ToDecimalString (Buffer () {1, 20}) == "1,20") &&
                      (ToInteger (Local7) == 0x1F)))
    }

    /* Packages, Index and references */
    Method (T003)
    {
        Local0 = Package (3) {}
        Local0[0] = 10
        Local0[1] = "x"
        Store (Package () {7, 8}, Index (Local0, 2))
        PKG1[0] = 0x55
        Local1 = RefOf (INT1)
        Local2 = DerefOf (Local1) + 1
        Local3 = Index (PKG1, 3)
        Local4 = DerefOf (DerefOf (Local3)[1])
        Local5 = Match (Package () {1, 5, 9, 12}, MGT, 6, MLT, 10, 0)
        Local6 = Match (Package () {1, 5}, MEQ, 7, MTR, 0, 0)
        Return (GOOD ((SizeOf (Local0) == 3) && (DerefOf (Local0[0]) == 10) && (DerefOf (Local0[1]) == "x") &&
                      (DerefOf (DerefOf (Local0[2])[1]) == 8) && (DerefOf (PKG1[0]) == 0x55) &&
                      (Local2 == 0x1235) && (Local4 == 5) && (Local5 == 2) && (Local6 == Ones) &&
                      (ObjectType (PKG1) == 4) && (ObjectType (INT1) == 1) && (ObjectType (\_SB.DEV1) == 6) &&
                      (ObjectType (Local1) == 1) && CondRefOf (\_SB.DEV1) && !CondRefOf (\_SB.NONE)))
    }

    /* While, Break, Continue and a method that changes its caller's object through a reference */
    Method (ADDN, 2)
    {
        Arg0 = DerefOf (Arg0) + Arg1
    }
    Method (T004)
    {
        Local0 = 0
        Local1 = 0
        While (Local0 < 100)
        {
            Local0++
            If (Local0 % 2)
            {
                Continue
            }
            If (Local0 > 20)
            {
                Break
            }
            Local1 += Local0
        }
        CNT1 = 1
        ADDN (RefOf (CNT1), 41)
        Return (GOOD ((Local0 == 22) && (Local1 == 110) && (CNT1 == 42)))
    }

    /* Buffer fields over a named buffer and a local one */
    Method (T005)
    {
        CreateWordField (BUF1, 1, BW1)
        CreateBitField (BUF1, 0, BB0)
        BW1 = 0xABCD
        BB0 = 0
        Local0 = Buffer (8) {}
        CreateDWordField (Local0, 4, LD1)
        LD1 = 0x11223344
        CreateField (Local0, 32, 12, LF1)
        Return (GOOD ((DerefOf (BUF1[1]) == 0xCD) && (DerefOf (BUF1[2]) == 0xAB) && (DerefOf (BUF1[0]) == 0) &&
                      (DerefOf (Local0[5]) == 0x33) && (LF1 == 0x344) && (BW1 == 0xABCD)))
    }

    /* Memory fields: widths, bits across bytes, write rules, buffers */
    Method (T006)
    {
        MB0 = 0x12
        MW1 = 0x3456
        MD1 = 0x789ABCDE
        MN1 = 0xF
        MN2 = 0xABC
        MQ1 = 0x0102030405060708
        OB1 = 0
        Local0 = MBIG
        Return (GOOD ((MB0 == 0x12) && (MB1 == 0) && (MW1 == 0x3456) && (MD1 == 0x789ABCDE) && (MN1 == 0xF) &&
                      (MN2 == 0xABC) && (MQ1 == 0x0102030405060708) && (ObjectType (Local0) == 3) &&
                      (SizeOf (Local0) == 16)))
    }

    /* I/O ports, an index field and a bank field */
    Method (T007)
    {
        P80 = 0x5A
        P82 = 0x1234
        IF10 = 0x77
        IF11 = 0xBEEF
        BK2 = 0x99
        Return (GOOD ((P80 == 0x5A) && (P82 == 0x1234) && (IF10 == 0x77) && (IF11 == 0xBEEF) && (BK2 == 0x99) &&
                      (BNK == 2)))
    }

    /* PCI configuration and the embedded controller */
    Method (T008)
    {
        \_SB.EC0.ECB0 = 0x42
        \_SB.EC0.ECW1 = 0x1234
        Return (GOOD ((\_SB.PCI0.HB.VID == 0x8086) && (\_SB.PCI0.HB.DID == 0x1237) && (\_SB.EC0.ECB0 == 0x42) &&
                      (\_SB.EC0.ECW1 == 0x1234) && (\_SB.EC0.ECS == 0x44332211) && (\_SB.EC0.REGD == 1)))
    }

    /* Names a method makes go when it returns; recursion; _OSI */
    Method (RECU, 1)
    {
        If (Arg0 < 5)
        {
            Return (RECU (Arg0 + 1) + Arg0)
        }
        Return (Arg0)
    }
    Method (TEMP, 1, Serialized)
    {
        Name (TNAM, 0)
        Name (TBUF, Buffer (2) {})
        CreateByteField (TBUF, 1, TBYT)
        TBYT = Arg0
        TNAM = DerefOf (TBUF[1]) * 2
        Return (TNAM)
    }
    Method (T009)
    {
        Local0 = RECU (1)
        Local1 = TEMP (3) + TEMP (4)
        Return (GOOD ((Local0 == 15) && (Local1 == 14) && _OSI ("Windows 2015") && !_OSI ("Linux") &&
                      (\_REV == 2) && (ObjectType (\_OS) == 2)))
    }

    /* Mutex, Event, Notify, Timer */
    Method (T010)
    {
        Local0 = Acquire (MUT1, 0xFFFF)
        Release (MUT1)
        Signal (EVT1)
        Local1 = Wait (EVT1, 10)
        Local2 = Wait (EVT1, 1)
        Notify (\_SB.DEV1, 0x80)
        Local3 = Timer
        Return (GOOD ((Local0 == 0) && (Local1 == 0) && (Local2 != 0) && (Local3 > 0)))
    }

    /* Errors stop a method with a message */
    Method (E001)
    {
        Local1 = 0
        Local0 = 1 / Local1
        Return (Local0)
    }
    Method (E002, 1)
    {
        If (Arg0)
        {
            Local3 = 1
        }
        Return (Local3)
    }
    Method (E003)
    {
        Local0 = Package () {1}
        Return (DerefOf (Local0[5]))
    }
    Method (E004)
    {
        While (One)
        {
        }
    }
    Method (E005)
    {
        Return (E005 ())
    }
    Method (E006)
    {
        Return (\_SB.EC0.ECX)
    }
    OperationRegion (SMB1, SMBus, 0, 0x100)
    Field (SMB1, BufferAcc, NoLock, Preserve)
    {
        SMBF, 8
    }
    Method (E007)
    {
        Return (SMBF)
    }
}

/* A battery and an AC adapter for QEMU, which has none: tools/smoke/system.py loads this SSDT with
   -acpitable. It reads the host bridge's vendor through PCI_Config and the COM1 port from the
   BIOS data area through SystemMemory (both only read), so the values show that the kernel's
   region accesses work: 8086 and 03F8 give 43210 mWh of 50000 left, charging at 12345 mW. */
DefinitionBlock ("", "SSDT", 2, "SYTEM", "BATTERY", 1)
{
    External (\_SB.PCI0, DeviceObj)

    Scope (\_SB.PCI0)
    {
        Device (SYHB)
        {
            Name (_ADR, 0)
            OperationRegion (HCFG, PCI_Config, 0, 4)
            Field (HCFG, WordAcc, NoLock, Preserve)
            {
                VEND, 16
            }
        }
    }

    Scope (\_SB)
    {
        OperationRegion (BDA, SystemMemory, 0x400, 2)
        Field (BDA, WordAcc, NoLock, Preserve)
        {
            COM1, 16
        }

        /* the lid: open (power shows it, GPU.DRV darkens the panel when it closes) */
        Device (LID0)
        {
            Name (_HID, EisaId ("PNP0C0D"))
            Method (_LID, 0)
            {
                Return (One)
            }
        }

        Device (ADP1)
        {
            Name (_HID, "ACPI0003")
            Method (_PSR, 0)
            {
                Return (One)
            }
        }

        Device (BAT1)
        {
            Name (_HID, EisaId ("PNP0C0A"))
            Name (_UID, 1)
            Name (BIFP, Package () {
                Zero,          /* mW */
                55000,         /* design capacity */
                50000,         /* last full charge */
                One,           /* rechargeable */
                11100,         /* design voltage */
                5000, 1000, 10, 10,
                "SYtem Test Battery",
                "0001",
                "LION",
                "SYtem"
            })
            Method (_STA, 0)
            {
                Return (0x1F)
            }
            Method (_BIF, 0, Serialized)
            {
                Name (MODL, "")
                If (\_SB.PCI0.SYHB.VEND == 0x8086)
                {
                    MODL = "SYtem Test Battery"
                }
                Else
                {
                    MODL = "PCI read failed"
                }
                BIFP[9] = MODL
                Return (BIFP)
            }
            Method (_BST, 0)
            {
                Local0 = Package (4) {}
                Local0[0] = 2 /* charging */
                Local0[1] = 12345
                If (COM1 == 0x03F8)
                {
                    Local0[2] = 43210
                }
                Else
                {
                    Local0[2] = 1
                }
                Local0[3] = 12000
                Return (Local0)
            }
        }
    }
}

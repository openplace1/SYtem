/* An empty battery for QEMU: 1000 mWh of 50000 left (2 %), discharging at 9000 mW, the
   AC adapter unplugged. tools/smoke/system.py loads this SSDT with -acpitable and expects the desktop's
   shutdown of BATTERYOFF=ON (README: Zasilanie). */
DefinitionBlock ("", "SSDT", 2, "SYTEM", "CRITBATT", 1)
{
    Scope (\_SB)
    {
        Device (ADP1)
        {
            Name (_HID, "ACPI0003")
            Method (_PSR, 0)
            {
                Return (Zero)
            }
        }

        Device (BAT1)
        {
            Name (_HID, EisaId ("PNP0C0A"))
            Name (_UID, 1)
            Method (_STA, 0)
            {
                Return (0x1F)
            }
            Method (_BIF, 0)
            {
                Return (Package () {
                    Zero,          /* mW */
                    55000,         /* design capacity */
                    50000,         /* last full charge */
                    One,           /* rechargeable */
                    11100,         /* design voltage */
                    5500,          /* warning */
                    1650,          /* low */
                    100,
                    100,
                    "SYtem Low Battery",
                    "0002",
                    "LION",
                    "SYtem"
                })
            }
            Method (_BST, 0)
            {
                Return (Package () {
                    One,           /* discharging */
                    9000,          /* mW */
                    1000,          /* mWh left */
                    11000          /* mV */
                })
            }
        }
    }
}

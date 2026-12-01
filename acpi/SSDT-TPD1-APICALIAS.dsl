/*
 * Dell Latitude 5310 ALPS touchpad (TPD1, DELL099F) - APIC alias mode, macOS only.
 *
 * On macOS, TPD1 gets the I2C bus resource plus a spare, edge-triggered IOAPIC input
 * (GSI 40 = 0x28, below AppleAPIC's 48-input limit). The patched VoodooI2CHID copies
 * the vector AppleAPIC assigns to RTE 40 into RTE 51 (the pad's real IOxAPIC input,
 * active-low, edge) and masks RTE 40. No GpioInt is exposed, so the locked GPP_B3 pad
 * is never used as a GPIO interrupt.
 *
 * Requires OC ACPI patch: TPD1 _CRS -> XCRS (Base \_SB.PCI0.I2C1.TPD1._CRS).
 * Other OSes get the original _CRS (XCRS).
 */
DefinitionBlock ("", "SSDT", 2, "hack", "TPDALIAS", 0x00000000)
{
    External (_SB_.PCI0.I2C1.TPD1, DeviceObj)
    External (_SB_.PCI0.I2C1.TPD1.SBFB, BuffObj)
    External (_SB_.PCI0.I2C1.TPD1.XCRS, MethodObj)

    Scope (_SB.PCI0.I2C1.TPD1)
    {
        Name (SBFA, ResourceTemplate ()
        {
            Interrupt (ResourceConsumer, Edge, ActiveHigh, Exclusive, ,, )
            {
                0x00000028,
            }
        })

        Method (_CRS, 0, Serialized)
        {
            If (_OSI ("Darwin"))
            {
                Return (ConcatenateResTemplate (SBFB, SBFA))
            }

            Return (XCRS ())
        }
    }
}

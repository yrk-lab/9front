/*
 * DSDT for vmx(1) firmware boots: i440FX-like host bridge, PIIX3
 * ISA bridge and IDE, PIIX3 PIRQ link devices, legacy ISA devices.
 * The links' irqs are the same with the PIC and the IOAPIC.
 */
DefinitionBlock ("dsdt.aml", "DSDT", 1, "9FRONT", "VMX", 1)
{
	Name (\_S0, Package () { 0, 0, 0, 0 })
	Name (\_S5, Package () { 0, 0, 0, 0 })
	Name (PICF, 0)
	Method (\_PIC, 1) { Store (Arg0, PICF) }

	Scope (\_SB)
	{
		Device (PCI0)
		{
			Name (_HID, EisaId ("PNP0A03"))
			Name (_UID, 0)
			Name (_BBN, 0)
			Name (_CRS, ResourceTemplate ()
			{
				WordBusNumber (ResourceProducer, MinFixed, MaxFixed, PosDecode,
					0, 0, 0xff, 0, 0x100)
				IO (Decode16, 0xcf8, 0xcf8, 1, 8)
				WordIO (ResourceProducer, MinFixed, MaxFixed, PosDecode, EntireRange,
					0, 0, 0xcf7, 0, 0xcf8)
				WordIO (ResourceProducer, MinFixed, MaxFixed, PosDecode, EntireRange,
					0, 0xd00, 0xffff, 0, 0xf300)
				DWordMemory (ResourceProducer, PosDecode, MinFixed, MaxFixed, Cacheable, ReadWrite,
					0, 0xa0000, 0xbffff, 0, 0x20000)
				DWordMemory (ResourceProducer, PosDecode, MinFixed, MaxFixed, NonCacheable, ReadWrite,
					0, 0xe0000000, 0xfebfffff, 0, 0x1ec00000)
			})

			/* PCI interrupt routing: slot s, pin p -> link (s + p - 1) & 3, as SeaBIOS has it */
			Name (_PRT, Package ()
			{
				Package () { 0x0001ffff, 0, LNKA, 0 },
				Package () { 0x0001ffff, 1, LNKB, 0 },
				Package () { 0x0001ffff, 2, LNKC, 0 },
				Package () { 0x0001ffff, 3, LNKD, 0 },
				Package () { 0x0002ffff, 0, LNKB, 0 },
				Package () { 0x0002ffff, 1, LNKC, 0 },
				Package () { 0x0002ffff, 2, LNKD, 0 },
				Package () { 0x0002ffff, 3, LNKA, 0 },
				Package () { 0x0003ffff, 0, LNKC, 0 },
				Package () { 0x0003ffff, 1, LNKD, 0 },
				Package () { 0x0003ffff, 2, LNKA, 0 },
				Package () { 0x0003ffff, 3, LNKB, 0 },
				Package () { 0x0004ffff, 0, LNKD, 0 },
				Package () { 0x0004ffff, 1, LNKA, 0 },
				Package () { 0x0004ffff, 2, LNKB, 0 },
				Package () { 0x0004ffff, 3, LNKC, 0 },
				Package () { 0x0005ffff, 0, LNKA, 0 },
				Package () { 0x0005ffff, 1, LNKB, 0 },
				Package () { 0x0005ffff, 2, LNKC, 0 },
				Package () { 0x0005ffff, 3, LNKD, 0 },
				Package () { 0x0006ffff, 0, LNKB, 0 },
				Package () { 0x0006ffff, 1, LNKC, 0 },
				Package () { 0x0006ffff, 2, LNKD, 0 },
				Package () { 0x0006ffff, 3, LNKA, 0 },
				Package () { 0x0007ffff, 0, LNKC, 0 },
				Package () { 0x0007ffff, 1, LNKD, 0 },
				Package () { 0x0007ffff, 2, LNKA, 0 },
				Package () { 0x0007ffff, 3, LNKB, 0 },
				Package () { 0x0008ffff, 0, LNKD, 0 },
				Package () { 0x0008ffff, 1, LNKA, 0 },
				Package () { 0x0008ffff, 2, LNKB, 0 },
				Package () { 0x0008ffff, 3, LNKC, 0 },
			})

			Device (ISA)
			{
				Name (_ADR, 0x00010000)
				OperationRegion (PIRQ, PCI_Config, 0x60, 4)
				Field (PIRQ, ByteAcc, NoLock, Preserve)
				{
					PRQA, 8, PRQB, 8, PRQC, 8, PRQD, 8
				}

				Device (PIC)
				{
					Name (_HID, EisaId ("PNP0000"))
					Name (_CRS, ResourceTemplate ()
					{
						IO (Decode16, 0x20, 0x20, 1, 2)
						IO (Decode16, 0xa0, 0xa0, 1, 2)
						IRQNoFlags () { 2 }
					})
				}
				Device (TMR)
				{
					Name (_HID, EisaId ("PNP0100"))
					Name (_CRS, ResourceTemplate ()
					{
						IO (Decode16, 0x40, 0x40, 1, 4)
						IRQNoFlags () { 0 }
					})
				}
				Device (RTC)
				{
					Name (_HID, EisaId ("PNP0B00"))
					Name (_CRS, ResourceTemplate ()
					{
						IO (Decode16, 0x70, 0x70, 1, 2)
						IRQNoFlags () { 8 }
					})
				}
				Device (SPKR)
				{
					Name (_HID, EisaId ("PNP0800"))
					Name (_CRS, ResourceTemplate ()
					{
						IO (Decode16, 0x61, 0x61, 1, 1)
					})
				}
				Device (KBD)
				{
					Name (_HID, EisaId ("PNP0303"))
					Name (_CRS, ResourceTemplate ()
					{
						IO (Decode16, 0x60, 0x60, 1, 1)
						IO (Decode16, 0x64, 0x64, 1, 1)
						IRQNoFlags () { 1 }
					})
				}
				Device (MOU)
				{
					Name (_HID, EisaId ("PNP0F13"))
					Name (_CRS, ResourceTemplate ()
					{
						IRQNoFlags () { 12 }
					})
				}
				Device (COM1)
				{
					Name (_HID, EisaId ("PNP0501"))
					Name (_UID, 1)
					Name (_CRS, ResourceTemplate ()
					{
						IO (Decode16, 0x3f8, 0x3f8, 1, 8)
						IRQNoFlags () { 4 }
					})
				}
			}
		}

		/*
		 * PIIX3 PIRQ links: bit 7 set = routing disabled.
		 * Not irq 9: the SCI is active high.
		 */
		Name (PRSL, ResourceTemplate () { IRQ (Level, ActiveLow, Shared) { 5, 10, 11 } })

		Method (CRSL, 1, Serialized)
		{
			Store (ResourceTemplate () { IRQ (Level, ActiveLow, Shared) {} }, Local1)
			CreateWordField (Local1, 1, IRQW)
			If (LLess (Arg0, 0x80)) {
				ShiftLeft (1, And (Arg0, 0x0f), IRQW)
			}
			Return (Local1)
		}
		Method (SRSL, 1)
		{
			CreateWordField (Arg0, 1, IRQW)
			FindSetRightBit (IRQW, Local0)
			If (Local0) { Decrement (Local0) } Else { Store (0x80, Local0) }
			Return (Local0)
		}

		Device (LNKA)
		{
			Name (_HID, EisaId ("PNP0C0F"))
			Name (_UID, 1)
			Method (_STA) { If (And (\_SB.PCI0.ISA.PRQA, 0x80)) { Return (0x09) } Return (0x0b) }
			Method (_PRS) { Return (PRSL) }
			Method (_DIS) { Or (\_SB.PCI0.ISA.PRQA, 0x80, \_SB.PCI0.ISA.PRQA) }
			Method (_CRS) { Return (CRSL (\_SB.PCI0.ISA.PRQA)) }
			Method (_SRS, 1) { Store (SRSL (Arg0), \_SB.PCI0.ISA.PRQA) }
		}
		Device (LNKB)
		{
			Name (_HID, EisaId ("PNP0C0F"))
			Name (_UID, 2)
			Method (_STA) { If (And (\_SB.PCI0.ISA.PRQB, 0x80)) { Return (0x09) } Return (0x0b) }
			Method (_PRS) { Return (PRSL) }
			Method (_DIS) { Or (\_SB.PCI0.ISA.PRQB, 0x80, \_SB.PCI0.ISA.PRQB) }
			Method (_CRS) { Return (CRSL (\_SB.PCI0.ISA.PRQB)) }
			Method (_SRS, 1) { Store (SRSL (Arg0), \_SB.PCI0.ISA.PRQB) }
		}
		Device (LNKC)
		{
			Name (_HID, EisaId ("PNP0C0F"))
			Name (_UID, 3)
			Method (_STA) { If (And (\_SB.PCI0.ISA.PRQC, 0x80)) { Return (0x09) } Return (0x0b) }
			Method (_PRS) { Return (PRSL) }
			Method (_DIS) { Or (\_SB.PCI0.ISA.PRQC, 0x80, \_SB.PCI0.ISA.PRQC) }
			Method (_CRS) { Return (CRSL (\_SB.PCI0.ISA.PRQC)) }
			Method (_SRS, 1) { Store (SRSL (Arg0), \_SB.PCI0.ISA.PRQC) }
		}
		Device (LNKD)
		{
			Name (_HID, EisaId ("PNP0C0F"))
			Name (_UID, 4)
			Method (_STA) { If (And (\_SB.PCI0.ISA.PRQD, 0x80)) { Return (0x09) } Return (0x0b) }
			Method (_PRS) { Return (PRSL) }
			Method (_DIS) { Or (\_SB.PCI0.ISA.PRQD, 0x80, \_SB.PCI0.ISA.PRQD) }
			Method (_CRS) { Return (CRSL (\_SB.PCI0.ISA.PRQD)) }
			Method (_SRS, 1) { Store (SRSL (Arg0), \_SB.PCI0.ISA.PRQD) }
		}

		Device (PWRB)
		{
			Name (_HID, EisaId ("PNP0C0C"))
			Name (_UID, 1)
		}
	}
}

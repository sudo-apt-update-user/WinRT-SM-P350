/*
 * Differentiated System Description Table (DSDT) for
 * Samsung Galaxy Tab A 8.0 with S Pen (SM-P350 / gt5note8wifi, Qualcomm APQ8016).
 *
 * Target OS: Windows 8.1 RT (ARM32, ACPI 5.0).
 * Every physical base address, GSIV, I2C address, and TLMM GPIO is derived from
 * Samsung's msm8916-sec-gt5note8wifi-eur-r02.dts and mainline Linux msm8916.dtsi.
 */

DefinitionBlock ("DSDT.aml", "DSDT", 2, "SAMSNG", "SMP350  ", 0x00000001)
{
    Scope (\_SB)
    {
        /* =====================================================================
         * Processors (4x ARM Cortex-A53 in AArch32 mode)
         * ===================================================================== */
        Device (CPU0)
        {
            Name (_HID, "ACPI0007")
            Name (_UID, 0)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
        }

        Device (CPU1)
        {
            Name (_HID, "ACPI0007")
            Name (_UID, 1)
            Method (_STA, 0, NotSerialized) { Return (0x00) }
        }

        Device (CPU2)
        {
            Name (_HID, "ACPI0007")
            Name (_UID, 2)
            Method (_STA, 0, NotSerialized) { Return (0x00) }
        }

        Device (CPU3)
        {
            Name (_HID, "ACPI0007")
            Name (_UID, 3)
            Method (_STA, 0, NotSerialized) { Return (0x00) }
        }

        /* =====================================================================
         * Qualcomm TLMM GPIO Controller (122 GPIOs, 0x1000 stride, GSIV 240)
         * ===================================================================== */
        Device (TLMM)
        {
            Name (_HID, "QCOM240C")
            Name (_UID, 0)
            Method (_CRS, 0, NotSerialized)
            {
                Name (RBUF, ResourceTemplate ()
                {
                    Memory32Fixed (ReadWrite, 0x01000000, 0x00300000)
                    Interrupt (ResourceConsumer, Level, ActiveHigh, Shared, , , )
                    {
                        240
                    }
                })
                Return (RBUF)
            }
        }

        /* =====================================================================
         * Qualcomm SPMI / PMIC Arbiter v2 (PM8916)
         * ===================================================================== */
        Device (SPMI)
        {
            Name (_HID, "QCOM240A")
            Name (_UID, 0)
            Method (_CRS, 0, NotSerialized)
            {
                Name (RBUF, ResourceTemplate ()
                {
                    Memory32Fixed (ReadWrite, 0x0200F000, 0x00001000)
                    Memory32Fixed (ReadWrite, 0x02400000, 0x00800000)
                    Memory32Fixed (ReadWrite, 0x02C00000, 0x00400000)
                    Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, , , )
                    {
                        222
                    }
                })
                Return (RBUF)
            }
        }

        /* =====================================================================
         * Qualcomm BLSP1 BAM DMA Engine (0x07884000, GSIV 270)
         * ===================================================================== */
        Device (BAM1)
        {
            Name (_HID, "QCOM2425")
            Name (_UID, 1)
            Method (_CRS, 0, NotSerialized)
            {
                Name (RBUF, ResourceTemplate ()
                {
                    Memory32Fixed (ReadWrite, 0x07884000, 0x00023000)
                    Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, , , )
                    {
                        270
                    }
                })
                Return (RBUF)
            }
        }

        /* =====================================================================
         * SDHC1: Internal 16 GB eMMC (8-bit, Non-Removable)
         * Live SM-P350 X-ray v2 proved 0x07824900 + GIC155 works 100% as a
         * generic SDHCI 3.0 host (RESET_ALL, PWR cycle, PIO & 32-bit ADMA2 LBA0).
         * Expose pure _HID PNP0D40 (NOT QCOM2466) so inbox sdbus.inf binds the
         * standard SDA SDHCI path instead of Qualcomm's QCOM2466 PEP profile.
         * ===================================================================== */
        Device (SDC1)
        {
#ifdef SM_P350_SDC_HID_QCOM
            Name (_HID, "QCOM2466")
            Name (_CID, "ACPIQCOM2466")
#else
            Name (_HID, EisaId ("PNP0D40"))
#endif
#ifdef SM_P350_DIAG_NOSDC
            Method (_STA, 0, NotSerialized) { Return (0x00) }
#else
            Name (_STA, 0x0F)
#endif
            Name (_UID, Zero)
            Name (_CCA, Zero)
            Method (_CRS, 0, NotSerialized)
            {
                Name (RBUF, ResourceTemplate ()
                {
                    Memory32Fixed (ReadWrite, 0x07824900, 0x00000200)
                    Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, , , )
                    {
#ifdef SM_P350_SDC_IRQ_156
                        156
#else
                        155
#endif
                    }
                })
                Return (RBUF)
            }

#ifndef SM_P350_SDC_NO_EMMC
            Device (EMMC)
            {
                Name (_ADR, 0x00000008)
                Method (_RMV, 0, NotSerialized) { Return (Zero) }
            }
#endif
        }

        /* =====================================================================
         * SDHC2: External microSD Slot (disabled during eMMC bring-up so inbox
         * sdbus.sys does not touch unclocked 0x07864900 when no SD is inserted
         * or before QCOM240C TLMM GPIO driver is installed).
         * ===================================================================== */
        Device (SDC2)
        {
            Name (_HID, "QCOM2466")
            Name (_UID, 1)
            Method (_STA, 0, NotSerialized) { Return (0x00) }
            Method (_CRS, 0, NotSerialized)
            {
                Name (RBUF, ResourceTemplate ()
                {
                    Memory32Fixed (ReadWrite, 0x07864900, 0x00000200)
                    Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, , , )
                    {
                        157
                    }
                })
                Return (RBUF)
            }
        }

        /* =====================================================================
         * ChipIdea USB 2.0 OTG Controller (0x078D9000, GSIV 166)
         * IMPORTANT: Do NOT expose _CID PNP0D20 at 0x078D9000! ChipIdea vendor
         * regs start at 0x078D9000 (EHCI caps are at +0x100) and USB_HS clocks
         * are not initialized for EHCI host mode -> inbox usbehci.sys crashes
         * with SYSTEM_THREAD_EXCEPTION_NOT_HANDLED (0x7E).
         * ===================================================================== */
        Device (USB0)
        {
            Name (_HID, "QCOM24B7")
            Name (_UID, 0)
            Method (_STA, 0, NotSerialized) { Return (0x00) }
            Method (_CRS, 0, NotSerialized)
            {
                Name (RBUF, ResourceTemplate ()
                {
                    Memory32Fixed (ReadWrite, 0x078D9000, 0x00000300)
                    Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, , , )
                    {
                        166
                    }
                })
                Return (RBUF)
            }
        }

        /* =====================================================================
         * BLSP1 UART2: Debug Console Serial Port (0x078B0000, GSIV 140)
         * ===================================================================== */
        Device (UAR2)
        {
            Name (_HID, "QCOM2404")
            Name (_UID, 2)
            Method (_CRS, 0, NotSerialized)
            {
                Name (RBUF, ResourceTemplate ()
                {
                    Memory32Fixed (ReadWrite, 0x078B0000, 0x00001000)
                    Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, , , )
                    {
                        140
                    }
                })
                Return (RBUF)
            }
        }

        /* =====================================================================
         * BLSP1 I2C2 (0x078B6000, GSIV 128): Sensors (CM3323 Light, LIS2HH12 Accel)
         * ===================================================================== */
        Device (I2C2)
        {
            Name (_HID, "QCOM2402")
            Name (_UID, 2)
            Method (_CRS, 0, NotSerialized)
            {
                Name (RBUF, ResourceTemplate ()
                {
                    Memory32Fixed (ReadWrite, 0x078B6000, 0x00000500)
                    Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, , , )
                    {
                        128
                    }
                })
                Return (RBUF)
            }

            Device (ACC0)
            {
                Name (_HID, "STMA0001")
                Name (_UID, 0)
                Method (_CRS, 0, NotSerialized)
                {
                    Name (RBUF, ResourceTemplate ()
                    {
                        I2cSerialBus (0x001D, ControllerInitiated, 400000, AddressingMode7Bit, "\\_SB.I2C2", 0, ResourceConsumer, , )
                        GpioInt (Level, ActiveHigh, Exclusive, PullNone, 0, "\\_SB.TLMM", 0, ResourceConsumer, , )
                        {
                            115
                        }
                    })
                    Return (RBUF)
                }
            }

            Device (LGT0)
            {
                Name (_HID, "CPLA3323")
                Name (_UID, 0)
                Method (_CRS, 0, NotSerialized)
                {
                    Name (RBUF, ResourceTemplate ()
                    {
                        I2cSerialBus (0x0010, ControllerInitiated, 400000, AddressingMode7Bit, "\\_SB.I2C2", 0, ResourceConsumer, , )
                    })
                    Return (RBUF)
                }
            }
        }

        /* =====================================================================
         * BLSP1 I2C3 (0x078B7000, GSIV 129): Wacom EMR S-Pen Digitizer (0x56)
         * Unique to SM-P350 (gt5note8wifi):
         *   IRQ = GPIO 49, Sense = GPIO 31, PDCT = GPIO 101, FWE1 = GPIO 106, VDD_EN = GPIO 17
         * ===================================================================== */
        Device (I2C3)
        {
            Name (_HID, "QCOM2402")
            Name (_UID, 3)
            Method (_CRS, 0, NotSerialized)
            {
                Name (RBUF, ResourceTemplate ()
                {
                    Memory32Fixed (ReadWrite, 0x078B7000, 0x00000500)
                    Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, , , )
                    {
                        129
                    }
                })
                Return (RBUF)
            }

            Device (WAC0)
            {
                Name (_HID, "WCOM5000")
                Name (_UID, 0)
                Method (_CRS, 0, NotSerialized)
                {
                    Name (RBUF, ResourceTemplate ()
                    {
                        I2cSerialBus (0x0056, ControllerInitiated, 400000, AddressingMode7Bit, "\\_SB.I2C3", 0, ResourceConsumer, , )
                        GpioInt (Edge, ActiveHigh, Exclusive, PullNone, 0, "\\_SB.TLMM", 0, ResourceConsumer, , )
                        {
                            49
                        }
                        GpioIo (Exclusive, PullNone, 0, 0, IoRestrictionOutputOnly, "\\_SB.TLMM", 0, ResourceConsumer, , )
                        {
                            17, 106
                        }
                        GpioIo (Exclusive, PullNone, 0, 0, IoRestrictionInputOnly, "\\_SB.TLMM", 0, ResourceConsumer, , )
                        {
                            31, 101
                        }
                    })
                    Return (RBUF)
                }
            }
        }

        /* =====================================================================
         * BLSP1 I2C4 (0x078B8000, GSIV 130): Maxim MAX77849 Fuel Gauge (0x36)
         * ===================================================================== */
        Device (I2C4)
        {
            Name (_HID, "QCOM2402")
            Name (_UID, 4)
            Method (_CRS, 0, NotSerialized)
            {
                Name (RBUF, ResourceTemplate ()
                {
                    Memory32Fixed (ReadWrite, 0x078B8000, 0x00000500)
                    Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, , , )
                    {
                        130
                    }
                })
                Return (RBUF)
            }

            Device (BATT)
            {
                Name (_HID, "MAXM7849")
                Name (_UID, 0)
                Method (_CRS, 0, NotSerialized)
                {
                    Name (RBUF, ResourceTemplate ()
                    {
                        I2cSerialBus (0x0036, ControllerInitiated, 400000, AddressingMode7Bit, "\\_SB.I2C4", 0, ResourceConsumer, , )
                        GpioInt (Edge, ActiveLow, Exclusive, PullNone, 0, "\\_SB.TLMM", 0, ResourceConsumer, , )
                        {
                            121
                        }
                    })
                    Return (RBUF)
                }
            }
        }

        /* =====================================================================
         * BLSP1 I2C5 (0x078B9000, GSIV 131): Zinitix BT532/BT541 Touchscreen (0x20)
         * IRQ = GPIO 13 (falling), VDD_EN = GPIO 73
         * ===================================================================== */
        Device (I2C5)
        {
            Name (_HID, "QCOM2402")
            Name (_UID, 5)
            Method (_CRS, 0, NotSerialized)
            {
                Name (RBUF, ResourceTemplate ()
                {
                    Memory32Fixed (ReadWrite, 0x078B9000, 0x00000500)
                    Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, , , )
                    {
                        131
                    }
                })
                Return (RBUF)
            }

            Device (ZNT0)
            {
                Name (_HID, "ZNTX0532")
                Name (_UID, 0)
                Method (_CRS, 0, NotSerialized)
                {
                    Name (RBUF, ResourceTemplate ()
                    {
                        I2cSerialBus (0x0020, ControllerInitiated, 400000, AddressingMode7Bit, "\\_SB.I2C5", 0, ResourceConsumer, , )
                        GpioInt (Edge, ActiveLow, Exclusive, PullNone, 0, "\\_SB.TLMM", 0, ResourceConsumer, , )
                        {
                            13
                        }
                        GpioIo (Exclusive, PullNone, 0, 0, IoRestrictionOutputOnly, "\\_SB.TLMM", 0, ResourceConsumer, , )
                        {
                            73
                        }
                    })
                    Return (RBUF)
                }
            }
        }

        /* =====================================================================
         * Windows Inbox GPIO Buttons Array (PNP0C40):
         *   Home (GPIO 109), Volume Up (GPIO 107), Hall Cover Sensor (GPIO 52)
         * ===================================================================== */
        Device (BTNS)
        {
            Name (_HID, "PNP0C40")
            Name (_UID, 0)
            Method (_STA, 0, NotSerialized) { Return (0x00) }
            Method (_CRS, 0, NotSerialized)
            {
                Name (RBUF, ResourceTemplate ()
                {
                    GpioInt (Edge, ActiveBoth, Exclusive, PullUp, 0, "\\_SB.TLMM", 0, ResourceConsumer, , )
                    {
                        109 /* Home / Windows Key */
                    }
                    GpioInt (Edge, ActiveBoth, Exclusive, PullUp, 0, "\\_SB.TLMM", 0, ResourceConsumer, , )
                    {
                        107 /* Volume Up */
                    }
                    GpioInt (Edge, ActiveBoth, Exclusive, PullUp, 0, "\\_SB.TLMM", 0, ResourceConsumer, , )
                    {
                        52 /* Hall Sensor / Cover Switch */
                    }
                })
                Return (RBUF)
            }
        }

        /* =====================================================================
         * Adreno 306 GPU + MDSS Display Subsystem (0x01C00000 / 0x01A00000)
         * ===================================================================== */
        Device (GPU0)
        {
            Name (_HID, "QCOM243A")
            Name (_UID, 0)
            Method (_CRS, 0, NotSerialized)
            {
                Name (RBUF, ResourceTemplate ()
                {
                    Memory32Fixed (ReadWrite, 0x01C00000, 0x00040000)
                    Memory32Fixed (ReadWrite, 0x01A00000, 0x00100000)
                    Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, , , )
                    {
                        65,  /* KGSL-3D0 (SPI 33) */
                        104  /* MDSS (SPI 72) */
                    }
                })
                Return (RBUF)
            }
        }
    }
}

/* Copyright (c) 2014, The Linux Foundation. All rights reserved.
 * Adapted for Samsung Galaxy Tab A 8.0 with S Pen (SM-P350 / APQ8016).
 */

#ifndef __IRQS_MSM8916_H
#define __IRQS_MSM8916_H

/* 0-15:  SGI (software generated interrupts)
 * 16-31: PPI (private peripheral interrupts)
 * 32+:   SPI (shared peripheral interrupts)
 */
#define GIC_PPI_START                          16
#define GIC_SPI_START                          32

#define INT_QTMR_HYP_TIMER_EXP                 (GIC_PPI_START + 1)
#define INT_QTMR_SECURE_PHY_TIMER_EXP          (GIC_PPI_START + 2)
#define INT_QTMR_NON_SECURE_PHY_TIMER_EXP      (GIC_PPI_START + 3)
#define INT_QTMR_VIRTUAL_TIMER_EXP             (GIC_PPI_START + 4)

#define INT_QTMR_FRM_0_PHYSICAL_TIMER_EXP      (GIC_SPI_START + 8)
#define INT_QTMR_FRM_0_PHYSICAL_TIMER_EXP_8x16 (GIC_SPI_START + 8)
#define INT_QTMR_FRM_1_PHYSICAL_TIMER_EXP      (GIC_SPI_START + 9)

#define SDCC1_HC_IRQ                           (GIC_SPI_START + 123)
#define SDCC1_PWRCTL_IRQ                       (GIC_SPI_START + 138)
#define SDCC2_HC_IRQ                           (GIC_SPI_START + 125)
#define SDCC2_PWRCTL_IRQ                       (GIC_SPI_START + 221)

#define USB1_HS_IRQ                            (GIC_SPI_START + 134)
#define USB1_HS_BAM_IRQ                        (GIC_SPI_START + 135)
#define INT_USB_HS                             USB1_HS_IRQ

#define EE0_KRAIT_HLOS_SPMI_PERIPH_IRQ         (GIC_SPI_START + 190)

#define NR_MSM_IRQS                            256
#define NR_GPIO_IRQS                           173
#define NR_BOARD_IRQS                          0
#define NR_IRQS                                (NR_MSM_IRQS + NR_GPIO_IRQS + NR_BOARD_IRQS)

#define BLSP_QUP_IRQ(blsp_id, qup_id)          (GIC_SPI_START + 95 + (qup_id))

#endif /* __IRQS_MSM8916_H */

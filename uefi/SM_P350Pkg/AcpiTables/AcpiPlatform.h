/*
 * Common ACPI 5.0 definitions for Samsung Galaxy Tab A 8.0 with S Pen
 * (SM-P350 / gt5note8wifi, Qualcomm Snapdragon 410 APQ8016).
 */

#ifndef _SM_P350_ACPI_PLATFORM_H_
#define _SM_P350_ACPI_PLATFORM_H_

#include <IndustryStandard/Acpi50.h>
#include <IndustryStandard/Acpi51.h>

#define ACPI_OEM_ID_ARRAY         {'S','A','M','S','N','G'}
#define ACPI_OEM_TABLE_ID         SIGNATURE_64 ('S','M','P','3','5','0',' ',' ')
#define ACPI_OEM_REVISION         0x00000001
#define ACPI_CREATOR_ID           SIGNATURE_32 ('W','I','N','R')
#define ACPI_CREATOR_REVISION     0x00000001

#define APQ8016_GICD_BASE         0x0B000000ULL
#define APQ8016_GICC_BASE         0x0B002000ULL
#define APQ8016_WDOG_BASE         0x0B017000ULL
#define APQ8016_QTMR_AC_BASE      0x0B020000ULL
#define APQ8016_QTMR_F0_BASE      0x0B021000ULL
#define APQ8016_QTMR_F0_EL0_BASE  0x0B022000ULL
#define APQ8016_UART2_BASE        0x078B0000ULL

/* Microsoft ARM Multi-Processor Parking Protocol mailboxes (in reserved 0x80000000-0x801FFFFF) */
#define SM_P350_MP_PARK_CPU0      0x800F0000ULL
#define SM_P350_MP_PARK_CPU1      0x800F1000ULL
#define SM_P350_MP_PARK_CPU2      0x800F2000ULL
#define SM_P350_MP_PARK_CPU3      0x800F3000ULL

/* APQ8016 GICv2 GSIVs */
#define APQ8016_GSIV_TIMER_HYP    17U /* PPI 1 */
#define APQ8016_GSIV_TIMER_SEC    18U /* PPI 2 */
#define APQ8016_GSIV_TIMER_NS     19U /* PPI 3 */
#define APQ8016_GSIV_TIMER_VIRT   20U /* PPI 4 */
#define APQ8016_GSIV_PMU          23U /* PPI 7 */
#define APQ8016_GSIV_WDOG         35U /* SPI 3 */
#define APQ8016_GSIV_QTMR_F0_V    39U /* SPI 7 */
#define APQ8016_GSIV_QTMR_F0      40U /* SPI 8 */
#define APQ8016_GSIV_UART2        140U /* SPI 108 */

#define ACPI_HEADER_INIT(Sig, Type, Rev) { \
    Sig, \
    sizeof (Type), \
    Rev, \
    0, /* Checksum filled by AcpiTableDxe */ \
    ACPI_OEM_ID_ARRAY, \
    ACPI_OEM_TABLE_ID, \
    ACPI_OEM_REVISION, \
    ACPI_CREATOR_ID, \
    ACPI_CREATOR_REVISION \
}

#endif /* _SM_P350_ACPI_PLATFORM_H_ */

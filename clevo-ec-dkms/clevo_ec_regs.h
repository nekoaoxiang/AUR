/* SPDX-License-Identifier: GPL-2.0 */
/*
 * clevo_ec_regs.h - Hardware register map & ACPI protocol definitions
 *                   for Clevo/Colorful EC (verified on COLORFIRE MEOW R16 24H)
 *
 * All offsets are decoded from DSDT AML Field tables (see docs/ec_register_map.md
 * and tools/parse_ec_fields.py).
 *
 * Address model:
 *   DSDT OperationRegion (RAM,  SystemMemory, 0xFE708100, 0x1000)
 *   DSDT OperationRegion (RAM2, SystemMemory, 0xFE708300, 0x0100)  [RAM + 0x200]
 *   DSDT OperationRegion (EC81, EmbeddedControl, 0, 0xFF)          [ports 0x62/0x66]
 *   DSDT OperationRegion (OGNS, SystemMemory, 0xCAF7A718, 0x02A8)  [ACPI NVS]
 *
 * Registers > 0xFF (fans, curves, RGB) require MMIO (ioremap); ec_read()/ec_write()
 * take a u8 offset and silently truncate >= 0x100.
 */
#ifndef _CLEVO_EC_REGS_H
#define _CLEVO_EC_REGS_H

/* EC RAM MMIO window */
#define CLEVO_EC_RAM_BASE		0xFE708100UL
#define CLEVO_EC_RAM_SIZE		0x1000

/* Forbidden BIOS/EC power management mailbox (PRIN/PCAD/PWRL) */
#define CLEVO_EC_FORBIDDEN_START	0x072
#define CLEVO_EC_FORBIDDEN_END		0x090

/* FCMD polling timeout (ms) */
#define CLEVO_EC_CMD_TIMEOUT_MS		100

/* --- Temperatures & thermal thresholds --- */
#define EC_AC0				0x004	/* u8  constant threshold (100) */
#define EC_PSV				0x005	/* u8  constant passive threshold (99) */
#define EC_CRT				0x006	/* u8  constant critical threshold (103) */
#define EC_TMP				0x007	/* u8  CPU Tctl temperature (sole live temp) */
#define EC_AC1				0x008	/* u8  constant threshold (46) */
#define EC_TMPA				0x00A	/* u8  AML gap: low-gain (~0.2), experimental only */
#define EC_TMPB				0x00B	/* u8  AML gap: low-gain (~0.18), experimental only */
#define EC_TMPC				0x00C	/* u8  AML gap: constant 0 */
#define EC_TMPD				0x00D	/* u8  AML gap: low-gain (~0.11), experimental only */
#define EC_BTMP				0x06C	/* u16 constant 0 (battery temp unused) */
#define EC_CVRT				0x092	/* u8  constant 222 */
#define EC_GTVR				0x093	/* u8  constant 88 */
#define EC_FANT				0x094	/* u8  constant 83 (dead AML field) */
#define EC_SKNT				0x095	/* u8  constant 0 (dead AML field) */
#define EC_AMBT				0x096	/* u8  constant 0 (dead AML field) */
#define EC_MCRT				0x097	/* u8  constant 0 (dead AML field) */
#define EC_TSD0				0x09E	/* u8  constant 0 (dead AML field) */
#define EC_TSD1				0x09F	/* u8  constant 0 (dead AML field) */

/* --- Unverified u16 power candidates --- */
#define EC_MCHP				0x0A3
#define EC_SYSP				0x0A5
#define EC_CPAP				0x0A7
#define EC_MCAP				0x0A9
#define EC_SYAP				0x0AB
#define EC_CFSP				0x0AD
#define EC_CPUE				0x0AF

/* --- Fan sensors & status --- */
#define EC_DUT1				0x0CE	/* u8  unused on this firmware (0) */
#define EC_DUT2				0x0CF	/* u8  unused on this firmware (0) */
#define EC_RPM1				0x0D0	/* u16 LE inverse tachometer (~2.156M / RPM) */
#define EC_RPM2				0x0D2	/* u16 LE */
#define EC_RPM4				0x0D4	/* u16 LE */
#define EC_RPM3				0x0E0	/* u16 LE */

/* --- Flags, switches, power state --- */
#define EC_ADP				0x010	/* u8  bit0 = AC adapter present */
#define EC_ADP_BIT			0x01
#define EC_PRC1				0x074	/* u8  0x22 = transient 50/60/55W branch */
#define EC_PRC1_MAGIC			0x22
#define EC_OEM3				0x0CA	/* u16 LE capability bitmap */
#define EC_OEM4				0x0CC	/* u8  hotkey scancode */
#define EC_AIRP				0x0D9	/* u8  airplane mode */
#define EC_WINF				0x0DA	/* u8  Windows flag */
#define EC_ECKS				0x0E2	/* u8  EC switch bits */
#define EC_XFAN				0x0E7	/* u8  legacy global manual fan setpoint */
#define EC_FLSH				0x0E8	/* u8  bit4 = EC flash in progress */
#define EC_FLSH_BIT			0x10
#define EC_KPCR				0x0E9	/* u8  bit0 = keyboard power control */
#define EC_KPCR_BIT			0x01
#define EC_PDFG				0x0EA	/* u8  bit3 = power diverted to dGPU (15W cap) */
#define EC_PDFG_BIT			0x08
#define EC_PDFG_STAPM_MW		15000

/* --- CPU power cap mirrors (u16 LE, mW; truncates values > 65535) --- */
#define EC_PL1T				0x0F0	/* u16 LE Fast (short-term) power cap mirror */
#define EC_PL2T				0x0F2	/* u16 LE Long (sustained) power cap mirror */
#define EC_TAUT				0x0F4	/* u8  time constant */

/* --- EC command mailbox (0xF8-0xFD; port space & MMIO alias same regs) --- */
#define EC_FCMD				0x0F8
#define EC_FDAT				0x0F9
#define EC_FBUF				0x0FA
#define EC_FBF1				0x0FB
#define EC_FBF2				0x0FC
#define EC_FBF3				0x0FD
#define EC_CLCD				0x0FE

/* --- Secondary record mailbox --- */
#define EC_ACMD				0x0A0
#define EC_ADAT				0x0A1
#define EC_ABUF				0x0A2

/* --- RAM2 region (EC RAM + 0x200) --- */
#define EC_FANB				0x200	/* 112-byte static RPM/record buffer */
#define EC_F4CR				0x270	/* u16 BE fan 4 current RPM */
#define EC_SF4R				0x272	/* u16 BE fan 4 setpoint (read-only/inert) */
#define EC_F4ID				0x274	/* u8 */
#define EC_F1CR				0x2B6	/* u16 BE fan 1 (CPU) current RPM */
#define EC_F2CR				0x2B8	/* u16 BE fan 2 (GPU) current RPM */
#define EC_F3CR				0x2BA	/* u16 BE fan 3 current RPM */
#define EC_SF1R				0x2BC	/* u16 BE fan 1 setpoint (inert) */
#define EC_SF2R				0x2BE	/* u16 BE */
#define EC_SF3R				0x2C0	/* u16 BE */
#define EC_F1ID				0x2C2	/* u8 */
#define EC_F2ID				0x2C3	/* u8 */
#define EC_F3ID				0x2C4	/* u8 */
#define EC_PPPW				0x2C5	/* u16 */
#define EC_F1IO				0x2C9	/* u8  constant 0 on this firmware */
#define EC_F2IO				0x2CA	/* u8 */
#define EC_F3IO				0x2CB	/* u8 */
#define EC_F4IO				0x2CC	/* u8 */
#define EC_VER1				0x2CF	/* u8  EC firmware version byte 1 */
#define EC_VER2				0x2D0	/* u8  EC firmware version byte 2 */

/* --- Vendor 4-point fan curve table (inert on this EC firmware, read-useful) --- */
#define CLEVO_CURVE_FANS		3
#define CLEVO_CURVE_POINTS		4
#define EC_P1F1				0x28C
#define EC_P1D1				0x290
#define EC_SH11				0x294
#define EC_P1F2				0x29A
#define EC_P1D2				0x29E
#define EC_SH21				0x2A2
#define EC_P1F3				0x2A8
#define EC_P1D3				0x2AC
#define EC_SH31				0x2B0

/* --- Keyboard RGB registers (not live mirrors of FCMD 0xCA writes) --- */
#define EC_KLCR				0x280
#define EC_KLCR_G			0x281
#define EC_KLCR_B			0x282
#define EC_KMCR				0x283
#define EC_KMCR_G			0x284
#define EC_KMCR_B			0x285
#define EC_KRCR				0x286
#define EC_KRCR_G			0x287
#define EC_KRCR_B			0x288
#define EC_KBNS				0x289
#define EC_FANC				0x28A
#define EC_KBLD				0x28B

/* --- Keyboard MCU mailbox (unreferenced in ACPI) --- */
#define EC_MGI0				0x2DF
#define EC_MGO0				0x2EF
#define EC_MSTS				0x2FF

/* --- FCMD opcodes --- */
#define EC_CMD_READ_INDEX		0xB8	/* FDAT=idx -> read FDAT/FBUF/FBF1 */
#define EC_CMD_READ_INFO		0xC0	/* FDAT=idx -> read FDAT/FBUF/FBF1/FBF2 */
#define EC_CMD_FAN_DUTY			0xC1	/* FDAT=fan(1..4), FBUF=duty; or FDAT=0xFF, FBUF=fan -> auto */
#define EC_FAN_AUTO_MARK		0xFF
#define EC_CMD_KB_COLOR_1Z		0xC2	/* 9-bit single-zone color */
#define EC_CMD_KB_LED			0xC4	/* FDAT=0x02 brightness; 0x0D on; 0x0E off */
#define EC_CMD_KB_COLOR			0xCA	/* FDAT=zone+3, FBUF=B, FBF1=R, FBF2=G */
#define EC_KB_ZONE_BASE			3
#define EC_CMD_BAT_CHARGE		0xCB	/* FDAT=BTCP, FBUF=BSCP, FBF1=BAEE */
#define EC_CMD_KB_RGB_UNIFIED		0xCC	/* unified RGB write (ZEVT 0x79/0x07) */
#define EC_CMD_FAN_MANUAL		0xCD	/* FDAT=0x02, FBUF=1 manual / 0 auto (legacy XFAN) */
#define EC_CMD_LED_BRIGHT		0xDD	/* panel backlight / display status */

/* --- OGNS ACPI NVS region (0xCAF7A718, 0x2A8 bytes) --- */
#define CLEVO_OGNS_BASE			0xCAF7A718UL
#define CLEVO_OGNS_SIZE			0x02A8

/* Battery charge control fields in OGNS */
#define CLEVO_OGNS_BAEE			0x013	/* u8  bit1 = charge limit enabled */
#define CLEVO_OGNS_BTCP			0x014	/* u8  stop threshold (%) */
#define CLEVO_OGNS_BSCP			0x015	/* u8  start threshold (%) */

/* Battery-mode power limits (D group) */
#define CLEVO_OGNS_DSPT			0x05B	/* u32 LE battery STAPM (mW) */
#define CLEVO_OGNS_DFPT			0x05F	/* u32 LE battery Fast (mW) */
#define CLEVO_OGNS_DLPT			0x063	/* u32 LE battery Long (mW) */

/* Panel owner / dGPU presence flag */
#define CLEVO_OGNS_PSF0			0x243	/* u32 LE; bit4 = dGPU panel/always-on */
#define CLEVO_OGNS_PSF_DGPU_BIT		0x10

/* Fn+1 max-fan perf power limits (T group) */
#define CLEVO_OGNS_TSPT			0x27B	/* u32 LE Fn+1 STAPM (mW) */
#define CLEVO_OGNS_TPFT			0x27F	/* u32 LE Fn+1 Fast (mW) */
#define CLEVO_OGNS_TPLT			0x283	/* u32 LE Fn+1 Long (mW) */
#define CLEVO_OGNS_TPTM			0x287	/* u8  Fn+1 thermal limit (C) */

/* dGPU TGP limits (NPCF) */
#define CLEVO_OGNS_AMAP			0x299	/* u16 LE */
#define CLEVO_OGNS_AMIP			0x29B	/* u16 LE */
#define CLEVO_OGNS_ACBP			0x29D	/* u16 LE */
#define CLEVO_OGNS_ATPF			0x29F	/* u16 LE */
#define CLEVO_OGNS_CMAP			0x2A2	/* u16 LE */
#define CLEVO_OGNS_CCBP			0x2A4	/* u16 LE */

/* --- ACPI namespace paths & ZEVT protocol --- */
#define CLEVO_ACPI_ZEVT_PATH		"\\_SB.DCHU.ZEVT"
#define CLEVO_ACPI_DD25_PATH		"\\_SB.PCI0.LPC0.DD25"
#define CLEVO_ACPI_CCMO_PATH		"\\_SB.PCI0.LPC0.CCMO"
#define CLEVO_ACPI_PFLG_PATH		"\\_SB.DCHU.PFLG"
#define CLEVO_ACPI_Q59A_PATH		"\\_SB.PCI0.LPC0.Q59A"

#define CLEVO_ZEVT_BAT_SET		0x76	/* subcmd in Buffer[3] */
#define CLEVO_ZEVT_BAT_SUB_APPLY	0x05	/* apply BAEE + ECMD 0xCB + Notify BAT0 */
#define CLEVO_ZEVT_BAT_SUB_THR		0x06	/* set BSCP/BTCP in NVS */
#define CLEVO_ZEVT_BAT_GET		0x77	/* returns (BAEE>>1)|(BSCP<<8)|(BTCP<<16) */

#define CLEVO_ZEVT_PERF_FUNC		0x79	/* general subcommand group */
#define CLEVO_ZEVT_PERF_SUB		0x19	/* SET_PERF_PROF (Buffer[0] = CCMO) */

/* Battery threshold bounds */
#define CLEVO_BAT_STOP_MIN		50
#define CLEVO_BAT_STOP_MAX		100
#define CLEVO_BAT_START_MAX		99
#define CLEVO_BAT_START_GAP		5
#define CLEVO_BAT_BAEE_LIMIT		0x01	/* bit0 after >>1 (raw bit1 in NVS) */

#endif /* _CLEVO_EC_REGS_H */

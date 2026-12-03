/* SPDX-License-Identifier: GPL-2.0-only
 *
 * Hardware item #19, stage 0: Bluetooth (BCM4361 combo chip, HCI H4 over UART1 @ 0x10830000), run by the loader
 * before XNU (MMU off). Boot-arg btprobe=N, default off. Log lines are prefixed "BT:".
 *   btprobe=1  power BT_REG_ON, UART1 115200 8N1 no flow control, HCI_Reset, read Command Complete
 *   btprobe=2  + HCI_Read_Local_Version, HCI_Read_BD_ADDR, then retry the reset with RTS/CTS flow control on
 *   btprobe=3  + Broadcom patchram download (0xfc2e, the .hcd records, 0xfc4e inside the file), HCI_Reset again,
 *              Read_Local_Version again (needs -DBT_HAVE_HCD and the blob symbols bt_hcd / bt_hcd_end, see report)
 *   btprobe=4  + raise the UART baud rate with 0xfc18 (460800: the clock here is the 26 MHz oscillator)
 * Sources (read, not copied): Samsung ref/s8kernel-tgp-p exynos8895(-dreamlte_common).dtsi (uart@10830000, bt_en gpj1-7,
 * bt_btwake gpj1-4, bt_hostwake gpa2-3, uart1 pins gpa4-1..4 function 2), cal-if/exynos8895/cmucal-sfr.c (PERIC1 gates),
 * Linux hci_bcm.c / brcm_patchram_plus for the vendor commands.
 *
 * SAFETY: nothing is read from a block unless its clock gate was opened first with a write to an always-readable
 * CMU register, and every wait is bounded by a timeout counted in cntpct ticks (no endless loop anywhere).
 * Powering BT_REG_ON only drives a GPIO output; the chip rails (VBAT/VDDIO, the 32.768 kHz LPO clock from the PMIC)
 * are assumed to be on exactly as the Wi-Fi path (smp_probe.c wifi_bringup) leaves them. Not touched: PMU, PCIe, PHY.
 *
 * Built like the rest of the loader: -ffreestanding -mgeneral-regs-only -mstrict-align, no libc, no ABS64 relocations.
 * Everything carries the bt_ prefix. Compiles; NOT run on hardware.
 */
#include <stdint.h>

#define BT_TIMER_HZ	26000000ULL
#define BT_UART		0x10830000UL
#define BT_CMU_PERIC1	0x10800000UL
#define BT_MUX_USER	(BT_CMU_PERIC1 + 0x0180)	/* PLL_CON0 MUX_CLKCMU_PERIC1_UART_BT_USER, bit4 SEL (0 = OSC 26 MHz), bit7 BUSY */
#define BT_GATE_UCLK	(BT_CMU_PERIC1 + 0x207c)	/* GOUT EXT_UCLK: bit21 CG_VAL, bit20 MANUAL, bit28 auto-gating enable */
#define BT_GATE_PCLK	(BT_CMU_PERIC1 + 0x2080)	/* GOUT PCLK, same layout */
#define BT_GPJ1		0x11430000UL			/* FSYS1 pin controller, bank gpj1 at +0 (same one wifi uses): CON +0, DAT +4 */
#define BT_GPA2		(0x164B0000UL + 0x60)		/* ALIVE pin controller, bank gpa2: HOST_WAKE = gpa2-3 */
#define BT_GPA4		(0x164B0000UL + 0xA0)		/* ALIVE pin controller, bank gpa4: uart1 RXD 1, TXD 2, CTS 3, RTS 4 (function 2) */

/* Exynos UART registers */
#define ULCON	0x00
#define UCON	0x04
#define UFCON	0x08
#define UMCON	0x0c	/* bit0 RTS (manual), bit4 AFC (auto flow control) */
#define UTRSTAT	0x10	/* bit0 rx data ready, bit1 tx buffer empty, bit2 transmitter empty */
#define UERSTAT	0x14
#define UTXH	0x20
#define URXH	0x24
#define UBRDIV	0x28
#define UFRACVAL 0x2c

/* UCON: rx/tx mode = 1 (polled), clock select bits [11:10]. For Exynos with 'samsung,separate-uart-clk' Linux selects
 * the separate UART clock (index 3 = EXT_UCLK). UNVERIFIED: if no byte ever comes back, try 0x400 / 0x800 / 0x000. */
#ifndef BT_UCON_CLKSEL
#define BT_UCON_CLKSEL	(3u << 10)
#endif
#define BT_UCON		(0x5u | BT_UCON_CLKSEL)

typedef void (*bt_kv_t)(const char *, uint64_t);
typedef void (*bt_out_t)(const char *);

static inline uint32_t bt_rd(uintptr_t a) { return *(volatile uint32_t *)a; }
static inline void bt_wr(uintptr_t a, uint32_t v) { *(volatile uint32_t *)a = v; }
static inline uint64_t bt_ticks(void)
{
	uint64_t v;
	__asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(v));
	return v;
}
static void bt_us(uint32_t us)
{
	uint64_t end = bt_ticks() + (uint64_t)us * (BT_TIMER_HZ / 1000000ULL);
	while ((int64_t)(bt_ticks() - end) < 0)
		;
}

static uint32_t bt_clock_hz = 26000000;	/* the UART input clock chosen above */

/* Program UBRDIV/UFRACVAL for 'baud' (16x oversampling). Returns the baud rate actually produced. */
static uint32_t bt_set_baud(uint32_t baud)
{
	uint64_t x16 = (uint64_t)baud * 16;
	uint32_t div = (uint32_t)((bt_clock_hz + x16 / 2) / x16);	/* rounded ratio, >= 1 */
	if (div < 1)
		div = 1;
	/* UBRDIV = ratio - 1, UFRACVAL = fractional sixteenths */
	uint64_t scaled = ((uint64_t)bt_clock_hz * 16 + x16 / 2) / x16;	/* ratio * 16 */
	uint32_t ubrdiv = (uint32_t)(scaled / 16) - 1;
	uint32_t frac = (uint32_t)(scaled % 16);
	bt_wr(BT_UART + UBRDIV, ubrdiv);
	bt_wr(BT_UART + UFRACVAL, frac);
	return (uint32_t)(((uint64_t)bt_clock_hz * 16) / (scaled * 16));
}

static void bt_flush_rx(void)
{
	uint32_t n = 0;
	while ((bt_rd(BT_UART + UTRSTAT) & 1) && n++ < 4096)
		(void)bt_rd(BT_UART + URXH);
}

/* write one byte, bounded (~50 ms) */
static int bt_putc(uint8_t c)
{
	uint64_t end = bt_ticks() + BT_TIMER_HZ / 20;
	while (!(bt_rd(BT_UART + UTRSTAT) & 2)) {
		if ((int64_t)(bt_ticks() - end) >= 0)
			return -1;
	}
	bt_wr(BT_UART + UTXH, c);
	return 0;
}

/* read one byte with a timeout in ms; -1 on timeout */
static int bt_getc(uint32_t ms)
{
	uint64_t end = bt_ticks() + (uint64_t)ms * (BT_TIMER_HZ / 1000);
	while (!(bt_rd(BT_UART + UTRSTAT) & 1)) {
		if ((int64_t)(bt_ticks() - end) >= 0)
			return -1;
	}
	return (int)(bt_rd(BT_UART + URXH) & 0xff);
}

/* HCI command: 01 op_lo op_hi len data...  */
static int bt_cmd(uint16_t op, const uint8_t *d, unsigned n)
{
	if (bt_putc(0x01) || bt_putc(op & 0xff) || bt_putc(op >> 8) || bt_putc((uint8_t)n))
		return -1;
	for (unsigned i = 0; i < n; i++)
		if (bt_putc(d[i]))
			return -1;
	/* wait until the shifter is empty so a following baud change cannot truncate the frame (bounded) */
	uint64_t end = bt_ticks() + BT_TIMER_HZ / 20;
	while (!(bt_rd(BT_UART + UTRSTAT) & 4))
		if ((int64_t)(bt_ticks() - end) >= 0)
			return -1;
	return 0;
}

/* Wait for the Command Complete (0x0e) or Command Status (0x0f) event of 'op'.
 * Stores the event parameters after the opcode into rsp (max rsp_max bytes), *rlen = count. Returns the status byte
 * (0 = success), or -1 timeout / -2 malformed. Bounded: at most 64 packets and 'ms' per byte. */
static int bt_wait_cc(uint16_t op, uint8_t *rsp, unsigned rsp_max, unsigned *rlen, uint32_t ms)
{
	*rlen = 0;
	for (int pkt = 0; pkt < 64; pkt++) {
		int t = bt_getc(ms);
		if (t < 0)
			return -1;
		if (t != 0x04)
			continue;	/* resync: only event packets (type 4) are expected */
		int ev = bt_getc(ms), len = bt_getc(ms);
		if (ev < 0 || len < 0)
			return -1;
		uint8_t buf[260];
		for (int i = 0; i < len; i++) {
			int b = bt_getc(ms);
			if (b < 0)
				return -1;
			buf[i] = (uint8_t)b;
		}
		if (ev == 0x0e && len >= 4 && (buf[1] | (buf[2] << 8)) == op) {
			unsigned n = (unsigned)len - 3;
			for (unsigned i = 0; i < n && i < rsp_max; i++)
				rsp[i] = buf[3 + i];
			*rlen = n < rsp_max ? n : rsp_max;
			return buf[3];	/* status */
		}
		if (ev == 0x0f && len >= 4 && (buf[2] | (buf[3] << 8)) == op)
			return buf[0];
		/* other event (e.g. vendor): ignore */
	}
	return -2;
}

static int bt_xfer(bt_kv_t kv, const char *name, uint16_t op, const uint8_t *d, unsigned n, uint8_t *rsp, unsigned rsp_max,
		   unsigned *rlen, uint32_t ms)
{
	bt_flush_rx();
	if (bt_cmd(op, d, n)) {
		kv("BT: tx timeout, cmd", op);
		return -3;
	}
	int rc = bt_wait_cc(op, rsp, rsp_max, rlen, ms);
	kv(name, (uint64_t)(int64_t)rc);
	return rc;
}

static void bt_dump(bt_kv_t kv, const char *tag, const uint8_t *r, unsigned n)
{
	uint64_t v = 0;
	for (unsigned i = 0; i < n && i < 8; i++)
		v |= (uint64_t)r[i] << (8 * i);
	kv(tag, v);	/* first 8 bytes, little endian */
}

/* ---- bring-up ---- */

static void bt_power_and_uart(bt_kv_t kv, bt_out_t out, int flow)
{
	/* clocks: PERIC1 UART_BT user mux -> OSC (SEL = 0), then open both gates manually (MANUAL=1, CG_VAL=1, auto off).
	 * These are CMU registers, always readable. */
	bt_wr(BT_MUX_USER, bt_rd(BT_MUX_USER) & ~(1u << 4));
	for (int i = 0; i < 1000 && (bt_rd(BT_MUX_USER) & (1u << 7)); i++)
		bt_us(10);
	bt_wr(BT_GATE_PCLK, (bt_rd(BT_GATE_PCLK) | (1u << 20) | (1u << 21)) & ~(1u << 28));
	bt_wr(BT_GATE_UCLK, (bt_rd(BT_GATE_UCLK) | (1u << 20) | (1u << 21)) & ~(1u << 28));
	kv("BT: PCLK gate", bt_rd(BT_GATE_PCLK));
	kv("BT: UCLK gate", bt_rd(BT_GATE_UCLK));

	/* pins: gpa4-1..4 = function 2 (UART1 RXD/TXD/CTS/RTS), no pull; gpj1-4 BT_WAKE and gpj1-7 BT_EN = outputs, low */
	uint32_t c = bt_rd(BT_GPA4);
	c &= ~0xFFFF0u;
	c |= 0x22220u;
	bt_wr(BT_GPA4, c);
	uint32_t j = bt_rd(BT_GPJ1);
	bt_wr(BT_GPJ1 + 4, bt_rd(BT_GPJ1 + 4) & ~((1u << 4) | (1u << 7)));	/* both low first */
	bt_wr(BT_GPJ1, (j & ~0xF0F0000u) | (1u << 16) | (1u << 28));		/* outputs: pin4 = bits 19:16, pin7 = 31:28 */
	/* BT_REG_ON: low for 50 ms (a clean reset of the chip's BT core), then high; BT_WAKE high (device may talk) */
	bt_us(50000);
	bt_wr(BT_GPJ1 + 4, bt_rd(BT_GPJ1 + 4) | (1u << 7) | (1u << 4));
	kv("BT: GPJ1CON", bt_rd(BT_GPJ1));
	kv("BT: GPJ1DAT", bt_rd(BT_GPJ1 + 4));
	bt_us(150000);	/* chip power-up, Linux bluetooth_power waits similarly; the LPO clock must already run */
	kv("BT: HOST_WAKE gpa2-3 level", (bt_rd(BT_GPA2 + 4) >> 3) & 1);

	/* UART: 8N1, polled, FIFOs off (bytes then come one at a time), 115200 */
	bt_wr(BT_UART + UFCON, 0x0);
	bt_wr(BT_UART + ULCON, 0x3);
	bt_wr(BT_UART + UCON, BT_UCON);
	/*
	 * RTS asserted in every case (bit0 = 1 drives the pin low = "ready"): a BCM chip powers up with its own flow control on and stays
	 * silent while our RTS is inactive. gl76 (RTS inactive, 0) got no byte at all: 0xffff... on both HCI_Resets. AFC (bit4) only with flow.
	 */
	bt_wr(BT_UART + UMCON, flow ? (1u << 4) | 1u : 1u);
	kv("BT: baud", bt_set_baud(115200));
	{
		uint32_t pre = 0;	/* bytes the chip sent on its own at power-up (a bootloader banner or a stray event) */
		while ((bt_rd(BT_UART + UTRSTAT) & 1) && pre < 4096) {
			(void)bt_rd(BT_UART + URXH);
			pre++;
		}
		kv("BT: bytes received before the first command", pre);
		kv("BT: UTRSTAT", bt_rd(BT_UART + UTRSTAT));
		kv("BT: UERSTAT", bt_rd(BT_UART + UERSTAT));
		kv("BT: UMCON", bt_rd(BT_UART + UMCON));
	}
	bt_flush_rx();
	out("BT: uart up\n");
}

static void bt_power_off(bt_kv_t kv)
{
	bt_wr(BT_GPJ1 + 4, bt_rd(BT_GPJ1 + 4) & ~((1u << 4) | (1u << 7)));
	kv("BT: power off, GPJ1DAT", bt_rd(BT_GPJ1 + 4));
}

#ifdef BT_HAVE_HCD
/* the Samsung bcm4361*.hcd records: [op_lo op_hi len data...] repeated, ending with 0xfc4e Launch_RAM */
extern const uint8_t bt_hcd[], bt_hcd_end[];

static int bt_patchram(bt_kv_t kv, bt_out_t out)
{
	uint8_t rsp[16];
	unsigned rl;
	uint32_t sz = (uint32_t)(bt_hcd_end - bt_hcd);
	uint32_t off = 0, n = 0;
	kv("BT: hcd size", sz);
	if (bt_xfer(kv, "BT: Download_Minidriver status", 0xfc2e, 0, 0, rsp, sizeof rsp, &rl, 1000))
		return -1;
	bt_us(50000);
	while (off + 3 <= sz) {
		uint16_t op = (uint16_t)(bt_hcd[off] | (bt_hcd[off + 1] << 8));
		uint32_t len = bt_hcd[off + 2];
		if (off + 3 + len > sz) {
			kv("BT: hcd record overruns file at", off);
			return -2;
		}
		/* quiet: a line per record filled the loader's log before anything after it could be written */
		bt_flush_rx();
		if (bt_cmd(op, bt_hcd + off + 3, len) || bt_wait_cc(op, rsp, sizeof rsp, &rl, 1000) != 0) {
			kv("BT: record failed, index", n);
			kv("BT: record opcode", op);
			return -3;
		}
		off += 3 + len;
		n++;
		if (op == 0xfc4e)
			break;	/* Launch_RAM: the chip restarts into the patched firmware */
	}
	kv("BT: records sent", n);
	bt_us(250000);	/* firmware restart (Linux hci_bcm waits 250 ms after the last record) */
	bt_flush_rx();
	out("BT: patchram done\n");
	return 0;
}
#endif

/*
 * btprobe=6: can the radio hear anything with nothing but Samsung's patch RAM? (bluetoothd's passive scan never produced an event.)
 * Counts every event for 'ms': LE meta (0x3e, advertising reports), inquiry results (0x02 / 0x22 / 0x2f) and the rest. Addresses and names
 * are not logged.
 */
static void bt_listen(bt_kv_t kv, uint32_t ms)
{
	uint64_t end = bt_ticks() + (uint64_t)ms * (BT_TIMER_HZ / 1000);
	uint32_t le = 0, inq = 0, other = 0, junk = 0, lastother = 0;

	while ((int64_t)(bt_ticks() - end) < 0) {
		int t = bt_getc(100);
		if (t < 0)
			continue;
		if (t != 0x04) {
			junk++;
			continue;
		}
		int ev = bt_getc(100), len = bt_getc(100);
		if (ev < 0 || len < 0)
			continue;
		for (int i = 0; i < len; i++)
			if (bt_getc(100) < 0)
				break;
		if (ev == 0x3e)
			le++;
		else if (ev == 0x02 || ev == 0x22 || ev == 0x2f)
			inq++;
		else {
			other++;
			lastother = (uint32_t)ev;
		}
	}
	kv("BT: listen: LE meta events (advertising)", le);
	kv("BT: listen: inquiry result events", inq);
	kv("BT: listen: other events", other);
	kv("BT: listen: last other event code", lastother);
	kv("BT: listen: bytes outside events", junk);
}

static void bt_radio_test(bt_kv_t kv, bt_out_t out, void (*flush)(void))
{
	static const uint8_t evmask[8] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x3f };
	static const uint8_t lemask[8] = { 0x1f, 0, 0, 0, 0, 0, 0, 0 };
	/* active scan, interval = window = 10 ms (listen all the time), public address, accept everything */
	static const uint8_t scanpar[7] = { 1, 0x10, 0, 0x10, 0, 0, 0 };
	static const uint8_t scanon[2] = { 1, 0 }, scanoff[2] = { 0, 0 };
	/* general inquiry access code, 8 * 1.28 s, unlimited answers */
	static const uint8_t inquiry[5] = { 0x33, 0x8b, 0x9e, 8, 0 };
	uint8_t rsp[16];
	unsigned rl;

	bt_wr(BT_UART + UFCON, 0x7);	/* FIFOs on: reports come in bursts */
	(void)bt_xfer(kv, "BT: Set_Event_Mask status", 0x0c01, evmask, 8, rsp, sizeof rsp, &rl, 500);
	(void)bt_xfer(kv, "BT: LE_Set_Event_Mask status", 0x2001, lemask, 8, rsp, sizeof rsp, &rl, 500);
	(void)bt_xfer(kv, "BT: LE_Set_Scan_Parameters status", 0x200b, scanpar, 7, rsp, sizeof rsp, &rl, 500);
	if (bt_xfer(kv, "BT: LE_Set_Scan_Enable status", 0x200c, scanon, 2, rsp, sizeof rsp, &rl, 500) == 0)
		bt_listen(kv, 8000);
	(void)bt_xfer(kv, "BT: LE scan off status", 0x200c, scanoff, 2, rsp, sizeof rsp, &rl, 500);
	if (flush)
		flush();
	out("BT: classic inquiry\n");
	if (bt_xfer(kv, "BT: Inquiry status", 0x0401, inquiry, 5, rsp, sizeof rsp, &rl, 1000) == 0)
		bt_listen(kv, 12000);
	if (flush)
		flush();
}

/*
 * btprobe=7: which of iOS's commands stops reception? Replays a captured command list (bt_replay.h: [op_lo op_hi len data...] records,
 * generated from a boot log, kept out of git) and listens for advertising reports after every command. When reception stops, an
 * HCI_Reset follows, to tell whether a reset brings it back.
 */
#if defined(__has_include)
#if __has_include("bt_replay.h")
#include "bt_replay.h"
#define BT_HAVE_REPLAY 1
#endif
#endif

#ifdef BT_HAVE_REPLAY
/* our own full-time active scan for 'ms'; returns the number of LE meta events */
static uint32_t bt_le_window(uint32_t ms)
{
	static const uint8_t evmask[8] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x3f };
	static const uint8_t lemask[8] = { 0x1f, 0, 0, 0, 0, 0, 0, 0 };
	static const uint8_t scanpar[7] = { 1, 0x10, 0, 0x10, 0, 0, 0 };
	static const uint8_t scanon[2] = { 1, 0 }, scanoff[2] = { 0, 0 };
	uint8_t rsp[8];
	unsigned rl;
	uint32_t le = 0;

	bt_flush_rx();
	(void)(bt_cmd(0x200c, scanoff, 2) || bt_wait_cc(0x200c, rsp, sizeof rsp, &rl, 200));
	(void)(bt_cmd(0x0c01, evmask, 8) || bt_wait_cc(0x0c01, rsp, sizeof rsp, &rl, 200));
	(void)(bt_cmd(0x2001, lemask, 8) || bt_wait_cc(0x2001, rsp, sizeof rsp, &rl, 200));
	(void)(bt_cmd(0x200b, scanpar, 7) || bt_wait_cc(0x200b, rsp, sizeof rsp, &rl, 200));
	if (bt_cmd(0x200c, scanon, 2))
		return 0;
	uint64_t end = bt_ticks() + (uint64_t)ms * (BT_TIMER_HZ / 1000);
	while ((int64_t)(bt_ticks() - end) < 0) {
		if (bt_getc(50) != 0x04)
			continue;
		int ev = bt_getc(50), len = bt_getc(50);
		if (ev < 0 || len < 0)
			continue;
		for (int i = 0; i < len; i++)
			if (bt_getc(50) < 0)
				break;
		if (ev == 0x3e)
			le++;
	}
	(void)(bt_cmd(0x200c, scanoff, 2) || bt_wait_cc(0x200c, rsp, sizeof rsp, &rl, 200));
	return le;
}

static void bt_replay_test(bt_kv_t kv, bt_out_t out, void (*flush)(void))
{
	uint32_t off = 0, idx = 0, before;

	bt_wr(BT_UART + UFCON, 0x7);
	before = bt_le_window(1500);
	kv("BT: replay: LE events before the first command", before);
	while (off + 3 <= sizeof bt_replay) {
		uint16_t op = (uint16_t)(bt_replay[off] | (bt_replay[off + 1] << 8));
		unsigned len = bt_replay[off + 2];
		uint8_t rsp[16];
		unsigned rl;
		int rc = -3;

		if (off + 3 + len > sizeof bt_replay)
			break;
		bt_flush_rx();
		if (!bt_cmd(op, bt_replay + off + 3, len))
			rc = bt_wait_cc(op, rsp, sizeof rsp, &rl, 500);
		bt_us(30000);
		uint32_t le = bt_le_window(900);
		if (!le && before)
			le = bt_le_window(2000);	/* a second, longer look before calling it stopped */
		/* index << 48 | opcode << 32 | status << 24 | LE events in the window after it */
		kv("BT: replay: step", ((uint64_t)idx << 48) | ((uint64_t)op << 32) | ((uint64_t)(rc & 0xff) << 24) | (le & 0xffffff));
		if (!le && before) {
			(void)bt_xfer(kv, "BT: replay: reception stopped, HCI_Reset status", 0x0c03, 0, 0, rsp, sizeof rsp, &rl, 1000);
			bt_us(100000);
			le = bt_le_window(1500);
			kv("BT: replay: LE events after that reset", le);
		}
		before = le;
		off += 3 + len;
		idx++;
		if (flush && !(idx & 7))
			flush();
	}
	kv("BT: replay: commands replayed", idx);
	if (flush)
		flush();
	out("BT: replay done\n");
}
#endif

/*
 * stage: 1..4, see top. Returns 0 if the chip answered an HCI_Reset.
 */
int bt_probe(bt_kv_t kv, bt_out_t out, void (*flush)(void), unsigned stage)
{
	uint8_t rsp[32];
	unsigned rl = 0;
	int rc, ok = -1;

	kv("BT: stage", stage);
	bt_power_and_uart(kv, out, 0);

	/* 1. HCI_Reset: expect 04 0e 04 01 03 0c 00 (Command Complete, status 0) */
	rc = bt_xfer(kv, "BT: HCI_Reset status (no flow ctl)", 0x0c03, 0, 0, rsp, sizeof rsp, &rl, 500);
	if (rc != 0) {
		/* a 1-second second try; the chip may still be starting up */
		bt_us(500000);
		rc = bt_xfer(kv, "BT: HCI_Reset retry status", 0x0c03, 0, 0, rsp, sizeof rsp, &rl, 1000);
	}
	ok = rc;
	if (rc != 0) {
		kv("BT: UTRSTAT after the failed resets", bt_rd(BT_UART + UTRSTAT));
		kv("BT: UERSTAT after the failed resets", bt_rd(BT_UART + UERSTAT));
		kv("BT: HOST_WAKE gpa2-3 level now", (bt_rd(BT_GPA2 + 4) >> 3) & 1);
	}
	if (flush)
		flush();
	if (rc != 0)
		goto done;
	out("BT: HCI_Reset answered\n");
	if (stage < 2)
		goto done;

	/* 2. identity */
	if (bt_xfer(kv, "BT: Read_Local_Version status", 0x1001, 0, 0, rsp, sizeof rsp, &rl, 500) == 0 && rl >= 9) {
		/* status, hci_ver, hci_rev(2), lmp_ver, manufacturer(2), lmp_subver(2) ; rsp[] starts at the status byte */
		kv("BT: hci_version", rsp[1]);
		kv("BT: hci_revision", rsp[2] | (rsp[3] << 8));
		kv("BT: manufacturer (15 = Broadcom)", rsp[5] | (rsp[6] << 8));
		kv("BT: lmp_subversion", rsp[7] | (rsp[8] << 8));
	}
	if (bt_xfer(kv, "BT: Read_BD_ADDR status", 0x1009, 0, 0, rsp, sizeof rsp, &rl, 500) == 0 && rl >= 7)
		bt_dump(kv, "BT: bd_addr (low 6 bytes, LE)", rsp + 1, 6);	/* device address: do not paste into git */
	/* flow control: re-enable AFC and repeat the reset; a failure here means CTS/RTS wiring or the pin mux is wrong */
	bt_wr(BT_UART + UMCON, (1u << 4) | 1u);
	rc = bt_xfer(kv, "BT: HCI_Reset status (RTS/CTS on)", 0x0c03, 0, 0, rsp, sizeof rsp, &rl, 500);
	if (rc != 0) {
		out("BT: no answer with flow control, going back to none\n");
		bt_wr(BT_UART + UMCON, 0);
	}
	if (flush)
		flush();
	if (stage < 3)
		goto done;

#ifdef BT_HAVE_HCD
	/* 3. patchram */
	if (bt_patchram(kv, out) == 0) {
		rc = bt_xfer(kv, "BT: HCI_Reset after patch status", 0x0c03, 0, 0, rsp, sizeof rsp, &rl, 1000);
		if (rc == 0 &&
		    bt_xfer(kv, "BT: Read_Local_Version (patched) status", 0x1001, 0, 0, rsp, sizeof rsp, &rl, 500) == 0 && rl >= 9)
			kv("BT: lmp_subversion (patched)", rsp[7] | (rsp[8] << 8));
		if (rc == 0 && stage == 4) {
			/* 4. Update_UART_Baud_Rate 0xfc18: encoded_baud_rate_flag(1) (0), baud (u32 LE). Flow control stays on. */
			uint32_t want = 460800;
			uint8_t d[5] = { 0, (uint8_t)want, (uint8_t)(want >> 8), (uint8_t)(want >> 16), (uint8_t)(want >> 24) };
			bt_wr(BT_UART + UMCON, (1u << 4) | 1u);
			if (bt_xfer(kv, "BT: Update_UART_Baud_Rate status", 0xfc18, d, 5, rsp, sizeof rsp, &rl, 500) == 0) {
				bt_us(20000);
				kv("BT: new host baud", bt_set_baud(want));
				bt_flush_rx();
				rc = bt_xfer(kv, "BT: HCI_Reset at new baud status", 0x0c03, 0, 0, rsp, sizeof rsp, &rl, 500);
			}
		}
	}
#else
	out("BT: built without BT_HAVE_HCD, patchram skipped\n");
#endif
done:
	kv("BT: result (0 = chip answered)", (uint64_t)(int64_t)ok);
	if (stage == 5 && ok == 0) {
		/*
		 * Stage 5 (btprobe=5): leave the chip POWERED with the patch RAM running, UART at 115200 8N1, RTS asserted, no auto flow control,
		 * for the kernel's /dev/uart.bluetooth driver (bsd/dev/a5xelte_bt.c, boot-arg s8bt=1) to take over.
		 */
		bt_wr(BT_UART + UMCON, 1u);
		bt_flush_rx();
		out("BT: left powered for the kernel\n");
		return 0;
	}
	if (stage == 6 && ok == 0)
		bt_radio_test(kv, out, flush);
#ifdef BT_HAVE_REPLAY
	if (stage == 7 && ok == 0)
		bt_replay_test(kv, out, flush);
#endif
	bt_power_off(kv);	/* leave the chip off: XNU brings it up itself */
	return ok == 0 ? 0 : -1;
}

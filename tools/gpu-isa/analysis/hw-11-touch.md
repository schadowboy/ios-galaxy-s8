# Item 11: touch (S6SY761, sec_ts protocol)

Status: patch 0210 written, applies; NOT built, NOT run on hardware.

## What the current S8 driver already does (bsd/dev/a5xelte_touch.c, s8ts_*, patch 0124/0155)
- Not the A5XELTE ZT7538 path; S8 uses s8ts_* on hsi2c_23 (0x108e0000), addr 0x48, INT = GPA1 bit0 via ALIVE (0x164b0000 + 0x44), polled every 8 ms.
- Already uses the sec_ts FIFO: READ_ONE_EVENT (0x60, 8 bytes), then READ_ALL_EVENT (0x61, left*8) with left = ev[7]&0x3f. Tracks 10 slots (tid = ((ev[0]>>2)&0xf)-1), states press/move/release (ev[0]>>6), 12-bit x/y.
- Gaps vs stock sec_ts (ref s8kernel-tgp-p drivers/input/touchscreen/sec_ts/sec_ts.c, struct sec_ts_event_coordinate): touch type (ttype = ev[6]>>6 <<2 | ev[7]>>6) ignored, so palm/hover/stylus/proximity contacts are delivered as touches; only slots 0..4 reach HID although SweetHIDTouch (SWEET_TOUCH_FINGERS=10) supports 10; fixed 8 ms poll. Major/minor (ev[4], ev[5]) and pressure z (ev[6]&0x3f) are not forwarded: sweet_hid_touch(finger, down, x, y) has no such parameters.

## Event format (sec_ts, 8 bytes)
b0: eid[1:0] (0 coordinate, 1 status, 2 gesture, 3 empty), tid[5:2], tchsta[7:6] (1 press, 2 move, 3 release); b1 x[11:4]; b2 y[11:4]; b3 y[3:0] low nibble, x[3:0] high nibble (code: x low = b3>>4, y low = b3&0xf); b4 major; b5 minor; b6 z[5:0], ttype[3:2] in bits 7:6; b7 left_event[5:0], ttype[1:0] in bits 7:6. Types: 0 normal, 1 hover, 2 flipcover, 3 glove, 4 stylus, 5 palm, 6 wet, 7 proximity, 8 jig. Stock driver only reports 0,3,5(palm flagged),6 as contacts.

## Patch 0210-s8-touch-multitouch-palm (boot-arg s8touch2=1, default off)
- slots 5..9 forwarded to sweet_hid_touch (10 contacts);
- palm/hover/stylus/proximity/other ttype turned into a release of that slot (palm rejection);
- adaptive poll: 2 ms for ~100 polls after any event, 10 ms idle (was fixed 8 ms).
Verified: patch applies on top of 0118..0155 (chk-patch3). Reviewed only; not compiled, not run.

## Interrupt (not done)
The driver's own comment says no XNU interrupt routing exists for these I2C/GPIO devices (GIC SPI masked, polled everywhere). IRQ needs: (1) GPA1-0 EINT: ALIVE-domain external-interrupt controller (EINT mask/pend regs at 0x164b0000 + 0x700ff, falling-edge/low-level config GPA1CON bit0 = 0xf) mapped to its GIC SPI in the device tree/IOInterruptController stand-in; (2) a handler that signals s8ts_sleep (wakeup) instead of timeout, plus clearing EINT pend. Until an interrupt controller path exists, polling stays. Exact EINT register offsets and SPI number were not verified here (confirm in exynos8895.dtsi / pinctrl-exynos8895).

## Not done
Major/minor/pressure to HID (needs an extended sweet_hid_touch API in SweetHID.cpp), active hover, edge-rejection tuning, IRQ.

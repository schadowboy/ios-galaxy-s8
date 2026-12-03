# Item #15 battery / charger (MAX77865: fuel gauge 0x36, charger 0x69 on hsi2c 0x10970000)

- 0124 / 0251: percent, voltage, current, temperature, capacity, time-to-empty are read from the fuel gauge.
- bt16 / bt17 logs: some samples were lost and iOS was then given the made-up "100%, 4200 mV, full".
- 0266: register reads tried three times; after a good sample, up to 10 failures keep the last real values (next try after 3 s).
- bat1 (0266): charger registers 0xb2..0xc3 (read only, as the Samsung boot chain left them): df e0 33 00 ff 15 10 09 d9 18 1c 0c 30 ff 14 14 00 60.
  Samples still fail in runs of 11-12 with NO "unreadable" message: the transfers succeed and the voltage word is implausible. 0267 logs the raw
  words and re-reads after a controller reset.
- Open: cause of the implausible words; charger control; a software temperature cut-off for charging (Samsung does it in the kernel).
- bat2 (0267) ROOT CAUSE of the lost samples (the earlier guess about the bus was wrong): vcell 0xd8aa..0xd914 = 4.33..4.35 V, and vcell * 78125
  overflowed 32 bits above 4.294 V. Fixed in 0268 (64 bits), the 0267 re-read loop removed.
- Same logs: charger CNFG_00 = 0x15 (charger + buck + watchdog enabled). DETAILS_01 was 0x33 (top-off) early in bat1 and 0x3b (charger state 0xb)
  late in bat2. Samsung's max77865_charger.c clears the watchdog (CNFG_06 bit 0) on each health poll and restarts a charger in state 8 / 0xb.
  Reading: nobody serves the watchdog under our kernel, so charging stops after a while. 0268, boot-arg s8charge=1 (default off): clear the
  watchdog with each sample, restart if needed, switch off outside 0..45 C (fuel gauge temperature, NOT the pack thermistor). Currents and voltage
  are left as the boot chain set them. Not yet run.
- chg1 (0268, s8charge=1) on the phone: no failed sample; iOS gets 4334 mV, 100%, external power. Charger stays in state 3 (top-off) with
  config 0x15 / 0x0c for the whole 180 s run, 31.8 C, no restart needed. Not shown yet: real charging of a partly empty battery, behaviour over
  hours, the temperature cut-off.

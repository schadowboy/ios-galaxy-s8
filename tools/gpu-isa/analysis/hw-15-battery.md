# Item #15 battery / charger (MAX77865: fuel gauge 0x36, charger 0x69 on hsi2c 0x10970000)

- 0124 / 0251: percent, voltage, current, temperature, capacity, time-to-empty are read from the fuel gauge.
- bt16 / bt17 logs: some samples were lost and iOS was then given the made-up "100%, 4200 mV, full".
- 0266: register reads tried three times; after a good sample, up to 10 failures keep the last real values (next try after 3 s).
- bat1 (0266): charger registers 0xb2..0xc3 (read only, as the Samsung boot chain left them): df e0 33 00 ff 15 10 09 d9 18 1c 0c 30 ff 14 14 00 60.
  Samples still fail in runs of 11-12 with NO "unreadable" message: the transfers succeed and the voltage word is implausible. 0267 logs the raw
  words and re-reads after a controller reset.
- Open: cause of the implausible words; charger control; a software temperature cut-off for charging (Samsung does it in the kernel).

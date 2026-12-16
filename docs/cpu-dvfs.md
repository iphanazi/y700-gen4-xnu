<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# CPU clocks: a fixed SCMI performance level

Updated 2026-12-13. The driver passed its third run on the tablet that day and is part of every desktop image since.

## 1. Where the clocks are now

The estimate of `y700-cpu-mhz` (`drivers/Y700Ufs/Y700CpuClock.cpp`) on the tablet, after ABL:

| cores | MPIDR | cluster | SCMI perf domain | measured | maximum on SM8750 |
|---|---|---|---|---|---|
| cpu0-5 | 0x0-0x500 | 0 | 0 ("NCC0" on K90) | about 1996 MHz | 3532.8 MHz (sustained = maximum) |
| cpu6-7 | 0x10000, 0x10100 | 1 | 1 ("NCC1" on K90) | about 1017 MHz | 4320 MHz boost, 4089.6 MHz sustained |

- **Cluster 1 (cpu6-7) is the fast pair, the "prime" cores.** Our tree calls them the performance cores, and that is right. The live tree gives
  them `capacity-dmips-mhz` 0x766 (1894) against 0x700 (1792) for cpu0-5, and K90 and piano report 1017.6-4320 MHz for domain 1 against
  384-3532.8 MHz for domain 0. ABL left them at their **slowest** level (1017.6 MHz), so they currently run at half the speed of cpu0-5.
- With no DVFS driver the clocks stay where ABL left them, for the whole boot.

## 2. How the references raise them (what was ported)

SM8750 has no `qcom,cpufreq-hw` / EPSS register interface for the CPUs. The CPUCP firmware owns the clocks and voltages, and Linux asks it
through **SCMI's performance protocol (0x13)**:

- the `/firmware/scmi` node (`arm,scmi`), shared memory `0x17b4e000` (tx 0x200, rx 0x200),
- the mailbox `qcom,sm8750-cpucp-mbox` (rx regs 0x16430000, tx regs 0x17830000), tx channel 0, doorbell at tx + 0x104,
- `/cpus/cpu@*/power-domains` "perf" = `<&scmi_perf 0>` for cpu0-5 and `<&scmi_perf 1>` for cpu6-7,
- no OPP table in the tree: the firmware supplies the levels.

All of this is in the tablet's own live tree (`inputs/y700-live.dtb`) with the same addresses as reference A's erhai and UniXNU-native's
piano. Reference trail:

| what | where |
|---|---|
| SCMI transport, perf codec (polled, one message at a time) | reference A `403128f:drivers/soc/thermal/Scmi.h` (from UniXNU-native `2438556`) |
| addresses, doorbell value 1 | reference A `403128f:drivers/soc/thermal/ErhaiThermalBoard.h`, `Sm8750Thermal.cpp` `initScmi`; UniXNU-native `2438556:package/PianoThermal/PianoThermal.cpp` `ring()` |
| fixed level ("mode 1") | reference A `Sm8750Thermal.cpp` `scaleCpu` |
| boot boost with a sticky thermal back-off | UniXNU-native `2438556:package/PianoThermal` `piano-cpufreq-boost`, `-step`/`-end` (88/90 C), run on piano 2026-11-15 |
| TSENS read (VALID bit, three reads) | reference A `Sm8750Thermal.cpp` `poll()`; UniXNU-native `Tsens.h` |
| SCMI works natively at EL1 under Gunyah | UniXNU-native `docs/drivers/thermal.md` section 2 (K90, piano); reference A ships it as its default |
| this tablet | 5aaee9 `8341b1c` has no CPU DVFS (`Tb322fcArmCpu` only starts cores; `Tb322fcPower` is the battery) |

Linux on the tablet uses the same path (the live tree's `arm,scmi` + `qcom,sm8750-cpucp-mbox`, `scmi-cpufreq`). No EPSS L3, no PMIC.

Not ported: fast channels (`PERFORMANCE_DESCRIBE_FASTCHANNEL` would make the firmware name more MMIO at run time), the schedutil governor and
its scheduler callbacks, `LIMITS_SET`, CLPC / `sched_perfcontrol` registration. XNU is not told the cores got faster; it does not need to be
for a fixed level (its timers are the generic timer, 19.2 MHz).

## 3. The first deliverable: `Y700CpuPerf`, a fixed level

`drivers/Y700CpuPerf`, own collection `out/kc-cpuperf.bin` (= `kc-ufs.bin` + this driver; Y700Ufs is there for `y700-cpu-mhz`).

| boot argument | default | meaning |
|---|---|---|
| `y700-cpu-perf` | off | `1` report (TSENS, SCMI discovery and LEVEL_GET only), `2` boost; anything else: nothing touched |
| `y700-cpu-perf-at=S` | 0 | uptime in s before LEVEL_SET (0..600) |
| `y700-cpu-perf-secs=S` | 0 (none) | boost length, then back to the boot level (0..86400) |
| `y700-cpu-perf-mhz0/1=M` | the ceiling | a lower boost level; above the ceiling: refused, nothing touched |
| `y700-cpu-perf-hot=C` | 90 | the guard's end temperature, 60..90 only (step from C - 5) |
| `y700-cpu-perf-ramp=1` | 0 | start one level above the boot level and climb by the step-ups (one per 2 s below C - 15) instead of jumping to the boost level |

- **Level**: per domain the fastest firmware level at or under min(asked, ceiling, sustained). **Ceilings are compiled in: 3000 MHz for
  cpu0-5, 3500 MHz for cpu6-7.** Never below the boot level (a domain already there is left alone). The firmware must give every level's
  frequency (protocol 4 indicative kHz), or the domain is left alone. With K90's tables that is 2995.2 MHz and 3283.2 MHz.
- **Gates** (as Y700Ufs/Y700GpuProbe): the boot argument, `/chosen/y700-cpuperf` (only `CPUPERF=1 tools/bundle.sh y700` writes it, from the
  live tree, checked by `tools/cpuperf/cpucheck.py`), MIDR implementer 0x51. The emulator has neither: one log line, nothing mapped.
- **Order**: map TSENS read-only, log the temperatures; map the channel; read its status (read only): not free, nothing is sent;
  discovery (version, attributes, both domains' attributes and levels, LEVEL_GET = the boot level). Mode 2: at `-at`, if both clusters
  read below 80 C, LEVEL_SET domain 0, read the temperature again, LEVEL_SET domain 1; each followed by LEVEL_GET, which must name the level.
- **Thermal guard** (every 100 ms; the hottest VALID reading of TSENS0 s1-14 and TSENS1 s1-6, the `cpu-0-*`/`cpuss-0-*` and `cpu-1-*`/`cpuss-1-*`
  zones of the live tree): at 85 C every raised domain one level down per poll; back up one level per 2 s while both clusters read and
  every sensor stays below 75 C (since 2026-12-14, desk7v), never above the boost level; at 90 C (or the time limit, or 10 polls
  without a VALID reading from both clusters) back to the boot level at once. A restore is confirmed by LEVEL_GET, retried 20 times; after a
  transport timeout the channel is used again only when it shows free (at most 10 times); after 20 failed restores it tries every 10 s. The CPUCP's own limits management (LMh) stays in
  force underneath all of this.
- **Logs**: every 10 s the temperatures and LEVEL_GET of both domains. `y700-cpu-mhz=N` measures the clocks every N s on every core.

## 4. Write list

Everything the driver can write or send. Nothing else: the build audit (`drivers/Y700CpuPerf/compile.py`) stops the build otherwise.

**MMIO stores (two places in `Y700CpuPerfIo.cpp`)**

1. The SCMI tx channel, shared memory at 0x17b4e000 (0x200 bytes): status word (+0x04) = 0 (take the channel), flags (+0x10) = 0 (polled, no
   interrupt), length (+0x14) = 4 + 4 x words, header (+0x18) = message | 0x13 << 10 | token << 18, payload words +0x1c and +0x20 (at most
   two). Any other offset is refused and counted, never stored.
2. The CPUCP mailbox tx channel 0 doorbell, 0x17830104 = 1, once per message, after the channel is filled.

Read-only: TSENS TM windows 0xc228000 and 0xc229000 (mapped `kIOMapReadOnly`, the sensor status words +0xa0..+0xdc); the channel's status,
length, header and reply words. Not mapped at all: the rx channel (0x17b4e200), the mailbox rx registers (0x16430000), the rest of the
mailbox tx registers.

**SCMI messages (protocol 0x13 only; the gate in `Y700Scmi.h` refuses anything else before the first store)**

| message | id | words | when |
|---|---|---|---|
| PROTOCOL_VERSION | 0x0 | none | discovery, once |
| PROTOCOL_ATTRIBUTES | 0x1 | none | discovery, once |
| PERFORMANCE_DOMAIN_ATTRIBUTES | 0x3 | domain 0 or 1 | discovery |
| PERFORMANCE_DESCRIBE_LEVELS | 0x4 | domain 0/1, index < 32 | discovery (paged) |
| PERFORMANCE_LEVEL_GET | 0x8 | domain 0 or 1 | discovery, after each SET, every 10 s |
| PERFORMANCE_LEVEL_SET | 0x7 | domain 0/1, a key from the boot level up to the boost level | mode 2 only: the boost, a step down, the restore |

Never sent: PROTOCOL_MESSAGE_ATTRIBUTES (0x2), LIMITS_SET/GET (0x5/0x6), NOTIFY_* (0x9/0xa), DESCRIBE_FASTCHANNEL (0xb), any other
protocol (base, power, clock, sensor, reset, voltage).

**SMC/HVC**: none (the audit checks every object: no smc, hvc, msr, sys, dc, tlbi, at; one mrs of MIDR_EL1).
**PMIC, SPMI, regulators, RPMh, GCC/clock controllers, GPIO, interrupts**: none (no such symbol may exist in the objects).

Build-time audit, each run first on made-up bad inputs that must fail:
host test `tests/scmi_test.cpp` (gate over every protocol x message x word count; LEVEL_SET keys; the transport against a firmware model:
offsets stored, nothing stored or rung on a refusal or after a transport failure, resync, malformed tables and replies; TSENS decode; guard),
no system instructions, forbidden names, the TSENS object stores nothing but its stack (it has no store at all), exactly two device stores
and four windows in `Y700CpuPerfIo.cpp`, the store and doorbell named only by the transport, the channel written only in `Channel::call`
after the gate, every object's calls in an allowlist, the constants of this list.

## 5. Images

- `cores8-cpuperf` (test): cores8 (eight cores, our memory disk `out/root`) + `y700-cpu-mhz=20 y700-cpu-perf=2 y700-cpu-perf-at=60
  y700-cpu-perf-secs=120 piano-reset-after=240`: ABL's clocks for 60 s, the boost for 120 s, ABL's clocks again, reset at
  240 s. `tools/on-tablet.sh judge cores8` checks the cores8 rule plus the measured clocks and, with `y700-cpu-perf`, the driver's lines and the
  gain.

## 6. Next (not in this deliverable)

- A governor (reference A `Governor.h` / `SchedulerCallbacks.inc`, schedutil over fast channels) once the fixed level is proven.
- Telling XNU (CLPC-less `sched_perfcontrol` recommendations, reference A `applyClassPolicy`).


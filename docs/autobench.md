# Autobench - headless scripted benchmarking

`engine/autobench.c` is a benchmark sequencer that runs cellmark with no controller, no menu and no human required: arm it with a config file, capture the TTY, and every number the interactive benches produce arrives as machine parseable text. It exists so that a kernel change, an SDK bump, or an overclock can be measured in one command and compared against a stored baseline.

## Arming it

At startup cellmark looks for a config file at:

1. `/app_home/autobench.cfg`
2. `/dev_hdd0/cellmark/autobench.cfg`

If neither exists, cellmark boots to the normal interactive menu. If one does, the sequencer takes over: it walks every enabled step, prints results to TTY, then prints `AUTOBENCH done` and exits back to the XMB.

The file contains **suite keywords, whitespace separated**:

```
cell workload mandelbrot kleinian kbench kpre rsxmandel ppe fabric dma burn score
```

Matching is by substring, there is **no `all` keyword**, so a file saying `all` matches nothing and exits immediately. A completely **empty (zero byte)** file does run every suite, because an empty filter matches everything; listing the suites explicitly is still the clearer option, and some file transfer paths refuse to copy zero byte files at all.

## Running it

1. Put cellmark on the target however you normally would.
2. Put `autobench.cfg` at one of the two paths above.
3. Boot cellmark. It runs the enabled steps and exits on its own.
4. Read the numbers from `cellmark_results.txt` (see below), or from TTY if the target exposes it.

Listing every suite takes roughly 8 minutes; a single suite is seconds to a couple of minutes. There is no progress bar (yet?), `AUTOBENCH done` on the last line is how you know the run finished rather than died.

## Output grammar

```
AUTOBENCH armed filter='<cfg contents>'
AUTOBENCH begin id=<step>
AUTOBENCH result id=<step> key=value key=value ...
AUTOBENCH info id=<step> ...        (frame counted steps only)
AUTOBENCH done
```

One `result` line per step, `key=value` pairs, greppable.

## The results file

Every autobench run also writes its output to **`cellmark_results.txt`**, byte identical to what goes to TTY plus a host header. This exists because TTY is not a channel all platforms share:

| platform | TTY reachable? |
|---|---|
| DECR / debug unit | yes, if your target tooling captures it |
| RPCS3 | yes, the emulator captures `sys_tty_write` into its own log |
| retail PS3 | **sorta**, nothing on a retail console surfaces it unless you have PEX firmware installed with a target manager set up |

So the file is the only way to get numbers off a retail machine, and therefore the only way to put retail and emulator runs side by side.

The path is the first of these that opens for writing:

1. `/dev_hdd0/game/CELLMARK0/USRDIR/cellmark_results.txt` (retail and RPCS3 installs; `CELLMARKD` on DECR builds). Under RPCS3 this maps to a real folder in `dev_hdd0/game/` on the host, so the file is directly readable from the desktop.
2. `/dev_hdd0/cellmark/cellmark_results.txt` (side loaded bare `.self` on a devkit)
3. `/app_home/cellmark_results.txt`

The chosen path is echoed as `AUTOBENCH results_file <path>` at the start of the run and again on completion. The file is **truncated each run**, so it always holds exactly one run and two of them diff with no editing:

```
AUTOBENCH host cellmark=2.5.0 build=retail clock=3.19GHz spes=6 res=1280x720
AUTOBENCH result id=cell.sp gops=141.25 spes=6
...
```

```sh
diff retail_results.txt rpcs3_results.txt
```

Lines are flushed as they are produced, so a run that hangs or takes the machine down still leaves every completed step on disk, which matters for `burn`, and for emulator runs that hit an unimplemented call for example.

The `host` line records what produced the numbers (version, build variant, measured chip clock, active SPE count, resolution) so a file is self describing once it leaves the machine. Note that comparing across platforms is only meaningful for the compute figures; the render disciplines depend on the display path, and an emulator's is not the RSX.

## The suites

Windows are per step tuned, not uniform: the PPE bandwidth steps dwell 12 s so the PMU profile rotation reaches the deep profiles, burn needs 25 s for its EMAs to settle, and the compute steps saturate their counters in 6 s. Settle time before each measure window discards warm up.

| suite | steps | what it measures |
|---|---|---|
| `cell` | sp / dp / int / recip / shuf / byte / sfx / dual | 6 SPE peak issue rates (gops), counter delta |
| `workload` | pi / fft / nbody | DP scalar, radix-4 FFT, SP FMA+rsqrt kernels |
| `mandelbrot` | mandelbrot | SPE render, autopilot dive (fps, ms, Miter/s) |
| `kleinian` | kleinian | raymarcher, autopilot flight, default preset |
| `kbench` | fast / default / quality | **fixed frame** kernel A/B harness (180/90/60 frames) |
| `kpre` | fast.on / quality.on | same frames with the RSX cone march prepass forced on |
| `rsxmandel` | branch / fixed | RSX fragment ALU calibration, 120 fixed frames |
| `ppe` | vmx_fma / fp_scalar / fxu / smt / l1_bw / l2_bw / l1_lat / l2_lat / store / pgsz | PPE core: issue rates, SMT scaling, cache BW/latency, store hierarchy, page size |
| `fabric` | pairs / saturate / hotspot / atomic / mbox / branch / ifetch | EIB topology sweep, contention, atomics, mailbox, SPU branch hints and instruction fetch |
| `dma` | get / put | MFC XDR streaming bandwidth |
| `burn` | burn | all units saturation (inferno), 25 s steady state |
| `score` | pi / fft / nbody / mandel / klein | the CELLMARK number (see README §7.1) |

**Coverage caveat**: listing every suite runs 44 steps, but a few interactive benches deliberately have no autobench step, the disk suite (explicit X to run and entirely drive dependant, not a dwell and sample bench), the DMA size sweep, and the EIB hotspot reader sweep and NxN pair matrix. Those are diagnostic sweeps whose output is a table rather than a single figure. "Full run" in this document means every step in the table above.

## Reading the numbers honestly

Each of the following affects whether a number means what it appears to mean:

- **`wl.fft mpoints_per_sec` (counter delta) is vsync locked garbage** (~11.8 = 60 Hz x 1 batch/frame). Use the `ema=` field, which is decrementer based batch throughput. Pi and nbody batches are much longer than a frame, so both fields agree there

- **Render bench `fps` saturates at vsync** when a view is cheap. The kernel metrics are `ms=` (SPE decrementer compute time per frame) and the miters/msteps/mde rates, which are also decrementer based. The autobench steps fly deterministic autopilots specifically to stay off the cached frame/vsync path

- **Cross build comparisons of the render kernels use `wall_ms` from the `info` line only.** kbench/rsxmandel measure a fixed frame count from the path start, so every build renders the identical frame set; per second rates from a time window would let a faster build fly deeper into the path and average different frames

- **`fabric.saturate`: compare `best=`, never `best_cfg=`** - the winning pair matching depends on which physical SPE is disabled and varies per console

- **PPE read BW scatters +/-15% boot to boot** (cause open). Compare within a boot; treat cross boot BW deltas under 15% as noise. Everything else repeats to ~0.3%

- The score's render references are window and kernel sensitive: changing a render kernel or a measure window redefines the benchmark, and `SCORE_REF_*` in autobench.c must be rebaselined in the same commit.

## v2.5 stock baseline (DECR-1000A, 3.2 GHz, stock clocks)

Full suite reference run as of 2026/08/06, for future comparison. Only values listed under "honest fields" above are quoted.

| step | result |
|---|---|
| cell.sp / dp / int / recip / shuf / byte / sfx / dual | 141.3 / 10.1 / 141.1 / 69.7 / 70.6 / **282.0** / 70.4 / 210.9 (all 91-92% of their own peak) |
| wl.pi | 320.9 digits/s (ema) |
| wl.fft | 694-704 Mpts/s (ema; scatters a few % boot to boot) |
| wl.nbody | 3978 Mpairs/s |
| mandelbrot | 3183 Miter/s, 37.2 ms/frame (6 s window of the dive) |
| kleinian | 7.48 fps, 98.2 ms/frame (default preset) |
| kbench fast / default / quality | wall_ms **14373 / 11065 / 8594** (180/90/60 frames) |
| kpre fast.on / quality.on | wall_ms 13572 (1.06x) / 8702 (wash) |
| rsxm.branch / fixed | wall_ms 15841 / 24025; fixed = **2641 Miter/s exact** |
| ppe.vmx_fma | 23.80 GF (24 chain 24.12) |
| ppe.fp_scalar / fxu | 5.36 GF / 3.02 gops |
| ppe.smt | same type aggregate 6.06 GF, 1.18x |
| ppe.l1_bw / l2_bw | 17.97 (fxu 21.18) / 15.27 (fxu 15.74) GB/s (±15% boot scatter) |
| ppe.l1_lat / l2_lat | 1.77 / 11.09 ns |
| ppe.store | vmx28k 10.9, vmx400k 13.3, fxu400k 9.7, dcbz 16.2, cold28k 5.0 GB/s |
| ppe.pgsz | 125-126 ns chase, 5.3 GB/s stream (64K = 1M pages) |
| fabric.pairs / saturate | 113.6 / best 137.9 GB/s (compare `best`, not `best_cfg`) |
| fabric.hotspot | 23.7 GB/s |
| fabric.atomic | 149.5 ns/bounce; FFA 7.28/6.39/5.34 Mops at 2/4/6 SPEs |
| fabric.mbox | 11.6 us round trip |
| fabric.branch | hinted 17 vs 29 cyc, 1.71x |
| fabric.ifetch | cyc/insn even 1.039 / odd 1.258 / dual 0.758 / odd+hbrp 1.039 - **1.21x from hbrp on a load-bound loop** |
| dma.get / put | 22.83 / 22.12 GB/s |
| dma.saturate | 6 SPEs get 24.42 / put 23.60 / getput 21.53 GB/s; 1 SPE get 14.00 / put 22.62 (plateaus at 2-3 SPEs) |
| dma.wset | flat 24.39 get / 23.60 put across 256 KB - 32 MB per-SPE window (no TLB cliff) |
| dma.pgsz | 64K vs 1M pages ratio 1.000 both directions (no effect on sequential streaming) |
| dma.stride | 128 B DMAs: 24.14 (16 banks) / 2.05 (1 bank, stride 2048) / 24.13 (stride 2176 control) GB/s - **11.8x bank-conflict penalty** |
| burn | score 77.0: 113.9 GF SPE + 19.3 GB/s XDR + 86.3 GB/s EIB; PPE vmx 11.4 + fpu 4.6; atomics 2.1 Mops |
| **score** | **CELLMARK 993** (pi 999, fft 970, nbody 1000, mandel 1008, klein 987*) |

\* klein ref was repinned to the score window after this run (`SCORE_REF_KLEIN` 8.02); subsequent stock runs read ~1000. fft's 970 is its boot to boot scatter, not a regression, the fft kernel was untouched between the 725.7 reference run and this one.
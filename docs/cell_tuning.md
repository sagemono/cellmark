# PS3 Cell BE: Measurement & Optimization

A first-published characterization of the PS3's Cell Broadband Engine at the silicon level, with optimization guidance derived from on-hardware measurements. All numbers measured on retail and DECR PS3 hardware at stock 3.2 GHz using [cellmark](../README.md).

Companion documents carry deeper investigation notes for individual subsystems: [`ppe_tuning.md`](ppe_tuning.md), [`spu_tuning.md`](spu_tuning.md), [`disk_tuning.md`](disk_tuning.md).

## How to use this document

- **Developers** writing Cell / PS3 code: jump to [§0.6 Quick Reference](#06-quick-reference) for the optimization cheatsheet, then follow the cross-refs back to the section that proves each bullet.
- **Researchers (nerds)** studying Cell architecture: [§0.1–0.5](#part-0-methodology) cover methodology, PMU infrastructure and the bimodality caveat; [Parts 1–4](#part-1-ppe-powerpc-element) organize the findings by component (PPE, SPE, EIB, XDR) with measurement tables, PMU corroboration, and references to the IBM CBE Programming Handbook (CBE-PH).

---

## TL;DR

- **EIB SPE<->SPE pure-fabric bandwidth**: aggregate **115 GB/s** across 3 disjoint LS-to-LS pairs (74% of the per-direction 25.6 GB/s ring ceiling, 56% of the 204.8 GB/s nominal sustained EIB max). PMU shows **all 4 rings busy 66–77%** of the time - the 26% gap from nominal isn't ring imbalance, it's arbitration / half-ring overhead. [§3.1](#31-aggregate-spe-spe-bandwidth-pairs)

- **EIB hot-spot (5 readers -> SPE 0)**: aggregate **23.72 GB/s** into a single LS port = **93% of the 25.6 GB/s single-direction ceiling**. Ring breakdown reveals the EIB's physical topology directly: **RING2=47%, RING3=49% busy; RING0=1.5%, RING1=1.4% busy.** Two rings carry essentially all the traffic, two are idle. [§3.2](#32-hot-spot-saturation-5---1)

- **Hot-spot reader-count sweep**: saturation reached at **N=1 (23.58 GB/s = 92% of LS port)**. Adding readers does not increase aggregate; it divides the same pool. [§3.3](#33-reader-count-sweep---saturation-at-n1)

- **EIB saturation via topology discovery**: sweeping all 15 SPE pair-matchings finds **137.9 GB/s aggregate = 90% of the 6-SPE port-bound ceiling (153.6 GB/s)** - a **+24%** jump over the fixed logical pairing, from placement alone. The matching spread (70.9 to 137.9, a 2x range) proves lv2's logical->physical SPE mapping is stable and that ring placement, which the hypervisor hides, dominates fabric throughput. The 204.8/307.2 GB/s marketing figures are arithmetically unreachable with 6 SPE ports. [§3.5](#35-saturation-the-matching-sweep)

- **NxN matrix resolves the SPE physical layout**: logical SPE IDs 0–5 sit on the EIB ring in *numerical order* - CW goes 0->1->2->3->4->5, CCW the reverse. First published confirmation of the PS3's logical-to-physical SPE mapping on the EIB. [§3.4](#34-nxn-matrix---physical-topology)

- **Atomic-cache ping-pong (2-SPE `getllar`/`putllc`)**: **150 ns per line bounce, 6.65M rounds/sec**. Comparable to inter-core cache ping-pong on modern x86 (~50–100 ns) at much newer silicon / higher clock. [§3.6](#36-atomic-cache-fabric)

- **Mailbox PPE<->SPE round-trip**: **11.6 μs per round-trip, 5.8 μs one-way**. **~40x slower than the atomic-cache fabric** - mailbox is for occasional control events, not hot-loop signaling. [§3.7](#37-mailbox--event-queue)

- **PPE scalar FPU**: **5.40 GFLOPS** double-precision `fmadd` (84% of 6.4 GFLOPS peak; single FPU pipe, 10-cyc latency, 12 chains - the 4.93/8-chain figure published earlier was chain-starved). [§1.1.2](#112-fp-scalar-fma-double)

- **PPE FXU integer**: **3.00 GOPS** uint64 `add` (94% of 3.2 GOPS peak; single FXU pipe). **The PPE has one FXU, not two** - CBE-PH §3.1 rules out intra-unit dual-issue. [§1.1.3](#113-fxu-integer-add)

- **PPE store path**: `stvx` 11.4-14.4 GB/s to L2, `dcbz128` fill 16.3, scalar `std` 9.6, L2-miss (RWITM) stores 5.0 - and **L1-resident stores are ~25% slower than L1-missing ones** (10.9 vs 13+): the write-through L1D means a store hit updates both caches while a miss skips L1. Stream stores to *cold-in-L1* buffers. Only rows where Sony's table beats cellmark (stores have no chain-depth for their kernel to lose on). See ppe_tuning §8.8.

- **Page size is a non-factor on the PPE**: 8 MB chase and stream measure identically on 64 K and 1 M pages (125.0 vs 125.1 ns/hop; 5.42 vs 5.39 GB/s) - translation is fully hidden under XDR latency. lv2 gives static data 64 K pages, which also makes L2-set and XDR-bank mapping boot-invariant (eliminating page placement as the read-BW scatter cause). **PPU-from-XDR streaming: ~5.4 GB/s** with dcbt - a quarter of one SPE's MFC rate, the Cell thesis in one number. ppe_tuning §8.10.

- **SPE branch hint (`hbrr`) effectiveness**: **17 cyc/iter hinted, 30 cyc/iter unhinted, 13 cyc mispredict penalty, 1.71x speedup** on a tight 12-cycle backward loop. [§2.2](#22-branch-hint-hbrr-effectiveness)

- **PPE SMT scaling (TH0 + TH1)**: **1.18x aggregate** against properly-chained solo baselines (the 1.30x published earlier was measured against under-chained kernels - SMT reclaims latency holes, and better single-thread code leaves it less to reclaim). Aggregate is unchanged at ~6.07 GFLOPS = 95% of FPU peak. [§1.3](#13-smt-scaling-th0--th1)

- **Real-workload scoring**: stock 3.2 GHz PS3 baselines = score 100. **Pi BBP** (DP scalar number theory, hostile to SPE): 321 digits/sec at N=10000 (~10% of DP peak once the libgcc soft-float calls are replaced with native DP sequences). **FFT** (SIMD batched 4-lane radix-4 SP, 5 passes, twiddle-free first pass, pre-splatted N-entry tables): 725.7 Mpoints/sec, ~24% of SP-FMA peak. **N-body**: 3978 Mpairs/sec, ~49% of SP-FMA peak. Composite = geometric mean. [§5](#part-5-real-workload-benchmarks)

- **DMA chunk-size sweep (256B -> 16 KB)**: no knee. All chunk sizes hit ~22 GB/s aggregate. MFC issue rate is not the bottleneck. [§2.3.1](#231-chunk-size-sweep-negative-result)

- **XDR<->LS aggregate DMA**: GET 22.87 GB/s, PUT 22.15 GB/s on stock 3.2 GHz = **89%/87% of the 25.6 GB/s XDR pin rate**. The full path is instrumented: SPE 90% TAGW-bound, MFC queue never full (CH21=0), EIB all-4-rings-busy only ~4%, **MIC XDR command queues never full in either direction** - every buffer has headroom, the DRAM device itself (refresh/turnaround) is the governor. [§2.3.4](#234-the-chip-side-view-nothing-between-the-spe-and-the-dram-pins-is-full)

- **SP FMA SPU compute**: 88% dual-issue rate sustained. **DP FMA**: `DUAL=17` absolute but `PIPE0=PIPE1=36M` - direct PMU evidence that DFMA's 6-cyc even-pipe stall puts the two pipes out of phase. First time measured on retail/DECR PS3 silicon. [§2.1](#21-compute-pipelines--dual-issue)

- **Thermal/fan readout works on retail CFW only.** DECR kernel filters the syscalls by per-process privilege. [§6.1](#61-decr-thermalfan-readout-blocked)

---

# Part 0: Methodology

## 0.1 Hardware under test

- Retail PS3 (CECHB00 with CFW) and DECR-1000A development kit
- 6 user-accessible SPEs (Cell die has 8; 1 disabled at fabrication for yield, 1 reserved for the hypervisor)
- 256 MB XDR1 main memory (25.6 GB/s nominal ceiling)
- PPE: 32 KB I+D L1 (8-way), 512 KB unified L2 (8-way)
- SPE: 256 KB local store, 4 SP/2 DP FMA pipes
- LS port: 25.6 GB/s single-direction, 51.2 GB/s bidirectional
- EIB: 4 rings, 16B/cyc/ring at EIB clock = PPE clock / 2
- Stock clock: 3.2 GHz PPE/SPE, 79.8 MHz timebase
- Game OS / LV2 kernel under user-mode application execution

## 0.2 Build variants

`build.py retail` produces `cellmark.self` - fake-signed NPDRM, no libperf, runs on any CFW PS3 via `/dev_hdd0/game/CELLMARK0/USRDIR/EBOOT.BIN`.

`build.py decr` produces `cellmark_decr.elf` - defines `CELLMARK_DECR=1`, links `-lperf` for full PMU access. Loaded via ProDG Target Manager on a DECR development kit.

`make_pkg.py --variant decr` produces `cellmark_decr.pkg` with a distinct `TITLE_ID=CELLMARKD` so retail and DECR packages can coexist on the same console without overwriting each other's XMB slot.

DECR signing uses the same retail NPDRM auth-id (`0x1010000001000003`) - the alternate auth-ids in the Program Authority ID table are all path-locked to `/dev_flash/...` and can't be loaded from `/dev_hdd0/game/...`.

## 0.3 lv1 nclk read - accurate timebase on unpatched firmware

`sys_time_get_timebase_frequency()` is [stuck](https://github.com/sagemono/cell-xdr-overclocking/blob/main/lv0-lv1-timebase-analysis.md#2-root-cause) at the stock 79.8MHz value on firmware whose timebase patch hasn't been applied. An overclocked 3.857GHz chip still reports 79.8MHz timebase, making every wall-clock-derived metric in cellmark wrong by `(actual_clock / stock_clock)`.

Fix in [`ppu/main.c`](../ppu/main.c):

```c
system_call_8(10, 1ULL, 0x62650000ULL, 0ULL, 0x6e636c6b00000000ULL, 0ULL, 0ULL, 0ULL, 91ULL);
// p1 = status, p2 = nclk_hz
```

Syscall 10 = `sys_lv1_call` (lv1 passthrough). Hypercall 91 = `lv1_get_repository_node_value`. Path = `be.0.nclk` - the lv1 repository node holding the actual chip n-clock in Hz, regardless of LV2's view. [VshFpsCounter](https://github.com/sagemono/VshFpsCounter) uses the same path for its FPS overlay clock readout.

If lv1 returns a value that disagrees with `sys_time_get_timebase_frequency()`, the lv1-derived `nclk / 40` is used as the true timebase. If lv1 access fails, fall back to the SDK syscall.

## 0.4 PMU infrastructure (`pmu.h`/`pmu.c`)

Compiled into all builds; on retail every entry is a no-op so call sites don't need ifdefs. On DECR (`#ifdef CELLMARK_DECR`) it wraps libperf's NO_TRACE_MODE counter-only path:

```c
pmu_begin(profile);                    // PPE-only events
pmu_begin_spu(profile, spu_a, spu_b);  // SPU-targeted via thread ID
// ... kernel runs ...
pmu_end_and_read(&result);
```

**libperf hardware limits**: 4 32-bit counters per pass, at most 2 signal groups simultaneously. To cover more events the profiles are *rotated* every ~3 seconds wall-clock, each profile keeping its own rolling history. This is the same pattern game studios used internally with SN Tuner.

**Illegal group combinations**: not every pair of groups is legal even within the 2-group limit. **No more than one L2 group can connect to the Performance Monitor at a time** (Performance Monitor Overview ch 5.1) - mixing L2 group A (signals 0x0bxx) with group B (0x0cxx) fails with `CELL_PERF_ERROR_INVALID_PARAMETER` (0x80520005), which is also the error you get for any other illegal pairing. The group is the high byte of the signal constant; design 4-event profiles as 2+2 across two *different* islands (e.g. EIB 0x1c + MIC 0x33) or 4 from a single group.

**SPU PMU gotcha**: `pmu_begin_spu` must populate **both** `spuTraceTarget[0]` and `[1]` even when only one is used; libperf returns EINVAL if either slot is left at default `type=0, threadId=0`. Use thread IDs from `sys_spu_thread_initialize`, not `LOGICAL_ID` - the latter fails with EINVAL on DECR (libperf can't infer group context in NO_TRACE_MODE).

**COUNTER32 slot mapping**: in NO_TRACE_MODE, `counter32[i]` reads from `signal[i]` (slots 0,1,2,3), **not** from `signal[i*2]` (slots 0,2,4,6) as a cascade theory would suggest. Empirically verified by swapping events and watching which slots came back zero. Not documented in the SDK headers available.

## 0.5 The bimodal PPE PMU caveat

PPE PMU readings are **bimodal** across batches. The PMU counts events core-wide during the 8 ms wall-clock window regardless of which thread is running. When LV2 preempts the kernel for a syscall handler / sysutil callback / interrupt, that handler also generates events but at a different rate than the kernel, making the counter values vary 30–100x between samples.

The cellmark display uses **MAX of a 32-sample rolling window** as the "least-interrupted run" indicator. MIN reflects the worst preemption case; MAX is closest to a clean kernel measurement. Median is meaningless for a bimodal distribution.

SPE-side PMU is unimodal (LV2 doesn't preempt SPE threads the same way), so the SPU bench display shows median directly.

## 0.6 Quick Reference

The optimization cheatsheet. Each bullet points to the section that proves it.

**PPE compute** - [§1](#part-1-ppe-powerpc-element)
- The PPE has **one of each** execution unit (FXU, FPU, VSU, LSU, BXU). Dual-issue is *inter-unit*, never two of the same. [§1.1.4](#114-the-ppe-has-one-fxu-surprise)
- Use **8+ independent FMA chains** to hide the 7-cycle FPU latency. With fewer chains, throughput drops linearly. [§1.1.2](#112-fp-scalar-fma-double)
- **Use one independent chain per cycle of instruction latency.** `vmaddfp` is 12 cycles, `fmadd` 10, `add` 2 (PPE-UM tables 10-1/10-2). Under-chaining caps issue rate proportionally: 6 VMX chains = 50% of peak, and that cap looks exactly like an "SMT ceiling" if you don't check the latency. VMX FMA 77%, scalar FPU 84%, FXU 94% once correctly chained. [§1.1.5](#115-per-cycle-issue-summary)
- For SMT: put **identical work on both threads**, not different work. Cross-unit doesn't double; same-unit hits 95% of unit peak. [§1.3](#13-smt-scaling-th0--th1)

**PPE cache** - [§1.2](#12-cache-hierarchy)
- L1 pointer-chase latency floor is **5 cycles** (dependent load-to-load, PPE-UM table 10-1; the 2-cycle load latency applies only to non-load consumers), ~12 cyc with indexed addressing, where gcc emits a 5-insn address formation. [§1.2.2](#122-latency)
- `dcbt 0, base+512` (4 lines ahead) covers the ~36-cyc L2 hit latency for streaming reads. **`vec_dst()` is a no-op on Cell** per IBM tip 5, `dcbt` is the only effective prefetch primitive.

**SPE compute** - [§2](#part-2-spe-synergistic-processing-element)
- **SP FMA sustains 88% dual-issue.** Even pipe + odd pipe in lockstep is the goal; unrolled FMA + branch hits this. [§2.1.1](#211-sp-fma---88-dual-issue)
- **DP FMA cannot dual-issue with itself.** The 6-cyc even-pipe stall forces even and odd pipes out of phase. Interleave with SP/branch work if you need both pipes active during DP loops. [§2.1.2](#212-dp-fma---out-of-phase-pipes)
- **`hbrr` every backward branch in tight loops.** 1.71x speedup on a 12-cyc body; 3.6x on a 5-cyc body. Penalty for unhinted = 13 cyc full flush. A correctly hinted branch is zero-delay (manual §3.1.2.2) *if* the hint sits outside the 8-32-insn stallable window; in-loop hints closer than that pay ~5 cyc of hint-stall per iteration. [§2.2](#22-branch-hint-hbrr-effectiveness)
- **2-deep double-buffer DMA is sufficient.** Deeper queues don't help, XDR is the bottleneck. [§2.3.2](#232-queue-depth-negative-result)

**EIB / inter-SPE** - [§3](#part-3-eib-element-interconnect-bus)
- A single SPE can extract ~23.6 GB/s from another's LS port (92% of ceiling). **Many-to-one gather doesn't increase aggregate**, it just splits the same pool. [§3.3](#33-reader-count-sweep---saturation-at-n1)
- Logical SPE IDs map to **adjacent physical ring positions**. Producer -> `(src + 1) mod 6` is the cheapest CW neighbor. The opposite SPE (`(src + 3) mod 6`) is most expensive, the arbiter splits routing. [§3.4](#34-nxn-matrix---physical-topology)
- **Use atomic cache (`getllar`/`putllc`) for hot SPE<->SPE signaling.** 150 ns/bounce. Locks, atomic counters, work-queue heads. [§3.6](#36-atomic-cache-fabric)
- **Don't use mailbox for hot signaling.** 11.6 μs/round-trip, lv2-syscall-dominated. Use only for setup, error events, low-frequency control. [§3.7](#37-mailbox--event-queue)
- PPE<->SPE bootstrap: mailbox is fine (latency irrelevant once). PPE -> SPE periodic poke: signal notification or polled-flag DMA. SPE <-> SPE coordination: atomic cache always wins.

**XDR memory** - [§4](#part-4-xdr-memory)
- **6 SPEs saturate XDR at 22 GB/s.** Don't over-engineer per-SPE DMA; any reasonable 8-deep ring at any chunk size 256 B–16 KB hits the same ceiling. [§4.1](#41-aggregate-xdr-ls-bandwidth)
- Even single-SPE DMA approaches XDR ceiling with a deep enough queue; the bottleneck moves between SPE issue rate and XDR depending on active SPE count. [§4.2](#42-the-11-gap-from-nominal-xdr)

---

# Part 1: PPE (PowerPC Element)

## 1.1 Single-thread compute pipes

### 1.1.1 VMX FMA (vector)

`vmaddfp` throughput, 6 independent chains, 4-lane SIMD, 8x unrolled inner loop. Theoretical peak: 1 vmaddfp/cyc x 4 lanes x 2 ops = 8 FLOPS/cyc = 25.6 GFLOPS at 3.2 GHz.

| Metric | Value |
|---|---|
| Measured | **19.66 GFLOPS** (6-chain kernel: 12.34) |
| Peak | 25.6 GFLOPS |
| Efficiency | **77%** |

**The old 47% figure was our kernel, not the platform.** `vmaddfp` has 12-cycle latency at 1/cycle throughput, so the original 6 chains could fill at most half the issue slots - a self-inflicted 50% cap that coincidentally resembled an SMT dispatch split. 12 chains (one per cycle of latency) measure 19.66 GFLOPS with no other change. See [`ppe_tuning.md` §8](ppe_tuning.md) for the full retraction.

The remaining 23% is dispatch alternation against whatever the sibling hardware thread is running, plus loop overhead. 6 SPEs still hit ~141 GFLOPS SP combined, ~7x the corrected PPE-VMX number, so the "vectorise on the SPUs" guidance stands - just not by the margin previously claimed.

### 1.1.2 FP Scalar FMA (double)

8 independent `a = a*mul + add` chains, 8x unrolled = 64 `fmadd` per outer iter, total 64M fmadd per batch. `volatile` source operands force the mul/add constants to be loaded once and prevent constant folding. `-mfused-madd` causes gcc to emit one `fmadd` (not separate `fmul`+`fadd`) per source expression.

| Metric | Value |
|---|---|
| Measured | **4.93 GFLOPS** |
| Peak | 6.4 GFLOPS (1 fmadd x 2 ops x 3.2 GHz) |
| Efficiency | **77%** |

The 23% gap is the PPE FPU's 7-cycle FMA latency vs the in-order single-issue pipe: 8 independent chains barely cover the latency window, and there's residual cost from loop control and branch overhead.

### 1.1.3 FXU Integer Add

8 independent uint64 accumulators with distinct strides, 8x unrolled = 64 adds per outer iter. **Forced via inline asm** because integer adds are associative. Without inline asm, gcc collapses `a0 += s0; a0 += s0; ...` into `a0 += s0 * 64` and the loop becomes nearly empty:

```c
#define FXU_ADD(a, s) __asm__ volatile ("add %0, %0, %1" : "+r"(a) : "r"(s))
```

| Metric | Value |
|---|---|
| Measured | **3.00 GOPS** |
| Peak | 3.2 GOPS (1 add x 3.2 GHz) |
| Efficiency | **94%** |

### 1.1.4 The "PPE has ONE FXU" surprise

A common misconception is that the Cell PPE is a "PowerPC 970 with SMT2". It isn't. The PPE was specifically *simplified* from PPC970 to keep die area for the SPEs. CBE-PH §3.1 documents the issue rules:

> "Two instructions can be issued in the same cycle from different
>  execution units."

The execution units are FXU, FPU, LSU, VSU (VMX), BXU, and a few support units, **one of each**. So PPE dual-issue is *inter-unit* (e.g., FXU add + FPU fmadd in the same cycle), never *intra-unit* (two adds in the same cycle). This is why FXU peak is 1.0 GOPS/GHz, not the 2.0 GOPS/GHz that a PPC970-style dual-FXU core would give.

In contrast, the PPC970 had two integer units that could dual-issue two adds per cycle.

### 1.1.5 Per-cycle issue summary

| Bench | Op type | Latency (PPE-UM) | Chains | Peak per cycle | Measured |
|---|---|---|---|---|---|
| VMX FMA | 1 vmaddfp (4 SP lanes x 2 ops) | 12 cyc | 12 | 8 FLOPS | 6.15 (77%) |
| FP Scalar FMA | 1 fmadd x 2 ops | 10 cyc | 12 | 2 FLOPS | 1.68 (84%) |
| FXU Add | 1 add | 2 cyc | 8 | 1 op | 0.95 (94%) |

Efficiency tracks how well the chain count covers the unit's latency, not the width of the unit. The FXU needs only 2 chains to saturate and gets 8, hence 94%. VMX needs 12 and originally had 6 - which is precisely why it measured 47% and was misread as a platform ceiling.

## 1.2 Cache hierarchy

The PPE bench page measures L1/L2 read bandwidth and pointer-chase latency. Full results are in the cellmark runtime UI; key findings:

### 1.2.1 Bandwidth

L1 (28 KB working set) and L2 (400 KB) read bandwidth measured with a single moving pointer + `vec_ld(offset, base)` so gcc emits clean `lvx` with hoisted offsets, avoiding the per-`load addi + clrldi` address formation overhead gcc defaults to when indexing through `buf[i + n]`. Loads are issued ahead of the adds to hide the 7-cycle VMX load-to-use latency.

L2 path adds `dcbt 0, base+512` (4 cache lines = 512B ahead of current load). PPE L2 hit latency is ~36 cycles; 4 lines ahead at 8B/cycle issue gives 64 cycles of cover, comfortably overlapping the L2 miss path.

Per IBM Tip 5 (Altivec): `vec_dst()`/`dst` variants are **no-ops on
Cell**. `dcbt` is the only effective prefetch primitive.

### 1.2.2 Latency

Pointer chase using **Sattolo cycle** (single cycle visiting all N elements) over `void *` next-pointers. Compiles to `ld; bdnz` (2 insns, 4-cycle dependency = 1 PPE L1 hit latency per chase). The previous index-based version used 5 insns with a 7-cycle dependency chain (`rlwinm; extsw; add; lwz; bdnz`), inflating measured L1 latency to ~12 cycles.

PMU corroboration in §1.4 below: `l2_lat` profile shows 390K L1 misses in a 5 ms window for the 256 KB L2 chase = 14M cycles spent in L2-fill (390K x 36 cyc) = **87% of cycles miss-bound**, exactly what a 256 KB pointer chase should produce.

### 1.2.3 The 5-insn vs 2-insn pointer-chase difference

This is the kind of detail that easily moves a measured "L1 latency" number by 3x. The two compile paths:

Indexed (bad):
```
rlwinm  r9,r10,2,...     ; index *= 4
extsw   r9,r9            ; sign-ext
add     r8,r9,r4         ; addr = base + index
lwz     r10,0(r8)        ; load
bdnz+   loop             ; loop control
```

Pointer-chained (good):
```
lwz     r10,0(r10)       ; p = *p
bdnz+   loop             ; loop control
```

GCC chose `lwz` over `ld` because the BSS pointers fit in 32 bits. Same L1 latency, harmless in practice.

## 1.3 SMT scaling (TH0 + TH1)

The PPE is 2-way SMT. Conventional intuition from POWER5 / x86 SMT designs: **cross-unit kernels should scale near 2x because both threads can dispatch in the same cycle to different execution units.** Same-unit kernels should flatline at ~1x because they fight for one pipe.

The Cell PPE breaks this intuition. Two sub-tests were run back-to-back on the same SPU-idle PPU bench page, with a persistent worker PPU thread at priority 100 (matching the master's elevated priority) that sleeps on `sys_timer_usleep(50)` while idle so the inline solo baselines run on a truly empty TH1:

| Pair | Aggregate | Scaling vs solo (v2.0, 8 chains) | Scaling (v2.2, 12 chains) |
|------|-----------|-----------------|-----------------|
| **Same-unit** (FPU + FPU) | 6.07 GFLOPS | 1.30x | **1.19x** |
| **Cross-unit** (FPU + FXU) | 3.28 GFLOPS + 1.55 GOPS | 1.30x | **1.19x** |

> **v2.2 correction.** These scaling factors were inflated by the same
> under-chaining that produced the retracted VMX ceiling. The *aggregate*
> barely moved (6.10 -> 6.07 GFLOPS) but the solo baseline rose from 4.69 to
> ~5.1 once the scalar kernel carried 12 chains instead of 8, so the measured
> SMT benefit fell from 1.30x to **1.19x**. The mechanism is the point: SMT was
> filling latency holes our own kernel left open. Fix the chains and there is
> less for the second thread to reclaim. Same-unit and cross-unit still tie,
> which remains the genuinely counter-intuitive part.

### Why same-unit wins

The PPE silicon dispatches **one thread per cycle**, alternating between TH0 and TH1 by default (TSRL[TP] favours equal weight; problem-state code can't change it, see [`ppe_tuning.md` §4.5](ppe_tuning.md)). Each thread therefore gets ~50% of dispatch bandwidth when both are busy.

So in cross-unit:
- TH0's FPU gets dispatched ~0.5 fmadd/cyc -> 3.2 GFLOPS theoretical
- TH1's FXU gets dispatched ~0.5 add/cyc -> 1.6 GOPS theoretical
- Each unit is **half-utilised** because the other half of its potential cycles belong to the other thread, which isn't using it.
- Measured: 3.55 GFLOPS + 1.54 GOPS, very close to theoretical.

In same-unit:
- Both threads dispatch into the FPU at 0.5 fmadd/cyc each
- The FPU pipe is fed every cycle (alternating threads) -> ~1.0 fmadd/cyc sustained throughput
- 1.0 fmadd/cyc x 3.2 GHz x 2 ops = 6.4 GFLOPS peak
- Measured: 6.10 GFLOPS = **95.3% of FPU peak**

Single-thread FP scalar only hits 4.69 GFLOPS (73% of peak) because one thread alone can't fully hide the 7-cycle fmadd latency even with 8 chains, the second thread's chains fill the gap.

### Implications

- **SMT on Cell PPE caps at ~1.2x total throughput** (v2.2 re-measurement; 1.3x when measured against under-chained kernels), not 1.8–2x. The published "two-way SMT" capability is technically real but the silicon dispatch policy throws away most of the benefit you'd get on other SMT designs - and the better your single-thread code is, the less SMT has left to recover.

- **Same-unit pairing is not a penalty** here, it can be a *win* when the bottleneck is the unit's latency hiding rather than its throughput. Counter-intuitively, the right way to use PPE SMT for compute is to put the same kind of work on both threads.

- **Cross-unit SMT does not double throughput**. The 50/50 dispatch alternation means each thread runs at ~half its solo rate, summed back to ~the same aggregate as one fully-dispatched thread.

- Cinebench-style aggregate scoring should use **single-thread numbers** for PPE compute (or apply a flat ~1.3x SMT factor); modelling cross- vs same-unit separately is not warranted on this silicon.

## 1.4 PPE PMU profile

4 events from groups `PPU_IU_1` + `PPU_XU` (both TH0):

- `DUAL` - `TWO_PPC_INSTRUCTIONS_COMPLETED` (IPC ceiling indicator)
- `RAW`  - `ISSUE_STALL_DUE_TO_REG_DEPENDENCY` (register-dep stalls)
- `L1MISS` - `L1_DCACHE_MISS` (D-cache miss count)
- `LHS`  - `LOAD_HIT_STORE` (LHS hazards, the in-order PPE killer)

### What the data shows

| Bench | DUAL max | RAW max | L1MISS max | Notes |
|---|---|---|---|---|
| vmx_fma  | 6.1M (24%) | 5.9M (23%) | ~3.5K  | FMA loop, L1MISS ~zero (register-resident) |
| l1_bw    | 1.35M (35%) | 471K (12%) | ~45K | L1-resident, mild miss noise |
| l2_bw    | 1.18M (37%) | 728K (23%) | ~22K | L2-resident, more miss activity |
| l1_lat   | 327K       | 14K       | ~3.5K  | Tight pointer chase, fits L1 |
| l2_lat   | 330K       | 6.5M      | **390K** | 256 KB chase blows L1 - 87% miss-bound |

`L1MISS` correctly scales across the cache hierarchy, `l2_lat` shows. 390K misses in 5 ms, ≈ 14M cycles spent in L2-fill (every miss x ~36 cyc L2 latency) ~87% of cycles miss-bound, exactly what a 256KB pointer chase should produce.

The profile *rotates* every 3 seconds through three sub-profiles: `issue`, `branch`, `mem`. Each maintains its own rolling history so all 12 events are visible over time, working around the 4-counter / 2-group hardware limit.

---

# Part 2: SPE (Synergistic Processing Element)

## 2.1 Compute pipelines & dual-issue

`PAGE_CELL` runs SPE compute kernels in a forever-loop, so the per-batch `pmu_begin/end` pattern doesn't apply. `cell_pmu.c` runs a state machine called from the main loop: 900 ms idle -> 100 ms libperf window on SPE 0 -> read -> idle, with per-mode history reset.

Profile: `DUAL`, `PIPE0`, `PIPE1`, `BRANCH_HINT_MISS_PREDICTION`. SPE samples have <1% variance (no LV2 preemption on SPE side), so MIN ≈ MAX ≈ p50, the display just shows median as a clean number.

### 2.1.1 SP FMA - 88% dual-issue

```
DUAL  ≈ 278M (88% of cycles dual-issuing)
PIPE0 ≈ 278M
PIPE1 ≈ 278M
HMISS ≈ 11
```

PIPE0 = PIPE1 = DUAL, both pipes retire on the same cycle nearly every cycle. **88% dual-issue is the saturated case**: the unrolled FMA + branch / counter ops fill both pipes essentially every cycle. The `MAX` figure of ~324M is the rare uninterrupted run hitting effectively 100%.

### 2.1.2 DP FMA - out-of-phase pipes

```
DUAL   = 17 (yes, seventeen, absolute)
PIPE0 ≈ 36M
PIPE1 ≈ 36M
HMISS  ≈ 0
```

DUAL is essentially zero, but PIPE0 and PIPE1 are both at 36M. **The pipes retire on different cycles, never simultaneously.**

This is the architectural fingerprint of DFMA's 6-cycle even-pipe stall (SPU-ISA §10): the dfma forces a 7-cycle gap between successive even-pipe retirements, and the branches/counter ops slot into the odd-pipe holes between dfma retirements. PIPE0 and PIPE1 are out of phase. Total retirement = 72M / 320M = 22.5%, which matches the 79% efficiency seen at the GFLOPS level.

The IBM Cell SDK docs warn DP FMA can't dual-issue with itself, but I'm not aware of any prior published PMU measurement showing it directly on retail PS3 hardware. This is a genuinely new datapoint.

**v2.2 addendum**: the 79%-of-peak ceiling itself turned out to be the kernel's `lnop` fillers, not the silicon - in-order issue means an lnop after a dfma buys nothing during the stall but still costs an issue slot, stretching the cadence from 7 to ~9 cycles. With back-to-back dfmas the kernel measures **10.06 GFLOPS = 91.7% of peak** at the documented cadence. The out-of-phase pipe finding above is unaffected. See [`spu_tuning.md` §8.2](spu_tuning.md).

## 2.2 Branch hint (`hbrr`) effectiveness

The SPU has no dynamic branch predictor, the default static prediction is **predict-not-taken**. Every taken backward branch in a loop is therefore a mispredict unless the program inserts an `hbrr` (hint branch relative) instruction at least 8 cycles before the branch, telling the fetch unit which target to load.

### Measurement

One SPE runs two back-to-back kernels measured with the SPU decrementer. Both kernels are identical except the hinted version has an `hbrr` at the top of the loop body:

```asm
.balign 16
.Lloop:
    hbrr  .Lbranch, .Lloop     ; (hinted version only)
    lnop ; lnop ; lnop ; lnop ; lnop
    ai    $40, $40, -1
    lnop ; lnop ; lnop ; lnop ; lnop
.Lbranch:
    brnz  $40, .Lloop
```

10 `lnop`s give the 8+ cycle separation the hint hardware needs. 1M iterations per pass, decrementer at the timebase clock (79.8 MHz); cycles per iter = (decrementer ticks x 40) / iterations.

### Results (stock 3.2 GHz)

| Version | Cycles/iter | Notes |
|---|---|---|
| **Hinted** (`hbrr`) | **17** | loop body floor (~12 odd-pipe) + ~5 cyc redirect |
| **Unhinted** (no hint) | **30** | hinted floor + full pipeline flush per iter |
| **Penalty** (= unhinted − hinted) | **13** | the actual mispredict cost |
| **Speedup** | **1.71x** | for this body size |

### Interpretation

The 13-cycle mispredict penalty is in the expected range for an 18-stage SPU pipeline that resolves branches near the back of the pipe but not at the very end. The SPE Users Manual (§3.1.2.6) specifies the flush-and-refetch penalty as exactly **17 or 18 cycles from branch resolution**, depending on the halfline of the fetched address; the measured 30 − 17 = 13 delta reflects the part of that flush not overlapped with the loop body.

**The ~5-cycle hinted residual is hint-stall, not an intrinsic redirect cost.** Per the manual (§3.1.2.2), a *correctly hinted* branch has **zero-cycle delay** - but only when the branch target buffer is already loaded when the branch reaches issue. This kernel re-executes `hbrr` inside the loop with the branch just 12 instructions ahead, inside the manual's 8-32-instruction "stallable" window, so every iteration the branch waits in the pipeline for the hint fetch to complete (hint stall). That wait is the measured 17 − 12 = 5 cycles. A hint hoisted *outside* the loop (the BTB persists across iterations until replaced or `sync`) shows the documented zero-delay steady state - which is exactly how the v2.2 compute kernels behave: their in-body `hbrr`s sit 250+ instructions ahead of the branch, far beyond the stallable window, so the BTB reload completes in the shadow of the body. The bench deliberately measures the per-iteration re-hint pattern, since that is what compilers emit for generic loops.

### Speedup depends on body size

For a tighter loop (5-cyc body minimum, the absolute floor), the same 13-cyc penalty would give:

| Body cycles | Hinted total | Unhinted total | Speedup |
|---|---|---|---|
| 5  | 5  | 18 | **3.6x** |
| 12 | 17 | 30 | 1.71x (measured) |
| 20 | 25 | 38 | 1.52x |
| 50 | 55 | 68 | 1.24x |

The same 13-cycle absolute penalty becomes a smaller *relative* overhead as the loop body grows. Tightly-unrolled SPU kernels see the biggest wins from `hbrr`; loops with heavy bodies care less.

### Why this matters

Most SPU compute kernels - FMA loops, vector blends and DMA pipelines have loop counters and backward branches. Without `hbrr`, every iteration pays the 13-cycle penalty; with `hbrr`, the penalty drops to ~5 cycles. The PPE has dynamic branch prediction (PowerPC branch predictor) so it doesn't need an `hbrr` equivalent. The SPU's hint-based scheme is a die-area tradeoff: the SPU saves the predictor's storage and logic, and pushes the responsibility onto the compiler.

cellmark's existing SPU kernels (`spu_fma_kernel.spu`, etc.) all use `hbrr` at the top of their main loops, these benchmarks would lose the 1.71x speedup without it.

## 2.3 SPE-side DMA

The DMA bench (`PAGE_DMA`) runs all 6 SPEs in parallel pulling/pushing between LS and XDR. Results in §4, this section covers the SPE-side **programming patterns** and the negative results that fell out of the investigation.

### 2.3.1 Chunk-size sweep (negative result)

Sweep mode cycles GET chunk size through 256, 512, 1024, 2048, 4096, 8192, 16384B, four batches per value. Per-batch byte budget held constant at 64 MB/SPE so the wall-clock window is comparable across all sizes.

PMU window times from the per-chunk TTY log:

| Chunk | Window | Aggregate GB/s |
|-------|--------|----------------|
|   256B | ~17 ms | ~22.0 |
|   512B | ~17 ms | ~22.0 |
|  1024B | ~17 ms | ~22.0 |
|  2048B | ~17 ms | ~22.0 |
|  4096B | ~17 ms | ~22.0 |
|  8192B | ~17 ms | ~22.0 |
| 16384B | ~17 ms | ~22.0 |

(`64 MB x 6 SPEs / 17 ms ≈ 22 GB/s`. All bucket windows are identical to within sample noise.)

**No knee.** Throughput is invariant across the entire 256B -> 16 KB range, there's no chunk size at which MFC issue rate becomes the bottleneck within this sweep. With 6 SPEs each running an 8-deep ring, the *aggregate* MFC issue rate (~30 ns per `mfc_get` channel write x 6 x 8 in-flight ≈ tens of GB/s of issue capacity even at 256B) comfortably exceeds the 25.6 GB/s XDR ceiling at every size in the sweep. The XDR DRAM bus is the bottleneck, and the SPE-side queues self-throttle.

To find the issue-rate knee you'd need to either (a) drop to chunk sizes <=128B (likely below MFC pipeline efficiency), or (b) run the sweep with fewer active SPEs so the aggregate issue rate is no longer sufficient. Both are open follow-up experiments.

### 2.3.2 Queue depth (negative result)

Original speculation: "queue more outstanding DMAs per SPE, CH21 should climb, TAGW should drop, throughput should approach 25.6 GB/s." Now tested with a proper 8-deep ring kernel (tags 16..23, 128 KB LS for ring buffers, `queue_depth` parameter plumbed PPU->SPU).

Result: **no change**. PMU is identical at 2-deep and 8-deep:

| | 2-deep | 8-deep |
|---|---|---|
| TAGW% (GET) | 90.6% | 90.6% |
| TAGW% (PUT) | 93.5% | 89.5% |
| CH21 | 0 | 0 |
| Window | ~70 ms | ~70 ms |
| GB/s | 22.83 | 22.83 |

The original prediction was wrong. The XDR DRAM channel was already saturated at 2-deep. TAGW% being high doesn't mean the queue is too shallow, it means the SPE is waiting for the next slot in a fully-saturated XDR pipeline. 6 SPEs x 2 in-flight = 12 outstanding DMAs is already enough to keep XDR's 25.6 GB/s pipeline full; adding more in-flight per SPE just means each one waits longer for its turn. Wait *fraction* stays constant.

The 8-deep kernel was kept (it's the cleaner code), but the throughput ceiling for this workload is genuinely XDR-bound.

### 2.3.3 What the PMU tells us

SPU_MON profile on logical SPE 0 of the DMA bench group, 100% reproducible:

| | DUAL | PIPE0 | TAGW | CH21 |
|---|---|---|---|---|
| GET (70 ms ≈ 224M cyc) | 49K | 107K | **203M (90.6%)** | **0** |
| PUT (73 ms ≈ 234M cyc) | 49K | 107K | **210M (93.5%)** | **0** |

`TAGW` = cycles waiting for an MFC tag completion (in-flight DMA to finish). `CH21` = cycles stalled writing to channel 21 (DMA cmd queue when full).

**The kernel is 90–93% DMA-latency-bound, not bandwidth-bound from the SPE side.** With the 2-deep double-buffer (`A` and `B` chunks alternating), the SPE has at most 2 DMAs in flight. The instant one completes, the SPE issues the next and immediately blocks on tag completion. The MFC's 16-deep cmd queue is **never** full (CH21=0), meaning the SPE could issue commands much faster than completions arrive, but won't, because the kernel's structure limits it to 2 outstanding.

The 22 GB/s aggregate is set by: **6 SPEs x in-flight-DMA-count x per-chunk-completion-time**

### 2.3.4 The chip side view: nothing between the SPE and the DRAM pins is full

The SPU-side PMU says the kernel waits (TAGW 90%) but never queues (CH21=0). The chip-global islands complete the picture - an EIB+MIC profile (ring-occupancy pair from EIB group 0x1c, XDR queue-full pair from MIC group 0x33) taken during the same storm:

| signal | GET | PUT |
|---|---|---|
| 2-3 data rings busy | ~96% of cycles | ~10% |
| all 4 data rings busy | ~4% | ~4% |
| XDR read cmd queue full | **0 cycles** | **0** |
| XDR write cmd queue full | **0 cycles** | **0** |

Reading it end to end: the SPEs wait, the MFC queues never fill, the EIB rings are never all busy, and the MIC command queues are **never full in either direction** - yet GET moves 22.87 GB/s = **89% of the 25.6 GB/s XDR pin rate** (PUT 22.15 = 87%). Every queue in the path has headroom because the DRAM device itself is the governor: the missing ~11% is refresh, read/write turnaround and bank management, not a buffer anywhere in the fabric. Sony's own figures (23.6/22.8) sit at the same wall.

One oddity worth recording: at identical throughput, GET holds 2-3 rings busy ~96% of cycles while PUT shows ~10%. A get is MIC-sourced (one bus master streaming to 6 destinations), a put is 6 SPE-sourced masters converging on one destination - the ring-grant accounting sees the former as long continuous tenancies and the latter as short bursts. Occupancy is not throughput; the RING* signals measure tenancy, and only the all-4-busy signal (equal in both directions) tracks actual contention.

### 2.3.5 Never mix DMA latency classes in one MFC queue

Found building the v2.4 inferno burn: an SPE running XDR-bound and LS-bound DMA commands through the same MFC saw its LS-pair transfers collapse from ~23 GB/s to **4.7 GB/s** - each 16 KB partner-LS transfer took ~21 us instead of 0.7. The XDR commands, backed up against MIC pressure, **head-of-line block the fast LS transfers in the shared MFC/SBI pipeline**. Splitting the roles onto different SPEs (2 SPEs XDR-only, 4 SPEs LS-pair-only, identical total pressure) restored the LS traffic to 82.5 GB/s instantly - a causal confirmation, not a correlation.

Program-design rule: an SPE that streams from main memory should not also be your low-latency LS-to-LS communication hop. Put the latency classes on different MFCs.

The EIB is Cell's on-die interconnect, 4 rings (2 CW + 2 CCW), 16B/cyc each at EIB clock = PPE clock / 2. The atomic-cache fabric and mailbox event path run on separate channels off the same physical bus structure.

## 3.1 Aggregate SPE<->SPE bandwidth (PAIRS)

### Measurement

`PAGE_EIB` runs all 6 SPEs in three disjoint pairs (0<->1, 2<->3, 4<->5). Each SPE DMA-reads 64 KB windows from its partner's local store via the SDK-fixed peer-LS EA mapping:

```
peer_ls_ea = SYS_SPU_THREAD_BASE_LOW + partner_idx * SYS_SPU_THREAD_OFFSET
           = 0xF0000000 + partner_idx * 0x100000
```

The MFC routes the DMA based on the high address bits, no LS-EA discovery handshake needed. Pure EIB traffic; the MIC and XDR are never touched.

### Results (stock 3.2 GHz)

```
Pairs GET (LS<->LS):  114.73 GB/s aggregate
  per-pair: 37.80 GB/s (74% of 51.2 GB/s bidirectional ceiling)
  per-dir:  18.90 GB/s (74% of 25.6 GB/s single-ring ceiling)
  aggregate: 56.0% of 204.8 GB/s EIB sustained max
```

Each pair runs **two** simultaneous flows (i->j AND j->i), so per-pair is counted bidirectionally. ~37.8 GB/s/pair is plausible against 51.2 GB/s nominal because the EIB has 2 rings going in each direction.

### PMU ring breakdown

`EIB_DARB_1` group, 4x `EIB_DATA_RING_X_WAS_IN_USE` counters:

| Ring | Median busy cycles (14 ms window) | % of EIB cycles |
|------|-----------------------------------|-----------------|
| RING0 | 14.8M | **66%** |
| RING1 | 16.6M | **74%** |
| RING2 | 15.6M | **70%** |
| RING3 | 17.2M | **77%** |
| Avg   |       | **72%** |

(EIB cycles = window_us x tb_freq x 20, since EIB clock = PPE clock / 2)

### Interpretation

The 72% average ring-busy figure matches the 74% per-direction efficiency seen at the GB/s level. **The 26% inefficiency is NOT because some rings are idle**, all 4 are saturated 66–77% of the time. The headroom is in:

- Ring arbitration overhead (CBE-PH §1.7.3: arbiter denies any transfer >half-ring on a given direction, forcing it onto the opposite-direction ring or the queue)
- Command-vs-data phase gaps (a "ring busy" cycle includes both grant and data phases)
- Inter-master scheduling delays at the EIB ramps

Ring imbalance is small (15% spread RING0 lowest to RING3 highest), so the EIB scheduler distributes flows reasonably across rings under PAIRS load.

To my knowledge no public benchmark has previously published a per-ring EIB utilization breakdown. The IBM Cell BE Programming Handbook (§1.7.2) quotes 204.8 GB/s sustained / 307.2 GB/s instantaneous for the fully-populated 8-SPE Cell, but real measurements on the PS3's 6-SPE config are nonexistent.

## 3.2 Hot-spot saturation (5 -> 1)

### Measurement

Same SPE kernel as PAIRS, but the partner mapping flattens: SPEs 1–5 all target SPE 0's LS via the peer-LS EA. SPE 0 itself is spawned with `iterations=0` so its kernel returns immediately and its MFC is free to service the 5 inbound flows.

### Results (stock 3.2 GHz)

```
Hotspot (5 -> SPE 0):  23.72 GB/s aggregate
  per-reader: 4.74 GB/s (23.7 GB/s into target LS port)
  LS port:    93% of 25.6 GB/s single-direction ceiling
```

### PMU ring breakdown - the publishable finding

`EIB_DARB_1` group, 56 ms PMU window (89.6M EIB cycles):

| Ring | Median busy cycles | % of EIB cycles |
|------|--------------------|-----------------|
| RING0 | 1.39M | **1.5%** |
| RING1 | 1.27M | **1.4%** |
| RING2 | 42.0M | **46.9%** |
| RING3 | 44.2M | **49.3%** |

**Only two of four rings carry the traffic.** This is the cleanest possible demonstration of the EIB's "two rings per direction" physical topology. Under PAIRS, traffic flows in both directions and all four rings sit at 66–77% busy. Under HOTSPOT, traffic is unidirectional (5 sources -> 1 sink), so the EIB arbiter routes everything onto the two rings whose direction points toward SPE 0's ramp. The other two rings, which would have to carry data the wrong way, get nothing.

### LS-port ceiling

23.72 GB/s = 93% of the 25.6 GB/s single-direction LS port ceiling
quoted by CBE-PH §1.7.3. The remaining 7% is:

- Inter-master arbitration at SPE 0's MFC, which cycles between requests from the 5 readers (CBE-PH §7.5.6)
- Half-ring policy denials when a reader's physically-farther path would require >½ ring traversal in the active direction; the arbiter forces those onto the opposing-direction ring path back through the queue, which shows up as the residual 1.5% on RING0/RING1
- Grant/data phase gaps on the two active rings (each is only ~47–49% busy despite carrying all the traffic, they have plenty of capacity, the bottleneck is at the destination LS port)

For program design: a master/worker pattern where the master gathers from N workers is fundamentally limited by the master's LS port (~25 GB/s). A peer-to-peer pattern (workers exchange with each other in pairs) can scale to ~115 GB/s aggregate. The 5x scaling gap between the two patterns is now PMU-measured rather than theoretical.

## 3.3 Reader-count sweep - saturation at N=1

Sweep mode walks the active-reader count N through 1, 2, 3, 4, 5 (SPEs `1..N` read from SPE 0; the rest are idle), four batches per value, EWMA per slot. Each reader does 256 MB of DMA per batch from SPE 0's LS.

### Results

| N readers | Aggregate | Per-reader | % of LS port |
|-----------|-----------|------------|--------------|
| 1 | 23.58 GB/s | 23.58 GB/s | **92%** |
| 2 | 23.78 GB/s | 11.89 GB/s | 93% |
| 3 | 23.86 GB/s |  7.95 GB/s | 93% |
| 4 | 23.76 GB/s |  5.94 GB/s | 93% |
| 5 | 23.71 GB/s |  4.75 GB/s | 93% |

### Interpretation

The aggregate is **flat** across N, 23.6–23.9 GB/s independent of reader count. Per-reader bandwidth scales as aggregate/N. **The destination LS port is the bottleneck immediately at N=1.** A single SPE can extract 23.58 GB/s out of another SPE's LS, hitting 92% of the 25.6 GB/s single-direction ceiling on its own. Additional readers just split the same pool fairly.

Practical consequence: a many-to-one gather pattern doesn't degrade *aggregate* throughput beyond what a one-to-one transfer already gives, it just multiplexes that same fixed bandwidth across more consumers. The LS port arbitration is fair (no reader is starved or privileged).

### Per-N ring distribution - dynamic routing exposed

Median ring busy% from the per-N PMU log:

| N | RING0 | RING1 | RING2 | RING3 | Active pair |
|---|-------|-------|-------|-------|-------------|
| 1 | 0.7%  | **54%** | 1.7%  | **60%** | RING1 + RING3 |
| 2 | 0.8%  | **43%** | 1.4%  | **60%** | RING1 + RING3 |
| 3 | 0.8%  | **36%** | 1.4%  | **63%** | RING1 + RING3 |
| 4 | 1.3%  |  1.4%   | **33%** | **64%** | RING2 + RING3 |
| 5 | 1.5%  |  1.5%   | **47%** | **49%** | RING2 + RING3 |

The active *pair* changes between N=3 and N=4. With 1–3 readers the EIB arbiter routes everything through RING1 + RING3; at 4–5 readers it switches to RING2 + RING3. RING3 is in the "preferred direction" pair for all N, but its partner ring flips.

This is direct PMU evidence of dynamic per-pattern ring routing. The rings have fixed physical directions, and the arbiter picks the shorter-hop ring out of each direction-pair based on which readers are active. At N<=3 the active readers sit on one side of SPE 0's ramp on the silicon; at N>=4 readers are on the opposite side, forcing the arbiter onto a different ring pair to keep traversal short.

## 3.4 NxN matrix - physical topology

All 30 ordered SPE pairs measured in isolation: only `src` reads from `dst`'s LS, all other SPEs idle. Each pair classified by which EIB direction-pair carried the traffic, rings 0+2 (clockwise) versus rings 1+3 (counter-clockwise). If one direction's combined ring busy% exceeds 2x the other's, the pair is labeled `CW` or `CCW`; otherwise `SPL` (arbiter routed roughly equally in both directions).

### Result

```
src\dst   0    1    2    3    4    5
   0:     -   CW   CW   SPL  CCW  CCW
   1:    CCW   -   CW   CW   SPL  CCW
   2:    CCW  CCW   -   CW   CW   SPL
   3:    SPL  CCW  CCW   -   CW   CW
   4:    CW   SPL  CCW  CCW   -   CW
   5:    CW   CW   SPL  CCW  CCW   -
```

Per-pair aggregate: 22.97–23.60 GB/s, average 23.42 GB/s. Single-reader saturation of the destination LS port confirmed at every pair.

### The topology

The matrix is **perfectly rotationally symmetric**. For every source SPE
the same pattern holds:

- The 2 SPEs at logical distance +1, +2 (mod 6) use the CW direction-pair.
- The 2 SPEs at logical distance −1, −2 (mod 6) use the CCW direction-pair.
- The 1 SPE at logical distance +3 (mod 6, i.e. directly across the ring) is SPL equidistant in both directions, so the arbiter routes roughly half each way.

**This proves the logical SPE IDs 0-5 follow the physical cyclic order on the EIB ring** (up to rotation/reflection - any cyclic-order- preserving mapping produces the same CW/CCW matrix). The CW direction traverses 0->1->2->3->4->5->0; CCW the reverse.

Cyclic **order** is preserved, but the **distances are not uniform** - the physical ring has 12 stops (PPE, MIC, IOIF0/1 and the 8 SPE sites interleaved), so consecutive logical SPEs can be 1 or several physical hops apart. The direction matrix can't see that; the matching sweep can, and does.

```
                    EIB ring (CW)
       ╔════════════════════════════════════════╗
       ║                                        ║
       ║   SPE0  ──►  SPE1  ──►  SPE2  ──►      ║
       ║                                        ║
       ║      ◄──  SPE5  ◄──  SPE4  ◄──  SPE3   ║
       ║                                        ║
       ╚════════════════════════════════════════╝
                   EIB ring (CCW)
```

### Why this matters

On the PS3, 2 of the Cell's 8 physical SPEs are disabled (one yield, one hypervisor-reserved). The 6 SPEs exposed to applications have logical IDs 0–5, but until now there was no public confirmation that these logical IDs map directly to *adjacent* physical ring positions. The NxN matrix's clean rotational symmetry is direct PMU evidence that they do. The SDK / Lv-2 numbers the available SPEs in physical-ring order without gaps in the visible window.

For program design this means:
- Communication cost on the EIB grows with logical-ID distance.
- A producer -> consumer flow that targets `(src + 1) mod 6` is the cheapest possible (closest CW neighbor); `(src − 1) mod 6` is the cheapest CCW neighbor.
- The opposite SPE (`(src + 3) mod 6`) is the most expensive target; the arbiter splits its traffic across both directions, doubling the ring-busy footprint per unit of data.

For master/worker patterns where the master gathers from N workers, placing the master at SPE 0 and workers at 1, 2, 3, 4, 5 means workers at distance +/-1 and +/-2 cost roughly the same (CW or CCW near-neighbor), but the worker at SPE 3 (distance 3) costs roughly 2x the ring time of the others. The reader-count sweep's RING2<->RING3 partner-flip between N=3 and N=4 (§3.3) now makes sense: at N=3, all readers (SPE 1, 2, 3) sit on the CW arc and one direction-pair suffices; adding SPE 4 and SPE 5 (CCW arc) forces the arbiter to also engage the CCW rings, appearing in PMU as a partner-ring switch.

## 3.5 Saturation - the matching sweep

### The question

The EIB's marketing numbers are 204.8 GB/s "sustained" and 307.2 GB/s "peak". Neither is reachable on PS3 by arithmetic: 204.8 is exactly 8 SPE ports x 25.6 GB/s, and we have 6. The honest 6-SPE ceiling is **port-bound at 153.6 GB/s** (each LS port sinks 25.6 while sourcing 25.6). The pairs bench (§3.1) reached 115 - 74%.

Where's the rest?

### The method: let the floorplan reveal itself

Concurrent EIB transfers share a ring only when their arcs don't overlap, so placement decides everything - and the guest cannot see the placement. Guest SPEs are allocated through lv1's `lv1_construct_logical_spe`, which constructs a *logical* SPE and returns hypervisor-assigned problem-state, local-store and shadow-register mappings; no public lv1 or lv2 interface reports a physical ring position. The abstraction is required by yield harvesting - PS3 ships with one SPE disabled so a die with one defective SPE is still sellable, and which physical site that is varies per die. What the mapping actually does on this hardware is a measurement, not a documented contract: §3.4 shows logical IDs preserve physical *cyclic order*, and the sweep below shows their *spacing* is not uniform. Instead of guessing, `EIB_BENCH_SATURATE` sweeps **all 15 perfect matchings** of the 6 SPEs into 3 bidirectional pairs, plus both directed 6-cycles, ~30 ms each, then re-runs the winner with GET+PUT interleaved (12 flows). Whichever schedule doesn't collide *is* the topology measurement.

### Result (stock 3.2 GHz, DECR-1000A)

```
cfg   matching        GB/s      cfg   matching        GB/s
 0    01/23/45       110.9       9    04/12/35       137.4
 1    01/24/35       100.2      10    04/13/25       131.4
 2    01/25/34       135.1      11    04/15/23       136.7
 3    02/13/45       136.9      12    05/12/34       123.8
 4    02/14/35       137.5      13    05/13/24       136.3
 5    02/15/34       127.8      14    05/14/23       137.9  <- best
 6    03/12/45       137.6      15    cycle +1        89.7
 7    03/14/25        70.9      16    cycle -1        69.9
 8    03/15/24        76.6
```

**Best: 137.9 GB/s = 90% of the 153.6 port-bound ceiling** - +24% over the fixed logical pairing (config 0), from placement alone. GET+PUT on the winner adds nothing (136.8): one flow per port direction already saturates the grant path. Under config 14 the PMU shows **all four data rings loaded** (86/72/86/60% busy) where the old fixed pairing pinned two rings and idled two.

### What the spread says

- The worst matching (config 7, all three "distant" pairs) is **half** the best. Placement can cost you 2x on this fabric.
- The spread is stable and reproducible, so **LV2's logical->physical mapping is stable** - and NOT uniformly spaced: under §3.4's evenly-spaced model, config 0 (all logical-adjacent pairs) should have been optimal; it is mediocre. The physical ring interleaves the PPE, MIC and IOIFs between SPE sites, so logical neighbours can be several physical hops apart. The direction matrix (§3.4) sees only cyclic order; the matching sweep sees distance.
- Both 6-cycles are terrible (70-90): a cycle forces at least one long arc per direction, and one long arc blocks a whole ring's worth of short ones.

### The verdict on "300 GB/s"

| ceiling | GB/s | status |
|---|---|---|
| 307.2 "peak" (12 concurrent transfers) | 307.2 | needs 12 ring stops active - not on 6 SPEs |
| 204.8 "sustained" (8 SPE ports) | 204.8 | needs 8 SPEs - 2 of ours are fused off / reserved |
| 6-SPE port-bound | 153.6 | the real target |
| **cellmark, matching-swept** | **137.9** | **90% of real target** |
| IBM bare-metal, 8 SPEs, hand-placed | 197 | 96% of their 204.8 - same efficiency class |

The remaining 10% is now instrumented rather than speculative: the SBI profile (each SPE's bus interface, group 0x16) during the saturated getput phase shows SPE 0 moving **24.2 GB/s in + 24.2 GB/s out = 95% of the port in both directions**, with the SBI request queue full 12-15% of cycles and zero command retries. The last 5% per port dies in those brief queue-full stalls - nothing is left recoverable from software.

**`best_cfg` is not stable across runs.** Repeat runs on this console return 6, 14 or 11. This is not topology drift: configs 6/14/9/11 measure 137.9 / 137.7 / 137.3 / 137.3, a spread of 0.6 GB/s (**0.44%**), so the argmax is selected by measurement noise and every member of the cluster is equivalent. Cache the measured throughput, not the config label, and treat anything within ~1% of the winner as equal.

Cluster *membership* changes between consoles: a retail CECHB00 returns 14 and 2, and config 2 measures 135.1 here - 2% outside this console's cluster. Two machines disagreeing about which matchings are near-optimal indicates the visible SPEs occupy different physical ring positions, i.e. the fused-off site differs per die. The full 17-value `cfgs_a`/`cfgs_b` vector is a better topology fingerprint than the argmax; two consoles sharing a fused-off position should produce near-identical curves.

Program-design takeaway: on PS3, **SPE pairing is worth discovering at runtime**. A 30 ms matching probe at startup buys up to 24% fabric bandwidth for pipeline topologies - and the best matching cannot be hardcoded, because the disabled-SPE position (and thus the map) varies between consoles. Note the realistic penalty for *not* probing is ~20%, not 2x: config 0, the logically-adjacent pairing any programmer would write by hand, measures 110.9 = 80% of best. The 2x cliff belongs to config 7, which nobody would choose deliberately.

## 3.6 Atomic-cache fabric

The atomic cache is a separate, dedicated 8-entry-per-SPE structure (CBE-PH §8) used by `getllar` / `putllc` reservation-based atomic ops. It bypasses the main MFC DMA queue and the EIB data rings, atomic traffic uses the atomic-cache fabric directly. Until now, nobody had published a measurement of its latency on retail PS3 silicon.

### Measurement

Two SPEs share a single 128B cache-aligned EA. A 4-byte counter sits at offset 0. Each SPE polls the counter via `getllar`; when its turn parity matches, it increments and does `putllc`. Strict turn-by-turn alternation means reservation losses are extremely rare and each successful `putllc` represents one full line handoff through the atomic cache fabric.

```c
while (successful < target) {
    mfc_getllar(buf, ea_atomic, 0, 0);
    (void)mfc_read_atomic_status();
    val = *(volatile uint32_t *)buf;
    if ((val & 1) != my_parity) continue;        /* spin */
    *(volatile uint32_t *)buf = val + 1;
    mfc_putllc(buf, ea_atomic, 0, 0);
    if (mfc_read_atomic_status() & MFC_PUTLLC_STATUS)
        continue;                                /* lost reservation - retry */
    successful++;
}
```

The PPU times the full 2-SPE thread-group join over 256K rounds per SPE (512K total bounces) and reports `ns/bounce = total_time / total_rounds`.

### Result (stock 3.2 GHz)

```
Atomic-cache:  150 ns/bounce   6.65M rounds/sec
```

### What the ATO island counters say (v2.3)

The atomic unit's own PMU group (0x13), measured during the ping-pong: `PUTOK` = 262,144 per window with `PUTRTY` = **1** - of a quarter million lock handoffs, exactly one reservation was ever lost. The turn-parity protocol makes putllc failure a non-event; **150 ns is pure line-transfer latency, not contention churn**. ~44% of `getllar` spins draw a retry response while the line is in the remote cache - that is the spin loop working as designed, not a pathology.

### Contention scaling (free-for-all, v2.3)

N SPEs all `getllar`/increment/`putllc` one line unconditionally - real
reservation contention, no turn protocol:

| N SPEs | successful Mops (aggregate) | putllc loss rate |
|---|---|---|
| 2 | 7.25 | 37% |
| 4 | 6.40 | ~43% |
| 6 | **5.33** | **48%** |

Two things worth framing. Free-for-all at N=2 *beats* the polite turn-taking protocol (7.25 vs 6.65 Mops) - blind optimism wins when contention is cheap. And scaling degrades remarkably gracefully: tripling the contenders costs only 26% of aggregate throughput, with the loss rate saturating just under 50%. A single atomic line under maximum possible contention on this machine still completes 5.3M updates/sec - **lock-free single-line structures (counters, queue heads, tickets) remain fully viable at 6 SPEs**. Compare x86-class parts where a hot cacheline under 6-way contention routinely loses an order of magnitude.

### Interpretation

**150 ns per bounce** = the time for one 128B atomic line to transit from one SPE's atomic cache to another's, including the snoop / invalidate of the source cache. This is comparable to inter-core cache ping-pong on modern x86 (~50–100 ns, but on much newer silicon and at 4–5 GHz). For 2006 Cell silicon at 3.2 GHz it's a pretty competitive number.

For program design:

- A spin-lock acquire/release cycle across two SPEs is bounded by ~2x this number (one bounce to acquire, one to release) = **~300 ns per fully-contended critical section** on the atomic cache. Fine for coarse-grain work, costly for tight loops.
- A producer->consumer work-queue handoff is one bounce per item, the fabric can sustain **6.6M items/sec** between two SPEs at a single atomic head pointer. Bandwidth-wise, that's 128B x 6.6M = 850 MB/s of atomic traffic between two SPEs, much lower than EIB pair bandwidth (~38 GB/s per pair) but the per-op overhead is fixed.
- The atomic cache is the right primitive for SPE<->SPE control plane (mutexes, work counters, ring-buffer indices). Doing the same with DMA + spin-on-LS-poll would cost >=600 ns per round-trip and burn EIB ring cycles to boot.

The atomic-cache fabric is the under-documented half of Cell's inter-SPE communication story. Most public discussion focuses on EIB ring bandwidth; the atomic path is mentioned in IBM docs as "fast and dedicated" with no concrete latency number for the PS3 silicon. This benchmark fills that gap.

## 3.7 Mailbox + event queue

The mailbox is the dedicated PPE<->SPE control channel. A hardware FIFO on each SPU's local store interface. There are three mailboxes per SPU:

- `SPU_RdInMbox` (channel 29, 4-deep) - PPE writes, SPE reads
- `SPU_WrOutMbox` (channel 28, 1-deep) - SPE writes, PPE polls via MMIO
  (not accessible to thread-mode SPUs)
- `SPU_WrOutIntrMbox` (channel 30, 1-deep) - SPE writes, raises an
  interrupt routed to a connected event queue on PPU

For thread-mode SPUs (which is everything in cellmark), the SPE->PPE direction must use the *interrupting* outbox plus an lv2 event queue, there's no syscall to directly read the non-interrupting outbox.

### Measurement

1 SPE thread tightly loops `spu_read_in_mbox -> sys_spu_thread_send_event`. PPE loops `sys_spu_thread_write_spu_mb -> sys_event_queue_receive` and times the steady-state window over 4096 iterations. The PPU-side mailbox write is a lv2 syscall (~1-2 μs); the SPE-side `send_event` is also a syscall under the hood (it must pack the SPE thread's port into the intr_mbox value and route via the event subsystem); lv2 schedules the event delivery into the queue.

```c
// SPE (linked with -lsputhread):
for (i = 0; i < n; i++) {
    uint32_t v = spu_read_in_mbox();
    sys_spu_thread_send_event(SPU_PORT, (v + 1) & 0x00FFFFFF, 0);
}

// PPE:
sys_event_queue_create(&eq, ..., SYS_EVENT_QUEUE_LOCAL, 8);
sys_spu_thread_connect_event(thread, eq, SYS_SPU_THREAD_EVENT_USER, SPU_PORT);
sys_spu_thread_group_start(group);
for (i = 0; i < n; i++) {
    sys_spu_thread_write_spu_mb(thread, val);
    sys_event_queue_receive(eq, &event, timeout);
    val = (uint32_t)(event.data2 & 0x00FFFFFF);
}
```

### Result (stock 3.2 GHz)

```
Mailbox PPE<->SPE:  11600 ns roundtrip   5800 ns one-way   0.086M rounds/sec
```

### Interpretation

11.6 μs per round-trip is consistent with **~4 lv2 syscall dispatches plus 2 channel waits plus event-queue scheduling** in the loop hot path. This is the unavoidable cost a thread-mode PS3 program pays for explicit PPE<->SPE control plane signaling.

For comparison across Cell's inter-unit signaling paths:

| Path | Round-trip | Use case |
|------|-----------|----------|
| **Atomic cache** (`getllar`/`putllc`) | 300 ns (2x150 ns) | locks, atomic counters |
| **EIB ring DMA** (small chunk) | ~600–800 ns | bulk data, work queues |
| **Mailbox + event queue** | **11600 ns** | low-frequency control events |

The mailbox is **40x slower than atomic cache** for a comparable ping-pong. The disparity is entirely lv2-syscall overhead on the PPE side plus event-queue scheduling, the underlying intr_mbox hardware is single-cycle, but the software path to access it from thread-mode programs requires multiple kernel dispatches per direction.

### Practical implication

Don't use mailbox for hot signaling. The standard programming patterns:

- **PPE -> SPE bootstrap** (one-shot, "here's your params EA"): mailbox is fine, latency is irrelevant for setup
- **SPE -> SPE coordination** (work queue heads, completion flags): atomic cache (`getllar`/`putllc`) at 150 ns per transfer
- **PPE -> SPE periodic poke** (frame boundaries, mode changes): signal notification or a polled flag in EA via DMA
- **SPE -> PPE rare events** (errors, completion of long-running batches): mailbox is acceptable; 12 μs is negligible if the SPE just spent milliseconds doing real work

cellmark's own SPE spawn/join cycles for the DMA and EIB benches go through this same path implicitly (the thread group join is event-based), which is why batch overhead in those benches is dominated by spawn time rather than the bench kernel itself for short iteration counts.

### Bare-metal floor (not measured, design-only)

The mailbox hardware itself is single-cycle. A bench that uses `sys_raw_spu_create` + direct MMIO writes to `SPU_In_MBox` / `SPU_Out_MBox` (no lv2 calls on the hot path) would estimate the silicon floor at **~300–800 ns per round-trip**, roughly 15–30x faster than the 11.6 μs measured thread-mode cost. The full implementation (raw-SPU bootstrap, manual LS load via `sys_raw_spu_image_load`, MMIO polling loop) was prototyped but the PS3 only has 6 user-accessible SPUs total, and reserving one for raw mode forces every existing 6-SPE thread group (compute, EIB pairs, DMA aggregate) to drop to 5 SPEs and re-measure. The trade-off wasn't worth disrupting the other benches, so the silicon floor is documented here as a predicted bound; the 11.6 μs is the realistic cost any thread-mode PS3 program actually pays.

---

# Part 4: XDR Memory

## 4.1 Aggregate XDR<->LS bandwidth

### Results (stock 3.2 GHz)

```
GET (XDR -> LS):  22.83 GB/s aggregate (89% of 25.6 GB/s XDR1 ceiling)
PUT (LS -> XDR):  22.13 GB/s aggregate (86%)
```

Both within ~13% of the published XDR1 DRAM ceiling. PUT being only ~3% behind GET is interesting, I originally predicted "10–20% lower for PUT due to write coalescer latency" but the actual delta is much smaller.

PMU corroboration and the queue-depth / chunk-size details are in [§2.3.1–2.3.3](#231-chunk-size-sweep-negative-result). Those numbers characterize the SPE-side programming patterns; the aggregate ceiling here is set by XDR DRAM, not anything SPE-side.

## 4.2 The 11% gap from nominal XDR

22.83 / 25.6 ≈ 89%. The 11% gap from the published XDR1 ceiling is
explained by:

- DRAM refresh cycles (~2–3% on XDR1)
- Bank conflict probability (6 SPEs hitting independent 1 MB slices = some unavoidable bank overlap)
- MIC scheduling overhead (read/write coalescer reset latency)

None of those are addressable from the SPE side. The 22 GB/s sustained
is the practical ceiling for any 6-SPE XDR-streaming kernel on retail
PS3 silicon.

---

# Part 5: Real-workload benchmarks

The measurements in Parts 1–4 characterize Cell at the *silicon* level, peak compute rates, fabric bandwidth, latency floors. Part 5 covers *application-level* workloads designed to exercise specific subsets of the silicon under realistic algorithmic load. Each workload reports a score normalised to a stock 3.2 GHz PS3 baseline (stock = 100); the composite cellmark score is the geometric mean across active workloads.

## 5.1 Pi (BBP hex digit extraction)

### Algorithm

Bailey-Borwein-Plouffe digit-extraction. Computes hex digit at
position n+1 of π directly (no need to compute prior digits) via:

```
S_j(n) = frac( sum_{k=0..n} [16^(n-k) mod (8k+j)] / (8k+j) ) + frac( sum_{k>n} [16^(n-k) / (8k+j)] ) 

digit_{n+1} = floor( 16 * frac(4*S_1 - 2*S_4 - S_5 - S_6) )
```

Each digit position is independent -> trivially parallel across 6 SPEs. Cost per digit grows linearly with N (the position): O(N log N) double-precision ops dominated by `16^p mod m` modular exponentiation.

### Implementation

`spu_pi_kernel.c`. Uses double precision throughout (SP would lose significance past ~10^4 digit positions). The SPE has no hardware DP divide, compare, or int conversion; on SPU builds those come from native DP sequences instead of libgcc soft-float calls:

- **mod reduction**: quotient estimate x `1/m`, rounded to an integer with the `+2^52` mantissa trick, subtracted exactly with one `dfnms`, then folded into `[0, m)` by a sign-bit select done with integer ops (no DP compare exists on PS3-era SPUs). Exact for this kernel's ranges (m < 2^20, products < 2^40) regardless of how the estimate rounds.

- **reciprocals**: SP `frest` estimate + 1 SP + 2 DP Newton steps (~51 bits), computed once per denominator and reused for the mod chain and the series term.

- **uint->double**: `csflt` + `fesd`, exact below 2^24.

The v2.0 kernel used portable expressions for all of these; on SPU each one compiled to a libgcc call (`__divdf3`, `__fixdfsi`, `__float_unssidf`, `__ledf2` - 150 call sites in the hot path, ~50-200 cycles each). Replacing them is an 8x throughput change with bit-identical digits.

PPU-side self-test at init: `pi_hex_digit(0..7)` is compared against the known first 8 hex digits of π (`243f6a88`). PASS confirms the algorithm is correct; the SPU path's digits at N=10000 also match the portable path bit-for-bit.

### Measurement at stock 3.2 GHz

Computing 30 digits per batch at position N=10000 (5 per SPE):

| Metric | Value |
|---|---|
| Throughput | **321 digits/sec** (v2.0 portable-C kernel: 40.0) |
| Batch wall time | 93 ms |
| Aggregate DP rate | ~1.1 GFLOPS |
| % of SPE DP peak | **~10%** |
| Stock baseline (score 100) | 321.2 digits/sec |

### Interpretation

Pi BBP remains the least SPE-shaped workload in the suite:

- **No hardware DP divide/compare/int-convert** - every one costs a multi-op native sequence (or, if written portably, a libgcc call an order of magnitude worse).
- **No SIMD utilisation** - BBP is scalar number-theory code.
- **DP FMA out-of-phase stall** (§2.1.2) caps SPE DP throughput at ~1.83 GFLOPS/SPE regardless.
- **Branchy** - `if (p & 1)` in `mod_pow16` can't be branch-hinted cleanly.

~10% of DP peak is the realistic ceiling for tuned DP scalar code on SPE; the naive portable version measured 1.2%. Real-CPU comparison at position N=10000: a modern Apple M5 / Ryzen core hits ~5000–10000 digits/sec single-threaded, still 15-30x faster than 6 PS3 SPEs combined. It's a deliberate inclusion in cellmark precisely because it *doesn't* showcase Cell's strengths, so the composite score reflects "general-purpose code", not just the best case.

## 5.2 FFT (1D radix-4 complex SP, SIMD batched)

### Algorithm

Cooley-Tukey **radix-4** decimation-in-time, single-precision complex, SoA layout (separate real/imag arrays). FFT_N = 1024 = 4^5, so **5 passes** instead of radix-2's 10 and 1,280 butterflies instead of 5,120. Reported flops keep the standard 5·N·log2(N) convention (25,600 per FFT) so Mpoints and GFLOPS stay comparable across kernel versions.

### Implementation

`spu_fft_kernel.c`. SIMD batched: 4 logical FFTs run in lockstep across the 4 lanes of `vector float` - lanes never exchange data, so there is zero shuffle cost. Base-4 digit-reversed input permutation, natural output. The 4-point DFT core (t3 rotated by ±i):

```c
t0 = a + c   t1 = a - c   t2 = b + d   t3 = b - d
X0 = t0 + t2                 X2 = t0 - t2
X1 = (t1r + t3i, t1i - t3r)  X3 = (t1r - t3i, t1i + t3r)
```

Pass 1 is twiddle-free (all w^0) - pure add/sub, no multiplies. Later passes apply w^j, w^2j, w^3j to b/c/d before the core; twiddles come from pre-splatted `vector float` tables (N entries, not N/2 - the w^3j index reaches 765). Four butterflies unroll per loop iteration: **320 iterations per FFT vs radix-2's 5,120**, with 4 independent dependency chains covering the mul -> madd -> add latency - the same chain-depth rule as every other kernel in this project.

The lineage: the SIMD-batch model and radix-4 direction come from **FFTC** (Bader, Agarwal, Petrini, *et al.*, CellBuzz 2007), but the parallelism model differs - FFTC distributes one FFT across 8 SPUs with a hardcoded log2(8) sync network that has no 6-SPU equivalent; cellmark runs **6 SPUs x 4 lanes = 24 independent FFTs, zero inter-SPE traffic**.

### Self-validation

Each batch's first SIMD-pass uses an **impulse at n=1** (`re[1]=1`, rest zero). Its transform is exactly w^k, so every twiddle the kernel can touch is checked against the kernel's own table. (The previous test used an impulse at n=0, whose transform is `X[k]=1` *for any twiddle values whatsoever* - it validated almost nothing.) The index math and twiddle schedule were additionally validated against a naive DFT in double precision before deployment (relative error 3e-13).

### Measurement at stock 3.2 GHz

32 FFTs per SPE per batch (8 SIMD-batches x 4 lanes), 6 SPEs:

| Metric | Value |
|---|---|
| Throughput | **725.7 Mpoints/sec** (radix-2 v2.2: 319.4, v2.0: 184.8) |
| Batch wall time | ~0.28 ms |
| Aggregate SP rate (5N·log2N convention) | ~36.3 GFLOPS |
| % of SPE SP-FMA peak | **~24%** |
| Self-test max error | 1.84e-16 (impulse@1 vs w^k) |
| Stock baseline (score 100) | 725.74 Mpoints/sec |

### The path here: 184.8 -> 304 -> 319 -> 725.7

Three separate fixes, in order of discovery:

1. **Loop interchange** (184.8 -> 304): v2.0 iterated blocks outer / twiddles inner, re-loading and re-splatting a twiddle pair per butterfly - 5,120 scalar loads + `shufb` per FFT. Twiddle-outer drops that to 1,023.

2. **Pre-splatted twiddle tables** (304 -> 319): the scalar table cost a load *and* a `shufb` per broadcast, both odd-pipe, in an odd-pipe bound loop. 16 KB of LS buys the op back.

3. **Radix-4** (319 -> 725.7, **2.29x**): the arithmetic saving is only ~12%, so the size of this jump is the interesting datum. Radix-2's real cost was structural: measured ~48 cycles per butterfly against ~8 even-pipe ops of work. The inner trip count collapses toward 1 in the late stages, so nearly every butterfly paid a loop branch (no dynamic predictor on the SPU) and ran as a lone 3-deep dependency chain. Radix-4 with a 4-butterfly unroll fixes the *shape*: 16x fewer iterations and 4 chains in flight. The win was never about flops.

FFTC's published figure is ~31% of peak - on 8 blade SPEs, bare metal. 725.7 Mpts = ~24% of peak on 6 SPEs under LV2/GameOS. The remaining gap is the odd-pipe load/store/quadword traffic per butterfly, which radix-8 or fused-pass variants would attack; deferred, since past this point the bench stops being comparable to its own history.

### Real-CPU comparison

A modern desktop FFTW or MKL single-thread N=1024 FFT hits ~5-10 GFLOPS = ~200-400 Mpoints/sec. 6 PS3 SPEs at 725.7 Mpoints/sec now sit **~2x a modern single core** rather than merely inside its range. SIMD-friendly dense FMA workloads are Cell's wheelhouse.

## 5.3 Composite cellmark score

Geometric mean across active workloads:

```
composite = (score_1 * score_2 * ... * score_N) ^ (1/N)
```

Each `score_k = (measured_k / ref_stock_k) * 100`, where `ref_stock_k` is the stock 3.2 GHz baseline for workload k. So at stock, every workload reads ~100 and the composite ~100 too. An overclocked / underclocked / patched-firmware console reads above or below 100 in proportion to its delta from stock.

Geometric mean is the standard Cinebench-style aggregate: it penalises any single very-low score (one failing workload tanks the composite) and rewards uniform improvement across all workloads. Future workload additions (AES, SHA, prime sieve) will each contribute a single normalised score to the same composite.

## 5.4 Kleinian raymarcher - divergence and ray compaction (v2.5)

### The problem

The Reflectoids Pseudo-Kleinian raymarcher is SoA-SIMD: 4 rays per vector, 16 rays in flight as four groups so the DE's ~60-cycle recurrence stays covered by independent chains (the chain-depth rule). But unlike mandelbrot's escape iteration, adjacent rays here terminate hundreds of steps apart and then *bounce* (up to 3 reflections). The v2.4 packet tracer marched a fixed 16-ray packet until its last ray died: the measured useful-lane fraction was ~28%, and every scheduling fix inside the packet (16-ray chains, forced inlining, pair-level retirement) moved the needle <=7%. Divergence, not issue scheduling, was the wall.

### The fix: persistent wavefront + per-lane refill

v2.5 keeps 16 lanes permanently full of live rays. A lane that terminates raises an event: its group's registers dump to LS, the lane is pushed on a shade queue and refilled in place - reflection queue first, then the next pixel of the strip. Rays finish out of order, so the frame renders in 4-row strips with pixels finalized by index and whole strips DMA'd double-buffered. Three details mattered:

1. **One branch in the steady state.** Lanes only die at termination events, so the all-dead and reflection-revive checks live *inside* the (gather-predicated, `__builtin_expect`-hinted) event branch. Each removed gather->extract->branch chain is serial latency the march can't hide.

2. **Shading is half the frame at low step counts** - and its 5-tap AO is a *dependent* chain of DE evaluations that a single 4-lane group cannot fill. The shade queue therefore flushes 8 terminations at a time and pairs the AO taps and the colour fold across two groups through the same paired-DE call the march uses. Compaction alone was *flat* on the fast preset; paired shading is what moved it.

3. **Cold per-ray state lives in LS arrays** (colour accumulator, bounce count, pixel id), not registers - the march loop's register set stays lean enough that GCC keeps all four groups' hot state (position/direction/distances/masks) register-resident. Disassembly check: the fold loop runs all four groups interleaved, 186 fp ops against 35 odd-pipe-absorbed memory ops.

### Results (identical frame sets, deterministic keyframe flight)

| preset | steps/bounces | packet v2.4 | wavefront v2.5 | speedup |
|---|---|---|---|---|
| fast | 64 / 1 | 104.2 ms/frame | 97.7 | 1.07x |
| default | 96 / 2 | 278.5 ms/frame | 218.8 | 1.27x |
| quality | 137 / 3 | 395.1 ms/frame | 288.2 | 1.37x |

The gain grows with divergence (longer marches, more bounces). It is honest but well short of the ~3.5x the 28%-useful-lane figure naively promised: pair retirement had already trimmed the packet tail, shading is a fixed cost compaction cannot touch (paired shading recovers some), and the event/refill machinery costs a few percent. Per-ray math is bit-identical to the packet tracer - the image and the useful-step counters are unchanged; only wall clock moves.

### The harness lesson: fixed frames, not fixed time

The kbench autopilot advances one keyframe-path step per *frame*, so a fixed measurement window in *seconds* lets a faster build fly deeper into the path and average over different (heavier) frames - the first compaction A/B read as a fast-preset *regression* purely from this. kbench now measures a fixed frame count from the path start (180/90/60 per preset) and reports `wall_ms` for that exact frame set; that number is the only valid cross-build comparator. Reproducibility of the fixed frame set is excellent: back-to-back runs repeat within ~0.3%.

### The second pass: relaxation + shade saturation (v2.5.x)

With compaction done, decrementer instrumentation (`shade_ticks` / `dma_ticks` in `klein_result_t`, printed as `shade_pct`/`dma_pct` on kbench info lines) corrected an assumption: **the march is ~80% of the frame at every preset** - the "shading is half of fast" estimate above was wrong. That reordered the lever list, and four more changes landed (kbench wall_ms, same fixed frame sets):

1. **16-wide fused fold (1.14-1.17x)**. Disassembly showed GCC compiles two adjacent 8-wide DE calls to two *sequential* fold loops - it never jams them. A hand-fused `d_pklein16` runs all four march groups through one 128-instruction fold body with zero spills, raising even-pipe occupancy from ~75% to near the ceiling.

2. **Over-relaxed sphere tracing, ω=1.4 (fast 1.03x / default 1.36x / quality 1.50x)**. Keinert-style: step by ω·D, detect sphere-overlap failure (step exceeded the sum of consecutive unrelaxed radii), roll back to the previous sphere boundary and re-step unrelaxed. The unrelaxed D is kept for termination and shading so the image class is preserved; glow is compensated by ω. DE evals/hit stayed high across the change - rays are not tunnelling. Image-affecting: the one deviation from boxplorer2's shipped marcher.

3. **DE micro-trims + tetrahedral normals (1.086/1.119/1.141x)**. The `r2>0` guard selects are droppable on SPU (SP has no inf/nan and `frest` saturates); the basic-shape distance folds its rsqrt into the Newton step. Normals moved from 6 half-occupied 8-wide calls (central differences) to a 4-tap tetrahedral basis packed as two *saturated* 16-wide calls.

4. **Batched AO (1.00/1.02/1.03x)**. The "serial" 5-tap AO chain is not serial: the tap distances are the fixed sequence (2,3,5,9,17)·ao_ed, independent of the DE results - only the occlusion *sum* depends on them. All 10 evals (5 taps x 2 shade groups) issue as two 16-wide calls plus one 8-wide.

Null results: **iteration LoD never fires** - dropping fold iterations once the pixel cone (proportional to ray t) exceeds their detail scale is sound in isolation, but the fused 16-wide loop runs one trip count for all lanes and compaction refills every retired lane with a fresh t~0 ray, so the youngest lane vetoes every single call (instrumented: average iterations/call equals the full count to two decimals even with the first threshold at t=0.1; the bound computation alone cost ~2%). Compaction and coherence-based LoD are structurally at odds - the same age-mixing that keeps the lanes full guarantees a veto; per-group trip counts would unfuse the fold and hand back its measured 1.14-1.17x. The other classic culls come free in a raymarcher: viewport culling by construction (work is per-pixel, there is no scene list), distance culling as the t-proportional epsilon plus relaxation (built). Also null: 8-row strips (double the DMA granularity) changed nothing - `dma_pct` was already 0; and the RSX cone-march prepass is now **off by default** (D-pad UP re-enables): relaxation superseded its win everywhere but ~7% at fast, and its glow term is inherently quantized to the 4x4 map texels - two compensation attempts both painted the block grid onto the image, unacceptable in a benchmark whose flight is the product.

| preset | packet v2.4 | final v2.5 | total |
|---|---|---|---|
| fast | 18757 wall_ms | 14364 | 1.31x |
| default | 25068 | 11066 | 2.27x |
| quality | 23708 | 8589 | **2.76x** (2.53 -> 6.99 fps) |

Where it stops: the march sits at the even-pipe issue ceiling, normals and AO are saturated, and shade is down to 16-33% of the frame.

## 5.5 RSX fragment ALU calibration (v2.5)

### The question

"Mandelbrot RSX is slow as hell" - is that the G70 dynamic-branch penalty (RSX-UM: a divergent branch costs ~6 stalled pipeline passes), or is the RSX simply out of ALU? And the question behind it: how much marching help could the RSX give the kleinian raymarcher?

### The instrument

`autobench.cfg` = `rsxmandel` flies the same deterministic seahorse dive as the SPE mandelbrot (120 frames, frame-counted) through two fragment shaders at native 1920x1080, 255 iterations:

1. **rsxm.branch** - the shipping shader: cardioid pre-trap plus TWO dynamic branches per iteration (uniform bound check + escape test).

2. **rsxm.fixed** - the calibration shader: no pre-trap, no branches; sce-cgc emits a constant-count hardware LOOP, and every pixel executes exactly 255 iterations, so `W*H*255*fps` is the *exact* ALU iteration rate.

### Results (stock DECR, 1920x1080)

| shader | fps | ms/frame | Miter/s |
|---|---|---|---|
| rsxm.fixed fp32 | 4.99 | 200.2 | **2641 exact** |
| rsxm.fixed fp16 | 4.99 | 200.2 | 2641 (bit-different binary, identical time) |
| rsxm.branch (early-out) | 7.58 | 132.0 | - |

Three findings:

1. **RSX fragment ALU = 2.64 Giter/s = 1.08x the entire 6-SPE aggregate** (2.45 Giter/s executed) on this fp arithmetic mix. Per pipe: 2641M / 550 MHz / 24 pipes = ~5 cycles/iteration for a ~7-op body - ~70% ALU efficiency inside a hardware loop. There is effectively a seventh-through-twelfth SPE's worth of fp32 compute sitting in the fragment array.

2. **fp32 runs at full fp16 rate.** The two fixed binaries differ but time identically to the millisecond - halves only pay off through register pressure, and a 4-register shader has none. Raymarcher- grade precision costs nothing.

3. **Dynamic branches are a real cost but a net win here**: early-out beats brute force 1.51x despite paying the divergence machinery up to 510 times per pixel. The manual's per-branch penalty is not a death sentence; it just shrinks early-out's margin (a mask-based SPE kernel gets far more from the same early-out).

Also worth recording: the GPU pipeline is *deterministic to ~1 ms per 120-frame run* - wall_ms repeated exactly across runs. RSX measurements need no scatter analysis.

### So why is RSX mandelbrot "slow as hell"?

Because the workload is huge, not because the RSX is misbehaving: 1080p x 255 iterations = 528M iterations/frame = ~20x a 60 fps budget at the measured ALU rate. The SPE version wins wall-clock 3.2x (24.4 vs 7.6 fps on the same flight) because its early-out is per-4-lane-mask rather than branch-granular and its cardioid pre-trap is free.

### Implication for the kleinian hybrid

The ALU is there, but the naive plan fails arithmetic: a fixed-step full-res RSX primary-march pass at quality (137 steps, ~27 mandel- iteration-equivalents per DE) costs ~320 ms of RSX time against a 288 ms total SPE frame - slower than not offloading, even fully pipelined. The credible hybrid is a **low-res conservative-distance prepass** (e.g. quarter-res cone march, ~40 ms RSX) that the SPE wavefront uses to fast-forward each ray past empty space; that and the FXAA DoF post-pass are the two RSX projects worth building.

### The hybrid, built (v2.5): what it took and what it bought

All three RSX assists shipped: FXAA post pass (XDR-texture sample -> scanout, NV3089 blit as fallback), DoF from an SPE-written primary-hit depth buffer with centre autofocus, and the 160x90 cone-march prepass, pipelined one frame ahead (drawn during render for the next autopilot camera, so the GPU overlaps the SPE march; manual flight skips it - a stale-camera map would overshoot). Hardware constraints that shaped the implementation:

1. **G70 float-RT colour writes silently produce zero** through the fragment path (F_X32 surface, `out float4` fp32 - doesn't matter). The map is byte-packed into an ARGB8 target instead: t = 10*(R*255+G)/65025, 16-bit fixed, quantization 1.5e-4.

2. **The ROP tile caches only flush to XDR on a surface switch** - a write-back label placed while the render target is still current fires with the data still in the ROPs. Switch the surface away, THEN write the label.

3. **A label queued behind `cellGcmSetWaitFlip` waits for vsync**: the serial in-tick prepass paid ~17 ms/frame (draw + flip alignment) and turned a real -12% SPE gain into a net loss until the pass was pipelined a frame ahead.

4. **The conservative margin must respect the scene's DE scale**: the flight keyframes hug the structure at DE ~1e-3 (host-verified), so a margin of 2x min_dist (1.6e-3) exceeded the camera DE and killed every march on its first step - an all-zero map that looked exactly like the float-RT bug. The margin only needs to beat the map quantization (3e-4).

Result on identical frame sets (kbench/kpre A/B): fast preset SPE march 111 -> 98 ms (-12%), net wall 1.056x with all display features; default recoups the FXAA cost; quality is bounce-dominated and unaffected. FXAA itself costs ~8 ms of display path (fragment pass + flip interaction vs the near-free blit) - the price of real AA, and the residual serialization (suspected dbgfont SYNC_ON waiting on our GPU passes) is a known open item. The honest headline: on a scene whose camera path hugs the geometry, a conservative prepass can only skip the open space that exists - a modest, real win at low bounce counts, nothing at high ones.

---

# Part 6: Limitations & known gaps

## 6.1 DECR thermal/fan readout blocked

`sys_game_get_temperature` (syscall 383) and `sys_sm_get_fan_policy` (syscall 409) are filtered by **per-process privilege** on the DECR LV2 kernel. Even when the SDK function call (PRX-imported via sysPrxForUser) is used instead of the raw syscall, the kernel returns ENOSYS (`0x80010003`) for npdrm-app processes.

webman/webMAN MOD's thermal/fan overlay works because it's injected into **vshmain** at runtime by Cobra/HEN's plugin loader. The webman PRX inherits vshmain's process auth (`0x10700005FF000001`, `vsh.self`), which clears the privilege check.

cellmark can't be elevated this way without changing its deployment model. The realistic fix is an LV1 hcall fallback (LV1 sits below LV2's process privilege table, same path used for nclk), but the exact LV1 thermal node paths or SM service hcalls aren't pinned down in the SDK docs.

For now: cellmark's `sysmon.c` gracefully omits the thermal/fan field on DECR. Run webman's overlay alongside cellmark for the live thermal data.

## 6.2 LV2 PPU thread affinity API doesn't exist

There's no Cell OS Lv-2 syscall to bind a PPU thread to TH0 vs TH1 on the PPE's SMT2. The scheduler decides; then observe whichever HW thread the kernel happens to land on. This is part of why the PPE PMU data is bimodal even with the same kernel run repeatedly.

A TH0+TH1 split profile that summed both threads was attempted; it didn't help because the DECR kernel evidently runs cellmark's PPE thread predominantly on TH0 (TH1 events were always zero). The bimodality is from LV2 preemption, not SMT scheduling.

See [§1.3](#13-smt-scaling-th0--th1) for what the SMT bench *can* show about TH0+TH1 dispatch, using lv2's natural scheduling onto both HW threads rather than affinity to expose the dispatch arbitration.

## 6.3 libperf is DECR-only, no retail fallback

`libperf` goes through lv1 hypercalls that retail lv2 refuses (`CELL_PERF_ERROR_LV1_NO_PRIVILEGE`). `libgcm_pm` (RSX PMU) and the SN Tuner sidechannel (`libprof_stub.a`) are similarly restricted to DECR.

This is documented in `Performance_Monitor-Overview_e.htm §2.1` and the DECR capability table: "Performance monitoring functions" is "Supported on DECR-1000/1000A and DECR-1400 development mode" only.

cellmark's PMU integration is therefore DECR-only by design. Retail builds get all the wall-clock-derived numbers but no PMU readouts.

## 6.4 Auth-id elevation isn't a viable path

The full PAID table makes it clear: every privileged auth-id is path-locked to `/dev_flash/...`. The kernel checks both auth-id and install path; an NPDRM SELF in `/dev_hdd0/game/.../EBOOT.BIN` can only legitimately use the npdrm-game auth-id. There's no "elevated DECR auth-id" to sign with that would escape the privilege filter, the alternative auth-ids would simply fail to load.

## 6.5 Raw-SPU unavailable due to 6-SPE constraint

`sys_raw_spu_create` could give direct MMIO access to an SPU (bypassing lv2 mailbox overhead, dropping PPE<->SPE round-trip from 11.6 μs to ~300–800 ns). The full bootstrap path was prototyped.

The blocker is that `sys_spu_initialize(MAX_SPES=6, 1)` requests 6 thread + 1 raw = 7 SPUs but PS3 only exposes 6. Reserving one for raw mode forces every 6-SPE thread group (compute, EIB pairs, DMA aggregate) to drop to 5 SPEs and re-measure. The trade-off wasn't worth disrupting the other benches.

The mailbox bare-metal floor is therefore documented as a *predicted bound* (§3.7); the measured 11.6 μs is the realistic cost any thread-mode PS3 program pays.

---

# Part 7: Future work

## Bandwidth side

- **Single-SPE saturation curve for XDR** - How many in-flight DMAs does a single SPE need to saturate XDR? Likely 4–8 deep given the latency.

## Compute side

- **PPE branch mispredict + sync fence cost** - currently uncovered; meaningful for understanding the PPE in-order pipeline penalties.

- **SPE inter-pipe stall map** - extend the DP FMA pipe-phase finding to cover all stall categories: load-use, channel-read, branch-redirect. The PMU events are there; a dedicated bench can isolate each.

## Workload pipeline (deferred from §5)

Additional real-workload benchmarks to extend the composite score's
coverage. Each is sized to ~200 ms / batch at stock 3.2 GHz so the
EMA rolls cleanly.

- **SGEMM** - canonical Cell demo workload. Dense SP matrix multiply with XDR streaming + double-buffered DMA pipeline. IBM published ~150 GFLOPS SP on full 8-SPU Cell BE; 6-SPU PS3 should land around 100–110 GFLOPS sustained when tuned. Hits SP-FMA + XDR + DMA overlap simultaneously. Reproducible against published Cell papers.

- **Mandelbrot deep zoom with RSX rendering** - real-time visual demo. Each SPE computes a screen tile, RSX rasterises and presents. Mandelbrot iteration uses DP at deep zoom (hits the SPU DP out-of-phase pipe stall from §2.1.2). First cellmark workload to actually use the RSX, this wires up libgcm draw calls, a colormap, and swapchain presentation. Score: pixels/sec at fixed zoom depth, or effective FPS for a fixed render path.

- **AES-128 bit-sliced** - pure crypto, 4 blocks per SPU per cycle via bit-slicing on the 4-wide vector lanes. Score: MB/sec encrypted. Real workload comparable to AES-NI on modern CPUs (none on PS3 of course). Tests bitops + LS sbox table lookups.

- **SHA-256** - bit shift / rotate / add heavy. 6-SPE parallel hashing of independent message streams. Score: MB/sec. Different ALU mix from AES (more ROL/ROR, more deps).

- **Prime sieve (segmented Eratosthenes)** - integer + memory bandwidth heavy. Each SPE sieves a segment of [N, N+block), composite results DMA'd out. Score: primes/sec.

- **Raytracer** - compute-heavy, scene data streamed from XDR. SPE does ray-triangle intersection on tiles of pixels. Score: rays/sec. Exercises DMA + SP FMA + branch-heavy code (visibility culling).

- **FFTC proper port** - port the CellBuzz/FFTC code faithfully to 6 SPUs. Needs sync-topology redesign since FFTC hardcodes 8 SPUs with log2(8)=3-stage radix-2 sync. Targets the paper's headline ~150 GFLOPS aggregate (scaled to ~110 for 6SPUs). Different parallelism model from §5.2 (one large FFT distributed), would complement the existing multi-FFT bench.

- **JPEG2000 / MPEG2 / zlib** - also in the CellBuzz reference suite. Useful for cross-validation against published Cell benchmark numbers from 2007.

- **Wavelet transform** - signal-processing primitive, similar structure to FFT but different memory access pattern. Useful for image-coding workloads.

## DECR-specific

- **LV1 thermal/fan path** - research the exact LV1 hcall + repository node paths (or SM service ID), wire as a DECR fallback when the lv2 syscalls ENOSYS. Lets cellmark show thermals on DECR without webman.

- **libgcm_pm RSX PMU** - wire an RSX-side bench page (vertex throughput, fragment fill, ROP rate, GDDR3/5 BW). Requires actually issuing GCM work from cellmark, so paired with adding a draw-call benchmark.

- **SN Tuner sidechannel** - `libprof_stub.a` lets Tuner.exe attach via DECI3 and drive the PMU remotely. Currently linked but unused; could expose cellmark's bench windows as bookmarks for deeper analysis.

## Scoring & workloads

- **Real workload kernels** - pi calculation (Bailey-Borwein-Plouffe or Chudnovsky on SPEs), prime sieve, AES/SHA on SPEs, FFT. Each exercises a different subset of the silicon and gives publishable application-level numbers anchored to the architectural findings here.

- **Cinebench-style aggregate score** - geometric mean across PPE compute, SPE compute, EIB fabric BW, fabric latency, memory BW. One number per console for cross-OC comparisons.

---

# References

- IBM **Cell Broadband Engine Programming Handbook v1.11** (May 2008) - EIB ring architecture (§1.7), SPU pipeline rules (§3), MFC commands (§7), DFMA latency tables (§3.2)
- IBM **Cell Broadband Engine Architecture v1.01** (Oct 2006) - PMU hardware spec, atomic cache (§8), MFC (§17)
- IBM **SPU ISA Reference Manual v1.2** (Jan 2007) - instruction latency tables, dual-issue rules
- Sony **Performance_Monitor-Overview_e.htm** (Cell SDK 3.0) - libperf semantics, 2-group simultaneous limit, NO_TRACE_MODE counter-only path
- Sony **libperf-Reference_e.htm** - full event list, signal group constants, `CellPerfCBEpmSetup` struct layout
- Sony **Reference_System_DECR1400-Setup_e.htm** §2 capability table - retail-vs-DECR PMU availability matrix
- **psdevwiki - Program Authority ID** - the PAID table confirming auth-id path-lock policy
- **psdevwiki - CELL_BE / Thermal** - thermal sensor architecture, syscon service IDs, syscall 383/409 documentation
- Kistler, Perrone, Petrini - **CELL MULTIPROCESSOR COMMUNICATION NETWORK:BUILT FOR SPEED** (IEEE Micro, 2006) - academic EIB performance reference
- Bader, Agarwal, Petrini, *et al.* - **FFTC: Fastest Fourier Transform for the IBM Cell Broadband Engine** (CellBuzz, 2007) - source for the SIMD butterfly inner-loop techniques used in §5.2. cellmark's FFT workload adopts FFTC's inner-loop SIMD pattern but uses a different parallelism model (6 SPUs x 4 lanes independent FFTs vs FFTC's single FFT distributed across 8 SPUs with hardcoded sync). Reference code lives under `docs/cell_code_examples/CellBuzz-main/fft/`.
- webMAN MOD source (`cpursx.h`, `fancontrol.h`) - reference implementation showing thermal/fan readout patterns from a vsh-injected context

*Investigation by sagemono, 2026. cellmark v2.0.0.*
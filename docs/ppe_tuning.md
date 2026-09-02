# PPE tuning on PS3: chasing 48% of peak across an SMT wall

This is the writeup of how the PPE benchmarks went from "the kernels are obviously broken" to "the kernels are fine. The platform documentation says you can't go faster from a userland thread, and the SDK explicitly nullifies the one workaround." The numbers moved meaningfully on three of five kernels and not at all on the fourth, and the fourth not moving is *the* finding.

If you only read one section, read [§4 what the disassembly told us](#4-what-the-disassembly-told-us).

---

## 1. The starting point

Test platform:

| | |
|---|---|
| Console     | PS3 (CECHA00, original 60 GB fat) |
| Firmware    | Evilnat 4.92 CFW |
| Compiler    | ppu-lv2-gcc 4.1.1 |
| Compiler flags  | `-W -Wall -O2 -g -m64 -maltivec` |

Initial cellmark PPE-page numbers:

```
VMX FMA      12.2 / 25.5 GFLOPS   (48% of theoretical peak)
L1 read BW   9.12 GB/s            (~30% of expected)
L2 read BW   2.75 GB/s            (~14% of expected)
L1 latency   3.9 ns / 12.5 cyc    (~3x over PPE-published 4-cyc hit)
L2 latency   16.1 ns / 51 cyc     (~40% over PPE-published 36-cyc hit)
```

Five out of five kernels under spec. The natural assumption, and the one initially made, was that the kernel code had bugs, the compiler was emitting garbage, or both. That hypothesis was partly right and partly very wrong.

---

## 2. The hypothesis space

Before instrumenting anything:

1. **SMT slot-splitting.** The PPE is 2-way SMT. If the second hardware thread is doing OS housekeeping during the timed window, it consumes ~50% of the dispatch slots. **A FMA result at exactly 48% of peak is the textbook signature of this.**
2. **Microcoded PowerPC ops in the inner loop.** Per IBM's "Maximizing the Power of the Cell BE" tip 6, anything `Rc=1` (record forms: `addic.`, `cmpwi.`, `subf.`), register-sourced shifts, load/store-multiple, or misaligned VMX loads stalls *both* SMT threads regardless of whether the second is idle. GCC commonly emits `addic.`/`cmpwi.` for loop counters.
3. **Compiler-emitted address arithmetic per load.** PPC64 with default `-m64` may generate per-load zero-extends or shifts when indexing through an array, bloating the inner.
4. **No prefetch.** The L2 buffer (400 KB) doesn't fit in L1 (32 KB). Every miss to L2 is ~36 cycles of unhidden latency. AltiVec `vec_dst` and friends, but tip 5 says those are no-ops on Cell.
5. **Bad latency loop construction.** The chase body might compile to more than the textbook `lwz; bdnz` if indices need scaling.
6. **VMX load-to-use latency mishandled.** Documented at 7 cycles on PPE; if the load-ahead pattern doesn't keep enough loads in flight, every dependent add stalls.

Half of these were correct. The most important one wasn't. The disassembler tells the difference.

---

## 3. Reading the binary

`ppu-lv2-objdump` on a stripped release `cellmark.elf`, with `--no-show-raw-insn`. Five symbols of interest: `run_vmx_fma`, `run_l1_bw`, `run_l2_bw`, `run_l1_lat`, `run_l2_lat`.

What the disassembler showed, kernel by kernel.

---

## 4. What the disassembly told us

### 4.1 FMA loop is clean

```
15470:  vmaddfp v0,v0,v8,v9
15474:  vmaddfp v1,v1,v8,v9
...     (48 vmaddfps total)
1552c:  vmaddfp v10,v10,v8,v9
15530:  bdnz+   15470
```

48 `vmaddfp` plus one `bdnz+` (decrement-and-branch with static "taken" hint) per inner. **No microcoded ops. No `Rc=1` forms. No spills. No address arithmetic.** The 6 chains x 8x unroll the source asked for, exactly as written. 49 instructions per inner, 384 FLOPs → 25.6 GFLOPS at 100% issue rate.

This gets 12.2. Half. **The kernel is operating as designed; the platform is the ceiling.** See §5.

> **v2.2 correction:** that conclusion was wrong, and this disassembly is why it
> was believable - the loop *is* clean, so the limit had to be elsewhere. What
> the disasm doesn't show is that 6 chains cannot cover `vmaddfp`'s 12-cycle
> latency. Clean code, wrong shape. See [§8](#8-the-lv2-smt-ceiling---retracted).

### 4.2 L1/L2 BW loop bleeds half its instructions to address arithmetic

```
152bc:  addi    r9,r6,16
152c0:  addi    r11,r6,32
152c4:  addi    r10,r6,48
152c8:  clrldi  r9,r9,32        # zero-extend address to 64-bit
152cc:  clrldi  r11,r11,32      # zero-extend address to 64-bit
152d0:  clrldi  r10,r10,32      # zero-extend address to 64-bit
152d4:  clrldi  r7,r6,32        # zero-extend address to 64-bit
...
152dc:  lvx     v10,r0,r9
152e4:  lvx     v9,r0,r11
...
```

Eight `lvx` need eight pairs of address computation: `addi` to compute the offset, then `clrldi` to zero-extend the result to a 64-bit address. **Half the instructions in the inner are doing this.** GCC defensively zero-extends because the source uses `l1_buf[i + N]` where `i` is a 32-bit signed `int` and the compiler can't prove the resulting address fits in 32 bits without further analysis.

Counting: ~32 instructions per 8 loads (128 B). At strict 1-issue: 32 cyc/128 B = 4 B/cyc = 12.8 GB/s. SMT-halved: 6.4 GB/s. This got 9, slightly above this, presumably because some `clrldi`s pair with adjacent ops. The L2 case is worse because every miss adds 36 cycles of platter the cycles can't hide.

### 4.3 Latency loop chase is 5 instructions per chase, not 1

Index-based Sattolo (`uint32_t lat_l1[N]; idx = lat_l1[idx];`) compiles to:

```
14f0c:  rlwinm  r9,r9,2,0,29    # idx * 4 (sizeof uint32_t)
14f10:  extsw   r9,r9            # sign-extend to 64-bit
14f14:  add     r9,r9,r0         # add base address
14f18:  lwz     r9,-20480(r9)    # the actual load
14f1c:  bdnz+   14f0c
```

Five instructions. The dependency chain `lwz → rlwinm → extsw → add → lwz` is 7 cycles minimum (4-cycle L1 hit + 3 cycles of address scaling). 7 cycles / 3.2 GHz = 2.19 ns. But this measured 3.9 ns, the published number was reading the *combined* latency of "load + address-formation chain," not the L1 hit itself.

### 4.4 The `__cctpl` bombshell

The 48% FMA result has a documented bare-metal fix on PPE. The PowerPC ISA defines priority hints `or 1,1,1` (low) / `or 2,2,2` (medium) / `or 3,3,3` (high), and the PPE manual (Table 6-1, p. 50) documents that a low-priority thread yields its dispatch slots to the other hardware thread. Spawn an idle thread that does `or 1,1,1` in a tight loop, LV2 schedules it onto the otherwise-busy second hardware context, the busy thread yields, and compute thread gets near-100% of peak.

The Cell SDK provides `__cctpl()` / `__cctpm()` / `__cctph()` GCC intrinsics for exactly this pattern. They are documented in `C_and_Cpp_Language_Extension-Specifications`, Tables 112–114.

The same SDK doc, in the same table, says this:

> **Note: This intrinsic has no effect on Cell OS Lv-2.**

LV2 does not enable `TSCR[UCP]` for problem-state code (the gate that allows user-mode threads to set hardware priority). The intrinsic compiles, the `or N,N,N` instruction assembles, the hardware sees it and silently drops it. The SDK ships these intrinsics specifically to inform you they don't work.

A `grep -r 'cctpl\|cctpm\|cctph\|or 1,1,1' samples/` across the entire SDK install returns zero matches. Sony shipped no example using them.

### 4.5 Enumerating the LV2 PPU-thread syscalls - does anything else help?

For completeness, the full PPU-thread syscall set in LV2 (syscalls 0x028–0x03A) was reviewed against `sys/ppu_thread.h` and the publicly documented LV2 syscall table:

| Syscall | API | What it controls |
|---|---|---|
| 0x02A | `sys_ppu_thread_get_id` | Read-only |
| 0x02B | `sys_ppu_thread_yield` | Yields *this* thread, wrong direction! |
| 0x02C | `sys_ppu_thread_join` | Wait for another thread |
| 0x02F | `sys_ppu_thread_set_priority` | Software ready-queue priority, range 0..3071 |
| 0x030 | `sys_ppu_thread_get_priority` | Read-only |
| 0x032 | `sys_ppu_thread_stop` | **`root`-flagged**; stops a software thread, LV2 just reschedules another onto the freed HW context |
| 0x033 | `sys_ppu_thread_restart` | **`root`-flagged**, not reachable from problem state |
| 0x034 | `sys_ppu_thread_create` | `prio` argument is the same software priority. Flags are only `JOINABLE` and `INTERRUPT` - **no hardware-thread affinity flag** |
| 0x036 / 0x037 | undocumented | **`root`-flagged**, kernel allocation information |
| 3071..3199 | privileged priority band | **`dbg`-flagged** (DECR/debug builds only) still software-side, not a hardware priority hint... |

None of these change PPE hardware dispatch arbitration. The privileged 3071..3199 priority band exists but is software-scheduler-only and gated behind the `dbg` flag. Even if reachable on CFW with kernel-syscall access, it just makes LV2's ready-queue pick this thread first, which is implicitly true anyway when no other normal-priority thread is runnable. The hardware-side arbiter on the PPE silicon decides slot allocation based on the TSRL[TP] register, which LV2 does not allow problem-state code to modify.

**The 48% PPE-VMX ceiling is the documented platform behaviour, not a bug.** No combination of public SDK can break it.

---

## 5. The fixes that mattered

### 5.1 Pointer-chase Sattolo

Source change: store `void *` next-pointers instead of `uint32_t` indices. Build the Sattolo cycle as a chain of pointers in-place. The chase becomes:

```c
register void *p = lat_l1_ptrs[0];
for (i = 0; i < CHASES; i++)
    p = *(void **)p;
```

Disassembled, with `-O3 -funroll-loops`, the inner is 8x unrolled:

```
20:  clrldi  r11,r9,32
24:  lwz     r10,0(r11)
28:  lwz     r9,0(r10)
2c:  lwz     r6,0(r9)
30:  lwz     r5,0(r6)
34:  lwz     r4,0(r5)
38:  lwz     r12,0(r4)
3c:  lwz     r11,0(r12)
40:  lwz     r9,0(r11)
44:  bdnz+   20
```

One `lwz` per chase, dependency-chained. The `clrldi` at line 0x20 only runs once per 8 chases (zero-extends the loop register). GCC chose `lwz` over `ld` because the BSS pointers fit in 32 bits. Same L1 latency, harmless on PS3.

### 5.2 Single moving pointer + `vec_ld(offset, base)` for BW

```c
const vector float *base = l1_buf;
for (i = 0; i < L1_BUF_VECS; i += 8) {
    t0 = vec_ld(0,   base);  t1 = vec_ld(16,  base);
    t2 = vec_ld(32,  base);  t3 = vec_ld(48,  base);
    t4 = vec_ld(64,  base);  t5 = vec_ld(80,  base);
    t6 = vec_ld(96,  base);  t7 = vec_ld(112, base);
    s0 = vec_add(s0, t0); /* ... */
    base += 8;
}
```

The literal offsets `16, 32, 48, ..., 112` get hoisted into registers once outside the loop (`li r5,16; li r7,32; ...`). The base pointer is zero-extended once per outer iteration. Per-load address arithmetic disappears.

### 5.3 `dcbt` prefetch for L2 only

```c
static inline void prefetch_l1l2(const void *p) {
    __asm__ __volatile__ ("dcbt 0,%0" : : "r"(p));
}
```

Issued 4 cache lines (512 B) ahead of the current load in the L2 BW kernel. PPE L2 hit is ~36 cycles; at 8 B/cycle issue, 4 lines covers ~64 cycles. Doesn't help L1 BW (already L1-resident).

Per IBM "Maximizing the Power of the Cell BE" tip 5: AltiVec `vec_dst()` / `dst` / `dstst` / `dststt` are explicit no-ops on Cell. `dcbt` (with `th=0` for L1+L2 fetch) is the only effective prefetch primitive on the PPE.

### 5.4 LV2 thread priority bump

In `ppe_run_batch`, the calling thread queries its current priority, sets it to 100 (well above the default 1000), runs the timed kernel, then restores. This is the *software* LV2 ready-queue priority, it doesn't change PPE hardware dispatch slot allocation, but it reduces how much normal-priority sysutil/callback work runs on either hardware context during the timed window.

This did not visibly move any number on its own, but it's defensible best practice and harmless.

### 5.5 Compiler flags

`-O2 -g` → `-O3 -g -mfused-madd -funroll-loops`. The `-funroll-loops` is responsible for the 8x unroll on the chase loop (the source has no manual unroll). `-mfused-madd` is a no-op for code already using `vec_madd`, kept for safety.

---

## 6. Headline numbers

All v2.2 figures below are from one uncontaminated run (wave-8), after the
SMT-worker fix in §8.3 - earlier runs mixed clean and contaminated numbers.

| Metric        | v2.0 start    | v2.1         | v2.2 (measured DECR) | Verdict |
|---------------|---------------|--------------|----------------------|---------|
| VMX FMA       | 12.2 GFLOPS   | 12.2         | **23.5** (92% of peak) | 6 -> 20 chains; §8 ceiling retracted |
| FP scalar FMA | 4.69          | 4.94         | **5.40** (84%)       | 8 -> 12 chains (`fmadd` = 10 cyc) |
| FXU add       | 3.00          | 3.00         | 3.03 (95%)           | Already saturated at 2-cyc latency |
| L1 read BW    | 9.12 GB/s     | 11.8         | **18.01**            | Hand-paired asm + 16 accumulators (was 4) |
| L2 read BW    | 2.75 GB/s     | 10.1         | **14.06**            | Same, plus `dcbt` 1.5 KB ahead |
| L1 latency    | 3.9 ns / 12.5 cyc | 1.77 ns   | **1.75 ns / 5.6 cyc** | At the 5-cyc dependent-load floor |
| L2 latency    | 16.1 ns / 51 cyc | 11.0 ns    | **10.96 ns / 35 cyc** | At the published L2 hit latency |
| SMT scaling   | 1.30x (claimed) | 1.30x      | **1.18x**            | Prior figure inflated by under-chaining |

 Every kernel is now within 6–23% of its documented issue-rate ceiling, and the two that were previously declared "at the platform limit" moved once the limit was modelled from the manual's real latencies instead of assumed ones.

### The prefetch-distance trap

The first cut of the hand-written L2 loop *regressed* bandwidth to 8.18 GB/s - worse than the C version it replaced. The asm consumes 512 B per iteration across four bases, and its `dcbt`s fired at the bases *after* they had already stepped, giving barely one iteration (~72 cycles) of lead against a ~36-cycle L2 hit plus queueing. Moving the prefetch to +1024 B (three iterations out) took it to 12.11. Faster loops need proportionally *longer* prefetch distance - speeding up the consumer shortens the time the prefetch has to land.

---

## 7. What was considered and didn't ship

- **Software-pipelined L1 BW loop.** Each `vaddfp` consumes a load issued a full group earlier, so the loop body carries no load-to-use stall. Measured L1 10.3 -> **13.5 GB/s** (+14%) and, with the prefetch distance widened to 8 lines for the faster loop, L2 8.4 -> **11.9 GB/s** (+18%). gcc's schedule still bursts loads and adds rather than alternating 1:1 and re-forms addresses once per group, so the hand-asm perfect alternation (SMT-halved ceiling ~25 GB/s) remains the last unclaimed step.
- **Allocating buffers from the 1 MB-page pool.** Done for the disk benchmark; not done here. The PPE benchmark buffers all fit in cache (28 KB / 400 KB / 28 KB / 256 KB) so TLB pressure isn't the bottleneck.
- **Disabling `cellSysutilCheckCallback` during timed windows.** Considered but the callback is necessary for the exit handler to fire. The kernel only runs for ~100ms anyway.

---

## 8. The "LV2 SMT ceiling" - RETRACTED

The headline finding of this document was wrong. It read:

> ~~**A single problem-state PPU thread cannot exceed roughly 50% of the documented PPE VMX FMA peak on GameOS / LV2.**~~

The 12.2 GFLOPS wall was **latency starvation in our own kernel**, not hypervisor
arbitration. Two facts, both from the PPE User's Manual:

1. **`vmaddfp` has 12-cycle latency at 1/cycle throughput** (Table 10-2). The kernel ran **6 independent chains**. Six dependent-chain slots against a 12-cycle pipe fills exactly half the issue opportunities - a hard 50% cap that has nothing to do with the other thread. The 7-cycle VMX latency this document assumed appears nowhere in the manual.
2. **A thread with nothing to dispatch yields its slot** (§6.6.3.2). Dispatch alternates *by default*, but "the thread that is chosen to dispatch is not gated by dispatch being stalled" - a busy thread beside an idle one gets substantially more than half the slots.

Raising the kernel to **12 chains** (one per cycle of latency), changing nothing else, measured on the DECR-1000A at stock 3.2 GHz:

| | 6 chains | 12 chains |
|---|---|---|
| VMX FMA | 12.34 GFLOPS (48%) | **19.66 GFLOPS (77%)** |

+59%, straight through a ceiling this document called impossible. The same correction applied to scalar FP (`fmadd` is 10-cycle, kernel had 8 chains -> 12) moved 4.94 -> **5.38 GFLOPS** (77% -> 84% of peak).

What survives from the original §4.4 investigation: the `__cctpl`/`__cctpm`/ `__cctph` intrinsics genuinely are no-ops on LV2, and there genuinely is no syscall to pin a thread to a hardware context. Those facts are still true. The error was concluding *from a number we had mis-modelled* that they were the binding constraint. **The measurement matched the wrong theory closely enough (48% vs "50% SMT split") that it looked like confirmation** - the textbook shape of a coincidence mistaken for a mechanism.

### 8.1 The chain sweep, and where the knee actually is

Rather than argue about the remaining gap, the kernel now compiles four chain depths and times them through one harness. Measured together in a single run:

| Chains | GFLOPS | % of 25.6 peak |
|--------|--------|----------------|
| 12 | 20.67 / 20.92 | 81% |
| 16 | 20.83 / 20.90 | 81% |
| **20** | **24.07 / 23.24** | **91–94%** |
| 24 | 24.31 | 95% |

(multiple independent runs where both were measured)

**The knee is between 16 and 20, not at 12.** If the table's 12-cycle latency were the whole story, 12 chains would already saturate and 16 would be pure insurance. Instead 12 and 16 are indistinguishable - to three digits - and 20 jumps ~13%. Past 20 the curve flattens: 24 chains is within run-to-run spread of 20, so the plateau starts around 20. The effective reuse distance the VSU wants is longer than the nominal latency - plausibly issue-queue depth or write-port scheduling that Table 10-2 doesn't model.

20 chains is the shipped kernel (24 buys nothing reliable and costs four more vector registers). All four depths stay compiled in and are reported every run, so the choice is re-checkable on any console rather than a claim to trust.

### 8.2 What the PMU says (DECR, libperf)

The counters settle the mechanism instead of inferring it. VMX FMA, ~13 ms window (≈41.6M cycles), max-of-32 samples:

| Event | Count | % of cycles | Reading |
|---|---|---|---|
| `DISPATCH_BLOCKED` | 199K | **0.5%** | SMT dispatch contention is *not* the limiter |
| `INSTRUCTION_BUFFER_EMPTY` | 287K | 0.7% | not fetch-starved |
| `ISSUE_STALL_DUE_TO_REG_DEPENDENCY` | 8.1M | **~19%** | latency starvation, at IS2 |
| `VIQ_STALL_DUE_TO_REG_DEPENDENCY` | ≤2.1M | ≤5% | the VSU queue is not where it binds |

`DISPATCH_BLOCKED` at half a percent is the direct measurement that kills the SMT-ceiling theory: if the hypervisor's thread arbitration were costing us half the machine, that counter would dominate. It doesn't. The stall is register dependency at the issue stage, exactly what more chains fixes - and the sweep above confirms it behaviourally.

### 8.3 A measurement that depended on what you looked at first

Adding the SMT bench to the automated sequence dropped L1 read bandwidth from 13.57 to 11.78 GB/s and L2 from 12.11 to 10.98 - every bench *after* SMT in the run order, and none before it. The cause is not the PMU (the first suspect, and wrong): `run_smt_scaling` spawns a helper PPU thread that is never joined, and its idle loop polls `sys_timer_usleep(50)` forever. At 50 us it keeps taking sibling-thread dispatch slots, costing ~14% on load-bound kernels.

Two things worth keeping from this:

- **The bench suite had an order dependency nobody would have noticed** from a single number. It only surfaced because the same kernels were measured across several runs with different step orders and the deltas didn't reconcile.

- It is a live demonstration of the very effect §8 wrongly blamed for the VMX ceiling. Sibling-thread activity *does* cost real throughput here - roughly 14% from a thread that is doing nothing but sleeping. What it never did was cost 50%.

Fixed by parking the worker (20 ms poll) whenever a non-SMT bench runs.

### 8.4 The L1 bandwidth answer: the same bug, one level down

The load loop was doing 0.287 VMX loads/cycle against a 1/cycle LSU, and §8.4 previously filed that as unexplained. It wasn't a mystery - it was the identical defect this whole writeup is about, hiding in the *other* half of the pair.

`vaddfp` is 12-cycle latency, exactly like `vmaddfp` (Table 10-2). The loop used **four** accumulators, so each one was reused every 4 cycles against a 12-cycle result. That caps issue at 4/12 = 0.333 - and the paired loads can only issue when their partner add does. The measured 0.287 loads/cycle *is* that cap, minus loop overhead.

| Accumulators | L1 read BW | L2 read BW |
|---|---|---|
| 4 (original) | 13.58 GB/s | 11.85 GB/s |
| **16** | **18.01-18.58** | **14.06-14.12** |
| 20 (data regs cut to 12) | 17.97 | 13.70 |

**16 is the measured optimum, and 20 is worse** - the opposite of the VMX FMA kernel, where 20 beat 16. The difference is that the register file is finite: past 16 accumulators the only way to buy more is to starve the load registers, and that costs more than the extra spacing gains. The rule is not "more chains always win", it is "cover the latency, then stop paying for it somewhere else". Only measurement separates those, which is why both sweeps stay compiled in.

The lesson generalises past this kernel: **a dependency chain in the consumer throttles the producer.** The loads were never the problem; they were waiting for somewhere to land.

### 8.5 Versus Sony's own reference measurements

`CBE-Overview_e.pdf` publishes SCEI's Reference Tool numbers at 3.2 GHz. Reference Tool being the same development kit cellmark is measured on - so this is a direct check against the vendor's own instrument on the same silicon, not against theory:

| Measurement | SCEI Reference Tool | cellmark v2.2 | |
|---|---|---|---|
| L1 hit read BW, VMX load (16 B) | 10.1 GB/s | **18.01 GB/s** | **1.78x** |
| L2 hit read BW, VMX load (16 B) | 5.3 GB/s | **14.0 GB/s** | **2.65x** |
| L2 hit read latency | 12.6 ns | **10.96 ns** | 13% better |
| L1 hit read latency | 1.6 ns | 1.79 ns | 12% behind* |
| Inter-LS DMA get bandwidth | 23.6 GB/s | 23.75 GB/s (hotspot) | matches |
| DMA put to memory | 22.8 GB/s | 22.08 GB/s (6-SPE aggregate) | matches |

\* Sony's 1.6 ns is 5.1 cycles - the bare dependent-load latency. Ours includes the chase loop's own branch, so the gap is the harness, not the cache.

Two things worth noting. The DMA and inter-LS figures **agree closely**, which is the control that says both instruments measure the same machine. Against that backdrop the cache-bandwidth gaps are real: the difference is chain depth in the measuring kernel, and it is the single largest error multiplier found anywhere in this project.

**How comparable is this, honestly?** Two caveats, one of which cuts in our favour and one against:

- *In favour of the comparison:* "Reference Tool" is SCEI's name for the **DECR-1000A development kit** - the exact machine these cellmark numbers were measured on. Same 6-SPE part, same 3.2 GHz, same XDR. This is not a Cell blade with 8 SPEs, so none of the usual "IBM measured a different chip" caveats apply. Table 1 is also PPU-initiated, and PPE L1/L2 bandwidth and latency do not depend on SPE count at all.

- *Against:* we do not know Sony's **software** environment. If their Reference Tool measurements were taken bare-metal or under a minimal harness rather than under GameOS with LV2, sysutil callbacks and a hypervisor between them and the silicon, then we are beating them while carrying a handicap they did not have - which would make the gap more impressive but also means it is not a controlled comparison. Treat these ratios as "cellmark vs the published vendor figure", not as a clean like-for-like benchmark duel.

Sony's table also contains a genuine surprise: **FXU 8 B loads sustain 23.3 GB/s while VMX 16 B loads reach only 10.1** - scalar loads beat vector loads for L1 streaming on this core, despite moving half the data per instruction. Now tested - see §8.7: confirmed, and it holds at L2 too.

One note on why this comparison is legitimate at all (a fair objection: "you don't know their measuring kernel, maybe it's a compiler difference"): PPE L1/L2 are hardware-managed - nothing about cache use is compiler-assigned - and both cellmark bandwidth kernels are hand-written assembly, so codegen is not a variable on our side. The decisive evidence is *internal to Sony's own table*: their FXU row proves the LSU sustains 0.91 loads/cycle, while their VMX row shows the same port at 0.20 - a 4.5x issue-rate gap between two load flavours through one LSU has no hardware explanation. Their VMX kernel was software-limited, almost certainly by consumer chain depth (our own 4-accumulator loop measured the same signature). The rows where hardware genuinely is the limit (DMA, inter-LS) agree between both instruments to within 1%, which is the control.

### 8.7 The FXU-vs-VMX scalar-load experiment (v2.3)

The bench now runs a scalar twin of the vector read loop in the same batch: identical shape, (`add` slot 0, `ld` slot 1) pairs, 8 accumulators on the 2-cycle FXU add, 8 data registers reused every 8 pairs, 64 x 8 B = 512 B per iteration. Both loops in one batch means whatever perturbs one perturbs both - the comparison is internally controlled even where absolute numbers scatter.

| L1 streaming read | Sony table | cellmark v2.3 |
|---|---|---|
| VMX 16 B loads | 10.1 GB/s | 16.0-16.5 |
| FXU 8 B loads | 23.3 GB/s | **17.3** |
| L2, VMX | 5.3 | 15.0-15.7 |
| L2, FXU | (not published) | **16.0-16.3** |

Findings:

- **Sony was right: scalar beats vector**, at L1 and (unpublished by them) at L2 as well. 0.68 loads/cycle scalar vs 0.32 vector - the 8 B instruction moves half the data but issues at over twice the rate, netting more bandwidth.

- **The scalar loop is latency-immune**: 17.3 at L1 vs 16.0-16.3 at L2, a 6% drop, against the vector loop's historical 24% drop. An issue-bound consumer with dcbt cover simply does not see the L2.

- **We do not reach Sony's 0.91 loads/cycle** (they: 23.3, we: 17.3). Their kernel likely streams pure loads with no consumer at all; ours pays for the add pairing. The gap is a harness difference, not silicon.

**A 32% loop-alignment landmine, found by accident.** Adding `.balign 16` before the loop label - following the manual's §6.3.6 advice to put branch targets at the start of a fetch group - dropped the L1 vector loop from ~16 to 12.6 GB/s, reproducibly, at stock and deep PMU rotation alike. Every historically fast build turns out to have had its loop entry at quadword+4 (verified in archived disassembly). The same alignment *helps* the L2 variant (+0.9 GB/s) and is kept there and in the scalar loops. For dual-issue-saturated loops on this core, branch-target alignment is a parameter to sweep, not a rule to follow.

**What clips L2 read BW** (l2rc PMU profile, all signals from L2 group A - see cell_tuning on the one-L2-group libperf rule): during L2 streaming, all-6-RC-machines-busy is 12-19% of cycles, versus ~0% during L1 streaming and ~0.3% under VMX FMA. The RC machines are heavily loaded but not pinned; combined with the LMQ's 8 entries and the CIU's 4 demand-load credits (PPE-UM ch 7), the L2 ceiling looks like a miss-pipeline credit limit rather than RC starvation.

### 8.8 The store path (v2.3)

The suite measured only reads until now. `ppe.store` streams `stvx` (16 B), `std` (8 B) and `dcbz` (128 B line-fill) into the same buffers the read benches use. Stores have no destination register, so there is no chain-depth question - the limits are the LSU's 1 store/cycle and the CIU's 8-entry gathering store queue draining to L2.

| kernel | cellmark | Sony Table 1 |
|---|---|---|
| `stvx` -> 28 KB, L1-resident | **10.8-11.0 GB/s** | - |
| `stvx` -> 400 KB, L2 | 11.4-14.4 (boot scatter) | 18.6 |
| `stvx` -> dcbf-evicted (L2 miss, RWITM) | **5.0-5.2** | ~5.5 |
| `std` -> 400 KB | 9.6 | 11.1 |
| `dcbz` -> 400 KB | 16.1-16.3 | 17.6 |

The full store hierarchy: **miss-everything 5.0 < L1-hit 10.9 < L2-hit-L1-miss 11.4-14.4 < dcbz 16.3**. The dcbf-evicted row measures the L2-*miss* store path - every 16 B store forces a 128 B RWITM read from XDR first - and matches Sony's L2-miss write row, another both-instruments-agree control. (It was designed as the L1-hit-penalty causal test; `dcbf` evicts L2 too, so causality for the L1-hit penalty still rests on the 10.9-vs-13+ correlation. A set-aliasing L1-only eviction would close it.)

Two findings:

- **L1-resident stores are ~25% slower than L1-missing ones** (10.9 vs 14.4). The L1D is write-through: a store that *hits* L1 must update both caches; a store that misses (no write-allocate) skips L1 entirely. Counter-intuitive consequence: **keeping an output buffer cache-warm hurts - stream stores to cold buffers.** This inverts the usual intuition and the read-side behaviour.

- **Sony's store numbers beat ours by 15-20%** - the only rows of their table where they lead, and exactly the rows where their measuring kernel had no chain-depth handicap to carry (stores have no chains). This is strong corroborating evidence that chain starvation was the *entire* story of the read-side gap. Closing our store shortfall (their gathering pacing? flushed-L1 methodology?) is open.

Their table also shows `dcbt`-driven L2->L1 streaming at **69.7 GB/s** - 4x any load loop - confirming the read loops were never bus-limited, only issue-limited.

### 8.9 Remaining open questions

The vector-load issue gap is *narrowed but not closed*: the scalar twin proves the LSU port sustains at least 0.82 loads/cycle (21.0 GB/s measured on a good boot), so the VMX path's ~0.36 is specific to vector loads, not the port. Candidates remain L1 bank/sector behaviour on 16 B accesses and a VMX-load issue restriction not captured in §10.5.1. The 32% alignment sensitivity (§8.7) shows issue slotting is fragile enough that a mundane explanation may yet fall out.

Second item, resolved in part: the suspected co-residence contamination was actually **boot-to-boot scatter**. With byte-identical read kernels, consecutive boots measured L1 vmx 15.97 / 16.48 / 18.55 / 16.57 / 16.01 and L1 fxu 17.35 / 17.34 / 21.0 / 17.13 / 17.20; the store bench's `vmx400k` scatters 11.4-14.4 the same way while its fxu/dcbz/cold rows never move. The pre-v2.3 18.0-18.6 figures were the top of the same distribution, not a different regime. Scalar-beats-vector holds within every boot; cross-boot comparisons of absolute BW need a scatter disclaimer.

The page-size experiment (§8.10) then **eliminated the leading suspect**: `.bss` sits on 64 K pages, and with 64 K pages both the L2 set index (bits 15:7) and the XDR bank select are entirely page-offset-determined - boot-invariant by construction. Physical page placement *cannot* alias L2 sets or DRAM banks differently between boots. What remains: LV2/interrupt background timing beating against the sub-ms measurement windows, or something thermal. Genuinely open.

### 8.10 Page size does not matter (v2.3)

8 MB regions allocated on 64 K and 1 M pages (`sys_memory_allocate`),
identical Sattolo chase and dcbt-stream on each:

| | 64 K pages | 1 M pages |
|---|---|---|
| 8 MB pointer chase | 125.0 ns/hop | 125.1 |
| 8 MB dcbt stream | 5.42 GB/s | 5.39 |

A clean null: PPE translation cost is invisible under the XDR miss latency at any footprint that fits the TLB (the hardware reload from the hashed page table is fast and fully overlapped). Do not spend effort on large pages for PPE-side data on this platform. Two facts worth keeping anyway: **LV2 gives .bss/static data 64 K pages** (DECR user memory: 407 MB), and the stream row is the first measured **PPU-from-XDR streaming read: ~5.4 GB/s** with dcbt (Sony's DCBT XDR->L1 row: 5.8) - about a quarter of what a single SPE's MFC pulls from the same DRAM, which is the whole Cell thesis in one comparison.

Cellmark's six-SPU SP FMA result lands at ~134 GFLOPS combined, which is more than 12x the PPE-VMX practical ceiling and within 90% of theoretical SPU peak. The chip [WORKS](https://www.youtube.com/watch?v=nVqcxarP9J4), you just have to use it the way the STI folks designed it to be used.

---

## 9. The unknown

- **Whether the PPE handbook's `or 31,31,31` (16-cycle dispatch block) escapes the LV2 gate.** The PPE manual notes this is a different mechanism from the priority hints, it forces a deterministic dispatch stall for 16 cycles regardless of priority. This wasn't attempted, but it could be useful for forcing a window where the active thread runs alone, but the SDK doesn't document it as supported either.

- **Whether running two PPU threads, both doing the FMA workload, would beat the 19.6 GFLOPS a single correctly-chained thread now gets.** The SMT bench (§1.3 of cell_tuning) measured 1.30x aggregate for same-unit pairing *when both kernels were under-chained*; that experiment is worth redoing at 12 chains, since the dispatch-sharing story may look different when one thread can already saturate the unit.

- ~~**Why L1 latency lands at 6.4 cycles instead of the 4-cycle published L1 hit.**~~ Answered by the PPE Users Manual instruction table (10-1): a load feeding a *dependent load* has **5-cycle latency** - the 2-cycle figure only applies to non-load consumers. A pointer chase is by definition the dependent-load case, so its documented floor is 5.0 cycles (1.56 ns at 3.2 GHz); cellmark measures 5.6 (1.76 ns), the remainder being loop and SMT background noise. The "4-cycle L1 hit" was never the right reference for a chase.

---

## 10. Sources

- PPE-Users_Manual_e.pdf - Table 6-1 (p. 50) for SMT priority slot-yielding behaviour, Table 11-1 (p. 110) for the `or 1/2/3` priority encodings, p. 135 for the TSRL/TSCR registers.
- Lv2-Users_Manual_e.pdf - p. 19 for the LV2 fixed-priority scheduler description.
- Lv2_System_Call_and_Library-Reference_e.pdf - `sys_ppu_thread_set_priority` reference (range 0..3071, 0 = highest); explicitly does not affect hardware-side priority.
- [psdevwiki](https://www.psdevwiki.com/ps3/LV2_Functions_and_Syscalls#sys_ppu_thread_Syscalls) - full LV2 syscall table including the privilege flags (`dbg`, `root`) and the 3071..3199 privileged priority band. Used in §4.5 to rule out every PPU-thread syscall as a route to influence hardware dispatch.
- `ppu_thread.h` - public SDK header showing the priority range cap at 3071 (line 89) and the absence of any hardware-affinity flag in `sys_ppu_thread_create`'s flags argument (lines 91–99: only `JOINABLE` and `INTERRUPT`).
- C_and_Cpp_Language_Extension-Specifications_e.htm - Tables 112–114, the `__cctpl`/`__cctpm`/`__cctph` intrinsics with the load-bearing "*has no effect on Cell OS Lv-2*" note.
- [Maximizing the power of the Cell Broadband Engine: 25 tips to optimal application performance](https://arcb.csc.ncsu.edu/~mueller/cluster/ps3/25tips.pdf) - Tip 3 (SP vs DP, and PPE/SPE data-type differences), Tip 5 (`vec_dst` is a no-op, use `dcbt`), Tip 6 (microcoded ops stall both SMT threads), Tip 21 (`__builtin_expect`). Note that Tip 3's FMA latency figures are SPU numbers, not PPE VMX - see [literature.md §10.1](literature.md#101-ppe_tuningmd-10---the-tip-3-citation-is-wrong).

---

*Investigation by sagemono, 2026. cellmark v2.0.0.*
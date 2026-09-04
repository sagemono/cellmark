# Cell BE literature review

Notes from a full read of the 47 papers in `docs/cell_performance_misc/`, mined specifically for numbers cellmark can compare against, techniques it can adopt, and claims that contradict its own measurements.

Most of these papers were collected and credited in the README but never read. The FFT was the one case where methodology had actually been applied (`CellBuzz/FFTC-inspired`). This document is the result of going through the rest.

**Contents**

1. [How to read a number from these papers](#1-how-to-read-a-number-from-these-papers)
2. [Paper provenance table](#2-paper-provenance-table)
3. [Scoreboard: cellmark's contested findings vs the literature](#3-scoreboard-cellmarks-contested-findings-vs-the-literature)
4. [Reference constants](#4-reference-constants)
5. [PS3-native reference measurements](#5-ps3-native-reference-measurements)
6. [Interconnect and DMA mechanism](#6-interconnect-and-dma-mechanism)
7. [SPU micro-architecture and scheduling](#7-spu-micro-architecture-and-scheduling)
8. [The 25 tips, enumerated](#8-the-25-tips-enumerated)
9. [Per-paper notes](#9-per-paper-notes)
10. [Caveats on secondary sources](#10-caveats-on-secondary-sources)
11. [Experiments the literature supports](#11-experiments-the-literature-supports)
12. [Sources](#12-sources)

---

## 1. How to read a number from these papers

Three questions decide whether a published Cell number means anything for cellmark.

**Which chip?** The original Cell/B.E. has an issue-blocking double-precision unit: one cycle to issue, six cycles of stall, one vector every seven cycles. The **PowerXCell 8i** has a fully pipelined DP unit and is roughly **7x faster per SPE in DP** (12.8 GFLOPS vs 1.825 at 3.2 GHz). Any DP figure from a QS22 blade is not comparable to a PS3. Kistler's 170.7 GFLOPS Linpack and cellmark's 10.06 GFLOPS DP FMA are not in the same universe and must never be quoted side by side.

**How many SPEs, and on how many chips?** Numbers labelled "16 SPE" are two chips with two memory controllers over a NUMA link. "8 SPE" is one blade chip. cellmark has six. Scaling by 6/8 is only valid for compute-bound kernels; for anything bandwidth-bound the answer is usually that SPEs 4-6 contribute nothing at all (see [§3](#3-scoreboard-cellmarks-contested-findings-vs-the-literature)).

**Silicon, simulator, or model?** Several of the most-cited papers have no hardware in them at all. Ainsworth & Pinkston is analytical cycle-counting. Saidi is the IBM full-system simulator with DDR2 modelled instead of XDR. Williams et al. is an analytic model plus Mambo, and invents a hypothetical `Cell+` that never shipped.

**The one caveat that turns out to be narrower than expected.** Costigan & Schwabe ran identical LS-resident SPU integer code on a PS3 and on QS21/QS22 blades and got **697040 / 697080 / 697080 cycles** - identical to within 40 cycles in 697,000 (0.006%). For LS-resident, DMA-free SPU code, PS3 and blade are the same machine. "Blade numbers don't transfer" is a **memory / EIB / hypervisor** caveat, not an SPU-core caveat. Blade-measured *cycle counts* for LS-resident kernels are usable; any PS3-vs-blade delta on such a kernel is the harness, not the silicon.

---

## 2. Paper provenance table

Papers with no reusable hardware content are omitted.

| File | Real identity | Hardware |
|---|---|---|
| `A4MMC-keller.pdf` | Keller & Varbanescu, *Performance Impact of Task Mapping on the Cell BE*, A4MMC 2010 | **PS3, 6 SPEs** + QS22 |
| `2009-016.pdf` | Costigan & Schwabe, *Fast elliptic-curve cryptography on the Cell BE*, AFRICACRYPT 2009 | **PS3 @ 3192 MHz** + QS21 + QS22 |
| `Extended Characterization of DMA Transfers...` | Khunjush & Dimopoulos, IEEE 2008 | **PS3, 3.2 GHz** |
| `Vectorized Data Processing on the Cell BE.pdf` | Héman, Nes, Zukowski, Boncz, DaMoN 2007 | **PS3, 6 SPEs** |
| `POWER EFFICIENCY AND SCALING...` | Johnson, MSc thesis, Penn State, May 2009 | **PS3, 6 SPEs** |
| `apspcell_ieice.pdf` | Matsumoto & Sedukhin, IEICE E92-D(6) 2009 | **PS3, 6 SPEs, gcc 4.1.1** |
| `1-s2.0-S0898122109002442-main.pdf` | Stürmer et al., *LBM on the Cell BE*, Comp. Math. Appl. 58 (2009) | **PS3** + QS20 |
| `samos11.pdf` | Alvanos et al., *Task-based Parallel H.264*, SAMOS XI 2011 | **PS3, 6 SPEs** |
| `icpp10.pdf` | Papagiannis & Nikolopoulos, *Rearchitecting MapReduce*, ICPP 2010 | **PS3, 6 SPEs** |
| `High Performance MPEG-2 Software Decoder...` | Bader & Patel, IPDPS 2008 | **PS3, 6 SPEs** + QS20 |
| `FULLTEXT01.pdf` | Lundberg, MSc thesis, Uppsala IT 09 029, 2009 | **PS3, 6 SPEs** |
| `2010McIlroyPhD.pdf` | McIlroy, PhD, Glasgow 2010 (Hera-JVM) | **PS3, 6 SPEs** |
| `Pinkston CENG-2006-15.pdf` | Ainsworth & Pinkston, *Characterizing the EIB*, USC CENG-2006-15 | **Analytical only** |
| `CELL MULTIPROCESSOR COMMUNICATION...` | Kistler, Perrone, Petrini, *IEEE Micro* 26(3) 2006 | IBM lab board, 8 SPEs |
| `Maximizing the power... 25 tips` | Brokenshire, IBM developerWorks, Jun 2006 | First-gen Cell |
| `Using_advanced_compiler_technology...` | Eichenberger et al., *IBM Systems Journal* 45(1) 2006 | First-gen Cell, XL/TPO |
| `Implementation of the Mixed-Precision HPL...` | Kurzak & Dongarra, LAWN 177, 2006 | 2.4 GHz blade, **original Cell** |
| `...Kistler - Programming the Linpack Benchmark...` | Kistler et al., *Sci. Prog.* 17 (2009) 43-57 | **QS22 PowerXCell 8i** |
| `...Lubeck - Implementation and Performance Modeling...` | Lubeck et al., *Sci. Prog.* 17 (2009) 199-208 | Original Cell + one PowerXCell point |
| `...Vishwas - Parallel Matrix Factorization...` | Vishwas, Gadia, Chaudhuri, *Sci. Prog.* 17 (2009) 3-29 | QS20, **16 SPEs / 2 chips** |
| `Parallelizing_SHA-256_SHA-1_and_MD5_and_AES...` | Dinolt et al., NPS-CS-10-011, 2010 | QS22 blade, per-SPU numbers |
| `FFTC Fastest Fourier Transform...` | Bader & Agarwal, HiPC 2007 | 8-SPE blade |
| `Computing discrete transforms...` | Bader, Agarwal, Kang, *Parallel Computing* 35 (2009) | QS20, up to 16 SPEs |
| `Performance Analysis of Cell BE for High Memory BW...` | Jiménez-González, Martorell, Ramírez, IEEE 2007 | **2.1 GHz** dual-chip blade |
| `2086696.2086716.pdf` / `dma1.pdf` | Saidi et al., ACM TACO/TECS 2011-2012 | **Simulator only** (DDR2, not XDR) |
| `978-3-642-15672-4_7.pdf` | Mao & Shen, *LU Decomposition on Cell BE*, NPC 2010 | **Simulator only** |
| `PPOPP07.pdf` | Blagojevic et al., *Dynamic Multigrain Parallelization*, PPoPP'07 | Blade, 2 chips, 8 SPEs/chip |
| `RAxML-Cell...` | Blagojevic et al., IPDPS 2007 | Blade, 8 SPEs |
| `preliminary-analysis-...-limitations-...` | Isaza et al., SAMOS VIII 2008 | Blade, **gcc 4.1.1** |
| `1542275.1542285.pdf` | Chellappa, Franchetti, Püschel, ICS'09 (Spiral) | QS20, 8 SPEs |
| `1463768.1463771.pdf` | Ahmed, Ammar, Rajasekaran, *SPENK*, IFMT'08 | QS20, 8 SPEs |
| `High performance combinatorial algorithm design...` | Bader et al., *Parallel Computing* 33 (2007) | QS20, single chip |
| `The potential of the cell processor...` | Williams et al., LBNL, CF'06 | **Analytic model + Mambo** |
| `Evaluation_of_Parallel.pdf` | Chi, Juurlink, Meenderinck, ICS'10 | BSC blade, **16 SPEs** |
| `Optimizing JPEG2000...` | Kang & Bader, ICPP 2008 | QS20, 16 SPEs / 2 chips |
| `Linux on Cell BE status update.pdf` | Bergmann, Linux Symposium 2007 | Linux/spufs (not GameOS) |
| `The Cell BE: Exploiting Multiple Levels...` | Gschwind, IBM RC24128, Oct 2006 | Architecture essay, no measurements |
| `Programming the IBM Cell BE: a general...` | Hauser & Gollnick, EOARD FA8655-07-1-3027, 2008 | PS3 + IBM simulator |

---

## 3. Scoreboard: cellmark's contested findings vs the literature

### 3.1 Dependency-chain depth dominates throughput - **strongly corroborated, never contradicted**

Four independent derivations of the same rule, none of which cite each other:

- **Costigan & Schwabe** split the modular-reduction carry chain (a textbook serial dependency, "in a typical reduction chain every instruction is dependent on the result of the preceding instruction") into **four interleaved parallel carry chains**. Separately, "digit-slicing" batches four *independent* big-integer operations into the SIMD lanes, cutting reduction cost by 4x. **The recovery factor equalled the number of independent chains created.**
- **Lubeck et al.** built a validated Monte Carlo CPI model (3-4% typical error, ~2 s per prediction) and found the dominant stall source is **dependence on FP instructions**, with *"very few stalls are associated with memory accesses to the local store."* Their loops unroll 3x for three vectorized angle pairs: *"Three consecutive SIMD instructions are independent, but the fourth uses results from the first causing the FPD dependence stalls."* Three-deep is not deep enough against a 7-cycle DP cadence.
- **Hackenberg's TU-Dresden matmul** (in the Hauser appendix) reaches **97.9% of SPU peak with 16 live accumulators**; Hauser's own 4-accumulator SIMD version of the same operation reaches 28%. Same chip, same intrinsic, 3.5x apart.
- **cellmark measures the rule directly on the SPU.** `cell.sfx` runs a 2 cycle simple-fixed unit at minimum chain depth; two chains alternating, every re-read exactly 2 cycles after its write, and reaches **91.9% of peak**. `cell.int` runs the 7 cycle `mpya` with **seven** chains and reaches **92.1%**. The chain depth required to saturate a unit tracks its latency exactly, and both units then hit the same ceiling.
- **Kistler et al.** size their DGEMM micro-block as `{m,n,k} = {4,8,4}` explicitly *to cover 9 cycles of DP latency vs 6 cycles for SP*. The blocking factor **is** the chain-depth requirement.

**The corollary cellmark already lived through.** Lubeck's model predicts that fixing the DP pipeline makes dependence stalls *worse* in relative terms, because the higher issue rate exposes chain depth the issue-block was previously hiding. That is a formal statement of chain depth masquerading as a pipeline limit - the same thing that read as an "SMT ceiling" in cellmark for two releases. He validated the surrounding prediction on real PowerXCell silicon: predicted 2x, measured 1.95x.

Supporting, weaker: FFTC used the IBM Assembly Visualizer to *"increase the gap between dependent instructions"*; Vishwas's stated doctrine is *"the loading of a data and its subsequent use are ensured to be far apart so that there are no pipeline stalls"*; Kurzak tuned for >90% dual-issue, only reachable on an in-order SPU with deep independent chains.

### 3.2 PPE SMT underdelivers - **confirmed four times, with a mechanism**

- **icpp10** (PS3, 6 SPEs) replaced a 20-PPE-thread MapReduce runtime with exactly **two** threads and won 1.81x, using SMT only to decouple two roles rather than to add throughput. Their conclusion: *"runtime systems should favor simplicity in their control structures... Complexity in control should be favored if adequate control-efficient resources are available on the processor. We find that this is not the case on Cell."* **samos11** (PS3, 6 SPEs) added a second SMT thread dedicated to entropy encoding. The serial fraction dropped, but allocator lock contention and L2 contention between the two PPE threads made the **sum** of sync + issue + stall time *larger* than single-threaded. Net win marginal.
- **PPOPP07** names *"contention between MPI processes sharing the SMT pipeline of the PPE"* as one of three reasons execution time does not stay flat under weak scaling.
- **RAxML-Cell**'s entire multi-grain scheduler exists because two SMT threads could not keep eight SPEs busy through function offload; they had to oversubscribe the PPE and context-switch on every offload ("switch-on-offload").

**Brokenshire's Tip 4 explains why cellmark's number is what it is.** SMT is "strongly encouraged" when threads have *"poorly pipelined FX/FP ops - i.e. dependency stalls."* cellmark removed the dependency stalls via chain depth, which is precisely why SMT has nothing left to reclaim. The drop from 1.30x to 1.18x is the documented mechanism working as specified, not a defect.

### 3.3 EIB throughput varies by SPE pairing - **confirmed; the cluster is predicted by the mechanism**

- **Keller & Varbanescu**, on a **real 6-SPE PS3**, swept all 120 task-mapping permutations, three runs each. Best:worst = **2.35x on averages, 2.8x on individual runs** at 1 KB packets. The identity permutation - the naive default - sits **1.8-2.0x off optimum**.
- **Ainsworth & Pinkston** cite IBM's own measurements: non-conflicting SPE-to-SPE patterns reach **197 GB/s (96% of the 204.8 GB/s command-bus max)**; conflicting overlapping patterns collapse to **78 GB/s (38%)**.
- **Jiménez-González et al.** ran every experiment ten times specifically to sample different logical-to-physical SPE mappings, and measured **40-50 GB/s max-min spread on 8 SPEs** (~±17% about the median) on identical code. Their note: the API *"does not allow the programmer to control such layout (not even to learn which layout has been used)."*

**Kistler dissents** - *"in all our experiments, we found no performance difference attributable to SPE location"* - but he ran on a fixed lab board and never varied the mapping, so he could not have detected sensitivity if present. Jiménez-González deliberately varied it. The dissent is the weaker evidence.

**Why cellmark sees a cluster rather than a winner.** Kistler documents that the data arbiter *"always selects one of the two rings travelling in the direction of the shortest transfer"* and schedules to avoid interference. Any permutation whose hop distances are short and non-overlapping therefore maps to the four rings equally well. There is a **class** of conflict-free permutations, not a unique optimum - exactly a tight cluster with a 0.44% spread. Worth checking whether cellmark's top four share a hop-distance signature.

**Reproducibility.** Keller's best-on-average permutation `[014235]` ranked 1st in run 3 and **42nd and 45th** in runs 1 and 2. Their conclusion is that no reliable forecast is possible. This is independent published confirmation of cellmark's §3.5 boot-stability note, arrived at by a different route. Report the distribution and the best:worst ratio, never the winner's identity.

**One structural limit.** Kistler's 197 GB/s headline came specifically from the **complement** permutation on 8 SPEs (SPE *i* to SPE *~i* over a 3-bit index). **That pattern is not expressible on six SPEs.** Scaling his 8-SPE pairwise figures by 6/8 gives ~116 GB/s (put) to ~146 GB/s (get); cellmark's 137.9 GB/s sits inside that band, which is a sanity check passing rather than a shortfall.

**Sensitivity grows as packets shrink** (Keller, 8-SPE blade): 3.4x at 2 KB, 5.3x at 1 KB, **9.3x at 0.5 KB**. The opposite of the usual assumption. An EIB sweep should extend *downward* in size.

### 3.4 SPU scalar sometimes beats vector - **contradicted as stated; a better rule exists**

The strongest counter-evidence is **Stürmer et al.**, measuring the same LBM kernel three ways on both a PS3 and a QS20:

| | Xeon 5160 3.0 GHz | PPE | SPU | SPU hand-SIMD asm |
|---|---|---|---|---|
| Straightforward C | 10.2 MFLUPS | 4.8 | **2.0** | - |
| SIMD assembly | - | - | - | **49.0** |

Scalar C on an SPU is **24.5x slower than hand-SIMD on the same SPU, and 2.4x slower than the same scalar C on the PPE**. Mechanism, in their words: on the SPU *"scalar operations are not available and must be emulated"*, and unaligned 16-byte operands cost *"up to two aligned loads and a so-called shuffle command… leading to drastically reduced performance."* Isaza et al. give the same mechanism from the compiler side: because SPU GPRs *are* vector registers, a scalar op needs its operand in the correct slot, so extra alignment instructions are emitted.

The supporting evidence for the original claim turns out to be about something else:

- **Mao & Shen** (simulator) do show scalar beating vector at a **2x2 block**: 20,710 vs 23,257 cycles, with the vector form issuing **24% more instructions**. But their stated mechanism is that the block is too small to fill the vector registers and amortize loop overhead, a working-set-size effect.
- **Costigan & Schwabe** deliberately write the reduction step *"without data level parallelism through SIMD instructions"* **because a carry chain cannot be vectorized**. Vectorization only returned once they batched four independent problems.
- **Liu et al.** (IBM) give the population statistic: across a full function set, ~50% of kernels got 4-16x from SIMD, 25% got 16-40x, and **25% got only 1.5-4x**. Bimodal - a suite average hides it.
- **RAxML-Cell** measured control-flow vectorization at **19-21%** against floating-point vectorization at **9-13%**, and led their abstract with the surprise: *"the less common optimizations yield higher performance improvements than the common optimizations."* They also quantified the SIMD tax exactly: **+25 vector-construction instructions to save 34 FP instructions.**

**Defensible restatement:** *SIMD width buys nothing when the dependence graph is a chain; the recovery is batching independent instances, not going scalar.* Cases where scalar wins are expected to be chain-shaped.

A related and well-supported claim survives intact: **the PPE beats the SPE on branchy integer code.** JPEG2000's EBCOT tier-1 stage runs faster on one PPE than one SPE (*"branchy and integer based, the PPE runs the code faster than the SPE"*); MPEG-2 decoding at 1 PPE + 1 SPE (13.413 s) is **slower** than PPE-only (12.759 s); samos11's entropy encoding *"runs slightly faster on the PPE than the SPE, due to the presence of dynamic branch prediction on the PPE"*; Isaza's Ssearch loses to the AltiVec PPE version by 1.07x on one SPU.

### 3.5 MFC head-of-line blocking - **contested; the mechanism is probably one layer down**

Three sources state that the MFC does **not** preserve issue order:

- **Kistler**: *"the MFC might process the commands in the queue in a different order from that in which they entered the queue"* - hence the barrier and fence command forms. Also *"the DMAC can continue to process other DMA commands"* while a command's bus requests are outstanding, and on a list-element fetch or TLB miss the entry is *deselected and must be reselected*, not blocked.
- **Saidi et al.**: triple buffering gave them no gain, *"partly because the requests are not necessarily executed in the same order they are issued. Therefore we need some extra synchronization to avoid that."*
- **Kistler's selection rules**: SPU-queue commands take priority over proxy-queue commands, and**the DMAC alternates between get and put commands**.

Four real serialization points that would *look* like head-of-line blocking:

1. **BIU queue full** - *"the DMAC is blocked from issuing further requests until resources become available."* Genuine back-pressure.
2. **Priority inversion** between the SPU queue (16 entries) and the proxy queue (8 entries). This is why Khunjush's PPE-initiated DMA is a flat 7.4-7.6 µs regardless of transfer size.
3. **Data-arbiter hop limit** (Ainsworth & Pinkston): a request longer than 6 hops must wait for an opposite-direction ring to free, and can lock out up to five elements from a given ring.
4. **Get/put alternation** in the DMAC. A get-only or put-only benchmark exercises a different selection path from a mixed one - Jiménez-González measured GET+PUT copy at 23 GB/s where pure GET or PUT hit 20. **Mixing helps.**

One measurement points the other way and is worth chasing. The NPS crypto team, writing assembly:

> *"The DMA Get operation is faster than the DMA Put operation. Also, tests have shown large
> intermittent pauses (perhaps 1,000 SPU clock ticks) on large DMA Put operations (over 2 KBytes and
> most evident on 16 KBytes). For these reasons… we always DMA Get data."*

They adopted a pull-only data model chip-wide. This may be a third mechanism rather than the same one.

The discriminating test: a long DMA followed by short ones should *not* delay them (per Kistler), while filling the BIU should. A put-size sweep from 512 B to 16 KB isolates the ~1000-cycle stalls the NPS team observed.

### 3.6 DMA bandwidth variance in the literature

cellmark's open ±15% scatter is **PPE L1/L2 read bandwidth, boot to boot** (`autobench.md`: *"PPE read BW scatters +/-15% boot to boot (cause open)"*), measured with byte-identical kernels across consecutive boots. That is a PPE-cache-side phenomenon. The mechanisms below are all **SPE-side** - MFC TLB, XDR channels, EIB arbitration - and are the wrong layer for it. `cell_tuning.md` §8.10 has already eliminated page placement as a cause, since lv2 gives static data 64 KB pages, which makes L2-set and XDR-bank mapping boot-invariant.

Everything cellmark measures on the *SPE DMA* side is in fact extremely stable: `dma.saturate`, `dma.wset`, `dma.pgsz` and `dma.stride` all repeat to **~0.2%** run to run ([§5.1.1](#511-cellmark-replication-dmasaturate)-[§5.1.3](#513-xdr-bank-conflicts-dmastride)). The mechanisms catalogued below are what the literature shows *can* move DMA bandwidth; none of them bear on the PPE-side scatter.

**MFC TLB conflict replacement.** Khunjush & Dimopoulos, on a **3.2 GHz PS3**, Table 7:

| | 16 B | 256 B | 1 KB | 4 KB | 8 KB | 16 KB |
|---|---|---|---|---|---|---|
| TLB miss penalty | 0.15 µs | 0.15 | 0.15 | 0.13 | 0.29 | 0.42 |
| **Conflict replacement** | **36.5 µs** | **37.0** | **36.5** | **36.8** | **69.4** | **146.0** |

The MFC TLB is **256 entries at 4 KB = 1 MB of reach**. A cold miss is cheap; a *conflict replacement* costs 36-146 µs, roughly 100x the cost of the 16 KB transfer it is attached to. cellmark's memtest region is up to 384 MB. A handful of replacements per measurement window moves the mean 15%, and moves it differently each run because the physical page mapping changes.

**Tested on hardware, and the capacity form is dead.** `dma.wset` swept the per-SPE window from 256 KB to 32 MB - past the 16 MB TLB reach - and `dma.pgsz` compared 64 KB against 1 MB backing pages. Both are completely flat ([§5.1.2](#512-two-refuted-hypotheses-working-set-size-and-page-size)). A sequential stream that outruns the TLB costs nothing measurable. Khunjush's **conflict replacement** case at 36-146 µs needs addresses that alias to the same TLB entry, which a linear sweep never produces.

A stride sweep does produce aliasing, and it found something very large - but it is a **DRAM bank** effect, not a TLB effect ([§5.1.3](#513-xdr-bank-conflicts-dmastride)).

**XDR channel imbalance.** Héman et al., on a **PS3 with 6 SPEs**: a single SPE doing *sequential* reads gets **6 GB/s** because *"these sequential accesses use only a single memory channel"*; the same SPE doing *random 128-byte list-DMA* reads gets **10 GB/s** - 67% faster - *"because these random transfers use both memory channels."* The PS3 memory controller is two channels at 12.6 GB/s. Physical page placement is not under program control and varies per run, so the fraction of the buffer landing on each channel varies too.

Test: sequential vs 128 B-alternating vs randomized 128 B-aligned list-DMA reads on one SPE.

**Lesser contributors**, in descending order of plausibility: logical-to-physical SPE mapping (Jiménez-González, ±17%); EIB arbitration phase, where the memory controller has priority and all others are round-robin, and where a read-only benchmark structurally idles two of four rings; intrinsic per-DMA latency spread (Kistler Fig. 7 - under a hot spot the distribution peaks at 5.6 µs with a **worst case of 13 µs, twice the average**); DRAM refresh and snoop overhead; single-memory-controller serialization.

**Not found anywhere in the 47 papers:** explicit XDR bank-conflict or row-buffer measurements. The bank *structure* is documented three times over (see [§4](#4-reference-constants)) but nobody instrumented it. That is open ground.

---

## 4. Reference constants

Values cellmark can cite or check against. Provenance is marked where it matters.

### 4.1 Interconnect

| Quantity | Value | Source |
|---|---|---|
| EIB clock | half core clock (1.6 GHz at 3.2 GHz) | Kistler |
| Data network | 4 rings x 16 B wide; 2 clockwise, 2 counter-clockwise | Kistler |
| Concurrent transfers per ring | up to 3, if paths do not overlap | Kistler |
| Per-element bandwidth | 25.6 GB/s in + 25.6 GB/s out | Kistler |
| Raw ring bandwidth | 307.2 GB/s | Ainsworth & Pinkston |
| **Command-bus ceiling, non-coherent** | **204.8 GB/s** (1 request/bus cycle) | Ainsworth & Pinkston |
| **Command-bus ceiling, coherent** | **102.4 GB/s** (1 request per 2 bus cycles) | Ainsworth & Pinkston |
| Practical fraction of raw, main-memory traffic | **33%** (coherent) | Ainsworth & Pinkston |
| Practical fraction of raw, SPE-to-SPE | **66%** (non-coherent) | Ainsworth & Pinkston |
| EIB packet size | always 128 bytes | Ainsworth & Pinkston |
| Data arbiter ring selection | shortest direction; grant only if path =<6 hops | Ainsworth & Pinkston |
| Arbiter priority | MIC highest, all other elements round-robin | Kistler |
| Back-to-back pipelined DMA spacing | 8 bus cycles (5 ns) | Ainsworth & Pinkston |

The command bus, not the data rings, is the bottleneck. Everything that touches the MIC or the PPE cache is coherent and therefore capped at 102.4 GB/s.

### 4.2 DMA and MFC

| Quantity | Value | Source |
|---|---|---|
| SPU command queue depth | **16 entries** | Kistler, Gschwind |
| Proxy (PPE/MMIO) command queue depth | **8 entries** | Kistler, Gschwind |
| Outstanding requests: EIB / MIC allow | 64 each | Ainsworth & Pinkston |
| Outstanding requests: SPE supports | **16** - the SPE saturates first | Ainsworth & Pinkston |
| Max single DMA | 16 KB | all |
| DMA list length | up to 2048 transfers | Kistler, Gschwind, CBEA |
| Legal transfer sizes | 1, 2, 4, 8, or multiples of 16 B | all |
| Peak requires | EA **and** LSA 128-byte aligned, size a multiple of 128 B | Kistler |
| **Zero-load DMA latency, non-coherent** | **159 CPU cycles (49.69 ns)** | Ainsworth & Pinkston |
| **Zero-load DMA latency, coherent** | **183 CPU cycles (57.19 ns)** | Ainsworth & Pinkston |
| **Coherent vs non-coherent delta** | **24 CPU cycles** - directly A/B testable | Ainsworth & Pinkston |
| DMA latency, measured | **90 ns / 270 cycles** | Bader et al. (combinatorial) |
| Latency-hiding saturation | **4 outstanding requests**; 4.1x measured gain at 8 buffers | Bader et al. |
| DMA issue cost | 5 instructions (LSA, EA-hi, EA-lo, size, cmd) = 10 CPU cycles | Ainsworth & Pinkston |
| DMAC command selection | 20 CPU cycles | Ainsworth & Pinkston |
| List element fetch | ~20 SPU cycles | Kistler |
| Coherence protocol phase | ~100 SPU cycles | Kistler |

**Kistler Table 1** - full latency decomposition at 3.2 GHz: DMA issue 10 cycles / 3.125 ns; DMA to EIB 30 / 9.375; list element fetch 10 / 3.125; coherence protocol 100 / 31.25; data transfer for inter-SPE put 140 / 43.75. **Total 290 cycles / 90.61 ns.**

**Tag-status stall (Kistler et al., Linpack).** `mfc_read_tag_status_all` / `spu_mfcstat` write MFC Tag Update then read Tag Status. Issued back-to-back these have a **minimum combined latency of 50 cycles**, because the write restarts the tag-status state machine. **If the Tag Status read occurs >=35 cycles after the Tag Update write, the stall vanishes and combined latency is 2 cycles** - saving ~48 cycles per completion wait. In a double-buffered loop, issue the Tag Update immediately after the last DMA of the group and read the status later.

**Confirmed on hardware, and it was costing cellmark 6.7%.** The shared ring kernel (`engine/spu_shared/spu_dma_kernel.c`) pairs a Tag Update write with an immediate Tag Status read on every transfer. Measured on the DECR at 16 KB chunks, 6 SPEs, same run:

| Path | Get | Put |
|---|---|---|
| `dma.get` / `dma.put` - 8-deep ring, tag wait per transfer | 22.88 | 22.12 |
| `dma.saturate` - no completion wait in the issue loop | **24.42** | **23.60** |
| | **+6.7%** | **+6.7%** |

Identical margin in both directions, reproducible to 0.2%. So cellmark's long-published **22.12 GB/s peak put was partly a harness artefact** - it sat almost exactly on Kistler's *blocking* figure of 22.5 GB/s ([§6.3](#63-batching-payoff-kistler-8-spe-board)) for exactly the reason he documents, and removing the per-transfer tag round trip recovers most of the gap to his non-blocking 25.4.

### 4.3 Memory

| Quantity | Value | Source |
|---|---|---|
| XDR theoretical | 25.6 GB/s (2 channels x 12.8) | all |
| **XDR practical ceiling** | **~20-21 GB/s** | Héman (PS3), Jiménez-González, Johnson |
| Read/write bus turnaround cost | ~2 GB/s | Johnson, citing Chen et al. |
| **XDR banks** | **16, interleaved on 128-byte cache-line boundaries** | Kurzak, Vishwas, Brokenshire |
| **Bank aliasing stride** | **addresses 2 KB apart hit the same bank** | same three |
| Measured payoff from fixing it | **+25%** (16M FFT, imaginary array offset by 1 KB) | Brokenshire Tip 13 |
| **Bank conflict penalty, measured** | **11.8x** (128 B DMAs, stride 2048 vs 128 or 2176) | cellmark `dma.stride`, [§5.1.3](#513-xdr-bank-conflicts-dmastride) |
| Perfect bank balance | 16 KB cache-line-aligned contiguous DMA | Kurzak |
| **SPE TLB** | **256 entries** (PPE has 1024) | Kurzak, Vishwas |
| Default page size | 4 KB - 256 entries x 4 KB = **1 MB reach** | Khunjush |
| Page sizes supported | 4 KB + any two of 64 KB / 1 MB / 16 MB | Brokenshire Tip 11 |
| Large-page payoff | **up to 3x** (SDK 16M-point FFT, 16 MB vs 4 KB pages) | Brokenshire Tip 11 |
| Large-page payoff, measured | **up to 50%** reduction in SPE communication time | samos11 (PS3) |
| Large-page payoff, **sequential streaming DMA** | **none - 1.000x, 64 KB vs 1 MB** | cellmark `dma.pgsz`, [§5.1.2](#512-two-refuted-hypotheses-working-set-size-and-page-size) |
| Page-fault rate, 4 KB pages at 20 GB/s | one every **~0.2 µs** | Stürmer |
| **Every SPE TLB miss interrupts the PPE** | PPE code time fell ~5% on switching to hugepages | samos11 |
| Local store latency | 6 cycles (load), ~8 ns / 24 cycles access | Kistler, icpp10 |
| XIO/XDR pin rate | 3.2 Gbps/pin, giving the 25.6 GB/s headline | Yeung et al. (Rambus, DATE07) |
| FlexIO pin rate | 5 Gbps/pin, giving 60 GB/s system interface | Yeung et al. (Rambus, DATE07) |
| LS bandwidth ceiling | 16 bytes/cycle | Héman |

### 4.4 Compute peaks

| Quantity | Value | Source |
|---|---|---|
| SP peak, per SPE at 3.2 GHz | 25.6 GFLOPS | all |
| **DP cadence, original Cell** | **1 cycle issue + 6 stall = one vector per 7 cycles** | Kurzak (verbatim) |
| DP peak, per SPE at 3.2 GHz | **1.825 GFLOPS** | Kurzak |
| SP:DP ratio | **14** | Kurzak |
| DP peak, PowerXCell 8i per SPE | 12.8 GFLOPS - **7.0x** the original | Kistler |
| Best published single-SPE SP matmul | **25.40 GFLOPS = 99.22% of peak** (Hackenberg, hand asm) | via apspcell |
| Same kernel, instruction census | 4096 `fma`, 1364 `lqd`, 1106 `stqd`+`shufb`, 12 `lnop`, 1 `brnz`, **0 hints, 0 `nop`** | Hauser appendix |
| Register high-water for 16-way ILP | **`$79`** - ~70 of 128, no spills | Hauser appendix |
| Published SP FFT efficiency on Cell | **20.4%** of peak (41.9 GFLOPS, 64K) | Williams via ChinaXiv |
| IBM SDK libraries vs hand-tuned | **2-3x off** (MPM 360 vs 144 cycles; SDK FFT 1.83-3x) | Costigan, Spiral |

### 4.5 Latency, timing, and OS costs

| Quantity | Value | Source |
|---|---|---|
| **PS3 SPU decrementer** | **79,800,000 Hz = 3.192 GHz / 40** | Hauser + Dresden header |
| PS3 SPU decrementer tick | 12.5 ns | Khunjush |
| QS20 decrementer | 14,318,000 Hz | Hauser |
| SPU branch mispredict | **18 cycles** (Isaza, Eichenberger); 18-19 (Brokenshire); ~20 (RAxML) | see [§10](#10-caveats-on-secondary-sources) |
| `hbr` must precede its branch by | **>=11 cycles**; correctly hinted branch ~1 cycle | Eichenberger |
| `hbr` range | 8-bit signed relative - **within 256 instructions** | Eichenberger |
| Branch hint prefetch depth | up to 32 instructions from the target | Eichenberger |
| **SPE context switch (kernel path)** | **~20 µs (>33,000 bus cycles)** | Ainsworth & Pinkston |
| PPE voluntary context switch | 1.5 µs | PPOPP07 |
| **Mailbox via libspe** | **5.69 µs** | Khunjush (PS3) |
| **Mailbox via direct MMIO problem state** | **0.279 µs** - 20x faster | Khunjush (PS3) |
| Mailbox round trip, SPU to SPU | ~300 ns | Kistler |
| Mailbox message, PPE to SPE | ~150 ns | Kistler |
| Inter-SPE tree barrier | **~3,200 cycles** (2 log p mailbox stages) | FFTC |
| PPE-coordinated barrier | **20 µs** - 6x worse | FFTC |
| PPE-to-SPE dispatch, end to end | **~11,000 cycles / 3.4 µs** | Kistler (Linpack) |
| SPE thread spawn | ~3,804,000 cycles (1.2 ms) | Héman (PS3) |
| Overlay load | ~775 cycles; cross-overlay call ~236 cycles | Héman (PS3) |
| SPU-to-SPU messaging | 1.2 µs startup, 12 GB/s asymptotic | Lubeck |
| LS-to-LS load/store copy | ~2 cycles/byte | Saidi (simulator) |

### 4.6 PS3 power

Johnson measured wall-plug power on a first-generation 90 nm 80 GB PS3:

> *"The system consumes approximately **197 watts while idling**; during computation, power consumption
> reaches **200-220 watts** depending on SPE utilization."*

The entire dynamic range from idle to six saturated SPEs is **~3 to ~23 W on a ~200 W baseline**  1.5% to 12%. The GPU, Blu-ray drive, PSU losses, and fans dominate. **Wall-plug measurement canno resolve SPE-level power efficiency on a PS3.** If cellmark ever reports perf/W it must repor **energy-to-solution** with the idle baseline stated.

**No paper in the collection instruments temperature, runs a long-duration stability test, or checks clock drift under sustained load.** There is no published thermal-throttling study of the Cell on PS3. Given cellmark already reads lv1 nclk and cross-checks the timebase, measuring this would be novel rather than a replication.

---

## 5. PS3-native reference measurements

The most directly usable numbers in the collection: measured on six SPEs at 3.2 GHz.

### 5.1 DMA saturation by SPE count (Johnson, PS3)

Benchmark fully specified: **32 outstanding requests per SPE, no completion wait**, SPE decrementer timing, chunk-size sweep, three variants. Adapted from Jiménez-González et al.

| SPEs | Get (read) | Put (write) | Get+Put |
|---|---|---|---|
| 1 | **12.7** | **19.6** | 14.3 |
| 2 | 19.2 | 20.6 | 18.6 |
| 3 | 20.7 | 20.7 | 19.3 |
| 4 | 21.2 | 20.8 | 19.3 |
| 5 | 21.2 | 20.8 | 19.2 |
| 6 | **21.1** | **20.7** | **19.0** |

GB/s. Three things to take from it:

1. **Saturation is essentially complete at 3 SPEs.** >90% of peak at 2.
2. **Write exceeds read at 1 SPE by 54%** (19.6 vs 12.7), converging by 3. Even with 32 requests outstanding a single MFC cannot cover DRAM read latency, while writes are fire-and-forget. This is a Little's-Law measurement of outstanding-request capability, isolated from bus width, and it is the single most diagnostic point in the table.
3. **No throughput gain from the 4th, 5th, or 6th SPE** on a streaming workload.

Get+Put sits ~2 GB/s low because of **read/write bus turnaround**, not contention, so read-only, write-only, and mixed genuinely need reporting separately.

### 5.1.1 cellmark replication (`dma.saturate`)

Same construction: no completion wait in the issue loop, SPE decrementer timing so thread group creation is excluded, 16 KB chunks, 64 MB per SPE per run, 1 MB window per SPE. DECR-1000A at 3.192 GHz, GameOS, 6 SPEs. Two independent runs, EMA over ~20 passes each:

| SPEs | Get | Put | Get+Put |
|---|---|---|---|
| 1 | **14.00** | **22.62** | 15.09 |
| 2 | 24.17 | 23.79 | 21.46 |
| 3 | 24.65 | 23.88 | 21.73 |
| 4 | 24.69 | 23.83 | 21.78 |
| 5 | 24.69 | 23.83 | 21.76 |
| 6 | **24.42** | **23.60** | **21.53** |

GB/s. Run-to-run agreement is **within 0.2% on every cell**.

**All four of Johnson's structural signatures reproduce:**

1. **The 1-SPE read/write asymmetry** - his 12.7 vs 19.6 (write 54% higher), ours 14.00 vs 22.62 (write 62% higher). A single MFC cannot generate enough outstanding reads to cover DRAM latency; writes are fire-and-forget. This is the diagnostic point and it lands.
2. **Saturation by 2-3 SPEs**, >90% of plateau at 2.
3. **No gain from the 4th, 5th or 6th SPE** - both curves go slightly *down* at 6.
4. **Get+Put below both single-direction modes**, from read/write bus turnaround.

**But every cell is 13-16% higher than his:** get6 +15.7%, put6 +14.0%, getput6 +13.3%. The offset is far too uniform to be noise. **The cause is not established** - see §5.1.2, which tested the obvious candidate and refuted it.

Two secondary results:

- **The published ~20-21 GB/s "practical XDR ceiling" is beaten.** 24.69 GB/s of get traffic is 96% of the 25.6 GB/s theoretical, against Héman's 20 GB/s for the same shape on a Linux PS3. Whatever the mechanism, that ceiling is an *environment-conditioned* number rather than a silicon one.
- **This bench does not show the ±15% read-bandwidth scatter** ([§3.6](#36-dma-bandwidth-variance-in-the-literature)). 0.2% run-to-run is evidence against the scatter being intrinsic to DMA measurement.

### 5.1.2 Two refuted hypotheses: working-set size and page size

The obvious explanation for the gap above was TLB pressure - GameOS reports `.bss page_size=64K` and Johnson ran Fedora Core 6 on the standard 4 KB. Both forms of that hypothesis were tested and **both are false for sequential streaming DMA.**

**Working set (`dma.wset`)** - same kernel, 6 SPEs, 16 KB chunks, sweeping the per-SPE window. At
64 KB pages the 256-entry MFC TLB reaches exactly 16 MB, so the 32 MB point is 2x oversubscribed:

| per-SPE window | 256 KB | 1 MB | 4 MB | 16 MB | 32 MB |
|---|---|---|---|---|---|
| Get | 24.37 | 24.39 | 24.39 | 24.38 | 24.39 |
| Put | 23.62 | 23.59 | 23.58 | 23.60 | 23.63 |

GB/s. **Flat across a 128x range**, including well past the point where the working set cannot be covered by the TLB. No cliff.

**Page size (`dma.pgsz`)** - identical 1 MB window and access pattern, run against the 8 MB `SYS_MEMORY_PAGE_SIZE_64K` region and the 8 MB `SYS_MEMORY_PAGE_SIZE_1M` region allocated at boot. A 16 KB DMA needs one translation per 4 transfers on 64 KB pages and one per 64 on 1 MB pages - a 16x difference in translation rate:

| | Get | Put |
|---|---|---|
| 64 KB pages | 24.38 | 23.59 |
| 1 MB pages | 24.39 | 23.60 |
| **ratio** | **1.000** | **1.000** |

**No effect whatsoever.**

**What this means.** The MFC fully absorbs address translation for sequential streaming DMA. Capacity misses on a linear sweep are cheap (Khunjush: 0.13-0.42 µs) and are hidden by the 8-16 deep transfer pipeline - the MFC resolves translations for transfers still in the queue while earlier ones are on the bus. Translation *rate* does not matter either, at least down to 64 KB pages.

This does **not** contradict the literature's large-page results, and the distinction is the useful part. Brokenshire's 3x, samos11's 50%, and Kurzak's "order of magnitude" are all about **strided DMA lists, random access, or column-major layouts** - patterns that produce TLB *conflict* replacement, which Khunjush measured at **36-146 µs**, two to three orders of magnitude above a capacity miss. A sequential stream never generates them. The rule to carry forward is therefore:

> Page size and working set are first-order for scattered, strided, and list DMA. They are
> **irrelevant** for sequential streaming DMA at 16 KB chunks.

It also removes the leading explanation for the 13-16% gap against Johnson. What remains is the environment - Linux-under-LV1 with all DMA passing through the hypervisor versus GameOS - which is what Stürmer also falls back on when he cannot account for a PS3 shortfall, and which cellmark cannot test from inside GameOS. The gap is unexplained.

### 5.2 Sequential DMA read bandwidth vs granularity (Héman, PS3, 6 SPEs)

| Granularity | 1 SPE | 2 | 3 | 4 | 5 | 6 |
|---|---|---|---|---|---|---|
| 16 B | 0.12 | 0.24 | 0.35 | 0.45 | 0.55 | 0.62 |
| 128 B | 0.9 | 1.8 | 2.6 | 3.4 | 4.1 | 4.7 |
| 512 B | 3.0 | 5.6 | 8.0 | 10 | 12 | 13 |
| 2 K | **6.0** | 12 | 15 | 17 | 18 | 19 |
| 16 K | **6.3** | 14 | 17 | 19 | 19.5 | **20** |

GB/s. *"DMA latency dominates using small transfer sizes, but good bandwidth is achieved with memory blocks >= 2 KB, giving one SPE a maximum of 6 GB/s (these sequential accesses use only a single memory channel)."*

**Random list-DMA, single SPE**, list length 1 to 128: reaches **11 GB/s at 2 KB elements** - *"surpassing the 6 GB/s achieved with sequential access. The reason is that these random transfers use both memory channels."* With 6 SPEs it reaches **22 GB/s at 128-byte transfers**.

*"The linear bandwidth increase up to 128 byte transfers is simply caused by the fact that all data transfers over the EIB have a minimum 128-byte granularity. For transfer sizes below 128 bytes, one is simply wasting bandwidth."*

Per-SPE usable throughput caps at roughly **3 GB/s (1 byte/cycle)** when all SPEs are active.

### 5.3 Blocking DMA latency by method (Khunjush, PS3)

| Method | 16 B | 1 KB | 4 KB | 8 KB | 16 KB |
|---|---|---|---|---|---|
| PPE-initiated GET | 7.43 | 7.43 | 7.43 | 7.43 | 7.47 |
| SPE-initiated GET | 0.15 | 0.19 | 0.39 | 0.69 | 1.28 |
| PPE-initiated PUT | 7.6 | 7.6 | 7.6 | 7.6 | 7.6 |
| SPE-initiated PUT | 0.10 | 0.15 | 0.28 | 0.49 | 0.89 |
| SPE-to-SPE (GET) | 0.072 | 0.21 | 0.23 | 0.39 | 0.71 |
| SPE-to-SPE (PUT) | 0.067 | 0.10 | 0.23 | 0.39 | 0.71 |
| Same SPE (DMA) | 0.070 | 0.075 | 0.10 | 0.23 | 0.74 |
| Same SPE (ld/st copy) | 0.0022 | 0.091 | 0.28 | 1.1 | 4.2 |

µs. **PPE-initiated DMA is 100% issue-overhead-dominated** - transfer size is invisible up to 16 KB.

**Intra-LS DMA vs SIMD copy crossover is between 256 B and 1 KB**; at 16 KB the DMA is 5.7x faster.

### 5.4 SPE scaling shape as a bench classifier

The scaling curve tells you which regime a benchmark is actually in.

**Bandwidth-bound** (Johnson, PS3, speedup over 1 SPE at 6 SPEs): SP dot product **1.68x**, DP dot product **1.68x**, vector add **1.35x**. All three sit at **100% of achievable bandwidth from a single SPE onward**.

**Compute-bound** (same paper): PRNG **5.95x** - 99% of linear, reaching 97% of bandwidth only at the sixth SPE.

**Compute-bound, real kernel** (Matsumoto & Sedukhin, PS3, gcc 4.1.1): APSP **5.99x** on 6 SPEs (8.45 to 50.6 GFLOPS) with one contiguous 16 KB DMA per block.

**Bandwidth-bound, real kernel** (Stürmer, PS3): 96³ LBM at 42 / 81 / 93 / 94 / 95 MLUPS for 1/2/3/4/6 SPEs. **3 to 6 SPEs buys 2%.** *"At most 4 SPEs are sufficient to saturate the local memory bus and using more SPEs might even decrease the efficiency due to increased synchronization overhead."*

**Four sources independently put the streaming saturation knee at ~3 SPEs**: Johnson (measured), Vishwas (derived analytically - 7.35 GB/s per BLAS-2.5 SPE against 25.6 GB/s), Vishwas again (SVD scales linearly to exactly 3 threads per chip), Stürmer (3-4).

**Non-monotonic curves are real, not necessarily bugs.** PPOPP07's work-shared loop got monotonically *worse* past 5 SPEs. Hauser's Mandelbrot went 1.29 / 0.65 / **0.77** / 0.52 s for 1/2/3/4 SPEs - 3 SPEs slower than 2 - from static equal-height strips against a non-linear iteration distribution. (That particular comparison is invalid as published: the PPE path uses `double` and the SPE worker uses `float`, there is a `printf` inside the timed region, and thread creation is inside the interval. The load-imbalance *mechanism* is still real and worth checking against cellmark's own Mandelbrot decomposition.)

### 5.5 MPEG-2 decode scaling (Bader & Patel, PS3, 704x480, 450 frames)

| Config | PS3 | QS20 |
|---|---|---|
| 1 PPE + 0 SPE (gcc) | 18.836 | 16.909 |
| 1 PPE + 0 SPE (xlc) | 12.759 | 12.777 |
| 1 PPE + 1 SPE | **13.413** | 13.805 |
| 1 PPE + 2 SPE | 6.766 | 6.983 |
| 1 PPE + 3 SPE | 4.549 | 4.663 |
| 1 PPE + 4 SPE | 3.636 | 3.726 |
| 1 PPE + 5 SPE | 2.788 | 2.863 |
| 1 PPE + 6 SPE | **2.354** | 2.399 |
| Intel Xeon 3.2 GHz | 3.736 | 3.736 |

Seconds, lower is better. Three observations:

1. **1 PPE + 1 SPE is slower than PPE-only.** Offloading to a single SPE is a net loss for this workload.
2. **The PS3 consistently beats the QS20 at equal SPE count.** Rare published evidence in that direction; the authors attribute it to OS and memory-allocation differences.
3. **gcc vs xlc on the PPE-only build differ by 1.48x** (18.836 vs 12.759) while the two xlc builds agree across platforms. PPE code quality is extremely compiler-sensitive.

---

### 5.1.3 XDR bank conflicts (`dma.stride`)

Three papers state the XDR bank structure - 16 banks interleaved on 128-byte boundaries, so addresses 2 KB apart collide (Kurzak, Vishwas, Brokenshire) - and **none of them measured it**. Vishwas is explicit that they had *"limited understanding of the functioning and the protocols of the XDR RAMBUS DRAM module"*. Brokenshire's Tip 13 is the only quantified case and it is a partial conflict worth +25% on an FFT.

The probe: 128-byte transfers (one transfer = one 128-byte line = one bank), 6 SPEs, no completion wait, sweeping the stride. A transfer lands in bank `(addr / 128) % 16`, so the number of distinct banks a fixed stride walks is `16 / gcd(stride / 128, 16)`. **Stride 2176 = 17 x 128 is the control**: it is *larger* than the 2048 worst case but walks all 16 banks, which separates a bank effect from a plain large-stride effect.

| stride | banks walked | Get | Put |
|---|---|---|---|
| 128 B | 16 | **24.14** | **23.39** |
| 256 B | 8 | 12.19 | 11.89 |
| 512 B | 4 | 8.12 | 7.99 |
| 1024 B | 2 | 4.07 | 4.02 |
| 2048 B | **1** | **2.05** | **2.03** |
| 4096 B | **1** | **2.05** | **2.03** |
| **2176 B** | **16** | **24.13** | **23.48** |

GB/s, two runs agreeing to 0.2%.

**An 11.8x penalty**, and the control is decisive: stride 2176 is a *larger* stride than 2048 and runs **11.8x faster**, recovering to within 0.05% of the contiguous case. This is the bank index, not the stride magnitude, and not a TLB effect - at a 1 MB window all strides touch the same 16 pages, so TLB pressure is identical across the whole table.

The degradation tracks bank count but is worse than proportional (1 / 0.51 / 0.34 / 0.17 / 0.085 against 16 / 8 / 4 / 2 / 1 banks), which is consistent with row-buffer thrashing *within* the reduced bank set on top of the loss of bank-level parallelism.

One alternative explanation is ruled out by direction: stride 2048 touches only 512 distinct offsets in the window while strides 128 and 2176 touch 8192. If "fewer distinct addresses" were the mechanism the slow case would be the *fast* one. It is not.

**Consequences.** This is a direct measurement of the Cell XDR bank structure, confirming the 128 B / 16-bank / 2 KB-alias model exactly as the three papers assert it. Practically: any SPE DMA pattern with a power-of-two stride at or above 2 KB - which is the natural stride for a row of a 2^n-wide matrix, an RGBA framebuffer line, or a power-of-two struct array - is running at up to **1/12th of achievable bandwidth**. Kurzak's insistence on block data layout, and samos11's note to *"adjust the stride of non-contiguous DMA arguments to avoid memory bank conflicts"*, are both this effect. Adding a single 128-byte pad to a 2 KB stride recovers all of it.

**Caveat.** Bank index derives from the *physical* address. With lv2 handing out 64 KB pages, a page is 512 lines = 32 complete 16-bank cycles, so bank alignment is preserved across page boundaries and this measurement is boot-invariant. On a 4 KB-page system it would still hold (4 KB = 32 lines = 2 cycles), but any allocator that hands out non-128 B-aligned buffers shifts the whole pattern.

## 6. Interconnect and DMA mechanism

### 6.1 The DMA flow, and where it actually serializes

Kistler's eight steps:

1. SPU writes the command into the MFC SPU command queue via channels.
2. DMAC selects a command. Rules: SPU-queue commands take priority over proxy-queue commands; the DMAC **alternates between get and put**; the command must be *ready* (not awaiting address resolution, list-element fetch, or a dependency).
3. List-element fetch queued to the LS interface; on return the entry **must be reselected**.
4. Address translation queued to the MMU; on TLB miss the MMU walks page tables, updates the TLB, and the entry **must be reselected**.
5. DMAC unrolls the command into bus requests of up to 128 B; queues them to the BIU.
6. BIU issues to EIB; EIB orders and broadcasts for snoop; MIC acks.
7. BIU reads LS; EIB moves data.
8. The command stays in the queue until all bus requests complete, **but the DMAC continues processing other commands.**

**If the BIU queue fills, the DMAC is blocked from issuing further requests.** That is the real back-pressure point.

Gschwind adds that an LS-from-memory transfer **snoops the PPE cache** if the freshest copy lives there, and a memory-from-LS transfer **invalidates** the corresponding PPE cache lines. Consequence for cellmark: measured DMA bandwidth depends on whether the buffer is resident in the PPE's L2. Flush or explicitly warm the PPE cache before timing, or report both.

Also: an SLB miss or page fault in the MFC is **forwarded to the PPE while the transfer is suspended, then restarted**. A DMA touching an unmapped page does not fail - it stalls for a full PPE-mediated fault round-trip. An easily-mistaken latency outlier.

### 6.2 The size knee is a function of queue occupancy, not transfer size

The papers appear to contradict each other and the resolution matters:

- **Kistler Fig. 5** and **Héman Fig. 2a**: classic sigmoid, latency-dominated below ~256 B, knee at 1-4 KB, asymptote above.
- **Jiménez-González Fig. 9**: **completely flat from 128 B to 16 KB.**
- **Jiménez-González Figs. 13b/16b (DMA-list)**: completely flat at all sizes, at full bandwidth.
- **Khunjush Figs. 4/8 (PPE-initiated)**: completely flat, at *terrible* bandwidth - pure issue overhead.

Jiménez-González always keeps 32 DMAs in flight, so 128 B transfers already saturate DRAM and the size axis disappears. Kistler's blocking curve has the sharpest knee; his non-blocking curve saturates at 2 KB (memory) or 1 KB (LS), and batch-32 at 512 B. Héman's single-SPE knee at 2 KB is a *channel* limit, not a queue limit.

**cellmark's DMA sweep has only the size axis.** A 2-D sweep of size x queue depth {blocking, 2, 4, 8, 16, 32, fully-non-blocking} separates size-limited from queue-limited immediately.

### 6.3 Batching payoff (Kistler, 8-SPE board)

| Panel | Asymptote | Size at which reached |
|---|---|---|
| Put, main memory | **25.4 GB/s** non-blocking vs **22.5** blocking | non-blocking at 2 KB; blocking still climbing at 16 KB |
| Get, main memory | 18.5 GB/s peak at 4 KB | ~4 KB |
| Put, local store | 25.5 GB/s | non-blocking at 1 KB |
| Get, local store | 25.5 GB/s | non-blocking at 1 KB; batch-32 at 512 B |

*"even a limited amount of batching is very effective for intermediate DMA sizes, between 256 bytes and 4 Kbytes, with a factor of two or even three of bandwidth increase compared with the blocking case."*

**cellmark's 22.12 GB/s peak put sits almost exactly on Kistler's blocking figure (22.5), while his non-blocking put reaches 25.4.** The likely cause of the shortfall against the MIC limit is queue depth.

### 6.4 Collective patterns (Kistler, 8 SPEs, 16 KB non-blocking)

| SPEs | 1 | 2 | 4 | 6 | 8 |
|---|---|---|---|---|---|
| Complement traffic | 52 | 73 | 116 | 158 | **~197** |
| Pairwise, get | 52 | 73 | 116 | 158 | **~195** |
| Pairwise, put | 52 | 71 | 105 | 137 | **~155** |
| Uniform random | 33 | 44 | 55 | 67 | **80** |

GB/s aggregate. Complement reaches **98% of aggregate peak**; uniform random - *"arguably the worst case"* - only **80 GB/s (39%)**. There is a **40 GB/s gap between put- and get-based pairwise.**

Reduced bandwidth occurs when: all requestors target the same destination; **all transfers go in the same direction, idling two of the four rings**; many partial-cache-line transfers; or all transfers travel halfway round the ring, inhibiting units on the way from using it.

A pure "all SPEs put in one direction" saturate test leaves half the ring capacity idle by construction.

### 6.5 DMA-list vs individual DMA (Jiménez-González)

DMA-list gives **constant bandwidth independent of element size and SPE count** and wins below 1 KB. But *"for DMA transfers larger than 512 Bytes, the use of DMA-list transfers seems to increase the number of conflicts"* - 95 GB/s (elem) vs 81 GB/s (list) at 8 SPEs.

Matsumoto & Sedukhin found block data layout vs row-major made **<1% difference**, because **DMA lists cause more TLB misses than a single contiguous DMA**, cancelling the theoretical win.

Chi et al. note **list (strided) DMA throughput is ~5x lower than contiguous** and therefore refuse to measure bandwidth in bytes at all - they microbenchmark the achieved throughput of each distinct DMA *shape* they use, then report bandwidth as a percentage of the memory subsystem consumed. A DMA benchmark that reports GB/s without distinguishing contiguous / strided / list / small is reporting a fiction.

### 6.6 Parallelism can push you off the packet-size cliff

Spiral's central finding: for a parallelized DFT, *"the maximally achievable DMA packet only grows with the square root of the DFT size."* For a 64-point DFT across two SPEs the largest legal packet is **4 complex SP values = 32 bytes**. Their throughput-optimized version *"does not scale well to 8 SPEs due to the small DMA packet sizes required"* - adding SPEs *shrinks* the per-SPE packet and transfer efficiency collapses.

---

## 7. SPU micro-architecture and scheduling

### 7.1 Facts the Users Manuals do not state

- **Register file has 6 read ports and 2 write ports.** Gschwind Fig. 2 annotates the interface as `16B x 3 x 2` on read and `16B x 2` on writeback, with *"Each instruction can read up to three 16B source operands, and write back one 16B result."* This sets the hard ceiling on sustainable dual issue.
- **The Local Store is a physically single-ported SRAM**, labelled as such in Gschwind Fig. 2, with a 128 B interface to the fetch path and 16 B to the LSU. Instruction fetch (128 B lines), DMA (128 B), and the LSU all contend for **one** port. The manual gives the arbitration priority; Gschwind gives the physical reason.
- **XDR is 16 banks interleaved at 128-byte granularity**, so addresses 2 KB apart conflict (Vishwas, Kurzak, Brokenshire). Vishwas notes they had *"limited understanding of the functioning and the protocols of the XDR RAMBUS DRAM module"* - this is acknowledged but never characterized anywhere.
- **The RMT (Resource Management Table) supports MMU translation locking and EIB bandwidth reservation** via a token manager (Gschwind). Largely ignored in the literature.

### 7.2 Dual issue is an alignment problem, not just an ordering problem

Stated identically by Costigan and Eichenberger:

> The fetch queue holds at most two instructions and is refilled only when empty. Instructions are
> fetched in pairs, the first from an **even** word address and the second from an odd address. Dual
> issue happens **only** when the queue holds a pipeline-0 instruction at the even slot and a
> pipeline-1 instruction at the odd slot, with all operands ready.

A correctly interleaved pipe-0/pipe-1 stream that lands on the wrong parity issues at half rate. Eichenberger calls the fix **bundling** - inserting no-ops purely to fix instruction *word-address parity* after scheduling has fixed the order. On the SPU this means `nop` for the even slot and `lnop` for the odd slot; cellmark's v2.0/v2.2 bugs were exactly this distinction, in both directions.

**Nothing in the collection measures the parity-misalignment penalty numerically.**

### 7.3 Instruction-fetch starvation

Eichenberger's model, which nothing in cellmark's docs currently considers:

- **3.5 fetch buffers, max 112 instructions buffered**; one reserved for the hint mechanism.
- With 2.5 buffers on the fall-through path the SPU can **starve after ~40 dual-issued cycles**.
- A buffer empties in **>=16 dual-issued cycles**; the refill window can be as small as **9 dual-issued cycles** against a **15-cycle fetch latency**.
- Long runs of consecutive odd-pipe (memory) instructions steal the LS port and starve fetch.
- Fix: explicit `ifetch` (`hbr.p`). **Worth 20% on matrix multiply**, avg 2% across their kernel set.
- **After a correctly hinted branch there is only ONE valid fetch buffer**, so branch targets must be aligned to a **16-instruction (64-byte) boundary**.
- Schedule and bundle **jointly**. Their first design bundled after scheduling, and the bundler would insert an `ifetch` to break a long memory run, burning an odd-pipe slot in a cycle whose even slot was already frozen.

**Two papers disagree about whether this matters.** Kistler (Linpack) documents the LS single-port priority order - MMIO > DMA > DMA list fetch > ECC scrub > SPU load/store > hint fetch > **inline instruction fetch**, dead last - and reports **~18-cycle runout stalls**, with `hbrp` as the fix (noting `hbrp` itself can stall up to 3 cycles, while `lnop` opens a slot a higher-priority access can steal). Lubeck, on the same hardware, says runout is *"negligible for Sweep3D because the instruction line buffer can buffer up to 112 instructions."*

Both can be true - Kistler's kernels are far denser in loads and stores.

**Measured (`fabric.ifetch`): Kistler is right for load-dense code, and `hbrp` recovers all of it.**
Four 512-instruction loop bodies on one SPE, timed with the decrementer, reported as cycles per
instruction. Each body is far past the 112-instruction line buffer, so fetch has to stream. Two runs
agreeing to three decimals:

| body | composition | cyc/insn |
|---|---|---|
| even | 512 independent `ai`, no LS data traffic | **1.039** |
| odd | 512 `lqd`, LS port saturated | **1.258** |
| dual | 256 `ai` + 256 `lqd` alternating from an 8-byte boundary | **0.758** |
| odd + `hbrp` | 496 `lqd` + 16 `hbrp`, one per 128-byte line | **1.039** |

**A pure load stream costs 25.8% more per instruction than a pure arithmetic stream**, and inserting
one `hbrp` at each 128-byte line boundary returns it **exactly** to the arithmetic baseline - 1.039
against 1.039, a **1.211x** speedup on the load loop. The even baseline is 1.039 rather than 1.000
because the loop branch is unhinted in every variant (a 512-instruction body puts the branch outside
`hbrr`'s reach); one ~18-cycle mispredict per 514 instructions is 0.035, which accounts for it.

The lost time is **0.219 cyc/insn x 512 = ~112 cycles per iteration**, spread over 16 line boundaries,
so roughly **7 cycles per 128-byte instruction line**. That is below Kistler's ~18-cycle figure, which
suggests either not every line boundary stalls or the stall is partly overlapped.

**The design controls the obvious confound.** The `odd` and `odd + hbrp` bodies use the identical
register pattern (repeated `lqd` into one destination) and the identical source address, and both are
512 instructions. The only difference is 16 `lqd` replaced by 16 `hbrp`. So the gain cannot be a
write-after-write hazard on the destination register - both variants have the same one - and it cannot
be the 16 fewer loads, which is 3.1% of the work against a 21% gain.

**Dual issue works, and the same effect eats into it.** The `dual` body at 0.758 is well under 1.0, so
pipe-0/pipe-1 pairing is happening and the parity alignment is correct; a mis-parityed stream would
issue at ~1.0. It is not the ideal 0.5, but applying the same ~112-cycle fetch penalty to an ideal 256
cycles gives 368 cycles, or 0.719 cyc/insn - close enough to the measured 0.758 that fetch starvation
accounts for most of the shortfall. Whether `hbrp` recovers the dual case to ~0.5 is untested.

**Consequence.** Any SPU kernel whose inner loop is long enough to stream instruction fetch and dense
enough in loads or stores to hold the LS port is paying up to ~25% without showing anything obvious in
a pipe-utilisation count. The fix costs one instruction per 32.

### 7.4 Latency and pipe assignment

Brokenshire's table, reproduced because it is more complete than most:

**Even pipe** - SP float 6; DP float 6+7; integer multiply / int-float convert / interpolate estimate 7; immediate loads, logical, add/sub, sign extend, count-leading-zero, select bits, carry/borrow generate 2; element rotates/shifts and special byte ops 4.

**Odd pipe** - loads/stores, branch hints, channel ops, moves to/from SPRs 6; shuffle, quadword rotate/shift, reciprocal/rsqrt estimate, gather bits, form select mask, generate insertion control, branches 4.

Johnson's unit table: Simple Fixed (word arithmetic, logicals, count-leading-zeros, **selects, compares**, shifts, rotates) **even**; Single Precision multiply-accumulate **even**; Byte (population count, absolute sum of differences, byte average, byte sum) **even**; Permute (quadword shifts, rotates, gathers, shuffles) **odd**; Local store load/store **odd**; **Channel read/write odd**; Branch **odd**.

The channel placement matters: a channel read or write competes with loads, stores, and branches - not with arithmetic.

**Correction to a common assumption:** SHA-256, SHA-1 and MD5 are **even-pipe** workloads, not odd-pipe. Word rotates (`rot`, `rotm`, `rotma`) are even; only quadword byte/bit rotates (`rotqby`, `rotqbi`) and `shufb` are odd. From the NPS crypto paper: *"all these operations correspond directly to 'even'-pipeline instructions; none are available directly in the 'odd'-pipeline. While this gives unbalanced pipelines, it does mean the 'odd' pipeline is free to move words around."* **AES** - SubBytes and ShiftRows via `shufb` - is the odd-pipe workload.

### 7.5 Other ISA constraints

- **No 4-byte integer multiply.** The SPU has only a 16x16 multiplier; a 32-bit multiply costs **5 instructions** (3 x 16-bit multiplies + 2 adds). Bader et al. note it must be emulated.
- **No load/store-with-update form.** Use d-form (register + immediate) offsets from a base pointer rather than incrementing the pointer (Brokenshire Tip 23).
- **No scatter/gather into LS.** *"The SPE does not support scatter and gather type memory access to the local store, so this cannot be vectorized"* (Bader). This is the mechanism behind the NPS finding that **classical T-table AES is slower than byte-SIMD `shufb` AES** on the SPU.
- **No saturating add; no `max`.** Saturating add must be emulated in **9 SPU instructions** (signedshort); `max` in **2**. Both exist in AltiVec. There is no overflow flag, so overflow checking is software (Isaza).
- **SP rounding is truncate-only**, denormals flush to zero, NaN treated as normal (Kurzak; McIlroy confirms *"the SPE only supports the rounding towards zero rounding mode for single-precision operations"*).
- **No hardware data-alignment network.** Shift and rotate to the preferred slot are exposed to software (Vishwas).

### 7.6 Local store pressure

McIlroy measured two independent cliffs on a real PS3:

- **Exceeding the LS data partition costs ~8x** (random-access sweep, 96 KB software data cache; the PPE over the same sweep degrades only ~2x).
- **Exceeding the LS code partition costs ~5x** (3 M invocations spread over 32 to 8192 distinct method bodies, every body doing identical trivial work).
- **There is no single correct code/data split.** Benchmarks fall into four distinct response shapes, and per-benchmark tuning recovers most of the gap for the worst performers. The response depends on the *ratio*, not total occupancy, and the code side cliffs independently of the data side.

Real code sizes for scale: MPEG-2 SPE image **142 KB** (leaving ~114 KB for everything else, forcing mostly-blocking DMA); H.264 task-based encoder **145 KB** (which *"practically eliminates the prefetching of arguments"* and forced them to disable compiler loop unrolling); RAxML three offloaded functions **117 KB**; Kistler's Linpack SPU program **249,580 B total - 50,888 instructions, 198,692 data, 12,564 left for stack**.

Kurzak allocates **8 DMA buffers = 128 KB = exactly half the LS**, deliberately leaving the other half for code: going beyond 8 *"would be a serious limitation for the space for code."*

**Overlays** exist in the GNU toolchain via binutils `OVERLAY` linker-script statements. Only code and read-only data can be overlaid - never written data, because overlay segments are loaded but never written back (Bergmann).

---

## 8. The 25 tips, enumerated

Brokenshire, IBM developerWorks, 27 Jun 2006. Grouping per the article: 1-3 system, 4-6 PPE, 7-14
memory, 15-25 SPE.

| # | Tip | Mechanism / payoff |
|---|---|---|
| 1 | Offload as much work onto the SPEs as possible | 8x as many SPEs as PPEs. Offload even branchy scalar code. PPE = control processor; SPEs = data plane. |
| 2 | Choose a partitioning strategy that minimizes atomics and synchronization | Prefer SPEs computing their own partition algorithmically. Variable-duration work -> single queue + atomics; predictable work -> per-SPE queues. Partition in space *and* time. |
| 3 | Accommodate potential data type differences | PPE is ILP32 or LP64, SPE always ILP32 - watch shared struct layout. Use SP not DP. **(The latency figures under this tip are SPU numbers - see [§10](#10-caveats-on-secondary-sources).)** |
| 4 | Exploit PPE 2-way SMT | Threads share execution resources. SMT "strongly encouraged" when threads take heavy L1/L2 misses, **or have poorly pipelined FX/FP ops - i.e. dependency stalls**. |
| 5 | Self-manage cache | `dcbt th=0` prefetches one line into L1+L2; `th=8` prefetches up to a page into L2. **VMX `dst`/`dstst`/`dststt` have no effect on Cell.** |
| 6 | Avoid microcoded opcodes | A microcoded op **stalls both SMT threads**. List: CR-recording forms (`Rc=1`); shift/rotate with register-sourced shift amount; load/store algebraic, multiple, string; misaligned accesses including D-cache accesses crossing 32-byte boundaries and DP FP loads/stores to an odd word boundary. |
| 7 | Make efficient use of programmer-managed transfers | 16M-point FFT: Bailey/Stockham stride-by-1 with 8 butterfly stages at once cut passes over the data from **24 to 3**. |
| 8 | Design data structures for efficient access | MFC supports 1,2,4,8, n x 16 B (=<16 KB); sub-16 B must be naturally aligned with matching quadword offset. **EIB overhead minimized at >=128 B; >=128 B transfers should be 128-byte cache-line aligned.** |
| 9 | Initiate DMAs from the SPE | 8x more SPEs; **SPE command queue is 2x deeper than the proxy queue**; consumer-managed transfers easier to synchronize; fewer cycles to initiate. |
| 10 | Lock to avoid thrashing | Lock an address range into L2 via the **RMT** - stops hot buffers being cast out and stops streamed data evicting everything else. |
| 11 | Allocate large data sets from large pages | Three concurrent page sizes: 4 KB + any two of 64 KB / 1 MB / 16 MB. **SDK 16M-point FFT up to 3x faster on 16 MB pages.** |
| 12 | Keep synchronization variables in their own reservation block | Reservation granule = 128-byte cache line. Co-located non-atomic accesses cause inadvertent lost reservations. |
| 13 | Uniformly distribute memory bank accesses | **16 banks interleaved on cache-line boundaries; addresses 2 KB apart hit the same bank.** 16M FFT allocated real+imaginary on 16 MB boundaries used only 8 of 16 banks; **offsetting the imaginary array by 1 KB gave +25%.** |
| 14 | Stay on-chip | EIB >> system memory bandwidth. LS-to-LS DMA for SPE-to-SPE sharing; mailboxes/signals for small data + sync. |
| 15 | Avoid external scalars | LS is accessed a quadword at a time: scalar load = load + rotate-to-preferred-slot; scalar store = load, insert, store. **RC4: 256-byte state table expanded to 256 quadwords with the byte splatted across all 16 elements gave +86%.** |
| 16 | Exploit SIMD | Auto-vectorization rarely optimal; assembly daunting given 128 registers and issue rules; **intrinsics are the compromise**. |
| 17 | Understand the instruction set and issue rules | **Dual issue requires: no dependencies, operands available, even-addressed instruction (low 3 address bits = 000) is a pipe-0 op, odd-addressed (= 100) is a pipe-1 op, in pipe-0-then-pipe-1 order.** Full latency table in [§7.4](#74-latency-and-pipe-assignment). |
| 18 | Choose optimal SIMD strategy | Measured on curved PN-triangle subdivision. Vec-across one vertex at a time, unroll none/2/4: perf 1.0/1.26/1.54, CPI 1.10/1.04/0.90, dual-issue 9.1/12.6/18.5%, dep-stall 14.1/13.6/5.8%, regs 72/112/127. **Parallel-array, four independent triangles at a time - the winner: perf 1.70, CPI 0.99, dual 13.6%, dep-stall 4.7%, 113 regs, 512 B text.** Four subdivision vertices of one triangle: 1.34. |
| 19 | Unroll and pipeline loops | Constant trip count -> remove the loop. **Add extra local variables to break false dependencies or the compiler won't interleave the unrolled copies.** Transform-and-lighting, unroll 1/2/4/8: perf **1.0 / 1.52 / 1.73 / 1.66**; CPI 1.35/0.91/0.76/0.67; dual-issue **3.3 / 19.8 / 34.3 / 35.8%**; dep-stall **27.2 / 5.9 / 0.9 / 1.5%**; regs 78/103/128/128. **Note the regression at 8x - register-file exhaustion.** Software-pipelined (unroll 2/4): perf 1.82/1.83, dual-issue 36.7/47.8%, speedup vs non-pipelined 1.16x/1.08x. |
| 20 | Overlap data movement with computation | Double- or multi-buffer. **Unique DMA tag ID per buffer; fenced commands to order within a tag group; barrier commands to order within the queue.** |
| 21 | Eliminate or reduce branches | Mispredict costs **up to 18-19 cycles** and branches are scheduling barriers. Use `spu_sel`. Where you can't eliminate, reduce mispredicts via FDO or `__builtin_expect`. |
| 22 | Avoid integer multiplies | SPE has only a **16x16 multiplier**; a 32-bit int multiply costs **5 instructions**. Cast operands <16 bits to `unsigned short` before multiplying; **cast constants too**; keep array element sizes power-of-two. |
| 23 | Use offset pointers | SPE has **no load/store-with-update** form. Use d-form with small literal offsets from a base pointer. |
| 24 | Consider computing versus using pre-computed results | Lookup tables don't SIMDize and eat LS. Prefer recomputing. **(cellmark measured the opposite in one case - see [§10](#10-caveats-on-secondary-sources).)** |
| 25 | Design for limited local store | 256 KB for program + stack + local data + DMA buffers. Many of the above optimizations *increase* LS pressure. Reduce with code overlays / plugins. |

---

## 9. Per-paper notes

Only the papers with content not already folded into the sections above.

### 9.1 Techniques worth stealing

**Costigan & Schwabe - digit-slicing and non-integer radix.** Field elements stored as 20 coefficients at radix **2^12.75** (not 2^13), packed 4-per-register across 5 registers. The fractional radix costs some fixups (15 `shl` for multiply, 35 for squaring) but keeps all partial products in 32-bit lanes with no overflow check. Their squaring is only 20 cycles faster than multiplication despite needing 60 multiplies instead of 100, because the 244-cycle reduction dominates - Amdahl inside a single kernel. **GCC beat IBM XLC by 10% on this code.**

**Kistler (Linpack) - DMA bandwidth engineering via visitation order.** Traditional blocked DGEMM order transfers 4 blocks at the corner turns, demanding **17.9 GB/s aggregate with peaks to 23.8 GB/s** from 8 SPEs. **"Bounce" corner turns** (serpentine traversal of C) cap it at 3 blocks per step and let A and B use a rotating set of 3 buffers instead of full double buffering. **Sub-blocking** (128x128 LU block as a 2x2 grid of 64x64 sub-blocks, serpentine on C and B, **zigzag on A**) gets to **2 block transfers per time step, 11.9 GB/s steady state** - roughly half the naive memory pressure.

Their DGEMM inner kernel is `{m,n,k} = {4,8,4}` giving **64 even-pipe `dfnms` + 40 odd-pipe instructions per tile**, leaving ample odd slots for flow control. Loop control is by **two-level table lookup**: table 1 holds 128 B offsets into table 2; table 2 holds quadword entries with the A/B/C pointer addends **plus the loop branch target, so every iteration including the last is correctly predicted.**

Completion notification: each SPE writes **one byte at a unique offset in a shared doubleword** via a **fenced PUT** tagged with the final result buffer, so the fence preserves ordering without making the SPE wait; the PPE polls all 8 with **one atomic 8-byte load**.

**Kurzak - master/worker with LS effective addresses.** At thread creation the PPE passes the EA of a global control block holding global params, EAs of sync variables, and **the LS effective addresses of every SPE**, enabling direct LS-to-LS DMA. Each SPE then blocks on its inbound mailbox; the mailbox value is an integer BLAS opcode. Tile size **64x64 SP = 16 KB** chosen because that is the max single DMA, it balances all 16 memory banks, and 64x64 is a multiple of 128 B so every tile of a 128 B-aligned matrix is itself aligned.

**Level 2 BLAS had to be parallelized too** - counter-intuitive versus conventional multiprocessors, where parallelizing BLAS2 often slows things down: on Cell it was *"not only beneficial, but in most cases also necessary in order not to degrade the performance of the whole algorithm."*

**PPOPP07 - multiple code copies beat conditionals.** Keep separate compiled copies of a function (PPE version, serial-SPE version, parallel-SPE version) rather than selecting behaviour with conditionals: *"the use of multiple copies reduces the use of conditionals, which are very expensive on the SPEs"* - and to their own surprise, **the DMA cost of swapping the SPE code image was lower than the cost of the branches it replaced.** Also: **deliberate purposeful load imbalance**, giving the master SPE a larger share because workers must complete several DMAs before starting, auto-tuned by timing SPE idle periods.

**Stürmer - size the data structure backwards from the DMA granularity.** Patch size 8x8x8 chosen so a distribution-function line = 8 cells = exactly two SIMD vectors, and an 8-line plane = exactly two 128 B cache-line blocks. Branchless boundary handling via a bitfield per patch plus mask-generation and `select`, giving *"performance does not depend on the structure inside a patch"* - constant time regardless of geometry. Collision computes fake values for solid cells rather than branching around them, since **SIMD ops don't throw exceptions, so garbage lanes are free.**

**Bader (combinatorial) - SM-Threads.** The SPU has no hardware multithreading, so they hand-build a round-robin software context switch: each SPE owns s/p sublists grouped into b DMA-list transfers; issue a DMA list for one group, switch to the next, come back, then wait. Explicitly modelled on Cray MTA-2 latency-hiding-by-multithreading. Also: **`shufb` with a shuffle pattern fetched from a table** solves the overlapping byte-copy problem (LZ77 back-reference with <16-byte overlap), and **CRC32 via nibble-wise `shufb` table lookup** works because table lookups can be replaced with shuffles when the table is =<32 bytes.

They also **deliberately broke a scalar optimization to enable vectorization**: zlib computes each hash key incrementally from the previous one (cheap on a scalar machine but a **false serial dependency**); recomputing the hash from all 3 bytes every iteration does redundant work and wins overall.

**FFTC - chunk ownership that eliminates communication.** Input split into 2p chunks of N/2p; SPE *i* owns chunk *i* **and** chunk *i+p*. Those chunks sit exactly N/2 apart, which is the butterfly stride, so a stage needs **zero inter-SPE data movement** - only a barrier. They also duplicate the outer loop nest on the `NP < buffersize` predicate to remove a runtime branch from the inner loop, and hand- duplicate **stages 0 and 1** because vectorizing them requires `spu_shuffle()` on the *output* vector.

**Bader & Agarwal (DWT) - constant LS footprint by construction.** Pad every row so each row start is 128-byte aligned; split into column chunks whose width is a multiple of 128 B; each chunk's single row = one DMA = one compute unit. Consequences: every DMA is 128 B aligned and a multiple of 128 B; **LS footprint becomes constant, independent of image size**; loop trip counts become compile-time constant, letting gcc unroll and statically hint. The ragged remainder chunk goes to the PPE.

They **chose gcc over xlc because xlc's code was too large** to leave room for dynamic allocation. Fixed-point also **lost** to floating-point: `mpyh` 7, `mpyu` 7, `a` 2, `fm` 6 cycles, and no 4-byte integer multiply.

**Gschwind (editorial) and Hauser - block data layout.** *"bulk DMA transfers are most efficient on contiguous data residing in memory. Such a layout for a 2-D array is square block format."* In the Dresden matmul, `__USE_BDL__` is on by default and **replaces an entire branch-free unrolled DMA-list construction with a single contiguous 16 KB `mfc_get`.** Pre-swizzle host-side so the SPE does one flat DMA.

**icpp10 - a case where double buffering is wrong.** Removing double-buffering from the quick-sort stage made the *overall* sort faster: using the full 128 KB LS data region as one buffer instead of two 64 KB buffers made quick-sort slightly slower but merge-sort significantly faster, because it eliminated an entire parallel merge pass. The algorithm-level win from a bigger tile beat the latency-hiding win.

**samos11 - stride adjustment for bank conflicts.** *"adjust the stride of non-contiguous DMA arguments to avoid memory bank conflicts"* (citing the IBM Redbook ch. 4 p. 325). Also **expand scalar variables to vectors wherever possible, because a narrow store requires a read + scalar insert + write.** Their honest cost/benefit: unrolling and variable expansion were trivial; **branch elimination "requires significant effort for only minor performance improvement."**

**samos11 - head-of-line at the task-queue layer.** SPE task queues are FIFO, so a latency-critical entropy task gets stuck behind bulk tasks. Their fix is drastic: **run with exactly one slot per SPE queue**, accepting higher issue and stall time. Deeper queues (Q=4) measurably hurt.

### 9.2 Methodology worth stealing

**Report the distribution, not the winner.** Keller plots **ranked runtime curves for each individual run overlaid on the average**, which is what exposed that the ranking is noise-dominated. A single-run "best mapping" table would have been a fabrication. Jiménez-González publishes **min / max / median / average** over 10 runs, specifically to sample different logical-to-physical SPE mappings.

**k-best over many runs.** Khunjush: 20,000 repetitions per point, **reporting the minimum**, with the distribution kept alongside.

**Warm-up specifically for the TLB.** Both Saidi and Jiménez-González do a warm-up lap reading every memory location involved before any timing, explicitly *"in order to prevent TLB misses and page faults."* Saidi additionally allocates large pages to shrink the number of TLB entries needed.

**Synchronize DMA issue across SPEs.** Saidi synchronizes all SPEs at the start of a transfer burst so the p requests hit the interconnect simultaneously - this is what makes contention deterministic and measurable rather than a smear.

**Never spawn more threads than SPUs**, to eliminate context switching as a confound (Saidi).

**Constant work, varying footprint.** McIlroy fixes total method invocations at 3 M and varies only how many distinct method bodies they spread across, every body doing identical trivial work. Isolates instruction-fetch and overlay pressure with no confounder.

**Report a crossover, not a point.** McIlroy sweeps the write:read ratio and reports *the ratio at which the SPE stops winning* (10-15%). A crossover is far more robust to toolchain noise than an absolute ratio.

**Two-threaded PPE measurement.** Khunjush uses thread 1 to issue the DMA and thread 2 to spin on `Buffer[0]`, because the PPE's own issue path is 7.5 µs long and would swamp the measurement. He synchronizes PPE and SPE clocks via the direct problem-state mailbox and **quantifies his own sync error at 0.12-0.175 µs**.

**Decompose the latency.** Khunjush splits every measurement into DMA issue time / first-byte latency / data delivery / gap. cellmark reports only end-to-end.

**Report instructions issued alongside cycles.** Mao & Shen derive instructions-per-byte as well as cycles, which separates "did SIMD reduce work" from "did scheduling reduce stalls."

**Constant-time code as a noise floor.** Costigan's implementation is constant-time by construction, so cycle count is independent of input data - run-to-run spread is pure system noise and directly usable as a noise-floor estimate. Their three machines agreeing to 40 cycles in 697,000 is used as a self-validation signal.

**Ablate one feature and re-time.** RAxML's optimization ladder (see below) is the cleanest format in the collection: each row isolates one change on one input.

**Measure both sides and say which is which.** Hauser times the kernel with the SPE decrementer and the whole run with `gettimeofday` on the PPE, prints both plus theoretical peak plus an explicit accuracy caveat, and barriers all SPEs through the mailbox *before* starting the clock so thread creation is excluded. He also returns an **executed work-unit counter** rather than assuming work done - the same change cellmark made in v2.2.

**The DMA-deletion diagnostic** (Bader & Patel): delete all DMA commands while keeping the same SPU computation, and re-time. Large improvement -> DMA-bound, add buffering or a software cache. Little change -> compute-bound, SIMDize.

**Frequency-sensitivity as a bandwidth-bound classifier** (Williams): on SpMV, reducing DMA latency 10x gave only **+5%**, doubling the clock gave **+1%**, and halving it cost only **20%**. If halving effective compute rate costs far less than 50%, the kernel is bandwidth-bound. Emulate by padding the SPE inner loop with no-ops.

**Derive the serial fraction from the 2-way point** (Vishwas): from a measured 2-SPE speedup of 1.97, solve `x + (1-x)/2 = 1/1.97` -> serial fraction **0.015228**, predicting a 16-SPE bound of 13.0 against an achieved 12.8. Then check the 6-way point against it.

**Compare against a genuinely optimized baseline** (Lundberg): the gap between his optimized and unoptimized x86 reference was **>10x**. Any Cell-vs-x86 speedup quoted against a naive scalar baseline is inflated by roughly that factor.

**Single-user mode, all daemons off** (icpp10), to minimize OS noise.

### 9.3 The RAxML optimization ladder

The clearest ablation study in the collection. `42_SC` input, seconds, lower is better.

| Stage (cumulative) | 1 worker, 1 bootstrap | 2 workers, 32 bs |
|---|---|---|
| Whole app on PPE (baseline) | 36.9 | 824 |
| `newview()` offloaded to 1 SPE, unoptimized | **106.37** | 1836.6 |
| + SDK `exp()` replaces libm `exp()` | 62.8 | 1138.5 |
| + float-to-int cast & vectorize the `if()` | 49.3 | 917.09 |
| + double buffering (2 KB transfers) | 47 | 884.47 |
| + vectorize the two FP loops | 40.9 | 800.9 |
| + comms via memory/LS, not mailboxes | 39.9 | 712.2 |
| + offload `makenewz()` and `evaluate()` too | 27.7 | 444.87 |
| MGPS dynamic multi-grain scheduler (8 SPEs) | **17.6** | 167.57 |

Per-step deltas: SDK `exp()` **-37..41%**; cast+vectorize conditionals **-19..21%**; double buffering **-4..5%**; FP vectorization **-9..13%**; memory-vs-mailbox comms **-2..11%** (grows with SPE count); offloading two more functions **-31..38%**; scheduler **-36..63%**.

**Naive offload is a 2.9x regression** (36.9 -> 106.37 s).

Two supporting measurements: `exp()` was called ~150x per `newview()` invocation and was a tiny fraction of the 25,554 FP ops, yet consumed **50% of SPE time** before replacement. The 8-condition `if()` (4x `ABS()` + 4 double compares) consumed **45% of `newview()` time**; after the integer-cast rewrite, **6%** - and almost all of that time was *evaluating the condition*, not the body.

The transformation itself is worth having: under IEEE 754, positive floats and doubles are lexicographically ordered as sign-magnitude integers. Clear the sign bit with `spu_and` (no branch, replaces `ABS()`), reinterpret as `unsigned long long`, and compare with integer intrinsics. The compiler auto-optimizes an integer branch into a branchless select but does **not** do so for the double-precision form.

### 9.4 Mixed-precision iterative refinement (Kurzak & Dongarra)

Genuinely interesting on PS3 because the **14:1 SP:DP ratio is the entire premise**.

1. `A(32), b(32) <- A, b` (DP to SP conversion)
2. `L,U,P <- SGETRF(A(32))` - LU with partial pivoting, **entirely single precision**
3. `x(1) <- SGETRS(L,U,P,b(32))` promoted to DP
4. Repeat: `r <- b - A*x` **in DP using the original DP matrix**; `r(32) <- r`; `z(32) <- SGETRS(L,U,P,r(32))` **in SP reusing the existing factors**; `z <- z(32)`; `x <- x + z`
5. Until the three HPL scaled residuals are O(1)

**Every O(n³) operation is SP; every DP operation is at most O(n²).** The factorization is never redone. Measured: **4 refinement iterations to O(10⁻¹⁴) backward error**, **9.9x over pure DP** (against a theoretical ceiling of 14), 84 GFLOPS effective at N=3712 on a 2.4 GHz chip.

Storage is 1.5x DP minimum, and PS3 memory caps N near **1500-2000** - which is exactly where Kurzak says panel factorization cost prevents good performance. **The reduced form is the sensible one**: bench the SP vs DP GEMM throughput ratio on 1 and 6 SPEs to test the 14:1 prediction directly, and optionally a modest-N solve reporting iterations-to-convergence and speedup over pure DP.

### 9.5 Crypto throughput (NPS, hand-written SPU assembly)

Per-SPU figures, which transfer to a PS3 exactly.

| Workload | Config | Gb/s | **cycles/byte @3.2 GHz** | IBM's published |
|---|---|---|---|---|
| MD5 | 1 SPU, 1 file | 2.544 | 10.06 | 2.448 |
| SHA-1 | 1 SPU, 1 file | 2.604 | 9.83 | 2.116 |
| SHA-256 | 1 SPU, 1 file | 1.392 | **18.39** | 0.854 |
| SHA-1 | 2 SPU pipelined | 3.352 | 7.64 | - |
| MD5 | 1 SPU, 4 lanes | 10.116 | 2.53 | - |
| SHA-1 | 1 SPU, 4 lanes | 7.335 | 3.49 | - |
| SHA-256 | 1 SPU, 4 lanes | 3.403 | **7.52** | - |
| AES-128 CTR | 1 SPU | 2.071 | **12.36** | - |
| AES-192 / 256 CTR | 1 SPU | 1.722 / 1.474 | 14.86 / 17.36 | - |
| AES-128 ECB enc | 1 SPU | 2.092 | 12.24 | 2.059 |
| AES-128 CBC enc | 1 SPU | 1.191 | 21.5 | 0.795 |

Aggregate per chip at 8 SPEs: SHA-256 **3,398.4 MB/s**; MD5 **10,032.0**; SHA-1 **7,296.0**. Scaled linearly to 6 SPEs (independent streams, compute-bound, far under XDR): SHA-256 ~2,552 MB/s; MD5 ~7,524; SHA-1 ~5,472; AES-128 CTR ~1,553 MB/s.

**AES**: 128-bit block == 128-bit register. ShiftRows and AddRoundKey operate on the register as one 128-bit quantity; MixColumns as four 32-bit words; SubBytes as sixteen bytes via SIMD table lookup. **The classical T-table approach was slower than the byte-SIMD approach.** Round loop not unrolled; the outer block loop partially unrolled to **4 blocks** - a chain-depth fix, not a SIMD-width fix. CTR and ECB parallelize across blocks; **CBC does not**, and is their slowest mode.

**Hashes**: round loop fully unrolled (all 64 rounds for SHA-256). Two mutually exclusive modes -
**4-lane across independent streams** (max throughput) and **within-one-stream** (message schedule 4
rounds at a time). Two-SPE pipelining for a single stream: SPE0 precomputes the message schedule and
pre-adds round constants, turning 4 KB of input into a 16 KB table pulled by SPE1 via DMA Get.

**Pipe rebalancing, measured**: *"when hashing a single file using SHA-256, it was possible to replace some of the word rotations ('even' instructions) with quad-word rotations ('odd' instructions), by keeping all four words of each register identical."* Identical computation, work migrated between pipes, everything else held constant.

The 4-lane mode gives SHA-256 only **2.45x** over the single-file SIMD version (18.39 -> 7.52 cycles/byte), not 4x, because the single-file version already had 4-wide message-schedule SIMD. **The remaining gain is entirely chain depth.**

---

## 10. Caveats on secondary sources

Points where a source is wrong, internally inconsistent, or says something narrower than it appears to. Recorded so a number is not quoted outside the conditions that produced it.

### 10.1 Brokenshire Tip 3's FMA latencies are SPU figures, not PPE

Tip 3 sits under a PPE heading but its numbers - 4-way SIMD SP FMA issuing every cycle at latency 6, 2-way SIMD DP FMA every 7 cycles at latency 13 - are SPU figures. The PPE has no 2-way DP SIMD unit, and `vmaddfp` is **12 cycles** (PPE-UM Table 10-2). The DP figures match the SPU exactly, including the 7-cycle cadence in [§4.4](#44-compute-peaks).

### 10.2 The SPU branch mispredict figure depends on what is counted

Brokenshire gives 18-19 cycles, Eichenberger and Isaza 18, RAxML ~20. cellmark measures **13**. These reconcile: the SPE Users Manual specifies a 17-18 cycle flush from branch resolution, and 30 - 17 = 13 is the portion not overlapped with the loop body. A measured value anywhere in 13-20 is consistent with the record depending on the counting convention.

### 10.3 Tip 24 is a pipe-balance question, not a universal rule

Brokenshire Tip 24 recommends recomputation over lookup tables. The opposite holds when the table load lands on an idle pipe: cellmark's FFT gained 5% (304 -> 319 Mpts) by *adding* a 16 KB pre-splatted twiddle table, because computing the twiddles instead cost an odd-pipe load and an odd-pipe `shufb` in an already odd-pipe-bound loop. The general form is: do not tabulate what can be computed on the *idle* pipe.

### 10.4 Branch-target alignment predicts opposite signs on the two cores

Eichenberger requires SPU branch targets aligned to a 16-instruction (64-byte) boundary, because only one fetch buffer is valid after a correctly hinted branch ([§7.3](#73-instruction-fetch-starvation)). cellmark measured a reproducible **32% L1-bandwidth loss** from adding `.balign 16` before a **PPE** loop label. Different cores, so both can hold; the SPU side is unmeasured directly.

An incidental measurement supports Eichenberger on the SPU side. Linking the `fabric.ifetch` kernels into the same SPU image as `fabric.branch` shifted the branch kernel's address, and the measured **hinted** cost moved from 17.0 to 19.0 cyc/iter while the unhinted cost stayed at 29-30 - a 12% change in a figure that otherwise repeats to ~0.3%. Splitting them into separate images restored 17.0 exactly. Hint effectiveness therefore depends on where the hint and its target sit relative to 128-byte fetch lines, not only on their separation, which is why the two probes are built as separate SPU images.

### 10.5 FFT reference regimes are not interchangeable

FFTC's 18.6 GFLOP/s is radix-2 DIF, out-of-place, **main memory in and out** with DMA and barrier overhead included, on 8 SPEs, at 9.1% of SP peak, using canonical 5 N log2 N FLOPs, and scaling only ~4x from 1 to 8 SPEs. cellmark's FFT is **LS-resident** - data is generated in local store and only parameters and results cross the bus - so it sits in Cico et al.'s regime (22.1 GFLOP/s single-SPE, which Bader flags as an estimate excluding main-memory overhead), not FFTC's. The two numbers are not comparable.

Spiral additionally uses a normalized "pseudo Gflop/s" with a nominal op count fixed by problem size, the opposite convention to cellmark's executed-only metric. Both are defensible; they answer different questions.

### 10.6 Individual numbers that do not survive scrutiny

- **Mercury's FFT table** - a 2-page HPEC extended abstract claiming **170.7 GFLOPS = 83% of SP peak** for a 1K FFT. Every other published Cell FFT result is 5-9x lower. No flop convention, no SPE count, no precision statement; measured at 2.4/3.0 GHz and arithmetically scaled to 3.2.
- **Johnson's EIB figures** - states 256 GB/s peak and 153.6 GB/s sustainable. The correct figure is **204.8 GB/s**. His DMA and power measurements are sound; the EIB numbers are not.
- **Saidi's per-byte cost at 8 SPEs** (7.22 cycles/byte) - inconsistent with his own model's 1.76, and from a simulator modelling DDR2 rather than XDR.
- **Lubeck's DP issue penalty** - the paper gives three values (6 cycles in one section, 7 in another, 8 in Table 1's arithmetic). Only the 8 is load-bearing, which makes his "% of best" figures 12.5% more pessimistic than the true cadence. The 7-cycle figure is correct and Kurzak's independent description matches it.
- **Hauser's scalar-to-SIMD 28.7x** - different problem sizes and layouts between the two measurements.
- **Ahmed's 160 ns SPE context switch** (SPENK) - a 4-tick measurement on an instrument with a 1-tick quantization floor, so it carries at least 25% error and is a bound rather than a measurement. The underlying claim that one SPU decrementer tick = 128 core cycles = 40 ns implies a 25 MHz decrementer, contradicting the PS3's measured 79.8 MHz ([§4.5](#45-latency-timing-and-os-costs)).
- **McIlroy's absolute ratios** - measured through a non-optimising JIT on a 256 MB PS3 with swap on video RAM and a PPE-only stop-the-world GC. Lower bounds on both cores' potential, not comparable to hand-tuned assembly.
- **Lundberg's 6.45x blocking result** - the author states the code still contains an unresolved DMA-alignment bug producing inaccurate results for certain pivot locations.

## 11. Experiments the literature supports

Measurements with a published anchor that cellmark has not yet made. Those already made are in
[§5](#5-ps3-native-reference-measurements).

**MFC and DMA**

- **Tag-status separation.** Placing 35 or more cycles of work between the MFC Tag Update write and the Tag Status read removes a 48-cycle stall per completion wait. Measured cost in cellmark's shared ring kernel: **6.7%** ([§4.2](#42-dma-and-mfc)). That kernel is used by `dma.get`, `dma.put`, the size sweep and the whole `fabric` suite, so changing it moves already-published numbers.
- **Queue-depth axis** crossed with the existing size sweep: blocking, 2, 4, 8, 16, 32, non-blocking. Separates size-limited from queue-limited. Anchors: Kistler's batching table ([§6.3](#63-batching-payoff-kistler-8-spe-board)), saturation at 4 outstanding with 4.1x at 8 buffers, hard limit 16 per SPE.
- **Coherent vs non-coherent DMA.** Ainsworth & Pinkston's model predicts a **24-CPU-cycle delta** on otherwise identical transfers. Their paper has no hardware and lists running it on a PS3 as future work.
- **Channel interleaving.** Sequential vs 128 B-alternating vs randomized 128 B-aligned list-DMA reads, single SPE. Anchor: **6 to 10 GB/s** (Heman, PS3).
- **Uniform-random collective.** Kistler's worst case, **80 GB/s = 39% of peak at 8 SPEs**, brackets cellmark's EIB cluster from below.
- **LS-DMA vs SIMD copy crossover.** Anchor: crossover between 256 B and 1 KB, DMA 5.7x faster at 16 KB (Khunjush, PS3).
- **Mailbox path cost.** libspe **5.69 us** against direct MMIO problem-state **0.279 us** (Khunjush, PS3, Linux). The GameOS equivalent path has not been established.

**SPU issue and fetch**

- **Dual-issue parity penalty.** Identical instruction stream, deliberately parity-misaligned. No paper in the collection measures this numerically. `fabric.ifetch`'s dual body confirms correct parity issues at 0.758 cyc/insn ([§7.3](#73-instruction-fetch-starvation)); the misaligned counterpart is untested.
- **Even/odd pipe rebalancing.** Word `rot` (even) against lane-splatted quadword rotate (odd), identical results.
- **Inter-SPE tree barrier.** Anchor: **~3,200 cycles** for 2 log2(8) mailbox stages against **20 us** PPE-mediated (FFTC).

**Scored kernels**

- **AES-128 CTR** (odd-pipe / `shufb`), anchor **12.36 cycles/byte per SPE**; **SHA-256** 4-lane (**7.52**) and single-stream (**18.39**), the pair differing only in chain depth. FIPS-fixed algorithms leave no algorithmic freedom to move the number, and the anchors are per-SPU.
- **SP vs DP GEMM throughput ratio** at 1 and 6 SPEs, testing the 14:1 prediction directly.
- **Float-compare vs integer-compare branch.** Anchor: 45% to 6% of function time (RAxML).

**Validation**

- **Hackenberg's matmul** is a known-good 97.9%-of-peak SPU assembly kernel with a published
  instruction census; deviation from 8 flops/cycle indicates instrumentation error rather than
  algorithm ([§4.4](#44-compute-peaks)).

**Unmeasured anywhere in the collection**

- **Sustained thermal and clock stability.** No paper instruments temperature, runs a long-duration
  stability test, or checks clock drift under load.

## 12. Sources

All files referenced are in `docs/cell_performance_misc/` unless noted. Identities, venues, and
hardware provenance are tabulated in [§2](#2-paper-provenance-table).

External:

- [Maximizing the power of the Cell Broadband Engine: 25 tips to optimal application performance](https://arcb.csc.ncsu.edu/~mueller/cluster/ps3/25tips.pdf) - Brokenshire, IBM developerWorks, 2006.
- [RipleyTom/SpuTest](https://github.com/RipleyTom/SpuTest) - an independently written SPU performance
  suite (`task_put.c`, `test_block.c`, `test_mfc64.c`) aimed at emulator accuracy. Its PUT tests are
  written to be *"more accurate of real PS3 usage with changing values and less contention"*, which is a
  methodology critique aimed squarely at benchmarks cellmark already has. Not yet cross-checked.

Papers, with links (these are the entries formerly listed in the project README):

- **Catherine H. Crawford, Paul Henning, Michael Kistler, Cornell Wright** - [Accelerating Computing with the Cell Broadband Engine Processor](https://dl.acm.org/doi/10.1145/1366230.1366234)
- **Michael Kistler, Michael Perrone, Fabrizio Petrini** - [CELL MULTIPROCESSOR COMMUNICATION NETWORK: BUILT FOR SPEED](https://users.cecs.anu.edu.au/~Alistair.Rendell/hons09/ieeemicro-cell.pdf)
- **David A. Bader, Virat Agarwal, Seunghwa Kang** - [Computing discrete transforms on the Cell Broadband Engine](https://davidbader.net/publication/2009-bak/2009-bak.pdf)
- **Farshad Khunjush, Nikitas J. Dimopoulos** - [Extended Characterization of DMA Transfers on the Cell BE Processor](https://ieeexplore.ieee.org/document/4536190)
- **David A. Bader, Virat Agarwal** - [FFTC: Fastest Fourier Transform for the IBM Cell Broadband Engine](https://davidbader.net/publication/2007-ba/2007-ba.pdf) and [source code](https://github.com/Bader-Research/CellBuzz/tree/main/fft)
- **David A. Bader , Virat Agarwal, Kamesh Madduri, Seunghwa Kang** - [High performance combinatorial algorithm design on the Cell Broadband Engine processor](https://davidbader.net/publication/2007-bamk/2007-bamk.pdf)
- **David A. Bader, Sulabh Patel** - [High Performance MPEG-2 Software Decoder on the Cell Broadband Engine](https://ieeexplore.ieee.org/document/4536234) and [source code](https://github.com/Bader-Research/CellBuzz/tree/main/mpeg2)
- **Olaf Lubeck, Michael Lang, Ram Srinivasan, Greg Johnson** - [Implementation and performance modeling of deterministic particle transport (Sweep3D) on the IBM Cell/B.E.](https://dl.acm.org/doi/abs/10.1155/2009/784153)
- **Jakub Kurzak, Jack Dongarra** - [Implementation of the Mixed-Precision High Performance LINPACK Benchmark on the CELL Processor](https://www.netlib.org/lapack/lawnspdf/lawn177.pdf)
- **Arnd Bergmann** - [Linux on Cell Broadband Engine status update](https://www.kernel.org/doc/ols/2007/ols2007v1-pages-21-28.pdf)
- **Daniel A. Brokenshire** - [Maximizing the power of the Cell Broadband Engine processor: 25 tips to optimal application performance](https://arcb.csc.ncsu.edu/~mueller/cluster/ps3/25tips.pdf)
- **David A. Bader, Seunghwa Kang** - [Optimizing JPEG2000 Still Image Encoding on the Cell Broadband Engine](https://ieeexplore.ieee.org/document/4625836) and [source code](https://github.com/Bader-Research/CellBuzz/tree/main/jpeg2000)
- **Daniel Jiménez-González Xavier Martorell, Alex Ramírez** - [Performance Analysis of Cell Broadband Engine for High Memory Bandwidth Applications](https://ieeexplore.ieee.org/document/4211037)
- **Luke Cico, Robert Cooper, Jon Greene, Michael Pepe** - [Performance Benchmarks and Programmability of the IBM/Sony/Toshiba Cell Broadband Engine Processor](https://archive.ll.mit.edu/HPEC/agendas/proc06/Day3/05_Cico_Pres.pdf)
- **Jacob Johnson** - [POWER EFFICIENCY AND SCALING OF THE CELL BROADBAND ENGINE](https://etda.libraries.psu.edu/files/final_submissions/2582)
- **Hauser, Jochem H., Cambier Jean-Luc, Surampudi Surya, Gollnick Torsten** - [Programming the IBM Cell Broadband Engine a general parallelization strategy](https://apps.dtic.mil/sti/pdfs/ADA525908.pdf)
- **Filip Blagojevic, Alexandros Stamatakis, Christos D. Antonopoulos, Dimitrios S. Nikolopoulos** - [RAxML-Cell: Parallel Phylogenetic Tree Inference on the Cell Broadband Engine](https://ieeexplore.ieee.org/document/4227995)
- **Pieter Bellens, Josep M. Perez, Felipe Cabarcas, Alex Ramirez, Rosa M. Badia, Jesus Labarta** - [CellSs: Scheduling techniques to better exploit memory hierarchy](https://dl.acm.org/doi/abs/10.1155/2009/561672)
- **Michael Gschwind, Fred G. Gustavson, Jan Prins** - [High Performance Computing with the Cell Broadband Engine](https://dl.acm.org/doi/10.1155/2009/979236)
- **Michael Kistler, John Gunnels, Daniel Brokenshire, Brad Benton** - [Programming the Linpack benchmark for the IBM PowerXCell 8i processor](https://dl.acm.org/doi/10.1155/2009/401691)
- **B.C. Vishwas, Abhishek Gadia and Mainak Chaudhuri** - [Implementing a parallel matrix factorization library on the cell broadband engine](https://dl.acm.org/doi/abs/10.1155/2009/710321)
- **Michael Gschwind** - [The Cell Broadband Engine: Exploiting Multiple Levels of Parallelism in a Chip Multiprocessor](https://courses.grainger.illinois.edu/ece511/fa2008/papers/cell.pdf)
- **Samuel Williams, John Shalf, Leonid Oliker, Shoaib Kamil, Parry Husbands, Katherine Yelick** - [The potential of the cell processor for scientific computing](https://dl.acm.org/doi/10.1145/1128022.1128027)
- **Sándor Héman, Niels Nes, Marcin Zukowski, Peter Boncz** - [Vectorized Data Processing on the Cell Broadband Engine](https://ir.cwi.nl/pub/12426/12426B.pdf)
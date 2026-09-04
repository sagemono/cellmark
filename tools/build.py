#!/usr/bin/env python3
"""
cellmark build driver

Usage:
    python tools/build.py                 # retail variant (default)
    python tools/build.py retail
    python tools/build.py decr            # DECR variant (libperf linked)
    python tools/build.py clean           # delete build artifacts
    python tools/build.py spu_stress      # rebuild just one SPU bench
    python tools/build.py ppu             # rebuild PPU only (assumes SPU obj exist)

Outputs land in build/:
    build/cellmark.elf
    build/cellmark.self            (retail variant only, fself)
    build/spu_elfs/<bench>.elf
    build/obj/spu_<bench>.ppu.o
    build/obj/cellmark_decr.elf    (decr variant)
"""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

PROJECT_ROOT = Path(__file__).resolve().parent.parent
BUILD_DIR    = PROJECT_ROOT / 'build'
OBJ_DIR      = BUILD_DIR / 'obj'
SPU_ELF_DIR  = BUILD_DIR / 'spu_elfs'

def _normalize_path(s: str) -> str:
    if len(s) >= 3 and s[0] == '/' and s[2] == '/' and s[1].isalpha():
        return s[1] + ':/' + s[3:]
    return s


CELL_SDK   = Path(_normalize_path(os.environ.get('CELL_SDK', r'C:\usr\local\cell')))
CELL_HOST  = CELL_SDK / 'host-win32'
PPU_CC     = CELL_HOST / 'ppu' / 'bin' / 'ppu-lv2-gcc.exe'
PPU_OBJCOPY= CELL_HOST / 'ppu' / 'bin' / 'ppu-lv2-objcopy.exe'
PPU_NM     = CELL_HOST / 'ppu' / 'bin' / 'ppu-lv2-nm.exe'
SPU_CC     = CELL_HOST / 'spu' / 'bin' / 'spu-lv2-gcc.exe'
SCE_CGC    = CELL_HOST / 'Cg' / 'bin' / 'sce-cgc.exe'
PPU_TARGET = CELL_SDK / 'target' / 'ppu'
SPU_TARGET = CELL_SDK / 'target' / 'spu'
DBGFONT_LIB= PPU_TARGET / 'lib' / 'libdbgfont_gcm.a'

INCLUDE_DIR = PROJECT_ROOT / 'include'
PPU_INCLUDE = PROJECT_ROOT / 'ppu'
ENGINE_DIR  = PROJECT_ROOT / 'engine'
BENCHES_DIR = PROJECT_ROOT / 'benches'
SHARED_SPU  = ENGINE_DIR / 'spu_shared'

def find_make_fself() -> Path | None:
    for name in ('make_fself.exe', 'make_fself_npdrm.exe'):
        candidate = CELL_HOST / 'bin' / name
        if candidate.exists():
            return candidate
    return None

SPU_BENCHES: dict[str, list[str]] = {
    'stress':  ['benches/cell/spu/spu_stress.c',
                'benches/cell/spu/spu_memtest.c',
                'benches/cell/spu/spu_fma_kernel.spu',
                'benches/cell/spu/spu_dp_fma_kernel.spu',
                'benches/cell/spu/spu_int_kernel.spu',
                'benches/cell/spu/spu_recip_kernel.spu',
                'benches/cell/spu/spu_shuf_kernel.spu',
                'benches/cell/spu/spu_byte_kernel.spu',
                'benches/cell/spu/spu_sfx_kernel.spu',
                'engine/spu_shared/spu_dual_kernel.spu'],
    'dma':     ['benches/dma/spu_dma_main.c',
                'engine/spu_shared/spu_dma_kernel.c'],
    'eib':     ['benches/eib/spu_eib_main.c',
                'engine/spu_shared/spu_dma_kernel.c'],
    'atomic':  ['benches/atomic/spu_atomic_main.c'],
    'mbox':    ['benches/mbox/spu_mbox_main.c'],
    'branch':  ['benches/branch/spu_branch_main.c',
                'benches/branch/spu_branch_kernel.spu'],
    'ifetch':  ['benches/branch/spu_ifetch_main.c',
                'benches/branch/spu_ifetch_kernel.spu'],
    'pi':      ['benches/pi/spu_pi_main.c',
                'benches/pi/spu_pi_kernel.c'],
    'fft':     ['benches/fft/spu_fft_main.c',
                'benches/fft/spu_fft_kernel.c'],
    'nbody':   ['benches/nbody/spu_nbody_main.c',
                'benches/nbody/spu_nbody_kernel.c'],
    'burn':    ['benches/burn/spu_burn_main.c',
                'engine/spu_shared/spu_dual_kernel.spu'],
    'mandelbrot':['benches/mandelbrot/spu_mandelbrot_main.c'],
    'kleinian':['benches/kleinian/spu_kleinian_main.c'],
}

CG_SHADERS: dict[str, list[str]] = {
    'mandelbrot_rsx': ['benches/mandelbrot_rsx/mandelbrot_vp.cg',
                       'benches/mandelbrot_rsx/mandelbrot_fp.cg',
                       'benches/mandelbrot_rsx/mandelbrot_fixed_fp.cg'],
    'kleinian_rsx':   ['benches/kleinian/klein_post_vp.cg',
                       'benches/kleinian/klein_post_fp.cg',
                       'benches/kleinian/klein_pre8_fp.cg',
                       'benches/kleinian/klein_pre11_fp.cg'],
}

PPU_SOURCES: list[str] = [
    'ppu/main.c',
    'engine/cellmark_engine.c',
    'engine/bench_modules.c',
    'engine/bench_registry.c',
    'engine/autobench.c',
    'engine/gcm.c', 'engine/spu.c', 'engine/render.c',
    'engine/pmu.c', 'engine/cell_pmu.c', 'engine/sysmon.c',
    'benches/cell/render_cell.c',
    'benches/ppe/ppe_benchmarks.c',  'benches/ppe/render_ppe.c',
    'benches/disk/disk_benchmark.c', 'benches/disk/render_disk.c',
    'benches/dma/dma_benchmark.c',   'benches/dma/render_dma.c',
    'benches/eib/eib_benchmark.c',   'benches/eib/render_eib.c',
    'benches/atomic/atomic_benchmark.c',
    'benches/mbox/mbox_benchmark.c',
    'benches/branch/branch_benchmark.c',
    'benches/pi/pi_benchmark.c',
    'benches/pi/spu_pi_kernel.c',    # cross-compiled for PPU self-test
    'benches/fft/fft_benchmark.c',
    'benches/nbody/nbody_benchmark.c',
    'benches/workload/render_workload.c',
    'benches/burn/burn_benchmark.c', 'benches/burn/render_burn.c',
    'benches/mandelbrot/mandelbrot_benchmark.c',
    'benches/mandelbrot/render_mandelbrot.c',
    'benches/mandelbrot_rsx/mandelbrot_rsx_benchmark.c',
    'benches/mandelbrot_rsx/render_mandelbrot_rsx.c',
    'benches/kleinian/kleinian_benchmark.c',
    'benches/kleinian/render_kleinian.c',
    'benches/kleinian/kleinian_rsx.c',
]

PPU_LIBS_RETAIL = [
    '-lgcm_cmdasm', '-lgcm_sys_stub', '-lsysutil_stub',
    '-lsysmodule_stub', '-lio_stub', '-lfs_stub', '-lm',
]

PPU_LIBS_DECR_EXTRA = ['-lperf']

PPU_CFLAGS_BASE = [
    '-W', '-Wall', '-O3', '-g',
    '-m64', '-maltivec', '-mfused-madd', '-funroll-loops',
]
SPU_CFLAGS_BASE = ['-W', '-Wall', '-O3', '-g', '-funroll-loops']

SPU_CFLAGS_OVERRIDES: dict[str, list[str]] = {
    'stress': ['-W', '-Wall', '-O3', '-g', '-funroll-loops'],
}

SPU_LIBS: dict[str, list[str]] = {
    'fft': ['-lm'],
    'kleinian': ['-lm'],
}

class BuildError(Exception):
    pass


def info(msg: str) -> None:
    print(f'[build] {msg}', flush=True)


def warn(msg: str) -> None:
    print(f'[build] WARNING: {msg}', file=sys.stderr, flush=True)


def fail(msg: str) -> 'NoReturn':
    print(f'[build] ERROR: {msg}', file=sys.stderr, flush=True)
    sys.exit(1)


def run(cmd: list[str | os.PathLike], cwd: Path | None = None) -> None:
    str_cmd = [str(c) for c in cmd]
    echo = str_cmd[0]
    if len(str_cmd) > 1:
        echo += ' ' + ' '.join(
            Path(a).name if Path(a).is_absolute() else a for a in str_cmd[1:]
        )
    if len(echo) > 200:
        echo = echo[:200] + ' ...'
    print(f'  $ {echo}', flush=True)
    try:
        subprocess.run(str_cmd, cwd=cwd, check=True)
    except subprocess.CalledProcessError as e:
        raise BuildError(f'command failed (exit {e.returncode}): {str_cmd[0]}')


def ensure_dir(p: Path) -> None:
    p.mkdir(parents=True, exist_ok=True)


def sanity_check_toolchain() -> None:
    for path, label in [
        (PPU_CC, 'PPU compiler'),
        (SPU_CC, 'SPU compiler'),
        (PPU_OBJCOPY, 'PPU objcopy'),
        (INCLUDE_DIR / 'stress_common.h', 'stress_common.h'),
    ]:
        if not Path(path).exists():
            fail(f'{label} not found at {path}')

def spu_source_args(sources: list[str]) -> list[str | os.PathLike]:
    args: list[str | os.PathLike] = []
    for s in sources:
        path = PROJECT_ROOT / s
        if path.suffix == '.spu':
            args += ['-x', 'assembler-with-cpp', path, '-x', 'none']
        else:
            args.append(path)
    return args


def build_spu_bench(name: str, sources: list[str], build_define: list[str]) -> Path:
    info(f'SPU build: {name} ({len(sources)} source{"s" if len(sources)!=1 else ""})')
    out_elf = SPU_ELF_DIR / f'{name}.elf'
    flags = SPU_CFLAGS_OVERRIDES.get(name, SPU_CFLAGS_BASE)
    extra_libs = SPU_LIBS.get(name, [])
    spu_includes = sorted({f'-I{(PROJECT_ROOT / s).parent}' for s in sources})
    cmd: list[str | os.PathLike] = [
        SPU_CC, *flags, *build_define,
        f'-I{SPU_TARGET / "include"}',
        f'-I{INCLUDE_DIR}',
        f'-I{ENGINE_DIR}',     # pmu.h etc. are now in engine/
        f'-I{SHARED_SPU}',
        *spu_includes,
        '-o', out_elf,
        *spu_source_args(sources),
        *extra_libs,
    ]
    run(cmd)
    return out_elf


def embed_spu_elf(name: str, elf_path: Path) -> Path:
    info(f'EMBED: {name}')
    embed_input = OBJ_DIR / f'spu_{name}.elf'
    embed_output = OBJ_DIR / f'spu_{name}.ppu.o'
    shutil.copyfile(elf_path, embed_input)

    cmd: list[str | os.PathLike] = [
        PPU_OBJCOPY,
        '-I', 'binary',
        '-O', 'elf64-powerpc-celloslv2',
        '-B', 'powerpc:common64',
        embed_input.name,
        embed_output.name,
    ]
    run(cmd, cwd=OBJ_DIR)

    # dump symbols for visibility, matching old build.bat output
    try:
        result = subprocess.run([str(PPU_NM), str(embed_output)], capture_output=True, text=True, check=True)
        for line in result.stdout.splitlines():
            print(f'    {line}')
    except (subprocess.CalledProcessError, FileNotFoundError):
        pass

    embed_input.unlink(missing_ok=True)
    return embed_output


def build_all_spu(build_define: list[str]) -> dict[str, Path]:
    embedded: dict[str, Path] = {}
    for name, sources in SPU_BENCHES.items():
        elf = build_spu_bench(name, sources, build_define)
        embedded[name] = embed_spu_elf(name, elf)
    return embedded


SHADER_DIR = lambda: BUILD_DIR / 'shaders'


def build_cg_shader(src: str) -> Path:
    src_path = PROJECT_ROOT / src
    stem = src_path.stem
    if stem.endswith('_vp'):
        profile, ext = 'sce_vp_rsx', '.vpo'
    elif stem.endswith('_fp'):
        profile, ext = 'sce_fp_rsx', '.fpo'
    else:
        fail(f'Cg source {src} must end in _vp.cg or _fp.cg')
    out_dir = SHADER_DIR()
    ensure_dir(out_dir)
    out_bin = out_dir / f'{stem}{ext}'
    info(f'CG compile: {stem}{ext}')
    run([SCE_CGC, '-profile', profile, '-O3', '-o', out_bin, src_path])
    return out_bin


def embed_cg_shader(bench_name: str, bin_path: Path) -> Path:
    info(f'EMBED CG: {bin_path.name}')
    embed_input = OBJ_DIR / bin_path.name
    embed_output = OBJ_DIR / f'{bin_path.stem}_{bin_path.suffix.lstrip(".")}.ppu.o'
    shutil.copyfile(bin_path, embed_input)

    cmd: list[str | os.PathLike] = [
        PPU_OBJCOPY,
        '-I', 'binary',
        '-O', 'elf64-powerpc-celloslv2',
        '-B', 'powerpc:common64',
        embed_input.name,
        embed_output.name,
    ]
    run(cmd, cwd=OBJ_DIR)

    try:
        result = subprocess.run([str(PPU_NM), str(embed_output)], capture_output=True, text=True, check=True)
        for line in result.stdout.splitlines():
            print(f'    {line}')
    except (subprocess.CalledProcessError, FileNotFoundError):
        pass

    embed_input.unlink(missing_ok=True)
    return embed_output


def build_all_cg() -> dict[str, list[Path]]:
    if not SCE_CGC.exists():
        warn(f'sce-cgc not found at {SCE_CGC}; skipping shader builds')
        return {}
    embedded: dict[str, list[Path]] = {}
    for bench_name, sources in CG_SHADERS.items():
        outs = []
        for src in sources:
            bin_path = build_cg_shader(src)
            outs.append(embed_cg_shader(bench_name, bin_path))
        embedded[bench_name] = outs
    return embedded


def link_ppu(variant: str, embedded_objs: dict[str, Path], cg_objs: dict[str, list[Path]] | None = None) -> Path:
    if variant == 'decr':
        out_name = 'cellmark_decr.elf'
        build_define = ['-DCELLMARK_DECR=1']
        libs = PPU_LIBS_RETAIL + PPU_LIBS_DECR_EXTRA
    else:
        out_name = 'cellmark.elf'
        build_define = []
        libs = PPU_LIBS_RETAIL
    out_elf = BUILD_DIR / out_name

    bench_includes = [f'-I{BENCHES_DIR / d.name}' 
                      for d in sorted(BENCHES_DIR.iterdir()) if d.is_dir()]

    cg_link_objs: list[Path] = []
    if cg_objs:
        for objs in cg_objs.values():
            cg_link_objs.extend(objs)

    info(f'PPU link: {out_name}')
    cmd: list[str | os.PathLike] = [
        PPU_CC, *PPU_CFLAGS_BASE, *build_define,
        f'-I{PPU_TARGET / "include"}',
        f'-I{INCLUDE_DIR}',
        f'-I{PPU_INCLUDE}',
        f'-I{ENGINE_DIR}',
        *bench_includes,
        f'-L{PPU_TARGET / "lib"}',
        '-o', out_elf,
        *[PROJECT_ROOT / s for s in PPU_SOURCES],
        *embedded_objs.values(),
        *cg_link_objs,
        DBGFONT_LIB,
        *libs,
    ]
    run(cmd)
    return out_elf


def make_self(elf_path: Path) -> Path | None:
    make_fself = find_make_fself()
    if not make_fself:
        warn('make_fself not found; skipping SELF creation')
        return None
    out_self = elf_path.with_suffix('.self')
    info(f'SELF: {out_self.name}')
    run([make_fself, elf_path, out_self])
    return out_self

SCETOOL_DIR = PROJECT_ROOT / 'scetool'
SCETOOL_EXE = SCETOOL_DIR / 'scetool.exe'

RESIGNER_DIR = PROJECT_ROOT / 'selfresigner'
RESIGNER_EXE = RESIGNER_DIR / 'resigner.exe'

def make_decr_dex_self(elf_path: Path) -> Path | None:
    import time
    if not RESIGNER_EXE.exists():
        warn(f'TA resigner not found at {RESIGNER_EXE}')
        return None

    out_self    = elf_path.with_suffix('.self')
    staged_elf  = RESIGNER_DIR / 'EBOOT.ELF'
    staged_self = RESIGNER_DIR / 'EBOOT.BIN'

    staged_self.unlink(missing_ok=True)
    staged_elf.unlink(missing_ok=True)
    shutil.copyfile(elf_path, staged_elf)

    info(f'SELF (DECR debug, DEX-OFW NON-DRM via TA): {out_self.name}')

    # so fkn hacky
    popen_kwargs = {
        'cwd':    str(RESIGNER_DIR),
        'stdin':  subprocess.PIPE,
        'stdout': subprocess.DEVNULL,
        'stderr': subprocess.DEVNULL,
    }
    if sys.platform == 'win32':
        popen_kwargs['creationflags'] = 0x08000000

    proc = subprocess.Popen([str(RESIGNER_EXE)], **popen_kwargs)
    try:
        proc.stdin.write(b'11\n')
        proc.stdin.flush()
    except OSError:
        pass

    deadline = time.monotonic() + 30.0
    last_size = -1
    stable_since = 0.0
    while time.monotonic() < deadline:
        time.sleep(0.2)
        if not staged_self.exists():
            continue
        sz = staged_self.stat().st_size
        if sz == 0:
            continue
        now = time.monotonic()
        if sz != last_size:
            last_size = sz
            stable_since = now
        elif now - stable_since >= 0.5:
            break
    try:
        proc.stdin.close()
    except OSError:
        pass
    proc.terminate()
    try:
        proc.wait(timeout=2)
    except subprocess.TimeoutExpired:
        proc.kill()

    if not staged_self.exists() or staged_self.stat().st_size == 0:
        warn('nope')
        staged_elf.unlink(missing_ok=True)
        return None

    shutil.copyfile(staged_self, out_self)
    staged_elf.unlink(missing_ok=True)
    staged_self.unlink(missing_ok=True)
    info(f'SELF written: {out_self}')
    return out_self


def make_decr_debug_self(elf_path: Path) -> Path | None:
    if not SCETOOL_EXE.exists():
        warn(f'scetool not found at {SCETOOL_EXE}; cannot produce DECR debug self')
        return None

    style      = os.environ.get('CELLMARK_DECR_STYLE', 'APP').upper()
    if style == 'NPDRM':
        fw_default = '0004004600000000'
        rev_default = '1C'
    else:
        fw_default = '0004008400000000'
        rev_default = '1D'
    fw_version = os.environ.get('CELLMARK_DECR_FW', fw_default)
    key_rev    = os.environ.get('CELLMARK_DECR_KEYREV', rev_default)

    out_self = elf_path.with_suffix('.self')
    info(f'SELF (DECR debug, {style}-signed, fw={fw_version[:8]}.{fw_version[8:12]}, rev={key_rev}): {out_self.name}')

    rel_elf  = os.path.relpath(elf_path, SCETOOL_DIR)
    rel_self = os.path.relpath(out_self, SCETOOL_DIR)

    common: list[str | os.PathLike] = [
        SCETOOL_EXE,
        '--sce-type',       'SELF',
        '--compress-data',  'FALSE',
        '--skip-sections',  'FALSE',
        '--key-revision',   key_rev,
        '--self-vendor-id', '01000002',
        '--self-fw-version', fw_version,
        '--self-app-version', '0001000000000000',
        '--self-add-shdrs', 'TRUE',
    ]
    if style == 'NPDRM':
        cmd: list[str | os.PathLike] = common + [
            '--self-type',      'NPDRM',
            '--self-auth-id',   '1010000001000003',
            '--np-license-type', 'FREE',
            '--np-app-type',    'EXEC',
            '--np-content-id',  'UP0001-CELLMARKD_00-0000000000000000',
            '--np-real-fname',  'EBOOT.BIN',
            '--encrypt',        rel_elf, rel_self,
        ]
    else:
        cmd = common + [
            '--self-type',      'APP',
            '--self-auth-id',   '1010000001000003',
            '--encrypt',        rel_elf, rel_self,
        ]
    try:
        subprocess.run([str(c) for c in cmd], cwd=SCETOOL_DIR, check=True)
    except subprocess.CalledProcessError as e:
        warn(f'scetool failed (exit {e.returncode}); falling back to fself')
        return None
    if not out_self.exists():
        warn('scetool ran but no self produced; falling back to fself')
        return None
    return out_self

def cmd_clean() -> None:
    info('cleaning build/')
    if BUILD_DIR.exists():
        shutil.rmtree(BUILD_DIR)
    legacy = [PROJECT_ROOT / 'obj',
              PROJECT_ROOT / 'cellmark.elf',
              PROJECT_ROOT / 'cellmark.self',
              PROJECT_ROOT / 'cellmark_decr.elf',
              PROJECT_ROOT / 'cellmark_decr.pkg']
    for f in legacy:
        if f.is_dir():
            shutil.rmtree(f)
        elif f.exists():
            f.unlink()
    for elf in (PROJECT_ROOT / 'spu').glob('spu_*.elf'):
        elf.unlink()


def cmd_build(variant: str, only: str | None = None, decr_debug: bool = False) -> None:
    sanity_check_toolchain()
    ensure_dir(BUILD_DIR)
    ensure_dir(OBJ_DIR)
    ensure_dir(SPU_ELF_DIR)

    info(f'variant: {variant.upper()}{" (debug-signed)" if decr_debug else ""}')
    info(f'project root: {PROJECT_ROOT}')
    info(f'CELL SDK:     {CELL_SDK}')

    build_define = ['-DCELLMARK_DECR=1'] if variant == 'decr' else []

    if only and only != 'ppu':
        if only not in SPU_BENCHES:
            fail(f'unknown SPU bench: {only} (known: {", ".join(SPU_BENCHES)})')
        elf = build_spu_bench(only, SPU_BENCHES[only], build_define)
        embed_spu_elf(only, elf)
        return

    if only == 'ppu':
        embedded = {n: OBJ_DIR / f'spu_{n}.ppu.o' for n in SPU_BENCHES}
        for p in embedded.values():
            if not p.exists():
                fail(f'ppu only build requested but {p} is missing; '
                     f'run a full build first')
        cg_embedded: dict[str, list[Path]] = {}
        for bench_name, sources in CG_SHADERS.items():
            objs = []
            for src in sources:
                stem = Path(src).stem
                ext = '.vpo' if stem.endswith('_vp') else '.fpo'
                objs.append(OBJ_DIR / f'{stem}_{ext.lstrip(".")}.ppu.o')
            cg_embedded[bench_name] = objs
        for objs in cg_embedded.values():
            for p in objs:
                if not p.exists():
                    fail(f'ppu only build requested but {p} is missing; '
                         f'run a full build first')
    else:
        embedded = build_all_spu(build_define)
        cg_embedded = build_all_cg()

    elf = link_ppu(variant, embedded, cg_embedded)

    if variant == 'decr' and decr_debug:
        signer = os.environ.get('CELLMARK_DECR_SIGNER', 'truesigner').lower()
        self_path = None
        if signer == 'truesigner':
            self_path = make_decr_dex_self(elf)
            if not self_path:
                warn('truesigner failed... trying scetool')
        if not self_path:
            self_path = make_decr_debug_self(elf)
        if not self_path:
            warn('all signing paths failed... bailing out')
            # self_path = make_self(elf)
    else:
        self_path = make_self(elf)

    info('')
    info('=' * 60)
    info(f'BUILD COMPLETE  (variant: {variant})')
    info('=' * 60)
    info(f'  ELF:  {elf}')
    if self_path and self_path.exists():
        info(f'  SELF: {self_path}')
        if variant == 'retail':
            info(f'  Retail: transfer {self_path.name} via FTP or USB')
        elif decr_debug:
            info(f'  DECR:   load {self_path.name} via Target Manager / ProDG')
            info(f'          (Sony DEBUG-keyed; Target Manager will accept this)')
        else:
            info(f'  DECR:   load {self_path.name} via Target Manager / ProDG')
            info(f'          (fself; if Target Manager rejects it, rebuild with: build.py decr debug)')
    elif variant == 'decr':
        info(f'  DECR:   load {elf.name} via Target Manager / ProDG (unsigned)')


def main() -> int:
    parser = argparse.ArgumentParser(description='cellmark build driver')
    parser.add_argument('args', nargs='*',
                        help='[variant] [debug] [clean|<bench>|ppu]')
    ns = parser.parse_args()

    args = list(ns.args)
    variant = 'retail'
    if args and args[0].lower() in ('retail', 'decr'):
        variant = args.pop(0).lower()
    variant = os.environ.get('CELLMARK_BUILD', variant).lower()

    decr_debug = False
    if args and args[0].lower() == 'debug':
        if variant != 'decr':
            fail("'debug' build flag only applies to the decr variant")
        decr_debug = True
        args.pop(0)

    if args and args[0] == 'clean':
        cmd_clean()
        return 0

    only = args[0] if args else None

    try:
        cmd_build(variant, only, decr_debug=decr_debug)
    except BuildError as e:
        fail(str(e))
    return 0


if __name__ == '__main__':
    sys.exit(main())
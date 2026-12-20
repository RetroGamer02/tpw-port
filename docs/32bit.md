# 32-bit hosts

The translation was written for a 64-bit little-endian host. This is the state of running it on a 32-bit one (x86 with
SSE2, ARMv7). On a 32-bit host the records are the Mac's own size and place, so most of the work was letting the sizes
the assertions state depend on the pointer width.

## Status by system

| System | State |
| --- | --- |
| Linux, 32-bit x86 | The launcher builds and links as a 32-bit program, starts, and the tests that run without game data pass (`ctest`: `host_divide`, `ref_count`, `cell_id_lookup`, `fly_zone`, `ground_pool`). Not played: no game data or display where it was made. |
| Windows, 32-bit x86 | **Not done.** `platform/host_win.cpp` compiles for 32-bit Windows (MinGW-w64 i686) and its division handler is written, but it was never run. The build tools are 64-bit only, see below. |
| macOS | **No 32-bit build, on purpose.** macOS dropped 32-bit programs in 10.15 and every Mac made since 2020 runs only 64-bit code, so a 32-bit Mac build would run on no current Mac. The Apple Silicon build is unchanged. |

## What Windows still needs

The Windows build runs on Windows (`build.cmd` -> `devtools/win/build.ps1`) and is written for 64-bit COFF:

* `build.ps1` and `install.ps1` refuse anything but 64-bit Windows and fetch x86-64 tools. A 32-bit launcher is built by the same
  64-bit tools targeting `i686-w64-mingw32` (llvm-mingw has it), so the host check can stay; the target is what changes.
* `launcher/gen_stubs.py` spells symbols as 64-bit COFF does. 32-bit COFF puts an underscore before every C and C++ symbol
  (`__ZN...`, `_main`) and `@N` after a stdcall one (`_Sleep@4`, `__imp__Sleep@4`). As written it takes every `__Z...` for one
  of its Mach-O-spelled labels. It needs a 32-bit COFF mode, and it can only be tried against the real `nm` output of a
  Windows 32-bit link.
* `devtools/slice_win.py` and `slicer_win.py` name symbols the same way.
* The exception handler (`host_win.cpp`) and the arena's Windows branch (`VirtualAlloc`, `_aligned_malloc`) compile and have
  not run; `tests/host_divide.cpp` builds for Windows (32 and 64 bit) and is the test to run on a Windows machine.

## What changed

| Where | What |
| --- | --- |
| `overrides/platform/arena.cpp`, `overrides/include/arena_ownership.h` | On a 32-bit host the arena is the heap with its base at 0, so a `Ptr32`'s offset is the block's address. `InArena` is an address below `0xF0000000` (from there up a word is a table handle, as on a 64-bit host); `ArenaOwns` is whether the arena allocated a block (a lock-free bitmap: one bit for each 16-byte granule, 3-5 ns whatever the number of blocks), and is what every `delete` that picks between the arena and the heap asks. The free span that starts at `0xF0000000` is reserved. |
| `overrides/include/TPCoaster.h`, `CoasterPylon.cpp` | `TPW_HOST32(...)` declares a filler only on a 32-bit host, where the 64-bit layout got its padding from alignment. |
| `tb_starfield.h`, `World.h`, `tb_drawprimitive.h`, `tb_rendermemory.h`, `ActionRecorder.cpp`, `LLCellSystem.cpp` | Size assertions and byte-array fillers stated by `sizeof(void*)`. |
| `platform/online_slots.cpp` | The representation's size assertion. |
| `CMakeLists.txt` | `-msse2 -mfpmath=sse` for a 32-bit x86 host: the x87 unit rounds in extended precision, which the translation's exact float results cannot have. |

Every size and offset of a 64-bit host is unchanged (`devtools/check_32bit.sh` compiles both widths; a comparison of 39
sizes and offsets of the edited records, before and after, is identical at 64 bits). Each override has a row of unit
`host32` in `FIXES.md`.

## Checked

* `devtools/check_32bit.sh`: all 393 translated sources compile at `-m32` and at `-m64`.
* The arena, as a 32-bit program: alignment, sizes, `Ptr32`, `Relocate`, four threads allocating and freeing, exact
  accounting, and 48 blocks of 8 MB all below `0xF0000000` (a 32-bit process on a 64-bit system is given addresses
  above it).
* The launcher builds and links for 32-bit Linux (`cmake -DCMAKE_C_FLAGS=-m32 -DCMAKE_CXX_FLAGS=-m32 -DCMAKE_SYSTEM_PROCESSOR=i686`),
  with SDL3, FFmpeg, libjpeg and zlib built from the tree, and starts (`tpw_launcher --help`). The tests `ref_count`,
  `cell_id_lookup`, `fly_zone`, `ground_pool`, `host_divide` and `host_arena` pass as 32-bit programs.
* `tests/host_divide.cpp`: every kind of `div` and `idiv` the Linux handler decodes (register, memory with 1- and 4-byte
  displacements, absolute, scaled index; 8, 16 and 32 bits; 64 on x86-64), by zero and `INT_MIN / -1`. Run against the
  handler as it was, it ends with SIGFPE on a 32-bit x86 host, which is the crash it prevents.

## Not checked

* Running the game on a 32-bit host. Nothing here ran with game data, a window, OpenGL or Vulkan.
* The Windows branch of the arena (`VirtualAlloc`, `_aligned_malloc`) and a 32-bit Windows build at all
  (`devtools/win` pins an x86-64 toolchain; the Android build allows only 64-bit ABIs).
* The unit tests of `tpw-decomp` (`tests/unit_*.cpp`): they are shared libraries a 64-bit Python loads, with
  struct layouts written for the 64-bit host. They need a 32-bit Python and 32-bit layouts.
* `platform` tests (need libclang), and the 32-bit builds of SDL3, FFmpeg and libjpeg beyond configuring.
* Address space. A 32-bit process has 2 GB (up to 4 GB if large-address-aware on a 64-bit system); the offscreen
  buffers at the larger resolutions, a GL driver's own use and the arena all count against it.

## Two things the 32-bit work found that no compiler would

* On 32-bit x86 Linux the division handler fell into its "nothing traps" branch, so the build linked and then died on the first
  division by zero (the game divides by a screen size of 0 while a park loads). `platform/host_linux.cpp` now decodes 32-bit
  code too (no REX prefix, absolute addressing instead of RIP-relative).
* `launcher/gen_stubs.py` asks the *build machine's* libc and libstdc++ whether they define a symbol. For a 32-bit program
  built with a 64-bit Python it looked in 64-bit libraries, found nothing under the 32-bit mangled names, and defined stand-ins
  that clashed with libstdc++ at link. The CMake Linux branch now reads the target's libraries as files when the generator's
  pointer size is not the target's (as the Android build does), and finds `libc_nonshared.a` for the target and not the host.

## Later targets (not started)

A 32-bit host is the base for a 32-bit big-endian PowerPC console such as the Wii U, but it is a part of the way only: the
translation also assumes a little-endian host (it byte-swaps what the Mac stored big-endian), the renderers are OpenGL and
Vulkan, and the memory is a few hundred MB to about a gigabyte. The division handler would not be needed there: the Mac's
PowerPC answers a division by zero with a value, as AArch64 does.

## Known differences from the 64-bit arena

* A block freed twice is caught only until the heap hands the memory out again.
* A fresh block is not guaranteed to be zero (the 64-bit arena's first-use pages are). `ArenaAllocZeroed` is.

## Who made a block (`ArenaOwns`)

On a 64-bit host `InArena(p)` says both that `p` can be a Ptr32 and that the arena made it, because the arena is one range. On a
32-bit host the arena is the heap, so the first is true of every address below `0xF0000000` and the second needs its own
question: **`ArenaOwns(p)`**, whether `ArenaAlloc` made the block at `p`. Every `delete` that chooses between the arena and
the heap asks it: the global `operator delete` of `platform/msl_runtime.cpp` (so every `delete` of the program),
`InterfaceWindow` and `lobby`'s operator delete, `CThingArrayEntry::FreeMe`, and the `AnyDelete` of the Msl and game shim glue.
Without it a heap block is handed to `ArenaFree`, which stops the program. A site that only turns a pointer into a word, or the
word back, needs `InArena` (those are the same on a 32-bit host, with the base at 0); `InArena` stays false from `0xF0000000`
up so that a stack variable or a library's data is given a table handle as on a 64-bit host.

`ArenaOwns` is a bitmap of the live blocks (one bit for each 16-byte granule, leaves made on first use), two loads, no lock
and no allocation: it is asked of every `delete`, so its cost must not depend on how many blocks are live (a hashed list of
1024 chains took 65 microseconds a question at 500,000 blocks; the bitmap takes 3-5 nanoseconds at any number).
`tests/host_arena.cpp` checks that, the threads, and that a bad free stops the program.

**Not covered by a check:** a block below 4 GB that the arena did not make and that reaches `GameShimGlue`/`MslContainerGlue`'s
`AnyDelete` is left alone, as on a 64-bit host (where it is a truncated address); on a 32-bit host that can be a real heap block,
which is then leaked and not freed.

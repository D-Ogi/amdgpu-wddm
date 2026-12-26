<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Compiler hints and fast paths that vanish without a message

An investigation record of 2026-12-26. It describes five traps from the user-mode part of the stack. They have one
thing in common: the source looks right, the build is clean, each test passes, and the fast code is not there.

The numbers here come from compiled code and from a run on a development PC. They are not facts about the GPU.

## 1. The short list

| Trap | What goes missing | How to see it |
|---|---|---|
| Section 2: a guard that names one compiler | Branch hints and forced inlining | Read the guard, then compile a sample |
| Section 3: a build tool that answers "no" without a test | All function attributes | Read the configure log |
| Section 4: rare code inside a hot function | A small stack frame | Read the unwind data of the DLL |
| Section 5: four small stores, then one wide load | 15 to 20 cycles for each call | Read the hot instructions in a profile |
| Section 6: a self-test that fails and does not say so | The complete fast path | Write one line to the log for each result |

## 2. A guard that names one compiler

DXVK had its hints behind this guard in `src/util/util_likely.h`:

```cpp
#ifdef __GNUC__
#define likely(x) __builtin_expect(bool(x), 1)
#else
#define likely(x) (x)
#endif
```

We compile with `clang-cl`. It defines `__clang__` and `_MSC_VER`, but not `__GNUC__`. Clang on Linux defines
`__GNUC__`, so the same source has the hints there. In our build `likely`, `unlikely` and `force_inline` did nothing.

**Repair:** the guard now also accepts `__clang__`.

**Better for new code:** ask for the function, not for the compiler. `clang-cl` 23.1.4 gives the true answer:

```cpp
#if defined(__has_builtin)
#if __has_builtin(__builtin_expect)
#define likely(x) __builtin_expect(bool(x), 1)
#endif
#endif
```

C++20 code can use `[[likely]]` and `[[unlikely]]`. They need no guard.

We read four code bases for the same mistake. This driver has no such guard. In vkd3d-proton one guard switches off only
the check of format strings and a warning. In DXVK the file above was the only one with an effect on speed.

Mesa has the same trap in one central file. `src/util/detect_cc.h` sets `DETECT_CC_GCC` to 1 only when `__GNUC__` exists. With
clang-cl it is 0, and these parts change:

| File in `src/util` | What our build gets |
|---|---|
| `half_float.h` | a function in C for each conversion between 16-bit and 32-bit floats, not one F16C instruction |
| `u_memset.h` | a plain loop, not `rep stos` (no code in `src/amd`, `src/compiler` or `src/vulkan` calls it) |
| `macros.h` (reads `__GNUC__` itself) | `container_of` without the check of the pointer type |

The shader compiler uses the conversion. We did not measure what it costs. These guards are not repaired.

## 3. A build tool that answers "no" without a test

Mesa asks Meson which function attributes the compiler knows. The log of our build says this:

```text
Compiler for C supports function attribute packed: NO
Compiler for C supports function attribute cold: NO
Compiler for C supports function attribute format: NO
```

All fifteen answers are "no". We compiled a sample with `packed`, `cold` and `format`, and all three work. Meson 1.12.0 does
not run a test here. For each compiler with MSVC arguments it returns "no", except for `dllimport` and
`dllexport`. Clang with MSVC arguments uses the same function.

The result is that macros such as `PACKED`, `MALLOCLIKE` and `PRINTFLIKE` are empty in our build of Mesa.

**What it changes.** We compiled copies of the structures with the attribute and without it:

| Structure | Without | With |
|---|---|---|
| Header of the shader cache database | 24 bytes | 20 bytes |
| Index entry of the shader cache database | 32 bytes | 28 bytes |
| `subsample_description`, one part of an encrypted video sample | 12 bytes | 10 bytes |
| Two keys of the shader type tables | same size | same size |

- **The shader cache database** is written and read by the same build, so it works. A file from a build with the
  attribute has a different layout. Do not mix them.
- **The parts of an encrypted video sample** are in a layout that the video firmware reads. One sample holds 288 of them, so
  `sample_description` has 3,484 bytes and not 2,908. It is wrong in our build. We do not decode encrypted video, so nothing
  uses it today. Repair this trap before somebody adds that function.
- **The type tables** have a static assertion on the size of each key. That is good protection: the build stops when the
  layout changes.
- **`PRINTFLIKE`** is the loss in daily work. The compiler does not check the arguments of a log line. In our sample the
  check finds a number that goes to `%s`.
- **Speed:** no function in our part of Mesa uses `ATTRIBUTE_COLD`, `ATTRIBUTE_PURE` or `FLATTEN`. We measured no gain, so we
  claim none.

`ALWAYS_INLINE`, `ATTRIBUTE_NOINLINE` and `likely` work in Mesa. They have their own branch for MSVC, or a test that
really compiles.

## 4. Rare code inside a hot function

A function reserves its stack frame at its start, for all of its paths. When the compiler puts a rare path with a
large array into a hot function, each call pays for that array.

We compiled one hot function with a rare path that fills a 1,024-byte array:

| Version | Frame on the hot path |
|---|---|
| No hint | 1,064 bytes |
| `__builtin_expect` | 1,064 bytes |
| `[[unlikely]]` | 1,064 bytes |
| Rare path in a `noinline` function | none, four instructions |
| `noinline` and the hint | none, four instructions |

**The hint alone does not help here.** It changes the order of the code, not the frame. Only the separate function removes
the cost. Use `noinline` for a rare path that has an array, a formatted message or an exception handler.

Two places had this trap:

- **DXVK:** a draw call carried a 3,072-byte array for the case of many draws. The array is now in a function of its own.
- **Our D3D11 shell:** the short way into a call carried the long way with its error report and 768-byte text buffer.

The unwind data of the x64 shell shows the second repair. Functions with a frame of 700 bytes or more went from 246 to
108. The two builds have some other changes between them, so the difference is not from this repair alone.

**Do not count large frames in the whole DLL as a score.** In DXVK, 149 functions had a frame of 1,024 bytes or more. After the
repair there are 163. Forced inlining works again there, so some callers became larger. Look at the frame of the hot function.

## 5. Four small stores, then one wide load

A caller builds a small structure on the stack with 32-bit stores. The function that it calls copies the structure with
one 16-byte load:

```text
mov      dword ptr [rsp + 36], ecx
mov      dword ptr [rsp + 40], 1
mov      dword ptr [rsp + 44], edx
mov      dword ptr [rsp + 48], r8d
call     batch
...
vmovups  xmm0, xmmword ptr [rcx]
```

A processor can give the data of one store to a later load before the data is in the cache. It cannot join four stores
for one load. The load waits until all four are in the cache.

We measured the two versions on a desktop processor (Intel Core i7-13700KF), 20 million calls, median of nine runs:

| How the structure goes to the function | Time for one call |
|---|---|
| By reference, copied with one wide load | 4.6 ns to 5.4 ns |
| As separate values | 1.0 ns to 1.8 ns |

A profile of a D3D11 test scene on a handheld with an AMD processor shows the same wait. The function that records an
indexed draw was the most expensive one in DXVK there. It took 13.2 % of the time of DXVK.

**Repair:** pass the values as separate arguments, or store them with the same width as the load. The trap needs two
functions that the compiler does not join. An inline function does not have it.

## 6. A self-test that fails and does not say so

DXVK can write buffer descriptors itself, without a call into the Vulkan driver. At the start it asks the driver for ten
test descriptors and compares them with its own idea of the layout. When one bit is different, it uses the slow way.

This is a safe design. But RADV clears one address bit in the descriptor of a uniform buffer, because of a hardware
defect of most GPUs up to GFX12. The self-test uses addresses that have this bit. So it failed on both of our GPU
families, and the fast path never ran there.

The program wrote a line to the log when the test passed. It wrote nothing when the test failed.

**Repair:** the self-test must accept the bit that the driver clears.

**Rule:** a fast path that can switch itself off writes one line for each result, with the reason.

## 7. How to look for the next one

1. Search for guards that name one compiler:

   ```powershell
   git grep -n '__GNUC__' -- '*.h' '*.hpp' '*.c' '*.cpp'
   ```

   Read each hit that has no `__clang__` next to it. When a hit defines a new name, search for that name too.
2. Read the configure log of the build tool. A group of answers that are all "no" is a sign of a test that did not run.
3. Compile a small sample with the flags of the real build and read the machine code.
4. Read the frame of each hot function from the unwind data of the DLL (`.pdata` and `.xdata`). No symbols are necessary.
5. Look in a profile for a wide load directly after a call, with a large share of the time.
6. Look in the log of a real run for the line of each fast path. No line means that nobody knows.

A test of the result cannot find these traps, because the result is right. Only a look at the machine code, a measured time or a
log line can.

## 8. Limits of this note

- The repairs of sections 2, 4 and 5 are in a series of changes. One trace before the series and one after it give the sum for
  all of them. There is no measurement for each trap, so this note gives none.
- The time in section 5 comes from a different processor than the one in the handheld or on the BC-250 board. The mechanism is
  the same. The number of cycles is not.
- The repairs of sections 5 and 6 were in work on the day of this record. The empty attributes of section 3 are not repaired.

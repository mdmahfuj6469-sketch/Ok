# Reference ABI observations (from the bundled reference modules)

These notes come from the six kernel modules embedded in the reference
`paradise-loader.sh` that was uploaded with the job. They are recorded here so
the numbering can be matched later if you ever need to talk to the original
`libparadise.so` instead of the checker shipped in this kit.

## What the reference loader actually contains

`1798122321_paradise-loader.sh` is not a shell script, it is an aarch64 ELF
loader with six relocatable objects embedded in it. All six report
`description=Paradise Android ARM64 instrumentation driver`, `name=paradise`:

| module | vermagic |
| --- | --- |
| 1 | `5.10.252-dirty SMP preempt mod_unload modversions aarch64` |
| 2 | `5.15.202-android13-5.15.202_r00-dirty SMP preempt mod_unload modversions aarch64` |
| 3 | `6.1.166-dirty SMP preempt mod_unload modversions aarch64` |
| 4 | `6.6.127-4k-g46a034eca005-dirty SMP preempt mod_unload modversions aarch64` |
| 5 | `6.12.76-4k SMP preempt mod_unload modversions aarch64` |
| 6 | `6.18.32-4k-g47cc22554442-dirty SMP preempt mod_unload modversions aarch64` |

There is **no 4.14 build in the bundle**, which is exactly why a driver has to be
compiled for `4.14.186-esp`: none of the six can ever load on the POCO M3 Pro 5G
`mt6833` kernel.

## The real ioctl encoding

The dispatcher in the reference module (`p_2efb3e4e552ffb31` in the 5.10 build)
is a jump table over `cmd`, and the constants are plain `_IOWR/_IOW/_IOR(_IOC_*,
nr, struct)` values. The type byte of the main family is **`'W'` (0x57)** — not
`'P'`. A second, smaller family uses `'I'` (0x49).

`PARADISE_IOC_*` in this kit uses its own magic (`'P'`). That is deliberate: if
the driver shared `'W'` with the reference but a different number→handler
mapping, a mismatched client would land on the *wrong* handler, which on a
memory-access driver means corruption or a panic. With a separate magic every
unmatched command is rejected with `-EINVAL` and nothing else happens.

### Command table, `'W'` family (33 commands)

`dir`: `RW` = `_IOWR` (0xC0…), `W` = `_IOW` (0x40…), `R` = `_IOR` (0x80…).

| cmd | dir | size | nr |
| --- | --- | --- | --- |
| `0xc020574b` | RW | 32 | 75 |
| `0xc0105714` | RW | 16 | 20 |
| `0xc018572a` | RW | 24 | 42 |
| `0xc028570b` | RW | 40 | 11 |
| `0xc040575d` | RW | 64 | 93 |
| `0xc028570c` | RW | 40 | 12 |
| `0xc030575d` | RW | 48 | 93 |
| `0xc0045728` | RW | 4 | 40 |
| `0xc3605749` | RW | 864 | 73 |
| `0xc360574a` | RW | 864 | 74 |
| `0xc3605754` | RW | 864 | 84 |
| `0xc0205739` | RW | 32 | 57 |
| `0xc020570e` | RW | 32 | 14 |
| `0xc020574c` | RW | 32 | 76 |
| `0xc0285709` | RW | 40 | 9 |
| `0xc018572b` | RW | 24 | 43 |
| `0xc0185749` | RW | 24 | 73 |
| `0xc0185753` | RW | 24 | 83 |
| `0xc0185713` | RW | 24 | 19 |
| `0xc040575e` | RW | 64 | 94 |
| `0xc104570b` | RW | 260 | 11 |
| `0xc008570d` | RW | 8 | 13 |
| `0xc008573c` | RW | 8 | 60 |
| `0xc360572c` | RW | 864 | 44 |
| `0xc020573a` | RW | 32 | 58 |
| `0xc020573b` | RW | 32 | 59 |
| `0xc120570a` | RW | 288 | 10 |
| `0x40105759` | W | 16 | 89 |
| `0x4010575a` | W | 16 | 90 |
| `0x40105764` | W | 16 | 100 |
| `0x4018571f` | W | 24 | 31 |
| `0x8008571e` | R | 8 | 30 |
| `0x80405765` | R | 64 | 101 |

### Command table, `'I'` family (10 commands)

| cmd | dir | size | nr |
| --- | --- | --- | --- |
| `0xc1204900` | RW | 288 | 0 |
| `0xc1204901` | RW | 288 | 1 |
| `0xc0284902` | RW | 40 | 2 |
| `0x40104903` | W | 16 | 3 |
| `0xc3404905` | RW | 832 | 5 |
| `0xc0184905` | RW | 24 | 5 |
| `0xc3404906` | RW | 832 | 6 |
| `0xc0204907` | RW | 32 | 7 |
| `0x80484907` | R | 72 | 7 |
| `0xc0204908` | RW | 32 | 8 |

## What is not known

The reference modules are stripped and built from obfuscated sources: no symbol
names, no command names, no debug info. So the table above tells you *which*
numbers exist and *how large* each request struct is, but not which number means
"read memory" or "touch down".

That mapping is recoverable the slow way (one handler at a time, by watching
which helper each case calls) if you decide you need drop-in compatibility with
the original `libparadise.so`. Everything in this kit speaks the documented
`'P'` ABI instead, driver and checker are consistent with each other, and every
struct layout is byte-identical to `paradise_api.h` — verified by
`BUILD_BUG_ON()` in `paradise_main.c` against the real reference header:

| struct | size |
| --- | --- |
| `pdr_hello` | 0x20 |
| `pdr_rw` | 0x20 |
| `pdr_batch_read` / `pdr_batch_item` | 0x20 / 0x10 |
| `pdr_pid_req` / `pdr_alive_req` / `pdr_list_req` | 0x10 / 0x08 / 0x18 |
| `pdr_mod_base` / `pdr_tls_req` / `pdr_pac_req` | 0x18 / 0x10 / 0x20 |
| `pdr_touch_init` / `pdr_touch_pt` / `pdr_touch_evt` | 0x10 / 0x14 / 0x10 |
| `pdr_bp_point` / `pdr_bp_config` / `pdr_bp_record` | 0x18 / 0x198 / 0x350 |
| `pdr_ipi_regs` / `pdr_ipi_fp_regs` | 0x118 / 0x338 |
| `pdr_ipi_sampler_stats` | 0x48 |

`0x350` (848) and `0x198` (408) and `0x118` (280) also match the C++ header
exactly (`paradise_bp_record`, `paradise_bp_config`, `paradise_ipi_regs`), which
is the part of the contract that cannot be guessed and must not drift.

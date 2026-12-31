# Binary Hardening Verification — 2026-12-31

Bead: arlobot-4jd6.37 (review-only). This report verifies whether the shipped
host artifacts retain the expected binary mitigations. It is a **verification
sweep only**: no code, tests, build files, specs, or beads were changed by it.
Findings here are recorded against produced artifacts, not build flags. The
remediation issue required by the bead's acceptance criteria is filed by the
pilot (see §5); the reviewer filed nothing.

---

## 1. Scope & method

**Question:** the repo audit left open whether shipped host or simulator
artifacts retain expected binary mitigations. This is an unverified-hardening
gap, not proof that a mitigation is absent. This sweep closes the verification
half of that gap for the artifacts this repo actually builds and ships.

**Method:** a fresh sanctioned build (`./tools/make.sh build`, artifacts in
`build-tools/`), then inspection of the produced ELF binaries with `readelf`
and `nm` run through the sanctioned container launcher (`tools/run.sh`;
binutils are not installed on the host). Inspection of the **produced
artifacts** was chosen deliberately over inspecting build flags: mitigations
here come from the toolchain's hardened defaults, not from repo flags, so flag
inspection would not prove what the shipped binaries contain.

**Toolchain:** Ubuntu 24.04 tools container, `gcc (Ubuntu 13.3.0-6ubuntu2~24.04.2) 13.3.0`,
`GNU readelf (GNU Binutils for Ubuntu) 2.42`. The repo build passes **no**
hardening flags (no `-fPIE`, `-fstack-protector`, `-D_FORTIFY_SOURCE`, or
linker hardening options); everything observed as present is a toolchain
default.

**Build:** `./tools/make.sh build` at commit `1c547ef`, clean tree, build
completed (`PASS: ci gate completed (requested steps: build)`).

---

## 2. Artifact inventory

| Artifact | Platform / toolchain | Status | Reason |
|---|---|---|---|
| `build-tools/arlobot_sim` | Linux x86-64, gcc 13.3.0 (Ubuntu 24.04 tools container) | **inspected** | shipped host simulator executable |
| `build-tools/arlobot_sim_fi` | Linux x86-64, gcc 13.3.0 (Ubuntu 24.04 tools container) | **inspected** | shipped host fault-injection simulator executable |
| `build-tools/libarlobot_core.a` | same | **not applicable** | static archive — mitigations bind at the final link, which the two sim binaries above embody; inspecting members would double-count, not add coverage |
| `build-tools/test_*` | same | **not applicable** | build/test-only binaries, not shipped |
| PSoC 5 firmware | external vendor toolchain (PSoC Creator) | **not applicable** | not built in this repo; outside this gate's reach (see §6) |
| Python `arlobot` dist | pure Python, no native extension | **not applicable** | no native code, so no binary mitigations apply |

There are no shipped shared libraries (`.so`) in the build output; the only
shipped native artifacts are the two simulator executables.

---

## 3. Checks and results — `build-tools/arlobot_sim`

| Check | Result |
|---|---|
| PIE (ET_DYN PIE executable) | **PRESENT** |
| RELRO segment | **PRESENT** |
| BIND_NOW / FLAGS_1 NOW PIE (full RELRO) | **PRESENT** |
| Non-executable stack | **PRESENT** |
| Stack protector (`__stack_chk_fail`) | **PRESENT** |
| `_FORTIFY_SOURCE` (fortified `_chk` functions) | **ABSENT** (see §5) |

Verbatim commands and outputs (all run from the repo root):

```
$ tools/run.sh sh -c 'readelf -h build-tools/arlobot_sim | grep -i "^  Type"'
  Type:                              DYN (Position-Independent Executable file)
```

```
$ tools/run.sh sh -c 'readelf -lW build-tools/arlobot_sim | grep GNU_RELRO'
  GNU_RELRO      0x016b70 0x0000000000017b70 0x0000000000017b70 0x000490 0x000490 R   0x1
```

```
$ tools/run.sh sh -c 'readelf -dW build-tools/arlobot_sim | grep -E "BIND_NOW|FLAGS"'
 0x000000000000001e (FLAGS)              BIND_NOW
 0x000000006ffffffb (FLAGS_1)            Flags: NOW PIE
```

```
$ tools/run.sh sh -c 'readelf -lW build-tools/arlobot_sim | grep GNU_STACK'
  GNU_STACK      0x000000 0x0000000000000000 0x0000000000000000 0x000000 0x000000 RW  0x10
```

```
$ tools/run.sh sh -c 'nm -D build-tools/arlobot_sim | grep -c __stack_chk_fail'
1
```

```
$ tools/run.sh sh -c 'nm -D build-tools/arlobot_sim | grep _chk'
                 U __stack_chk_fail@GLIBC_2.4
```

Interpretation: `Type: DYN (Position-Independent Executable file)` confirms
PIE. The `GNU_RELRO` segment together with `BIND_NOW` and `FLAGS_1 NOW`
confirms **full RELRO**. `GNU_STACK` with flags `RW` (no `E`) confirms a
non-executable stack. One `__stack_chk_fail` import confirms stack-protector
canaries. The fortified-function audit found the **only** `_chk` symbol is
`__stack_chk_fail` itself — no `_chk` fortified libc calls (e.g.
`__printf_chk`, `__memcpy_chk`) are present, i.e. `_FORTIFY_SOURCE` is not
active. This is consistent with the build passing no `-O` flag: Ubuntu's gcc
auto-enables `_FORTIFY_SOURCE` only at `-O1` or higher.

---

## 4. Checks and results — `build-tools/arlobot_sim_fi`

| Check | Result |
|---|---|
| PIE (ET_DYN PIE executable) | **PRESENT** |
| RELRO segment | **PRESENT** |
| BIND_NOW / FLAGS_1 NOW PIE (full RELRO) | **PRESENT** |
| Non-executable stack | **PRESENT** |
| Stack protector (`__stack_chk_fail`) | **PRESENT** |
| `_FORTIFY_SOURCE` (fortified `_chk` functions) | **ABSENT** (see §5) |

```
$ tools/run.sh sh -c 'readelf -h build-tools/arlobot_sim_fi | grep -i "^  Type"'
  Type:                              DYN (Position-Independent Executable file)
```

```
$ tools/run.sh sh -c 'readelf -lW build-tools/arlobot_sim_fi | grep GNU_RELRO'
  GNU_RELRO      0x018b70 0x0000000000019b70 0x0000000000019b70 0x000490 0x000490 R   0x1
```

```
$ tools/run.sh sh -c 'readelf -dW build-tools/arlobot_sim_fi | grep -E "BIND_NOW|FLAGS"'
 0x000000000000001e (FLAGS)              BIND_NOW
 0x000000006ffffffb (FLAGS_1)            Flags: NOW PIE
```

```
$ tools/run.sh sh -c 'readelf -lW build-tools/arlobot_sim_fi | grep GNU_STACK'
  GNU_STACK      0x000000 0x0000000000000000 0x0000000000000000 0x000000 0x000000 RW  0x10
```

```
$ tools/run.sh sh -c 'nm -D build-tools/arlobot_sim_fi | grep -c __stack_chk_fail'
1
```

```
$ tools/run.sh sh -c 'nm -D build-tools/arlobot_sim_fi | grep _chk'
                 U __stack_chk_fail@GLIBC_2.4
```

---

## 5. Findings

1. **PIE, full RELRO (RELRO + BIND_NOW), non-executable stack, and stack
   protector are PRESENT in both shipped host binaries.** Important caveat:
   these come from the **Ubuntu 24.04 gcc 13.3.0 hardened defaults**, not from
   repo build flags — the repo build passes none. A different toolchain or
   distro default set could silently drop any of them, and the build would not
   notice. The verification commands in §7 are the guard against that.

2. **`_FORTIFY_SOURCE` is ABSENT in both binaries** — confirmed by the
   fortified-function audit: the only `_chk` symbol in either binary is
   `__stack_chk_fail` itself. This is a confirmed gap, but **no current spec
   mandates `_FORTIFY_SOURCE`**, so it is **not** classified as a missing
   *required* mitigation. The root cause is that the build passes no `-O`
   flag, and Ubuntu gcc only auto-enables fortification at `-O1`+.

3. **Remediation issue:** the bead's acceptance criterion to file a separate
   remediation issue for the confirmed gap is satisfied by a **separate bead
   filed by the pilot**, proposing a hardened build type
   (`-O2 -D_FORTIFY_SOURCE=2`) plus a re-run of the checks in this report.
   The reviewer filed no beads.

4. **No check that could not apply was recorded as a failure.** The
   not-applicable classes (static archive, test binaries, PSoC firmware,
   pure-Python dist) are documented in §2 with reasons, per the approved
   approach.

---

## 6. Residual scope

Mitigations were verified **only for the x86-64 tools-container build**.
PSoC-side hardening depends on the external vendor toolchain (PSoC Creator),
is not built in this repo, and is tracked outside this repository. This report
makes no claim about PSoC firmware binary hardening.

---

## 7. Sanctioned verification commands

Anyone can re-run the full verification:

```bash
# 1. Fresh build (artifacts land in build-tools/)
./tools/make.sh build

# 2. Per-binary checks — repeat for arlobot_sim and arlobot_sim_fi
B=build-tools/arlobot_sim        # or build-tools/arlobot_sim_fi
tools/run.sh sh -c "readelf -h  $B | grep -i '^  Type'"          # expect: DYN (Position-Independent Executable file)
tools/run.sh sh -c "readelf -lW $B | grep GNU_RELRO"             # expect: a GNU_RELRO line
tools/run.sh sh -c "readelf -dW $B | grep -E 'BIND_NOW|FLAGS'"   # expect: BIND_NOW and FLAGS_1 NOW PIE
tools/run.sh sh -c "readelf -lW $B | grep GNU_STACK"             # expect: flags RW (no E)
tools/run.sh sh -c "nm -D $B | grep -c __stack_chk_fail"         # expect: >= 1
tools/run.sh sh -c "nm -D $B | grep _chk"                        # fortified-function audit: if the only hit is __stack_chk_fail, _FORTIFY_SOURCE is inactive
```

Expected results as of this report (2026-12-31, commit `1c547ef`): all five
mitigations PRESENT, `_FORTIFY_SOURCE` ABSENT pending the pilot-filed
hardened-build-type remediation.

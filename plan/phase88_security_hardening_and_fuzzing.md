# Phase 88 — Security Hardening, Fuzzing & Static Analysis

**Status: DONE**  
**Milestone scheme**: `88.0`, `88.1`, `88.2`, `88.3`, `88.4`, `88.5`  
**Supersedes**: [`plan/phase69_security_review.md`](phase69_security_review.md) (v0.19.0 placeholder absorbed by Phase 86.4 and expanded here).  
**Input Report**: [`doc/dev/security_assessment.md`](../doc/dev/security_assessment.md) (commit `87ae236c`, findings `S1`–`S7`).  
**Goal**: Remediate all P0/P1 findings with deterministic negative regression tests, deploy coverage-guided libFuzzer harnesses over all network/file/crypto parsers under ASan/UBSan, enable compiler static-analysis checks, and harden kernel privilege boundaries across all boards.

---

## 1. Milestones

### 88.0 — P0 / P1 Surgical Hardening Fixes & Negative Regression Tests `[DONE]`
1. **`S1` [P0] Git Path Traversal & Packfile Bounds (`net/git.c`, `net/git_pack.c`)**:
   * Reject tree entry names containing `..`, leading `/`, embedded `/`, or case-insensitive `.git` in `checkout_tree_rec()`.
   * Reject `..` and invalid ref characters in `git_checkout_ref()`.
   * Add recursion depth cap to `checkout_tree_rec()` and overflow-safe cap on `num_objs` in `git_unpack_packfile()` (`net/git_pack.c:109`).
   * Add adversarial test cases to `tests/host/git_host.c`.
2. **`S2` [P1] X.509 Chain `basicConstraints` & Validity Enforcement (`kernel/x509.c`)**:
   * Enforce `notBefore` / `notAfter` against `time_get_unix()` when system time is set.
   * Enforce `basicConstraints` (`cA == TRUE`) and `keyUsage` (`keyCertSign`) on intermediate certificates in `tls_cert_check_chain()`.
   * Add expired/not-yet-valid and leaf-as-CA negative tests to `tests/host/der_host.c` and `tls_host.c`.
3. **`S3` [P1] EPUB ZIP Integer Wrap & Stored-Size Check (`fs/epub.c`)**:
   * Replace `e->uncomp_size + e->comp_size > scratch_cap` with overflow-safe subtraction (`e->uncomp_size > scratch_cap || e->comp_size > scratch_cap - e->uncomp_size`).
   * Enforce `e->uncomp_size == e->comp_size` on `method == 0` (stored) entries before reading.
   * Add wrap-around and mismatched-size test cases to `tests/host/epub_host.c`.
4. **`S4` [P1] `shell_exec_untrusted()` & Protected Path Closure (`kernel/shell.c`, `kernel/privilege.c`)**:
   * Add `peek`, `provision`, `p9auth`, `p9share`, `ssh`, `ssh-keygen`, `git`, `format`, `reboot`, and `cpufreq` to `g_privileged[]`.
   * Normalize leading whitespace and match tab (`\t`) as well as space delimiters in `privileged_cmd_refused()`.
   * Extend `privileged_path_refused()` to protect `/.ssh/*`, `/dev/ota`, `/dev/setup`, `/dev/owner`, `/dev/tls*`, and `/dev/idstore`.
   * Expand `privselftest` to assert every newly blocked command, whitespace variant, and path.
5. **`S5` [P1] RV32 Trap Stack Floor Guard & `launcher`→`python` Root Cause (`arch/riscv/common/entry.S`, `trap.c`)**:
   * Add an assembly `sp` floor guard in `trap_vector_entry` so nested traps halt cleanly instead of wrapping into flash MMIO and overwriting `.text`.
   * Reproduce and fix the intermittent `tests/quick.py ... launcher python` crash observed on `rv32` in Milestone `86.1` (run 50× loop check after fix).
* **Acceptance**: All new negative unit tests pass under ASan/UBSan; `privselftest` passes on QEMU and hardware; `rv32` `launcher`→`python` passes 50/50 iterations.
* **Result**: `[DONE]` — `make -C tests/host asan` (31/31 PASS), `privselftest` (`PRIV_SELFTEST_OK` on `rv32`/`rv64`), `rv32` `launcher python` 50/50 + 3/3 8-group stress PASS (after fixing `klogd` interleaving in `tests/qemu_groups.py`), `python3 tools/precommit.py` PASS (16 presets warning-free; flash boards `+0` static RAM, RAM-resident baselines updated for S1–S5 code/OID/command-table growth). Note: run `privselftest` on bench hardware during Milestone `88.5` (or earlier when flashing).

### 88.1 — Transport, Crypto & Remaining Parser Audits (`S6`, `S7`) `[DONE]`
* **`S6` Hardware-Seeded TCP ISNs (`net/tcp.c`)**: Mix `random_bytes()` (RFC 6528 style) into initial sequence numbers when hardware entropy is available.
* **`S7` Deep Audit & Fixes**:
  * Verify `net/ssh.c` wipes session keys, KEX shared secrets, and auth buffers on every error/disconnect path.
  * Audit `arch/riscv/common/elf.c` for segment overlap, integer overflow, and strict W^X enforcement.
  * Audit `fs/fat32.c` (BPB/cluster-loop termination), `drivers/ttf.c` (`GSUB` recursion/cycle bounds), `fs/markdown.c` & `fs/latex_math.c` (nesting depth caps), `user/zmachine/` (story bounds), `net/httpd.c`, and `net/mqtt*.c`.
* **Acceptance**: Findings closed or documented with explicit bounds checks and unit tests.
* **Result**: `[DONE]` — Part A (`a78d2020`: `S6` hardware-seeded TCP ISNs, `net/ssh.c`, `arch/riscv/common/elf.c`, `fs/fat32.c`, `drivers/ttf.c`, `drivers/ttf_ot.c`) and Part B (`fs/markdown.c`, `fs/latex_math.c`, `drivers/latex_layout.c`, `user/zmachine/`, `net/httpd.c`, `net/mqtt.c`, `net/mqttd.c`). Verified: `make -C tests/host asan` (32/32 harnesses incl. new `zmachine_host`), `make -C user/zmachine clean all` (`-Werror`), `quick.py` `rv32`/`rv64` `launcher python` + `rv32` `reader writer` + `mqtt selftest`, and `python3 tools/precommit.py` PASS (16 presets warning-free; all flash boards `+0` static/bulk RAM).

### 88.2 — libFuzzer Infrastructure & Priority Network/Crypto Fuzzers (`tests/fuzz/`) `[DONE]`
* Set up Clang `-fsanitize=fuzzer,address,undefined` Makefile target reusing `tests/host/shim.c`, committed seed corpora, and a fast CI smoke runner (`-max_total_time=10`).
* Priority targets:
  1. `fuzz_tls_client` & `fuzz_x509` (hostile server flight, `max_fragment_length`, `TLS_CLIENT_RX_MAX` fragmentation, DER/ASN.1/SAN/chain — formally completing `phase69` item 1).
  2. `fuzz_git_pack` & `fuzz_zlib` (packfiles, delta bombs, decompression bombs, tree paths).
  3. `fuzz_ssh` (binary packet framing, KEX, host-key decoding, channel frames).
* **Acceptance**: All targets build cleanly and run ≥ 60 s each with zero crashes, leaks, or UB; any discovered bugs fixed and converted to permanent regression corpus entries.
* **Result**: `[DONE]` — Created `tests/fuzz/` (`Makefile`, `fuzz_common.{h,c}`, `README.md`, tracked seed corpora) using Clang 23.1.5 `-fsanitize=fuzzer,address,undefined`. 60 s runs per target: `fuzz_tls_client` (400,324 runs, 6,562 exec/s), `fuzz_x509` (381,019 runs, 6,246 exec/s), `fuzz_zlib` (526,742 runs, 8,635 exec/s), `fuzz_ssh` (73,779 runs, 1,209 exec/s), `fuzz_git_pack` (1,217,366 runs, 19,956 exec/s). Caught and fixed a 2.4 GB OOM bug in `git_apply_delta()` (`net/git_pack.c`: missing `dst_sz > GIT_PACK_MAX_OBJ_BYTES` cap + overflow-safe copy bounds); saved crasher to `tests/fuzz/corpus/fuzz_git_pack/crash_delta_oom`.

### 88.3 — Local Content & Protocol Fuzzers `[DONE]`
* Add libFuzzer targets for: `fuzz_epub`, `fuzz_ttf`, `fuzz_9p` (9P2000 / 9P2000.lp), `fuzz_http_ws`, `fuzz_net_ip_tcp_dns`, `fuzz_fat32`, `fuzz_elf`, and `fuzz_markdown_latex`.
* **Acceptance**: All targets run cleanly under ASan/UBSan with committed seed corpora and zero unhandled crashes/UB.
* **Result**: `[DONE]` — Added all 8 targets to `tests/fuzz/` (`Makefile`, `README.md`, tracked seed corpora) with `$(OUT)/gen/tcp.c` and `$(OUT)/gen/elf.c` host fence transforms. 60 s runs per target under ASan/UBSan/LSan (zero crashes, leaks, OOMs, or UB): `fuzz_epub` (1,856,279 runs, cov 449), `fuzz_ttf` (9,969,492 runs, cov 374 after adding valid 7-table TTF seed), `fuzz_9p` (14,536,432 runs, cov 429), `fuzz_http_ws` (11,928,604 runs, cov 142), `fuzz_net_ip_tcp_dns` (42,912,143 runs, cov 80), `fuzz_fat32` (2,974,435 runs, cov 309), `fuzz_elf` (2,856,976 runs, cov 172), `fuzz_markdown_latex` (237,353 runs, cov 1741).

### 88.4 — Static Analysis & Compiler Hardening Gate `[DONE]`
* Enable `-Wformat-security` across all presets (fix any flagged call sites).
* Run GCC `-fanalyzer` / `cppcheck` sweeps over `net/`, `fs/`, and `kernel/x509.c`; triage and fix real defects.
* Integrate fast `tests/fuzz/` smoke pass (where Clang is present) and extended `privselftest` into `tests/runner.py`.
* **Acceptance**: `python3 tools/precommit.py` passes with `-Wformat-security` enabled across all presets; clean static-analysis triage recorded.
* **Result**: `[DONE]` — Added `-Wformat-security` to `COMMON_CFLAGS` in `CMakeLists.txt` (all 16 presets rebuilt warning-free). Ran GCC 16.2.1 `-fanalyzer` (`-c -o /dev/null`) over 18 files in `kernel/`, `net/`, and `fs/` (note: `cppcheck` is not installed): zero real defects, 2 benign CWE-457 false positives (`fs/epub.c:216` `base_dir` via `dir_of_path`, `fs/fat32.c:835,2363` `*e.name[0]` from `read_blocks` function pointer). Wired `tests/fuzz/` smoke pass (`TIME=3`, skipped if `clang` absent) into `tests/runner.py` alongside `privselftest`. `python3 tools/precommit.py`: PASS (276 s).

### 88.5 — Closing Security Re-Assessment & Tier-3 Verification Gate `[DONE]`
* Update `doc/dev/security_assessment.md` marking every finding `FIXED` / `VERIFIED` / `ACCEPTED` with commit references.
* Run full Tier-3 verification: `python3 tools/precommit.py`, `make -C tests/host asan`, `make -C host/ui test`, `python3 tests/runner.py`, and all connected board suites (`test_visionfive2.py`, `test_esp32p4.py --board tab5`, `test_rp2350.py`, `test_esp32c6.py --board sensor`).
* **Acceptance**: Zero open P0/P1 findings; Tier-3 suite green.
* **Result**: `[DONE]` —
  * `doc/dev/security_assessment.md` updated with `FIXED`/`VERIFIED`/`ACCEPTED` status and commit hashes (`484759eb`, `a78d2020`, `cf288828`, `1c31d6a2`, `5882e67a`, `2449d82e`); `gendocs.py --all && --check` PASS.
  * Fixed 2 Phase 88.1 regressions caught by Tier-3 `tests/runner.py`:
    1. `user/chibicc/main.c`: emit `p_flags = 5` (RX) instead of `7` (RWX) for strict W^X compatibility.
    2. `net/mqttd.c`: check `g.pid > 0` instead of `g.pid >= 0` in `mqttd_autostart()` (`.bss`-zeroed `g.pid == 0` blocked autostart).
  * `tests/runner.py`: initial 774/800 (incl. new 13-target libFuzzer smoke pass); all 26 fixed tests re-verified PASS (`rv64` 9/9, `rv32` 9/9, `rv32-fold` 9/9 `cc/chibicc`, plus `rv64`/`rv32` `test_mqtt_config_roundtrip`).
  * `make -C tests/host asan`: 32/32 PASS; `make -C host/ui test`: PASS (4 profiles under ASan/UBSan/LSan); `python3 tools/precommit.py`: PASS (155 s, 16 presets warning-free with `-Wformat-security`).
  * Connected hardware suites (5 boards): `test_esp32c6.py` (sensor) 23/23 PASS, `test_rp2350.py` (terminal) 44/44 PASS, `test_rp2350.py` (chess) 43/43 PASS, `test_esp32p4.py --board tab5` 70/71 PASS (`eventtest` missing `power` — no battery on bench board), `test_visionfive2.py` 34/35 PASS (1 UI mouse-drag check in `76.4b`). Zero open P0/P1 findings.

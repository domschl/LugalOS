# LugalOS Security Assessment & Strategy (Step 1)

[Documentation](../README.md) > [System Programmer Manual](index.md) > **Security Assessment & Strategy**

---

This document records the Step-1 security assessment of LugalOS (commit `87ae236c`, Milestone `86.4`). It extends [ADR 006](../history/adr/006_remote_admin_trust_model.md) (remote administration), [ADR 007](../history/adr/007_c6_peripheral_confinement.md) (ESP32-C6 APM confinement), and [ADR 008](../history/adr/008_folded_endpoints.md) (folded endpoints) to workstations, untrusted remote content, local media parsers, and AI agent tool execution.

Remediation, continuous fuzzing, and compiler hardening are tracked in the follow-on execution plan (`plan/phase88_security_hardening_and_fuzzing.md`).

---

## 1. Threat Model & Trust Boundaries

1. **Hostile LAN / WAN Peers & Remote Servers**: LugalOS initiates outbound connections to remote HTTPS (`urequests`, `git`), SSH-2 (`ssh`), Git (`http://`, `https://`, `ssh://`), Spartan (`gem`, `reader`), NTP, DNS, and MQTT servers, and exposes inbound HTTP/HTTPS admin (`httpd`), 9P over TCP/WebSocket, DHCP/DNS (setup AP), and mDNS.
2. **Untrusted Local Media & Documents**: SD cards, NVMe SSDs, USB transfers, and downloaded files expose parsers for FAT32 (`fs/fat32.c`), EPUB/ZIP (`fs/epub.c`, `kernel/zlib.c`), TrueType/OpenType (`drivers/ttf.c`, `drivers/ttf_ot.c`), Markdown/LaTeX (`fs/markdown.c`, `fs/latex_math.c`), Z-Machine v3 stories (`user/zmachine/`), `moonbase.pak`, and user ELF binaries (`arch/riscv/common/elf.c`).
3. **Untrusted AI Agent Tool Calls (`ea`)**: `shell_exec_untrusted()` (`kernel/shell.c`) and `kernel/privilege.c` restrict commands and paths reachable from LLM-driven tool invocations.
4. **Physical & USB Interfaces**: Serial consoles and USB CDC `if02` carry full administrator authority (ADR 006). USB HID host input is untrusted at the descriptor/report parsing boundary (`drivers/usb*.c`, `drivers/xhci_jh7110.c`).

---

## 2. Verified Security Strengths

* **Constant-time cryptographic comparisons**: `crypto_equal()`, `sha256_verify()`, and `crypto_verify16()` are used consistently across `net/tls.c`, `kernel/crypto.c`, `fs/9p.c`, and `fs/p9_protect.c`. Audit found **zero** `memcmp()` calls on MACs, AEAD tags, HMACs, or TLS `Finished` digests.
* **Active secret zeroization**: `crypto_wipe_bytes()` / `crypto_wipe()` actively wipes ephemeral keys, shared secrets, master secrets, and signature buffers in `net/tls.c`, `kernel/crypto.c`, `kernel/x509.c`, and `net/ssh_cli.c`.
* **Minimal, audited crypto boundary**: Vendored `Monocypher 4.0.3` and `p256-m` are isolated behind `kernel/crypto.c`; `random_is_hardware()` gates key generation and signing (`kernel/tls_cert.c`, `net/ssh_cli.c`).
* **Strong remote-admin trust policy (ADR 006)**: Strict separation of `FACTORY`, `OWNER`, and `HARDWARE` scopes in `kernel/idstore.c`, signed OTA images (`kernel/ota_sig.c`), physical-only owner reset, and `9P2000.lp` per-frame HMAC integrity tags when TLS is absent.
* **Sanitizer & concurrency tooling**: 31 ASan/UBSan host harnesses (`tests/host/`), SDL3 host UI tests (`host/ui/`) with ASan/UBSan/LSan, and static ownership verification via `tools/racescan.py --check`.

---

## 3. Per-Board Hardware Isolation Matrix

| Target | Drivers | Services (`httpd`, `9p`, `mqtt`, `git`, `ssh`) | User ELFs (`mpy.elf`, `uprog`) | Security Consequence |
| :--- | :--- | :--- | :--- | :--- |
| **RP2350** (`rp2350-*`) | U-mode PMP domains | Kernel tasks (M-mode) | U-mode PMP domains | Driver bugs contained; network/file parser bugs hit M-mode |
| **ESP32-C6** (`esp32c6*`) | Wi-Fi blob in U-mode (APM); others kernel | Kernel tasks (M-mode) | U-mode PMP domains | Blob confined; HTTP/TLS/MQTT/9P bugs hit M-mode |
| **ESP32-P4** (`esp32p4*`) | Kernel tasks (M-mode) | Kernel tasks (M-mode) | U-mode PMP domains | Parser bugs in network/FS/display hit M-mode directly |
| **VisionFive 2** (`visionfive2`) | S-mode kernel tasks | S-mode kernel tasks | U-mode Sv39 page tables | Parser bugs in Git/SSH/TLS/FAT32/EPUB/TTF hit S-mode directly |

Because `git`, `ssh`, `tls`, `http`, `9p`, `fat32`, `epub`, and `ttf` run in kernel privilege (M-mode or S-mode) on ESP32-P4, ESP32-C6, and VisionFive 2, **memory safety in parsers equals kernel memory safety**.

---

## 4. Verified Findings (Severity-Ranked) & Remediation Status

| Finding | Severity | Status | Commit(s) |
| :--- | :--- | :--- | :--- |
| **S1** Git path traversal & packfile bounds | P0 / Critical-High | `FIXED` & `VERIFIED` | `484759eb`, `1c31d6a2` |
| **S2** X.509 `basicConstraints` & validity window | P1 / High | `FIXED` & `VERIFIED` | `484759eb` |
| **S3** EPUB ZIP integer wrap & stored-size check | P1 / High | `FIXED` & `VERIFIED` | `484759eb` |
| **S4** `shell_exec_untrusted()` & protected path closure | P1 / High | `FIXED` & `VERIFIED` | `484759eb` |
| **S5** RV32 trap stack floor guard & `launcher` -> `python` | P1 / Medium-High | `FIXED` & `VERIFIED` | `484759eb` |
| **S6** Hardware-seeded TCP ISNs; SSH key containment | P2 / Medium | `FIXED` / `ACCEPTED` | `a78d2020` (ISNs); plaintext key on FAT32 contained by `S1`/`S4` |
| **S7** Remaining parser audits (`ssh`, `elf`, `fat32`, `ttf`, `md`/`latex`, `zmachine`, `httpd`, `mqtt`) | P2 / Medium | `FIXED` & `VERIFIED` | `a78d2020`, `cf288828`, `5882e67a` |

*Bonus fuzzing finding (Phase 88.2, `1c31d6a2`)*: `fuzz_git_pack` caught a 2.4 GB OOM in `git_apply_delta()` (`net/git_pack.c`) where `dst_sz` was not capped at `GIT_PACK_MAX_OBJ_BYTES` (16 MB). Fixed with overflow-safe bounds checks and preserved as `tests/fuzz/corpus/fuzz_git_pack/crash_delta_oom`.

### S1 [P0 / Critical-High] -- Git Tree Checkout Path Traversal & Packfile Bounds (`FIXED` -- `484759eb`, `1c31d6a2`)
* **Locations**: `net/git.c:717-750`, `net/git.c:784-789`, `net/git_pack.c:109`
* **Evidence**:
  * `checkout_tree_rec()` builds `rel` and `full` paths from remote tree entry names without rejecting `..`, leading `/`, embedded `/`, or `.git` (case-insensitive on FAT32). A malicious remote repository can overwrite arbitrary files (e.g., `/sd0/system/etc/...`, `/sd0/.ssh/id_ed25519`).
  * `git_checkout_ref()` concatenates `ref_or_hex` directly onto `.git/refs/heads/` without rejecting `..`.
  * `checkout_tree_rec()` lacks a recursion depth cap (kernel stack exhaustion risk).
  * `git_unpack_packfile()` allocates `(num_objs ? num_objs : 1u) * sizeof(pack_idx_t)` using an untrusted 32-bit `num_objs` header value with no upper bound (32-bit multiplication wrap / OOM DoS).

### S2 [P1 / High] -- X.509 Chain Validation Missing `basicConstraints` & Validity Window (`FIXED` -- `484759eb`)
* **Locations**: `kernel/x509.c:180-181`, `kernel/x509.c:417-473`
* **Evidence**:
  * `tls_cert_parse()` reads `not_before` and `not_after`, but `tls_cert_check_chain()` never compares them against `time_get_unix()`.
  * Intermediate chain walking (`x509.c:450-467`) verifies subject/issuer byte equality and signature, but never checks X.509 `basicConstraints` (`cA == TRUE`) or `keyUsage` (`keyCertSign`). Any CA-signed leaf certificate can act as an intermediate CA and sign forged certificates for arbitrary hostnames.

### S3 [P1 / High] -- 32-Bit Integer Wrap & Stored-Size Mismatch in EPUB ZIP Extraction (`FIXED` -- `484759eb`)
* **Locations**: `fs/epub.c:170-192`
* **Evidence**:
  * Line 185 checks `if (e->uncomp_size + e->comp_size > scratch_cap)` using 32-bit unsigned arithmetic on untrusted ZIP central directory fields. Values summing past `2^32` wrap modulo `2^32`, bypassing the cap and passing an oversized output length to `zlib_inflate_raw()`.
  * Lines 170-176 (`method == 0`, stored) verify `e->comp_size <= b->file_size - payload_off` but then read `e->uncomp_size` without checking `e->uncomp_size == e->comp_size`.

### S4 [P1 / High] -- `shell_exec_untrusted()` (`ea` AI Agent Sandbox) Policy Gaps (`FIXED` -- `484759eb`)
* **Locations**: `kernel/shell.c:6986-6996`, `kernel/privilege.c:59-61`
* **Evidence**:
  * `g_privileged[]` blocks `httpd`, `identity`, `mqttcfg`, `netcfg`, `otakey`, `p9key`, `peers`, `poke`, `script`, `sdio`, `setup`, `tls`, `wlan`, but omits `peek` (arbitrary M-mode physical RAM read -- can dump TLS/SSH keys, Wi-Fi PSKs, and 9P grants), `provision`, `p9auth`, `p9share`, `ssh`, `ssh-keygen`, `git`, `format`, `reboot`, and `cpufreq`.
  * `privileged_cmd_refused()` checks `cmd_line[n] == ' '` (missing `\t` tab delimiter; leading whitespace must also be normalized before matching).
  * `privileged_path_refused()` protects `*/system/etc/*` only, leaving `/.ssh/*`, `/dev/ota`, `/dev/setup`, `/dev/owner`, `/dev/tls*`, and `/dev/idstore` open to untrusted shell/Lisp writes.

### S5 [P1 / Medium-High] -- RV32 Kernel Trap Stack Unbounded Re-Entry (`FIXED` -- `484759eb`)
* **Locations**: `arch/riscv/common/entry.S:531`, `arch/riscv/common/trap.c:1004`
* **Evidence**:
  * Reproduced live during Milestone `86.1` (`tests/quick.py screen settings reader writer input editor launcher python` on `rv32`): nested M-mode trap re-entry decremented `sp` below RAM (`0x80000000`) into flash MMIO (`sp=0x23948710`, `mcause=0x7`, `mepc=0x8006dfb6`, `pflash_write` at `0x21ffff80`) and overwrote `.text` before halting.
  * Needs an assembly `sp` floor guard in `trap_vector_entry` plus root-cause diagnosis of the `launcher` -> `python` trigger.

### S6 [P2 / Medium] -- Predictable TCP ISNs & Plaintext SSH Private Keys (`FIXED` / `ACCEPTED` -- `a78d2020`)
* **Locations**: `net/tcp.c:199`, `net/ssh_cli.c`
* **Evidence**:
  * `g_iss_counter = 0x1000` is a predictable counter. Acceptable on a closed LAN behind 9P auth, but LugalOS now initiates outbound WAN TCP connections (`https://`, `ssh`, `git`, `mip`). Mix `random_bytes()` (RFC 6528 style) when hardware entropy is present.
  * Raw Ed25519 private key seeds on FAT32 (`/sd0/.ssh/id_ed25519`) rely entirely on S1 and S4 containment.

### S7 [P2 / Medium] -- Remaining Audit Targets Requiring Deep Review & Fuzzing (`FIXED` & `VERIFIED` -- `a78d2020`, `cf288828`, `5882e67a`)
* **Locations**: `net/ssh.c`, `arch/riscv/common/elf.c`, `fs/fat32.c`, `drivers/ttf.c`, `fs/markdown.c`, `fs/latex_math.c`, `user/zmachine/`, `net/httpd.c`, `net/mqtt.c`, `net/mqttd.c`
* **Evidence / Scope**:
  * Verify `net/ssh.c` wipes session keys and shared secrets on every disconnect/error path.
  * Audit `arch/riscv/common/elf.c` for segment overlap and strict W^X enforcement.
  * Audit `fs/fat32.c` BPB/cluster-loop handling, `drivers/ttf.c` `GSUB` cycle bounds, `fs/markdown.c` & `fs/latex_math.c` recursion depth caps, and `net/httpd.c` / `net/mqtt*.c` request/packet limits.

---

## 5. Testing & Hardening Strategy (Executed in Phase 88)

### Phase A -- Immediate P0/P1 Fixes (Phase 88.0 `484759eb`, 88.1 `a78d2020`, `cf288828`)
`DONE` -- `S1` through `S7` remediated with deterministic negative regression tests in `tests/host/` (32/32 ASan/UBSan harnesses including `zmachine_host`) and expanded `privselftest`.

### Phase B -- Continuous Fuzzing Architecture (`tests/fuzz/`, Phase 88.2 `1c31d6a2`, 88.3 `5882e67a`)
`DONE` -- 13 Clang libFuzzer targets (`-fsanitize=fuzzer,address,undefined`) reuse `tests/host/shim.c` with tracked seed corpora and a smoke runner (`TIME=3`) wired into `tests/runner.py`. All 13 targets completed 60 s runs with zero crashes, leaks, or UB after fixing the `git_apply_delta()` 2.4 GB OOM bug (`1c31d6a2`).
1. **`fuzz_tls_client` & `fuzz_x509`**: Hostile server flight, `max_fragment_length`, `TLS_CLIENT_RX_MAX` fragmentation, DER/ASN.1/SAN/chain parsing.
2. **`fuzz_git_pack` & `fuzz_zlib`**: Crafted `PACK` headers, `OFS_DELTA`/`REF_DELTA` chains, decompression bombs, and tree checkout paths.
3. **`fuzz_ssh`**: Binary packet framing, KEX, host-key decoding, and channel frames.
4. **`fuzz_epub` & `fuzz_ttf`**: Malformed ZIP central directories, OPF/NCX XML, `sfnt`/`GSUB`/`GPOS` tables (seeded with a valid 7-table TTF).
5. **`fuzz_9p` & `fuzz_http_ws`**: `9P2000`/`9P2000.lp` frames, HTTP URL parsing, WebSocket frames.
6. **`fuzz_net_ip_tcp_dns`, `fuzz_fat32`, `fuzz_elf`, `fuzz_markdown_latex`**: Crafted packets, BPBs, ELF program headers, deeply nested Markdown/LaTeX.

### Phase C -- Static Analysis & Compiler Hardening (Phase 88.4 `2449d82e`)
`DONE`:
* `-Wformat-security` enabled in `COMMON_CFLAGS` (`CMakeLists.txt`); all 16 presets rebuild warning-free.
* GCC 16.2.1 `-fanalyzer` (`-c -o /dev/null`) sweep over 18 files in `kernel/`, `net/`, and `fs/`: zero real defects (2 benign CWE-457 false positives in `fs/epub.c:216` and `fs/fat32.c:835,2363`).
* Assembly `sp` floor guard added in `trap_vector_entry` (`arch/riscv/common/entry.S`).
* Extended `privselftest` verified in `tests/runner.py` and QEMU.

---

**Navigation:** [<- System Programmer Manual](index.md) | [Documentation Index](../README.md)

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

## 4. Verified Findings (Severity-Ranked)

### S1 [P0 / Critical-High] -- Git Tree Checkout Path Traversal & Packfile Bounds
* **Locations**: `net/git.c:717-750`, `net/git.c:784-789`, `net/git_pack.c:109`
* **Evidence**:
  * `checkout_tree_rec()` builds `rel` and `full` paths from remote tree entry names without rejecting `..`, leading `/`, embedded `/`, or `.git` (case-insensitive on FAT32). A malicious remote repository can overwrite arbitrary files (e.g., `/sd0/system/etc/...`, `/sd0/.ssh/id_ed25519`).
  * `git_checkout_ref()` concatenates `ref_or_hex` directly onto `.git/refs/heads/` without rejecting `..`.
  * `checkout_tree_rec()` lacks a recursion depth cap (kernel stack exhaustion risk).
  * `git_unpack_packfile()` allocates `(num_objs ? num_objs : 1u) * sizeof(pack_idx_t)` using an untrusted 32-bit `num_objs` header value with no upper bound (32-bit multiplication wrap / OOM DoS).

### S2 [P1 / High] -- X.509 Chain Validation Missing `basicConstraints` & Validity Window
* **Locations**: `kernel/x509.c:180-181`, `kernel/x509.c:417-473`
* **Evidence**:
  * `tls_cert_parse()` reads `not_before` and `not_after`, but `tls_cert_check_chain()` never compares them against `time_get_unix()`.
  * Intermediate chain walking (`x509.c:450-467`) verifies subject/issuer byte equality and signature, but never checks X.509 `basicConstraints` (`cA == TRUE`) or `keyUsage` (`keyCertSign`). Any CA-signed leaf certificate can act as an intermediate CA and sign forged certificates for arbitrary hostnames.

### S3 [P1 / High] -- 32-Bit Integer Wrap & Stored-Size Mismatch in EPUB ZIP Extraction
* **Locations**: `fs/epub.c:170-192`
* **Evidence**:
  * Line 185 checks `if (e->uncomp_size + e->comp_size > scratch_cap)` using 32-bit unsigned arithmetic on untrusted ZIP central directory fields. Values summing past `2^32` wrap modulo `2^32`, bypassing the cap and passing an oversized output length to `zlib_inflate_raw()`.
  * Lines 170-176 (`method == 0`, stored) verify `e->comp_size <= b->file_size - payload_off` but then read `e->uncomp_size` without checking `e->uncomp_size == e->comp_size`.

### S4 [P1 / High] -- `shell_exec_untrusted()` (`ea` AI Agent Sandbox) Policy Gaps
* **Locations**: `kernel/shell.c:6986-6996`, `kernel/privilege.c:59-61`
* **Evidence**:
  * `g_privileged[]` blocks `httpd`, `identity`, `mqttcfg`, `netcfg`, `otakey`, `p9key`, `peers`, `poke`, `script`, `sdio`, `setup`, `tls`, `wlan`, but omits `peek` (arbitrary M-mode physical RAM read -- can dump TLS/SSH keys, Wi-Fi PSKs, and 9P grants), `provision`, `p9auth`, `p9share`, `ssh`, `ssh-keygen`, `git`, `format`, `reboot`, and `cpufreq`.
  * `privileged_cmd_refused()` checks `cmd_line[n] == ' '` (missing `\t` tab delimiter; leading whitespace must also be normalized before matching).
  * `privileged_path_refused()` protects `*/system/etc/*` only, leaving `/.ssh/*`, `/dev/ota`, `/dev/setup`, `/dev/owner`, `/dev/tls*`, and `/dev/idstore` open to untrusted shell/Lisp writes.

### S5 [P1 / Medium-High] -- RV32 Kernel Trap Stack Unbounded Re-Entry
* **Locations**: `arch/riscv/common/entry.S:531`, `arch/riscv/common/trap.c:1004`
* **Evidence**:
  * Reproduced live during Milestone `86.1` (`tests/quick.py screen settings reader writer input editor launcher python` on `rv32`): nested M-mode trap re-entry decremented `sp` below RAM (`0x80000000`) into flash MMIO (`sp=0x23948710`, `mcause=0x7`, `mepc=0x8006dfb6`, `pflash_write` at `0x21ffff80`) and overwrote `.text` before halting.
  * Needs an assembly `sp` floor guard in `trap_vector_entry` plus root-cause diagnosis of the `launcher` -> `python` trigger.

### S6 [P2 / Medium] -- Predictable TCP ISNs & Plaintext SSH Private Keys
* **Locations**: `net/tcp.c:199`, `net/ssh_cli.c`
* **Evidence**:
  * `g_iss_counter = 0x1000` is a predictable counter. Acceptable on a closed LAN behind 9P auth, but LugalOS now initiates outbound WAN TCP connections (`https://`, `ssh`, `git`, `mip`). Mix `random_bytes()` (RFC 6528 style) when hardware entropy is present.
  * Raw Ed25519 private key seeds on FAT32 (`/sd0/.ssh/id_ed25519`) rely entirely on S1 and S4 containment.

### S7 [P2 / Medium] -- Remaining Audit Targets Requiring Deep Review & Fuzzing
* **Locations**: `net/ssh.c`, `arch/riscv/common/elf.c`, `fs/fat32.c`, `drivers/ttf.c`, `fs/markdown.c`, `fs/latex_math.c`, `user/zmachine/`, `net/httpd.c`, `net/mqtt.c`, `net/mqttd.c`
* **Evidence / Scope**:
  * Verify `net/ssh.c` wipes session keys and shared secrets on every disconnect/error path.
  * Audit `arch/riscv/common/elf.c` for segment overlap and strict W^X enforcement.
  * Audit `fs/fat32.c` BPB/cluster-loop handling, `drivers/ttf.c` `GSUB` cycle bounds, `fs/markdown.c` & `fs/latex_math.c` recursion depth caps, and `net/httpd.c` / `net/mqtt*.c` request/packet limits.

---

## 5. Testing & Hardening Strategy (Feeds Phase 88)

### Phase A -- Immediate P0/P1 Fixes (Phase 88.0)
Fix `S1` through `S6` with surgical patches and deterministic negative regression tests in `tests/host/` and `privselftest`.

### Phase B -- Continuous Fuzzing Architecture (`tests/fuzz/`)
Build Clang libFuzzer targets (`-fsanitize=fuzzer,address,undefined`) reusing `tests/host/shim.c`, with committed seed corpora and a fast CI smoke budget (`-max_total_time=10`). Priority order:
1. **`fuzz_tls_client` & `fuzz_x509`**: Hostile server flight (`ServerHello`, `EncryptedExtensions`/`max_fragment_length`, `Certificate`, `CertificateVerify`, `Finished`, post-handshake records against `TLS_CLIENT_RX_MAX`) and DER/ASN.1/SAN/chain parsing. *(Note: `tests/host/tls_host.c` already tests client vs `s_server` + 2,000 fuzzed records; libFuzzer replaces fixed-seed mutation with coverage-guided fuzzing.)*
2. **`fuzz_git_pack` & `fuzz_zlib`**: Crafted `PACK` headers, `OFS_DELTA`/`REF_DELTA` chains, decompression bombs, and tree checkout paths.
3. **`fuzz_ssh`**: Binary packet framing, KEX, host-key decoding, and channel frames.
4. **`fuzz_epub` & `fuzz_ttf`**: Malformed ZIP central directories, OPF/NCX XML, `sfnt`/`GSUB`/`GPOS` tables.
5. **`fuzz_9p` & `fuzz_http_ws`**: `9P2000`/`9P2000.lp` frames, HTTP request/header/chunked parsing, WebSocket frames.
6. **`fuzz_net_ip_tcp_dns`, `fuzz_fat32`, `fuzz_elf`, `fuzz_markdown_latex`**: Crafted packets, BPBs, ELF program headers, deeply nested Markdown/LaTeX.

### Phase C -- Static Analysis & Compiler Hardening
* Add `-Wformat-security` to default builds.
* Run periodic GCC `-fanalyzer` / `cppcheck` sweeps over `net/`, `fs/`, and `kernel/x509.c`.
* Add assembly `sp` floor guard in RV32/RV64 `trap_vector_entry` (`arch/riscv/common/entry.S`).
* Extend `privselftest` to verify every blocked command, tab/leading-whitespace variants, and protected paths (`/.ssh/*`, `/dev/*`).

---

**Navigation:** [<- System Programmer Manual](index.md) | [Documentation Index](../README.md)

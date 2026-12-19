# LugalOS libFuzzer Harnesses

Coverage-guided fuzz targets built with Clang `-fsanitize=fuzzer,address,undefined`.
Each harness reuses `tests/host/shim.c` plus deterministic RNG/clock overrides in
`fuzz_common.c`.

## Commands

```bash
make -C tests/fuzz                  # Build all targets into build/fuzz/
make -C tests/fuzz smoke TIME=10    # 10 s smoke pass per target (copies corpora)
make -C tests/fuzz fuzz             # 60 s pass per target
```

Tracked seed corpora live in `tests/fuzz/corpus/<target>/`. The Makefile copies
each corpus into `build/fuzz/work/<target>/` before running so generated inputs
never dirty the working tree.

## Targets (Milestone 88.2)

- `fuzz_tls_client`: TLS 1.3 client & server state machines, record reassembly,
  fragmentation (`TLS_CLIENT_RX_MAX` / `TLS_RECORD_MAX`), `max_fragment_length`.
- `fuzz_x509`: ASN.1 DER/PEM/base64, `tls_cert_parse`, `tls_cert_check`,
  `tls_cert_check_chain`, `tls_trust_store_init`.
- `fuzz_git_pack`: `git_apply_delta`, `git_unpack_packfile` (raw and SHA-1-fixed
  PACK v2), `git_checkout_tree`, `git_checkout_ref`.
- `fuzz_zlib`: `zlib_inflate`, `zlib_inflate_raw`, `zlib_deflate` round-trip,
  Adler-32, CRC-32.
- `fuzz_ssh`: SSH-2 banner, KEXINIT, X25519 ECDH reply, framing, channel I/O,
  Ed25519 pubkey formatting & SHA-256 fingerprint.

## Targets (Milestone 88.3)

- `fuzz_epub`: `epub_open`, `epub_load_chapter_md`, `epub_find_spine_href`,
  `epub_xhtml_to_md`.
- `fuzz_ttf`: `ttf_open_mem`, `ttf_glyph_index`, `ttf_advance_px`,
  `ttf_rasterize_glyph_id`, `ttf_ot_init`, `ttf_ot_shape`.
- `fuzz_9p`: `p9_server_process` across all 3 auth policies (`NOT_REQUIRED`,
  `REQUIRED`, `REQUIRED_RO`) over an in-memory VFS.
- `fuzz_http_ws`: `ws_parse_header`, `ws_unmask`, `ws_build_header`,
  `http_parse_url_ex`, `http_parse_url`, `ws_accept_key`.
- `fuzz_net_ip_tcp_dns`: `arp_input`, `ip_input`, and `tcp_service` against
  bound UDP (7777) and TCP (564) listeners.
- `fuzz_fat32`: `fat32_init_quiet`, `fat32_readdir`, `fat32_read_at`,
  `fat32_find_file`, `fat32_read_file`, `fat32_write_file`,
  `fat32_remove_file`, `fat32_check` over an in-memory 256-sector disk.
- `fuzz_elf`: `elf_spawn` over unmodified `arch/riscv/common/elf.c` with
  stubbed VFS, `mem_domain`, `sched`, and `palloc`.
- `fuzz_markdown_latex`: `md_parse_line`, `md_span_init`/`md_span_next`,
  `md_parse_table_cells`, `md_heading_slug`, `latex_parse`, `latex_layout`,
  all 3 renderers (`canvas1`, `gray8`, `rgb565`), `latex_to_unicode`.

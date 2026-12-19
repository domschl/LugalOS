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

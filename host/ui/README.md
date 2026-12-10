# LugalOS Host SDL3 UI Runner

Builds and runs the LugalOS `reader` (and upcoming `writer`) views natively on Linux under SDL3, sharing the exact `drivers/md_render.c`, `drivers/ugui.c`, `drivers/ttf_cache.c`, and `drivers/reader_view.c` code used on hardware.

## Build & Test

```bash
make -C host/ui
make -C host/ui test
```

## Run

```bash
./host/ui/bin/lugal-reader --profile tab5 doc/user/cas.md
```

Profiles: `rp2350` (800x480 1-bpp), `lcd7b` (1024x600 1x AA), `tab5` (1280x720 2x HiDPI AA), `vf2` (1920x1080 2x HiDPI AA).

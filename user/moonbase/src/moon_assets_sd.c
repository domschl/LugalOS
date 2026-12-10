/* user/moonbase/src/moon_assets_sd.c — Load Moonbase sprites & textures from SD/NVMe.
 *
 * Reads /nvme0/games/moonbase.pak or /sd0/games/moonbase.pak into PSRAM
 * (palloc_pages_bulk + BULK_BSS) on demand so ~221 KB of RGB565 asset data
 * does not consume ESP32-P4 XIP flash slot space.
 */

#include "moon_sprites.h"
#include "moon_textures.h"
#include "lugalos_config.h"

#if defined(CONFIG_BOARD_ESP32P4) || defined(CONFIG_BOARD_VISIONFIVE2)

#include "fs/vfs.h"
#include "kernel/crc32.h"
#include "kernel/palloc.h"
#include "kernel/printk.h"

#include <string.h>

#define MPAK_VERSION              1u
#define MPAK_SPRITE_BYTES         196608u
#define MPAK_REGOLITH_PAL_BYTES   32u
#define MPAK_REGOLITH_4BIT_BYTES  8192u
#define MPAK_CLIFF_BYTES          16384u
#define MPAK_PAYLOAD_BYTES        (MPAK_SPRITE_BYTES + MPAK_REGOLITH_PAL_BYTES + \
                                   MPAK_REGOLITH_4BIT_BYTES + MPAK_CLIFF_BYTES)

typedef struct {
    uint8_t  magic[4];
    uint32_t version;
    uint32_t payload_bytes;
    uint32_t crc32;
    uint32_t sprite_bytes;
    uint32_t regolith_pal_bytes;
    uint32_t regolith_4bit_bytes;
    uint32_t cliff_bytes;
} mpak_header_t;

/* single task: the one holding s_moon_session (moonbase_run()). */
uint16_t g_tex_regolith[16384] BULK_BSS;
/* single task: the one holding s_moon_session (moonbase_run()). */
uint16_t g_tex_cliff[8192] BULK_BSS;

/* single task: the one holding s_moon_session (moonbase_run()). */
moon_surface_t g_surf_lander         BULK_BSS;
/* single task: the one holding s_moon_session (moonbase_run()). */
moon_surface_t g_surf_solar_array    BULK_BSS;
/* single task: the one holding s_moon_session (moonbase_run()). */
moon_surface_t g_surf_battery_bank   BULK_BSS;
/* single task: the one holding s_moon_session (moonbase_run()). */
moon_surface_t g_surf_habitat_dome   BULK_BSS;
/* single task: the one holding s_moon_session (moonbase_run()). */
moon_surface_t g_surf_sinterer       BULK_BSS;
/* single task: the one holding s_moon_session (moonbase_run()). */
moon_surface_t g_surf_o2_extractor   BULK_BSS;
/* single task: the one holding s_moon_session (moonbase_run()). */
moon_surface_t g_surf_hydrolox_plant BULK_BSS;
/* single task: the one holding s_moon_session (moonbase_run()). */
moon_surface_t g_surf_cryo_dewar     BULK_BSS;
/* single task: the one holding s_moon_session (moonbase_run()). */
moon_surface_t g_surf_landing_pad    BULK_BSS;
/* single task: the one holding s_moon_session (moonbase_run()). */
moon_surface_t g_surf_starship       BULK_BSS;

/* single task: the one holding s_moon_session (moonbase_run()). */
static uint16_t *s_sprite_slab BULK_BSS;
/* single task: the one holding s_moon_session (moonbase_run()). */
static uint32_t  s_sprite_pages BULK_BSS;
/* single task: the one holding s_moon_session (moonbase_run()). */
static bool      s_assets_loaded BULK_BSS;

static bool read_exact(int fd, uint64_t *off, void *dst, uint32_t len) {
    uint8_t *p = (uint8_t *)dst;
    uint32_t done = 0;
    while (done < len) {
        int n = vfs_pread(fd, p + done, len - done, *off + done);
        if (n <= 0) return false;
        done += (uint32_t)n;
    }
    *off += len;
    return true;
}

static void bind_surfaces(uint16_t *slab) {
    static const struct {
        moon_surface_t *surf;
        int             w;
        int             h;
    } k_slots[] = {
        { &g_surf_lander,         SPRITE_LANDER_W,         SPRITE_LANDER_H },
        { &g_surf_solar_array,    SPRITE_SOLAR_ARRAY_W,    SPRITE_SOLAR_ARRAY_H },
        { &g_surf_battery_bank,   SPRITE_BATTERY_BANK_W,   SPRITE_BATTERY_BANK_H },
        { &g_surf_habitat_dome,   SPRITE_HABITAT_DOME_W,   SPRITE_HABITAT_DOME_H },
        { &g_surf_sinterer,       SPRITE_SINTERER_W,       SPRITE_SINTERER_H },
        { &g_surf_o2_extractor,   SPRITE_O2_EXTRACTOR_W,   SPRITE_O2_EXTRACTOR_H },
        { &g_surf_hydrolox_plant, SPRITE_HYDROLOX_PLANT_W, SPRITE_HYDROLOX_PLANT_H },
        { &g_surf_cryo_dewar,     SPRITE_CRYO_DEWAR_W,     SPRITE_CRYO_DEWAR_H },
        { &g_surf_landing_pad,    SPRITE_LANDING_PAD_W,    SPRITE_LANDING_PAD_H },
        { &g_surf_starship,       SPRITE_STARSHIP_W,       SPRITE_STARSHIP_H },
    };
    uint32_t off = 0;
    for (unsigned i = 0; i < (unsigned)(sizeof(k_slots) / sizeof(k_slots[0])); i++) {
        k_slots[i].surf->pixels = slab ? (slab + off) : NULL;
        k_slots[i].surf->width = k_slots[i].w;
        k_slots[i].surf->height = k_slots[i].h;
        k_slots[i].surf->stride = k_slots[i].w;
        off += (uint32_t)k_slots[i].w * (uint32_t)k_slots[i].h;
    }
}

bool moon_assets_load(void) {
    if (s_assets_loaded) return true;

    static const char *const k_paths[] = {
        "/nvme0/games/moonbase.pak",
        "/sd0/games/moonbase.pak",
    };
    int fd = -1;
    for (unsigned i = 0; i < 2u && fd < 0; i++) {
        fd = vfs_open(k_paths[i], VFS_O_READ);
    }
    if (fd < 0) {
        printk("[moonbase] missing moonbase.pak on /sd0/games/ (sync sd_root via p9sync.py)\n");
        return false;
    }

    uint64_t off = 0;
    mpak_header_t hdr;
    if (!read_exact(fd, &off, &hdr, sizeof(hdr)) ||
        memcmp(hdr.magic, "MPAK", 4) != 0 ||
        hdr.version != MPAK_VERSION ||
        hdr.payload_bytes != MPAK_PAYLOAD_BYTES ||
        hdr.sprite_bytes != MPAK_SPRITE_BYTES ||
        hdr.regolith_pal_bytes != MPAK_REGOLITH_PAL_BYTES ||
        hdr.regolith_4bit_bytes != MPAK_REGOLITH_4BIT_BYTES ||
        hdr.cliff_bytes != MPAK_CLIFF_BYTES) {
        printk("[moonbase] invalid moonbase.pak header\n");
        vfs_close(fd);
        return false;
    }

    uint32_t sprite_pages = (MPAK_SPRITE_BYTES + 4095u) / 4096u;
    uint16_t *slab = (uint16_t *)palloc_pages_bulk(sprite_pages);
    uint8_t *reg4 = (uint8_t *)palloc_pages_bulk(2u);
    if (!slab || !reg4) {
        printk("[moonbase] out of PSRAM for moonbase.pak\n");
        if (slab) palloc_free(slab, sprite_pages);
        if (reg4) palloc_free(reg4, 2u);
        vfs_close(fd);
        return false;
    }

    uint16_t pal[16];
    bool ok = read_exact(fd, &off, slab, MPAK_SPRITE_BYTES) &&
              read_exact(fd, &off, pal, MPAK_REGOLITH_PAL_BYTES) &&
              read_exact(fd, &off, reg4, MPAK_REGOLITH_4BIT_BYTES) &&
              read_exact(fd, &off, g_tex_cliff, MPAK_CLIFF_BYTES);
    vfs_close(fd);

    if (!ok) {
        printk("[moonbase] truncated moonbase.pak\n");
        palloc_free(reg4, 2u);
        palloc_free(slab, sprite_pages);
        return false;
    }

    uint32_t crc = 0xFFFFFFFFu;
    crc = crc32_update(crc, slab, MPAK_SPRITE_BYTES);
    crc = crc32_update(crc, pal, MPAK_REGOLITH_PAL_BYTES);
    crc = crc32_update(crc, reg4, MPAK_REGOLITH_4BIT_BYTES);
    crc = crc32_update(crc, g_tex_cliff, MPAK_CLIFF_BYTES);
    crc ^= 0xFFFFFFFFu;
    if (crc != hdr.crc32) {
        printk("[moonbase] moonbase.pak CRC mismatch (got 0x%08lx, want 0x%08lx)\n",
               (unsigned long)crc, (unsigned long)hdr.crc32);
        palloc_free(reg4, 2u);
        palloc_free(slab, sprite_pages);
        return false;
    }

    for (unsigned i = 0; i < MPAK_REGOLITH_4BIT_BYTES; i++) {
        uint8_t b = reg4[i];
        g_tex_regolith[i * 2u]      = pal[(b >> 4) & 0x0Fu];
        g_tex_regolith[i * 2u + 1u] = pal[b & 0x0Fu];
    }
    palloc_free(reg4, 2u);

    s_sprite_slab = slab;
    s_sprite_pages = sprite_pages;
    bind_surfaces(slab);
    s_assets_loaded = true;
    return true;
}

void moon_assets_unload(void) {
    bind_surfaces(NULL);
    if (s_sprite_slab) {
        palloc_free(s_sprite_slab, s_sprite_pages);
        s_sprite_slab = NULL;
        s_sprite_pages = 0;
    }
    s_assets_loaded = false;
}

void moon_textures_init(void) {
    if (!s_assets_loaded) {
        (void)moon_assets_load();
    }
}

#else

bool moon_assets_load(void) { return true; }
void moon_assets_unload(void) {}
void moon_textures_init(void) {}

#endif /* CONFIG_BOARD_ESP32P4 || CONFIG_BOARD_VISIONFIVE2 */

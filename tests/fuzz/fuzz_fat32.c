#include "fuzz_common.h"
#include "fs/fat32.h"

#include <stdlib.h>
#include <string.h>

#define FUZZ_SECTOR 512u
#define FUZZ_BLOCKS 256u
#define FUZZ_DISK_BYTES (FUZZ_SECTOR * FUZZ_BLOCKS)

static uint8_t *g_fuzz_disk = NULL;
static uint32_t g_fuzz_blocks = 0;

static int mem_read(block_dev_t *d, void *buf, uint32_t lba, uint32_t n) {
    (void)d;
    if (!g_fuzz_disk || lba >= g_fuzz_blocks || n > g_fuzz_blocks - lba) return -1;
    memcpy(buf, g_fuzz_disk + (size_t)lba * FUZZ_SECTOR, (size_t)n * FUZZ_SECTOR);
    return 0;
}

static int mem_write(block_dev_t *d, const void *buf, uint32_t lba, uint32_t n) {
    (void)d;
    if (!g_fuzz_disk || lba >= g_fuzz_blocks || n > g_fuzz_blocks - lba) return -1;
    memcpy(g_fuzz_disk + (size_t)lba * FUZZ_SECTOR, buf, (size_t)n * FUZZ_SECTOR);
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size < FUZZ_SECTOR || size > FUZZ_DISK_BYTES) return 0;

    uint8_t *disk = (uint8_t *)calloc(1u, FUZZ_DISK_BYTES);
    if (!disk) return 0;
    memcpy(disk, data, size);
    g_fuzz_disk = disk;
    g_fuzz_blocks = FUZZ_BLOCKS;

    block_dev_t dev = {
        .name = "fuzzfat",
        .block_size = FUZZ_SECTOR,
        .num_blocks = FUZZ_BLOCKS,
        .read_blocks = mem_read,
        .write_blocks = mem_write,
    };

    fat32_fs_t fs;
    memset(&fs, 0, sizeof(fs));
    if (fat32_init_quiet(&fs, &dev, true) == 0) {
        char name[64];
        fat32_dir_entry_t de;
        fat32_cursor_t cur;
        memset(&cur, 0, sizeof(cur));
        for (uint32_t i = 0; i < 16u; i++) {
            if (fat32_readdir(&fs, fs.root_dir_cluster, i, &cur, name, sizeof(name), &de) != 0) break;
            if (!(de.attr & FAT32_ATTR_DIRECTORY)) {
                uint8_t buf[512];
                (void)fat32_read_at(&fs, &de, buf, sizeof(buf), 0, NULL);
            }
        }
        fat32_dir_entry_t a_de;
        if (fat32_find_file(&fs, "/a.txt", &a_de) == 0) {
            uint8_t fbuf[512];
            (void)fat32_read_file(&fs, &a_de, fbuf, sizeof(fbuf));
        }
        (void)fat32_write_file(&fs, "/w.txt", "hi", 2u);
        (void)fat32_remove_file(&fs, "/w.txt");

        uint32_t nb = (fs.total_clusters + 2u + 7u) / 8u;
        if (nb > 0 && nb <= 4096u) {
            uint8_t *bits = (uint8_t *)malloc(nb);
            if (bits) {
                uint32_t q[16];
                fat32_check_t rep;
                (void)fat32_check(&fs, bits, nb, q, 16u, &rep);
                free(bits);
            }
        }
    }

    g_fuzz_disk = NULL;
    g_fuzz_blocks = 0;
    free(disk);
    return 0;
}

/* host/ui/lugalos_config.h — Host UI runner configuration */
#ifndef LUGALOS_CONFIG_H
#define LUGALOS_CONFIG_H

#define CONFIG_PALLOC_MAX_PAGES   8192
#define CONFIG_PALLOC_BULK_PAGES  4096
#define CONFIG_PSRAM_BYTES        (32u * 1024u * 1024u)
#define CONFIG_UGUI               1
#define CONFIG_LCD_TERM           1
#define CONFIG_ENABLE_CC          1
#define CONFIG_FONT_CELL_W        8
#define CONFIG_FONT_CELL_H        16
#define CONFIG_NODE_PERSONA       "host-ui"

#endif /* LUGALOS_CONFIG_H */

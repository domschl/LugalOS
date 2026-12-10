#ifndef MOON_SPRITES_H
#define MOON_SPRITES_H

#include <stdbool.h>
#include <stdint.h>
#include "moon_blitter.h"

#define MOON_KEY_COLOR 0x0000

#define SPRITE_LANDER_W 64
#define SPRITE_LANDER_H 64
#define SPRITE_SOLAR_ARRAY_W 64
#define SPRITE_SOLAR_ARRAY_H 48
#define SPRITE_BATTERY_BANK_W 64
#define SPRITE_BATTERY_BANK_H 48
#define SPRITE_HABITAT_DOME_W 96
#define SPRITE_HABITAT_DOME_H 80
#define SPRITE_SINTERER_W 64
#define SPRITE_SINTERER_H 48
#define SPRITE_O2_EXTRACTOR_W 64
#define SPRITE_O2_EXTRACTOR_H 48
#define SPRITE_HYDROLOX_PLANT_W 96
#define SPRITE_HYDROLOX_PLANT_H 80
#define SPRITE_CRYO_DEWAR_W 64
#define SPRITE_CRYO_DEWAR_H 48
#define SPRITE_LANDING_PAD_W 256
#define SPRITE_LANDING_PAD_H 224
#define SPRITE_STARSHIP_W 48
#define SPRITE_STARSHIP_H 128

#if defined(MOONBASE_EXTERNAL_ASSETS)
extern moon_surface_t g_surf_lander;
extern moon_surface_t g_surf_solar_array;
extern moon_surface_t g_surf_battery_bank;
extern moon_surface_t g_surf_habitat_dome;
extern moon_surface_t g_surf_sinterer;
extern moon_surface_t g_surf_o2_extractor;
extern moon_surface_t g_surf_hydrolox_plant;
extern moon_surface_t g_surf_cryo_dewar;
extern moon_surface_t g_surf_landing_pad;
extern moon_surface_t g_surf_starship;

bool moon_assets_load(void);
void moon_assets_unload(void);
#else
extern const uint16_t g_sprite_lander[4096];
extern const moon_surface_t g_surf_lander;

extern const uint16_t g_sprite_solar_array[3072];
extern const moon_surface_t g_surf_solar_array;

extern const uint16_t g_sprite_battery_bank[3072];
extern const moon_surface_t g_surf_battery_bank;

extern const uint16_t g_sprite_habitat_dome[7680];
extern const moon_surface_t g_surf_habitat_dome;

extern const uint16_t g_sprite_sinterer[3072];
extern const moon_surface_t g_surf_sinterer;

extern const uint16_t g_sprite_o2_extractor[3072];
extern const moon_surface_t g_surf_o2_extractor;

extern const uint16_t g_sprite_hydrolox_plant[7680];
extern const moon_surface_t g_surf_hydrolox_plant;

extern const uint16_t g_sprite_cryo_dewar[3072];
extern const moon_surface_t g_surf_cryo_dewar;

extern const uint16_t g_sprite_landing_pad[57344];
extern const moon_surface_t g_surf_landing_pad;

extern const uint16_t g_sprite_starship[6144];
extern const moon_surface_t g_surf_starship;

static inline bool moon_assets_load(void) { return true; }
static inline void moon_assets_unload(void) {}
#endif

#endif /* MOON_SPRITES_H */

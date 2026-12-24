#include "drivers/sensor_hub.h"
#include "kernel/lock.h"
#include "drivers/i2c_bus.h"
#include "drivers/bme280.h"
#include "drivers/bme680.h"
#include "drivers/ccs811.h"
#include "drivers/sgp30.h"
#include "drivers/scd4x.h"
#include "drivers/tlv493d.h"
#include "drivers/mmc5983.h"
#include "drivers/rm3100.h"
#include "drivers/tsl2561.h"
#include "drivers/tsl2591.h"
#include "drivers/mics6814.h"
#include "drivers/mhz19b.h"
#include "drivers/hdc1080.h"
#include "drivers/ina226.h"
#include "drivers/bmi270.h"
#include "drivers/tmp117.h"
#include "drivers/mcp9808.h"
#include "drivers/at24c32.h"
#include "kernel/printk.h"
#include "kernel/console.h"
#include "kernel/sched.h"
#include "kernel/time.h"
#include "kernel/identity.h"
#include "kernel/chan.h"
#include <string.h>

/* Centralized Sensor Hub.
 *
 * Keeps cached readings and staleness timers for all probed environmental
 * sensors. Bus-free readers (such as /proc/sensors and 9P) read from this cache.
 */

typedef struct {
    sensor_dev_t *dev;
    int32_t       raw_val[SENSOR_CHAN_MAX];
    int32_t       filtered_val[SENSOR_CHAN_MAX];
    uint32_t      valid;                          /* bit per sensor_chan_t */
    uint32_t      last_sample_s[SENSOR_CHAN_MAX]; /* seconds since boot */
    uint32_t      sample_count;
    uint32_t      fail_count;
    uint64_t      next_due_ms;   /* devices with their own period_ms only */
} dev_cache_t;

static inline bool cache_has(const dev_cache_t *c, uint32_t ch) {
    return (c->valid >> ch) & 1u;
}

typedef struct {
    int32_t  raw_val;
    int32_t  filtered_val;
    bool     valid;
    uint64_t last_sample_ms;
} derived_chan_t;

/* guarded by: s_hub_lock, everything down to s_have_altitude: the sampler
 * holds it for each device's conversion and for hub_derive(), `sensor init`
 * for the whole of a re-probe, and every reader for its copy. A reader waits
 * at most one device's conversion. */
static ylock_t        s_hub_lock;
static sensor_dev_t  *s_drivers[SENSOR_HUB_MAX_DEVS];
static uint32_t       s_driver_count = 0;
static dev_cache_t    s_caches[SENSOR_HUB_MAX_ACTIVE];
static uint32_t       s_active_count = 0;
static derived_chan_t s_derived[SENSOR_CHAN_MAX];
static int32_t        s_bme680_r_base = 0;
static bool           s_mox_contaminated = false;
static bool           s_fresh_air_verified = false;
static int32_t        s_co2_ratio_pct = 100;
static uint32_t       s_sample_period_s = SENSOR_HUB_DEFAULT_PERIOD_S;
static int            s_sampler_pid = -1;
static int32_t        s_altitude_m = 0;
static bool           s_have_altitude = false;

static void sensor_hub_altitude_reload_locked(void) {
    int32_t alt = 0;
    s_have_altitude = node_altitude(&alt);
    s_altitude_m = s_have_altitude ? alt : 0;
}

bool    sensor_hub_is_mox_contaminated(void)   { return s_mox_contaminated; }
bool    sensor_hub_is_fresh_air_verified(void) { return s_fresh_air_verified; }
int32_t sensor_hub_co2_ratio_pct(void)         { return s_co2_ratio_pct; }

#if defined(CONFIG_SENSOR_SKIP)
/* CONFIG_SENSOR_SKIP, a board file's comma-separated list of drivers never to
 * register: a part this board cannot carry, whose address a floating or noisy
 * bus sometimes appears to answer. */
static bool sensor_skipped(const char *name) {
    size_t n = strlen(name);
    for (const char *p = CONFIG_SENSOR_SKIP; *p; ) {
        const char *e = p;
        while (*e && *e != ',') e++;
        if ((size_t)(e - p) == n && memcmp(p, name, n) == 0) return true;
        p = *e ? e + 1 : e;
    }
    return false;
}
#endif

static bool sensor_hub_register_locked(sensor_dev_t *dev) {
    if (!dev || s_driver_count >= SENSOR_HUB_MAX_DEVS) return false;
#if defined(CONFIG_SENSOR_SKIP)
    if (dev->name && sensor_skipped(dev->name)) return true;
#endif
    for (uint32_t i = 0; i < s_driver_count; i++) {
        if (s_drivers[i] == dev) return true;
    }
    s_drivers[s_driver_count++] = dev;
    return true;
}

static void sensor_hub_init_locked(void) {
    /* Register built-in drivers. Onboard power and motion parts come first so
     * external sensor probes cannot disturb them before they are detected. */
    sensor_hub_register(&ina226_sensor_dev);
    sensor_hub_register(&bmi270_sensor_dev);
    sensor_hub_register(&tmp117_sensor_dev);
    sensor_hub_register(&mcp9808_sensor_dev);
    sensor_hub_register(&bme280_sensor_dev);
    sensor_hub_register(&bme680_sensor_dev);
    sensor_hub_register(&hdc1080_sensor_dev);
    sensor_hub_register(&mhz19b_sensor_dev);
    sensor_hub_register(&mics6814_sensor_dev);
    sensor_hub_register(&tsl2591_sensor_dev);
    sensor_hub_register(&tsl2561_sensor_dev);
    sensor_hub_register(&ccs811_sensor_dev);
    sensor_hub_register(&sgp30_sensor_dev);
    sensor_hub_register(&scd4x_sensor_dev);
    /* The first device with a channel is its primary source, so the better
     * magnetometers come before the TLV493D (+-130 mT, 98 uT per LSB). */
    sensor_hub_register(&rm3100_sensor_dev);
    sensor_hub_register(&mmc5983_sensor_dev);
    sensor_hub_register(&tlv493d_sensor_dev);

    s_active_count = 0;
    memset(s_caches, 0, sizeof(s_caches));
    memset(s_derived, 0, sizeof(s_derived));

    for (uint32_t i = 0; i < s_driver_count; i++) {
        sensor_dev_t *dev = s_drivers[i];
        if (!dev || !dev->ops || !dev->ops->init) continue;
        /* A driver's init searches addresses; the window keeps it off board
         * parts that share one (the ES8311 at an MCP9808 address, the ES7210
         * at the HDC1080's). */
        i2c_probe_begin(dev->name);
        bool found = dev->ops->init(dev);
        i2c_probe_end();
        if (found && s_active_count >= SENSOR_HUB_MAX_ACTIVE) {
            printk("[Sensor Hub] %s found, but %u devices are already active; not sampled.\n",
                   dev->name, (unsigned)SENSOR_HUB_MAX_ACTIVE);
        } else if (found) {
            s_caches[s_active_count].dev = dev;
            s_active_count++;
        }
    }

    sensor_hub_altitude_reload();

    sensor_cal_blob_t saved_cal;
    if (sensor_hub_cal_eeprom_has_saved(&saved_cal)) {
        sensor_hub_cal_apply(&saved_cal);
        printk("[Sensor Hub] Restored fast calibration from EEPROM (0x57).\n");
    } else if (sensor_hub_cal_has_saved(&saved_cal)) {
        sensor_hub_cal_apply(&saved_cal);
        printk("[Sensor Hub] Restored persistent calibration from identity store.\n");
    }
}

static uint32_t sensor_hub_device_count_locked(void) {
    return s_active_count;
}

static sensor_dev_t * sensor_hub_device_get_locked(uint32_t idx) {
    if (idx >= s_active_count) return NULL;
    return s_caches[idx].dev;
}

/* One conversion of one device, into its cache. */
static void hub_sample_dev(dev_cache_t *c) {
    sensor_dev_t *dev = c->dev;
    if (!dev || !dev->ops || !dev->ops->sample) return;
    if (dev->ops->sample(dev)) {
        c->sample_count++;
        uint64_t now = time_get_ms();
        for (uint32_t ch = 0; ch < SENSOR_CHAN_MAX; ch++) {
            if (!(dev->chan_mask & (1u << ch))) continue;
            int32_t val = 0;
            if (dev->ops->get_value(dev, (sensor_chan_t)ch, &val)) {
                c->raw_val[ch] = val;
                if (!cache_has(c, ch)) {
                    c->filtered_val[ch] = val;
                } else {
                    /* Exponential moving average with alpha_shift = 2 (weight 1/4 new, 3/4 old) */
                    c->filtered_val[ch] += (val - c->filtered_val[ch]) >> 2;
                }
                c->valid |= 1u << ch;
                c->last_sample_s[ch] = (uint32_t)(now / 1000u);
            }
        }
    } else {
        c->fail_count++;
    }
}

/* What the environmental readings feed: compensation, derived metrics,
 * calibration checkpoints. Runs at the hub's period, not a fast device's. */
static void hub_derive(void) {
    int32_t t = 0, h = 0;

    /* Cross-Sensor Compensation Pipeline:
     * If ambient temperature and humidity are available from BME280/BME680,
     * feed them into gas sensors (such as CCS811) for real-time baseline tuning. */
    if (sensor_hub_get(SENSOR_CHAN_TEMP, &t, NULL) &&
        sensor_hub_get(SENSOR_CHAN_HUMIDITY, &h, NULL)) {
        if (sgp30_is_detected()) {
            sgp30_set_absolute_humidity(t, h);
        }
    }
    /* The SCD4x corrects its CO2 reading for the air pressure it is given. */
    if (scd4x_is_detected()) {
        int32_t pa = 0;
        if (sensor_hub_get(SENSOR_CHAN_PRESSURE, &pa, NULL)) {
            scd4x_set_ambient_pressure(pa);
        }
    }
    /* The CCS811 wants the air at the sensor, not the room's. An HDC1080
     * shares the CCS811's daughterboard and reads that air -- several degrees
     * above the room from the CCS811's own heater, which is why it is the
     * last choice for the fused temperature and humidity and the first one
     * here. Without it, the room's values are the best there is. */
    if (ccs811_is_detected()) {
        int32_t ct = 0, ch = 0;
        if (sensor_hub_get_dev(&hdc1080_sensor_dev, SENSOR_CHAN_TEMP, &ct, NULL) &&
            sensor_hub_get_dev(&hdc1080_sensor_dev, SENSOR_CHAN_HUMIDITY, &ch, NULL)) {
            ccs811_set_env_data(ct, ch);
        } else if (sensor_hub_get(SENSOR_CHAN_TEMP, &ct, NULL) &&
                   sensor_hub_get(SENSOR_CHAN_HUMIDITY, &ch, NULL)) {
            ccs811_set_env_data(ct, ch);
        }
    }

    /* --- Derived Metrics Pipeline --- */
    uint64_t now = time_get_ms();

    /* 1. Mean Sea Level Pressure (P_msl / QNH) */
    int32_t p = 0;
    if (sensor_hub_get(SENSOR_CHAN_PRESSURE, &p, NULL) &&
        sensor_hub_get(SENSOR_CHAN_TEMP, &t, NULL) &&
        s_have_altitude) {
        int32_t p_msl = sensor_calc_sea_level_pa(p, t, s_altitude_m);
        s_derived[SENSOR_CHAN_PRESSURE_MSL].raw_val = p_msl;
        s_derived[SENSOR_CHAN_PRESSURE_MSL].filtered_val = p_msl;
        s_derived[SENSOR_CHAN_PRESSURE_MSL].valid = true;
        s_derived[SENSOR_CHAN_PRESSURE_MSL].last_sample_ms = now;
    } else {
        s_derived[SENSOR_CHAN_PRESSURE_MSL].valid = false;
    }

    /* 2. Absolute Humidity and Dew Point */
    if (sensor_hub_get(SENSOR_CHAN_TEMP, &t, NULL) &&
        sensor_hub_get(SENSOR_CHAN_HUMIDITY, &h, NULL)) {
        int32_t ah = sensor_calc_abs_humidity_c100(t, h);
        int32_t dp = sensor_calc_dew_point_c100(t, h);

        s_derived[SENSOR_CHAN_AH].raw_val = ah;
        s_derived[SENSOR_CHAN_AH].filtered_val = ah;
        s_derived[SENSOR_CHAN_AH].valid = true;
        s_derived[SENSOR_CHAN_AH].last_sample_ms = now;

        s_derived[SENSOR_CHAN_DEW_POINT].raw_val = dp;
        s_derived[SENSOR_CHAN_DEW_POINT].filtered_val = dp;
        s_derived[SENSOR_CHAN_DEW_POINT].valid = true;
        s_derived[SENSOR_CHAN_DEW_POINT].last_sample_ms = now;
    }

    /* 3. Open-Source BME680 IAQ Index */
    int32_t gas_r = 0;
    if (sensor_hub_get_dev(&bme680_sensor_dev, SENSOR_CHAN_GAS_RES, &gas_r, NULL) &&
        sensor_hub_get(SENSOR_CHAN_TEMP, &t, NULL) &&
        sensor_hub_get(SENSOR_CHAN_HUMIDITY, &h, NULL)) {
        int32_t iaq = sensor_calc_bme680_iaq(gas_r, t, h, &s_bme680_r_base);
        s_derived[SENSOR_CHAN_IAQ].raw_val = iaq;
        s_derived[SENSOR_CHAN_IAQ].filtered_val = iaq;
        s_derived[SENSOR_CHAN_IAQ].valid = true;
        s_derived[SENSOR_CHAN_IAQ].last_sample_ms = now;
    }

    /* 4. Ground-Truth Calibration & Contamination Disambiguation */
    int32_t co2_ndir = 0;
    int32_t eco2 = 0;
    int32_t tvoc = 0;
    bool have_ndir = sensor_hub_get_dev(&mhz19b_sensor_dev, SENSOR_CHAN_CO2, &co2_ndir, NULL) ||
                     sensor_hub_get_dev(&scd4x_sensor_dev, SENSOR_CHAN_CO2, &co2_ndir, NULL);
    bool have_eco2 = sensor_hub_get(SENSOR_CHAN_ECO2, &eco2, NULL);
    bool have_tvoc = sensor_hub_get(SENSOR_CHAN_TVOC, &tvoc, NULL);

    if (have_ndir && have_eco2 && co2_ndir > 0) {
        s_co2_ratio_pct = (int32_t)(((int64_t)eco2 * 100LL) / co2_ndir);
        /* If eCO2 > 1.8x true CO2, flag MOX sensor as chemically contaminated by VOC/solvents */
        s_mox_contaminated = (s_co2_ratio_pct > 180);
        /* If true CO2 is low outdoor baseline and TVOC is low, fresh outdoor air confirmed */
        s_fresh_air_verified = (co2_ndir <= 430 && (!have_tvoc || tvoc <= 25));
    } else {
        s_mox_contaminated = false;
        s_fresh_air_verified = false;
        s_co2_ratio_pct = 100;
    }

    if (at24c32_is_detected()) {
        /* guarded by: s_hub_lock, as hub_derive()'s caller holds it */
        static uint64_t s_last_eeprom_ckpt_ms = 0;
        static bool s_was_fresh_air = false;
        bool fresh_transition = s_fresh_air_verified && !s_was_fresh_air;
        s_was_fresh_air = s_fresh_air_verified;

        /* Checkpoint baseline to EEPROM on fresh air confirmation or once per hour (3600s) */
        if (fresh_transition || (s_last_eeprom_ckpt_ms != 0 && (now - s_last_eeprom_ckpt_ms >= 3600000ULL)) ||
            (s_last_eeprom_ckpt_ms == 0 && now >= 300000ULL)) {
            sensor_hub_cal_eeprom_save();
            s_last_eeprom_ckpt_ms = now;
        }
    }
}

static void sensor_hub_sample_all_locked(void) {
    for (uint32_t i = 0; i < s_active_count; i++) hub_sample_dev(&s_caches[i]);
    hub_derive();
}

/* Devices without a period of their own are sampled together every hub
 * period, then hub_derive() runs; a device with period_ms is sampled on its
 * own deadline in between. The task sleeps until the earliest deadline. */
static void sensor_hub_sampler_body(void *arg) {
    (void)arg;
    uint64_t next_env = 0;
    for (;;) {
        uint64_t now = time_get_ms();
        bool env_due = now >= next_env;
        /* One device per hold of the lock, so a reader waits one conversion
         * at most; the count is read again each time (`sensor init` may have
         * changed it in between). */
        for (uint32_t i = 0; ; i++) {
            ylock_acquire(&s_hub_lock);
            if (i >= s_active_count) { ylock_release(&s_hub_lock); break; }
            dev_cache_t *c = &s_caches[i];
            uint32_t own = c->dev ? c->dev->period_ms : 0u;
            if (own ? now >= c->next_due_ms : env_due) {
                hub_sample_dev(c);
                if (own) c->next_due_ms = now + own;
            }
            ylock_release(&s_hub_lock);
        }
        ylock_acquire(&s_hub_lock);
        if (env_due) {
            hub_derive();
            uint32_t period = s_sample_period_s ? s_sample_period_s : SENSOR_HUB_DEFAULT_PERIOD_S;
            next_env = now + (uint64_t)period * 1000u;
        }

        uint64_t wake = next_env;
        for (uint32_t i = 0; i < s_active_count; i++) {
            if (s_caches[i].dev && s_caches[i].dev->period_ms && s_caches[i].next_due_ms < wake) {
                wake = s_caches[i].next_due_ms;
            }
        }
        ylock_release(&s_hub_lock);
        now = time_get_ms();
        task_sleep_ms(wake > now ? wake - now : 1u);
    }
}

int sensor_hub_sampler_start(uint32_t period_s) {
    ylock_acquire(&s_hub_lock);
    int pid = -1;
    if (s_active_count != 0) {
        if (period_s != 0) s_sample_period_s = period_s;
        if (s_sampler_pid < 0)
            s_sampler_pid = task_create_sized("sensor_hub", sensor_hub_sampler_body, NULL, 2);   /* 1.0 KB high-water on four boards (66.1) */
        pid = s_sampler_pid;
    }
    ylock_release(&s_hub_lock);
    return pid;
}

uint32_t sensor_hub_sample_period_s(void) {
    return s_sample_period_s;
}

static bool sensor_hub_get_dev_locked(const sensor_dev_t *dev, sensor_chan_t chan, int32_t *out_val, uint32_t *age_s) {
    if (!dev || chan >= SENSOR_CHAN_MAX || !out_val) return false;
    for (uint32_t i = 0; i < s_active_count; i++) {
        dev_cache_t *c = &s_caches[i];
        if (c->dev == dev && cache_has(c, chan)) {
            *out_val = c->raw_val[chan];
            if (age_s) {
                uint64_t now = time_get_ms();
                uint32_t now_s = (uint32_t)(now / 1000u);
                *age_s = now_s >= c->last_sample_s[chan] ? now_s - c->last_sample_s[chan] : 0u;
            }
            return true;
        }
    }
    return false;
}

static bool sensor_hub_get_locked(sensor_chan_t chan, int32_t *out_val, uint32_t *age_s) {
    if (chan >= SENSOR_CHAN_MAX || !out_val) return false;

    /* 1. Handle derived channels */
    if (chan == SENSOR_CHAN_PRESSURE_MSL || chan == SENSOR_CHAN_AH ||
        chan == SENSOR_CHAN_DEW_POINT || chan == SENSOR_CHAN_IAQ) {
        if (s_derived[chan].valid) {
            *out_val = s_derived[chan].raw_val;
            if (age_s) {
                uint64_t now = time_get_ms();
                *age_s = (now >= s_derived[chan].last_sample_ms)
                             ? (uint32_t)((now - s_derived[chan].last_sample_ms) / 1000u)
                             : 0u;
            }
            return true;
        }
        return false;
    }

    /* 2. For Temperature: Prioritize high-accuracy remote sensors away from heat sources */
    if (chan == SENSOR_CHAN_TEMP) {
        static const sensor_dev_t *const temp_prio[] = {
            &tmp117_sensor_dev, &mcp9808_sensor_dev, &bme280_sensor_dev, &bme680_sensor_dev, &hdc1080_sensor_dev
        };
        for (size_t p = 0; p < sizeof(temp_prio)/sizeof(temp_prio[0]); p++) {
            if (sensor_hub_get_dev(temp_prio[p], SENSOR_CHAN_TEMP, out_val, age_s)) {
                return true;
            }
        }
    }

    /* 3. For CO2: Prioritize true physical NDIR optical absorption (mhz19b),
     * then the SCD4x's photoacoustic measurement */
    if (chan == SENSOR_CHAN_CO2) {
        if (sensor_hub_get_dev(&mhz19b_sensor_dev, SENSOR_CHAN_CO2, out_val, age_s)) {
            return true;
        }
        if (sensor_hub_get_dev(&scd4x_sensor_dev, SENSOR_CHAN_CO2, out_val, age_s)) {
            return true;
        }
        /* Fallback to eCO2 if NDIR is absent */
        return sensor_hub_get(SENSOR_CHAN_ECO2, out_val, age_s);
    }

    /* 4. Physical sensor cache search */
    for (uint32_t i = 0; i < s_active_count; i++) {
        dev_cache_t *c = &s_caches[i];
        if (cache_has(c, chan)) {
            *out_val = c->raw_val[chan];
            if (age_s) {
                uint64_t now = time_get_ms();
                uint32_t now_s = (uint32_t)(now / 1000u);
                *age_s = now_s >= c->last_sample_s[chan] ? now_s - c->last_sample_s[chan] : 0u;
            }
            return true;
        }
    }
    return false;
}

static bool sensor_hub_get_filtered_locked(sensor_chan_t chan, int32_t *out_val) {
    if (chan >= SENSOR_CHAN_MAX || !out_val) return false;

    /* 1. Derived channels */
    if (chan == SENSOR_CHAN_PRESSURE_MSL || chan == SENSOR_CHAN_AH ||
        chan == SENSOR_CHAN_DEW_POINT || chan == SENSOR_CHAN_IAQ) {
        if (s_derived[chan].valid) {
            *out_val = s_derived[chan].filtered_val;
            return true;
        }
        return false;
    }

    /* 2. For Temperature: Prioritize high-accuracy remote sensors */
    if (chan == SENSOR_CHAN_TEMP) {
        static const sensor_dev_t *const temp_prio[] = {
            &tmp117_sensor_dev, &mcp9808_sensor_dev, &bme280_sensor_dev, &bme680_sensor_dev, &hdc1080_sensor_dev
        };
        for (size_t p = 0; p < sizeof(temp_prio)/sizeof(temp_prio[0]); p++) {
            for (uint32_t i = 0; i < s_active_count; i++) {
                if (s_caches[i].dev == temp_prio[p] && cache_has(&s_caches[i], chan)) {
                    *out_val = s_caches[i].filtered_val[chan];
                    return true;
                }
            }
        }
    }

    /* 3. Physical sensor cache search */
    for (uint32_t i = 0; i < s_active_count; i++) {
        dev_cache_t *c = &s_caches[i];
        if (cache_has(c, chan)) {
            *out_val = c->filtered_val[chan];
            return true;
        }
    }
    return false;
}

static bool sensor_hub_get_origin_locked(sensor_chan_t chan, sensor_origin_t *out) {
    if (chan >= SENSOR_CHAN_MAX || !out) return false;

    if (chan == SENSOR_CHAN_PRESSURE_MSL) {
        if (!s_derived[SENSOR_CHAN_PRESSURE_MSL].valid) return false;
        out->tier = SENSOR_TIER_INFERRED;
        out->source_dev = bme680_is_detected() ? "bme680" : (bme280_is_detected() ? "bme280" : "unknown");
        out->model_name = "hypsometric";
        out->desc = "barometric reduction to MSL";
        return true;
    }
    if (chan == SENSOR_CHAN_DEW_POINT) {
        if (!s_derived[SENSOR_CHAN_DEW_POINT].valid) return false;
        out->tier = SENSOR_TIER_INFERRED;
        out->source_dev = bme680_is_detected() ? "bme680" : (bme280_is_detected() ? "bme280" : (hdc1080_is_detected() ? "hdc1080" : "unknown"));
        out->model_name = "magnus-tetens";
        out->desc = "dew point temperature";
        return true;
    }
    if (chan == SENSOR_CHAN_AH) {
        if (!s_derived[SENSOR_CHAN_AH].valid) return false;
        out->tier = SENSOR_TIER_INFERRED;
        out->source_dev = bme680_is_detected() ? "bme680" : (bme280_is_detected() ? "bme280" : (hdc1080_is_detected() ? "hdc1080" : "unknown"));
        out->model_name = "august-roche-magnus";
        out->desc = "absolute humidity in g/m3";
        return true;
    }
    if (chan == SENSOR_CHAN_IAQ) {
        if (!s_derived[SENSOR_CHAN_IAQ].valid) return false;
        out->tier = SENSOR_TIER_INFERRED;
        out->source_dev = "bme680";
        out->model_name = "bme680-iaq";
        out->desc = "index of air quality (0-500)";
        return true;
    }
    if (chan == SENSOR_CHAN_CO2) {
        int32_t val = 0;
        if (sensor_hub_get_dev(&mhz19b_sensor_dev, SENSOR_CHAN_CO2, &val, NULL)) {
            out->tier = SENSOR_TIER_FUSED;
            out->source_dev = "mhz19b";
            out->model_name = "ndir-optical";
            out->desc = "NDIR infrared optical absorption";
            return true;
        }
        if (sensor_hub_get_dev(&scd4x_sensor_dev, SENSOR_CHAN_CO2, &val, NULL)) {
            out->tier = SENSOR_TIER_HW;
            out->source_dev = "scd4x";
            out->model_name = "photoacoustic-ndir";
            out->desc = "photoacoustic NDIR absorption";
            return true;
        }
        if (sensor_hub_get(SENSOR_CHAN_ECO2, &val, NULL)) {
            out->tier = SENSOR_TIER_FUSED;
            out->source_dev = ccs811_is_detected() ? "ccs811" : (sgp30_is_detected() ? "sgp30" : "unknown");
            out->model_name = "mox-equivalent";
            out->desc = "metal oxide eCO2 fallback";
            return true;
        }
        return false;
    }

    if (chan == SENSOR_CHAN_TEMP) {
        static const sensor_dev_t *const temp_prio[] = {
            &tmp117_sensor_dev, &mcp9808_sensor_dev, &bme280_sensor_dev, &bme680_sensor_dev, &hdc1080_sensor_dev
        };
        for (size_t p = 0; p < sizeof(temp_prio)/sizeof(temp_prio[0]); p++) {
            for (uint32_t i = 0; i < s_active_count; i++) {
                if (s_caches[i].dev == temp_prio[p] && cache_has(&s_caches[i], chan)) {
                    out->tier = SENSOR_TIER_FUSED;
                    out->source_dev = s_caches[i].dev->name;
                    out->model_name = "hardware-transducer";
                    out->desc = s_caches[i].dev->name;
                    return true;
                }
            }
        }
    }

    for (uint32_t i = 0; i < s_active_count; i++) {
        dev_cache_t *c = &s_caches[i];
        if (cache_has(c, chan)) {
            out->tier = SENSOR_TIER_FUSED;
            out->source_dev = c->dev->name;
            out->model_name = "hardware-transducer";
            out->desc = c->dev->name;
            return true;
        }
    }
    return false;
}

uint32_t sensor_hub_selftest(bool report) {
    uint32_t failed = 0;
    /* Ensure default drivers are registered */
    sensor_hub_register(&tmp117_sensor_dev);
    sensor_hub_register(&mcp9808_sensor_dev);
    sensor_hub_register(&mhz19b_sensor_dev);
    sensor_hub_register(&hdc1080_sensor_dev);
    sensor_hub_register(&mics6814_sensor_dev);
    sensor_hub_register(&bme280_sensor_dev);
    sensor_hub_register(&bme680_sensor_dev);
    sensor_hub_register(&ccs811_sensor_dev);
    sensor_hub_register(&sgp30_sensor_dev);
    sensor_hub_register(&scd4x_sensor_dev);
    sensor_hub_register(&rm3100_sensor_dev);
    sensor_hub_register(&mmc5983_sensor_dev);
    sensor_hub_register(&tlv493d_sensor_dev);
    sensor_hub_register(&tsl2561_sensor_dev);
    sensor_hub_register(&tsl2591_sensor_dev);
    sensor_hub_register(&ina226_sensor_dev);
    sensor_hub_register(&bmi270_sensor_dev);

    for (uint32_t i = 0; i < s_driver_count; i++) {
        sensor_dev_t *dev = s_drivers[i];
        if (dev && dev->ops && dev->ops->selftest) {
            failed += dev->ops->selftest(report);
        }
    }

    /* Test derived math models */
    failed += sensor_derived_selftest(report);
    return failed;
}

static void sensor_hub_print_status_locked(void) {
    if (s_active_count == 0) {
        cprintf("sensor: none found on any I2C bus\n"
                "        `i2c scan` lists what is actually answering there\n");
        return;
    }

    for (uint32_t i = 0; i < s_active_count; i++) {
        dev_cache_t *c = &s_caches[i];
        sensor_dev_t *dev = c->dev;
        if (!dev) continue;

        /* If no sample has been taken yet, take one synchronously */
        bool has_sample = false;
        for (uint32_t ch = 0; ch < SENSOR_CHAN_MAX; ch++) {
            if (cache_has(c, ch)) { has_sample = true; break; }
        }
        if (!has_sample && dev->ops && dev->ops->sample) {
            if (dev->ops->sample(dev)) {
                c->sample_count++;
                uint64_t now = time_get_ms();
                for (uint32_t ch = 0; ch < SENSOR_CHAN_MAX; ch++) {
                    if (!(dev->chan_mask & (1u << ch))) continue;
                    int32_t val = 0;
                    if (dev->ops->get_value(dev, (sensor_chan_t)ch, &val)) {
                        c->raw_val[ch] = val;
                        c->filtered_val[ch] = val;
                        c->valid |= 1u << ch;
                        c->last_sample_s[ch] = (uint32_t)(now / 1000u);
                    }
                }
            } else {
                c->fail_count++;
            }
        }

        /* Print sensor identity and available channels */
        cprintf("%s at 0x%02x:", dev->name, dev->addr);
        if (cache_has(c, SENSOR_CHAN_TEMP)) {
            int32_t t = c->raw_val[SENSOR_CHAN_TEMP];
            int32_t w = t / 100;
            int32_t f = t < 0 ? -(t % 100) : (t % 100);
            cprintf(" %ld.%02ld C,", (long)w, (long)f);
        }
        if (cache_has(c, SENSOR_CHAN_PRESSURE)) {
            int32_t p = c->raw_val[SENSOR_CHAN_PRESSURE];
            cprintf(" %ld.%02ld hPa,", (long)(p / 100), (long)(p % 100));
        }
        if (cache_has(c, SENSOR_CHAN_HUMIDITY)) {
            int32_t h = c->raw_val[SENSOR_CHAN_HUMIDITY];
            cprintf(" %ld.%02ld %%RH,", (long)(h / 100), (long)(h % 100));
        }
        if (cache_has(c, SENSOR_CHAN_GAS_RES)) {
            int32_t g = c->raw_val[SENSOR_CHAN_GAS_RES];
            cprintf(" %ld Ohm (gas),", (long)g);
        }
        if (cache_has(c, SENSOR_CHAN_LUX)) {
            int32_t l = c->raw_val[SENSOR_CHAN_LUX];
            cprintf(" %ld.%02ld Lux,", (long)(l / 100), (long)(l % 100));
        }
        if (cache_has(c, SENSOR_CHAN_ECO2)) {
            cprintf(" %ld ppm eCO2,", (long)c->raw_val[SENSOR_CHAN_ECO2]);
        }
        if (cache_has(c, SENSOR_CHAN_TVOC)) {
            cprintf(" %ld ppb TVOC,", (long)c->raw_val[SENSOR_CHAN_TVOC]);
        }
        if (cache_has(c, SENSOR_CHAN_CO)) {
            int32_t val = c->raw_val[SENSOR_CHAN_CO];
            cprintf(" %ld.%02ld ppm CO,", (long)(val / 100), (long)(val % 100));
        }
        if (cache_has(c, SENSOR_CHAN_NO2)) {
            int32_t val = c->raw_val[SENSOR_CHAN_NO2];
            cprintf(" %ld.%02ld ppm NO2,", (long)(val / 100), (long)(val % 100));
        }
        if (cache_has(c, SENSOR_CHAN_NH3)) {
            int32_t val = c->raw_val[SENSOR_CHAN_NH3];
            cprintf(" %ld.%02ld ppm NH3,", (long)(val / 100), (long)(val % 100));
        }
        if (cache_has(c, SENSOR_CHAN_CO2)) {
            cprintf(" %ld ppm CO2 (NDIR),", (long)c->raw_val[SENSOR_CHAN_CO2]);
        }
        for (uint32_t ch = SENSOR_CHAN_VOLTAGE; ch < SENSOR_CHAN_MAX; ch++) {
            if (!cache_has(c, ch)) continue;
            char v[32];
            sensor_format_channel((sensor_chan_t)ch, c->raw_val[ch], v, sizeof(v));
            cprintf(" %s %s,", sensor_chan_name((sensor_chan_t)ch), v);
        }
        if (strcmp(dev->name, "mics6814") == 0) {
            uint32_t rem = 0;
            if (mics6814_is_warming_up(&rem)) {
                cprintf(" (warming up: %lum %02lus left),", (unsigned long)(rem / 60), (unsigned long)(rem % 60));
            }
        }
        if (strcmp(dev->name, "mhz19b") == 0) {
            uint32_t rem = 0;
            if (mhz19b_is_warming_up(&rem)) {
                cprintf(" (warming up: %lum %02lus left),", (unsigned long)(rem / 60), (unsigned long)(rem % 60));
            }
        }
        cprintf("\n");

        if (dev->period_ms) {
            cprintf("  /proc/sensors: sampled every %lu ms, %lu read%s, %lu failure%s\n",
                    (unsigned long)dev->period_ms,
                    (unsigned long)c->sample_count, c->sample_count == 1u ? "" : "s",
                    (unsigned long)c->fail_count, c->fail_count == 1u ? "" : "s");
        } else {
            cprintf("  /proc/sensors: sampler every %lu s, %lu read%s, %lu failure%s\n",
                    (unsigned long)s_sample_period_s,
                    (unsigned long)c->sample_count, c->sample_count == 1u ? "" : "s",
                    (unsigned long)c->fail_count, c->fail_count == 1u ? "" : "s");
        }
    }

    /* Print derived metrics report */
    int32_t p_msl = 0, ah = 0, dp = 0, iaq = 0;
    bool has_p_msl = sensor_hub_get(SENSOR_CHAN_PRESSURE_MSL, &p_msl, NULL);
    bool has_ah    = sensor_hub_get(SENSOR_CHAN_AH, &ah, NULL);
    bool has_dp    = sensor_hub_get(SENSOR_CHAN_DEW_POINT, &dp, NULL);
    bool has_iaq   = sensor_hub_get(SENSOR_CHAN_IAQ, &iaq, NULL);

    if (has_p_msl || has_ah || has_dp || has_iaq) {
        cprintf("derived metrics:\n");
        if (has_p_msl && s_have_altitude) {
            cprintf("  sea level pressure: %ld.%02ld hPa (altitude: %ld m)\n",
                    (long)(p_msl / 100), (long)(p_msl % 100), (long)s_altitude_m);
        }
        if (has_dp) {
            cprintf("  dew point: %ld.%02ld C\n", (long)(dp / 100), (long)(dp % 100));
        }
        if (has_ah) {
            cprintf("  absolute humidity: %ld.%02ld g/m3\n", (long)(ah / 100), (long)(ah % 100));
        }
        if (has_iaq) {
            cprintf("  BME680 IAQ: %ld (baseline: %ld kOhm)\n",
                    (long)iaq, (long)(s_bme680_r_base / 1000));
        }
    }

    /* Print ground-truth calibration analysis */
    int32_t co2_ndir = 0, eco2 = 0;
    if (sensor_hub_get_dev(&mhz19b_sensor_dev, SENSOR_CHAN_CO2, &co2_ndir, NULL) &&
        sensor_hub_get(SENSOR_CHAN_ECO2, &eco2, NULL)) {
        cprintf("calibration & ground truth:\n");
        cprintf("  true CO2: %ld ppm (NDIR), eCO2: %ld ppm (MOX ratio: %ld%%)\n",
                (long)co2_ndir, (long)eco2, (long)s_co2_ratio_pct);
        if (s_mox_contaminated) {
            cprintf("  [WARN] MOX contaminated by VOC/solvents (eCO2 > 1.8x true CO2)\n");
        } else if (s_fresh_air_verified) {
            cprintf("  [OK] Clean outdoor ventilation confirmed (CO2 <= 430 ppm)\n");
        }
    }

    sensor_cal_blob_t saved;
    if (sensor_hub_cal_has_saved(&saved)) {
        cprintf("stored calibration:\n");
        cprintf("  persisted in identity store: yes\n");
    }
}

/* --- Calibration Operations --- */

static bool sensor_hub_cal_get_current_locked(sensor_cal_blob_t *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    out->magic = SENSOR_CAL_MAGIC;
    out->version = SENSOR_CAL_VERSION;
    out->flags = 1u | (s_fresh_air_verified ? 2u : 0u);

    if (sgp30_is_detected()) {
        uint16_t eco2 = 0, tvoc = 0;
        if (sgp30_get_baseline(&eco2, &tvoc)) {
            out->sgp30_eco2_base = eco2;
            out->sgp30_tvoc_base = tvoc;
        }
    }
    if (ccs811_is_detected()) {
        uint16_t base = 0;
        if (ccs811_get_baseline(&base)) {
            out->ccs811_base = base;
        }
    }
    if (mics6814_is_detected()) {
        uint16_t nh3 = 0, co = 0, no2 = 0;
        if (mics6814_get_r0(&nh3, &co, &no2)) {
            out->mics6814_r0_nh3 = nh3;
            out->mics6814_r0_co  = co;
            out->mics6814_r0_no2 = no2;
        }
    }
    out->bme680_r_base = (uint32_t)(s_bme680_r_base > 0 ? s_bme680_r_base : 34000);
    return true;
}

static bool sensor_hub_cal_apply_locked(const sensor_cal_blob_t *cal) {
    if (!cal || cal->magic != SENSOR_CAL_MAGIC) return false;

    if (sgp30_is_detected() && (cal->sgp30_eco2_base || cal->sgp30_tvoc_base)) {
        sgp30_set_baseline(cal->sgp30_eco2_base, cal->sgp30_tvoc_base);
    }
    if (ccs811_is_detected() && cal->ccs811_base) {
        ccs811_set_baseline(cal->ccs811_base);
    }
    if (mics6814_is_detected() && (cal->mics6814_r0_nh3 || cal->mics6814_r0_co || cal->mics6814_r0_no2)) {
        mics6814_set_r0(cal->mics6814_r0_nh3, cal->mics6814_r0_co, cal->mics6814_r0_no2);
    }
    if (cal->bme680_r_base > 0) {
        s_bme680_r_base = (int32_t)cal->bme680_r_base;
    }
    return true;
}

bool sensor_hub_cal_has_saved(sensor_cal_blob_t *out) {
    sensor_cal_blob_t blob;
    if (!node_sensor_cal(&blob)) return false;
    if (blob.magic != SENSOR_CAL_MAGIC) return false;
    if (out) *out = blob;
    return true;
}

static bool sensor_hub_cal_save_locked(void) {
    sensor_cal_blob_t cal;
    if (!sensor_hub_cal_get_current(&cal)) return false;
    if (at24c32_is_detected()) {
        (void)sensor_hub_cal_eeprom_save();
    }
    return node_identity_set_sensor_cal(&cal) == NODE_ID_OK;
}

static bool sensor_hub_cal_restore_locked(void) {
    sensor_cal_blob_t cal;
    if (!sensor_hub_cal_has_saved(&cal)) return false;
    return sensor_hub_cal_apply(&cal);
}

static bool sensor_hub_cal_clear_locked(void) {
    if (at24c32_is_detected()) {
        (void)sensor_hub_cal_eeprom_clear();
    }
    return node_identity_clear_sensor_cal() == NODE_ID_OK;
}

static bool sensor_hub_cal_clear_dev_locked(const char *dev_name) {
    if (!dev_name || strcmp(dev_name, "all") == 0) {
        return sensor_hub_cal_clear();
    }

    sensor_cal_blob_t cal;
    bool had_flash = sensor_hub_cal_has_saved(&cal);
    if (!had_flash) {
        if (!sensor_hub_cal_eeprom_has_saved(&cal)) {
            sensor_hub_cal_get_current(&cal);
        }
    }

    if (strcmp(dev_name, "ccs811") == 0) {
        cal.ccs811_base = 0;
        if (ccs811_is_detected()) {
            ccs811_reset();
        }
    } else if (strcmp(dev_name, "sgp30") == 0) {
        cal.sgp30_eco2_base = 0;
        cal.sgp30_tvoc_base = 0;
        if (sgp30_is_detected()) {
            sgp30_init();
        }
    } else if (strcmp(dev_name, "mics6814") == 0 || strcmp(dev_name, "mics") == 0) {
        cal.mics6814_r0_nh3 = 0;
        cal.mics6814_r0_co = 0;
        cal.mics6814_r0_no2 = 0;
        if (mics6814_is_detected()) {
            mics6814_init();
        }
    } else if (strcmp(dev_name, "bme680") == 0) {
        cal.bme680_r_base = 0;
        s_bme680_r_base = 0;
    } else {
        return false;
    }

    if (at24c32_is_detected()) {
        (void)at24c32_write(SENSOR_CAL_EEPROM_ADDR, (const uint8_t *)&cal, sizeof(cal));
    }
    return node_identity_set_sensor_cal(&cal) == NODE_ID_OK;
}

bool sensor_hub_cal_eeprom_has_saved(sensor_cal_blob_t *out) {
    if (!at24c32_is_detected()) return false;
    sensor_cal_blob_t blob;
    int r = at24c32_read(SENSOR_CAL_EEPROM_ADDR, (uint8_t *)&blob, sizeof(blob));
    if (r != (int)sizeof(blob)) return false;
    if (blob.magic != SENSOR_CAL_MAGIC || blob.version != SENSOR_CAL_VERSION) return false;
    if (out) *out = blob;
    return true;
}

static bool sensor_hub_cal_eeprom_save_locked(void) {
    if (!at24c32_is_detected()) return false;
    sensor_cal_blob_t cal;
    if (!sensor_hub_cal_get_current(&cal)) return false;
    int w = at24c32_write(SENSOR_CAL_EEPROM_ADDR, (const uint8_t *)&cal, sizeof(cal));
    return w == (int)sizeof(cal);
}

static bool sensor_hub_cal_eeprom_restore_locked(void) {
    sensor_cal_blob_t cal;
    if (!sensor_hub_cal_eeprom_has_saved(&cal)) return false;
    return sensor_hub_cal_apply(&cal);
}

static bool sensor_hub_cal_eeprom_clear_locked(void) {
    if (!at24c32_is_detected()) return false;
    uint8_t zeros[sizeof(sensor_cal_blob_t)];
    memset(zeros, 0, sizeof(zeros));
    int w = at24c32_write(SENSOR_CAL_EEPROM_ADDR, zeros, sizeof(zeros));
    return w == (int)sizeof(zeros);
}

/* --- Publishing the hub's channels --- */
#include "net/mqttd.h"

typedef struct {
    const sensor_dev_t *dev;
    sensor_chan_t       chan;
    sensor_tier_t       tier;
} hub_source_ctx_t;

static hub_source_ctx_t s_source_ctx[MQTTD_MAX_SOURCES];
static char             s_topic_names[MQTTD_MAX_SOURCES][MQTTD_NAME_MAX];
static uint32_t         s_topic_count = 0;

static bool hub_chan_source(int32_t *out, void *ctx) {
    const hub_source_ctx_t *sc = (const hub_source_ctx_t *)ctx;
    if (!sc) return false;
    uint32_t age = 0;
    if (sc->tier == SENSOR_TIER_HW && sc->dev) {
        if (!sensor_hub_get_dev(sc->dev, sc->chan, out, &age)) return false;
    } else {
        if (!sensor_hub_get(sc->chan, out, &age)) return false;
    }
    return age <= 3u * sensor_hub_sample_period_s() + 5u;
}

void sensor_hub_register_sources(void) {
    static const mqttd_rule_t env_rule  = { .min_interval_s = 5, .max_interval_s = 300, .delta = 10,   .alpha_shift = 3 };
    static const mqttd_rule_t lux_rule  = { .min_interval_s = 5, .max_interval_s = 300, .delta = 500,  .alpha_shift = 2 };
    static const mqttd_rule_t gas_rule  = { .min_interval_s = 5, .max_interval_s = 300, .delta = 25,   .alpha_shift = 2 };
    static const mqttd_rule_t res_rule  = { .min_interval_s = 5, .max_interval_s = 300, .delta = 5000, .alpha_shift = 3 };
    /* mV, mA, mW: a change of 50 is worth a message; 0.1 %: 1 % is */
    static const mqttd_rule_t pwr_rule  = { .min_interval_s = 5, .max_interval_s = 300, .delta = 50,   .alpha_shift = 2 };
    static const mqttd_rule_t soc_rule  = { .min_interval_s = 5, .max_interval_s = 300, .delta = 10,   .alpha_shift = 2 };

    s_topic_count = 0;
    uint32_t have = 0;

    /* 1. Register direct hardware channels: sensor/<device>/<metric> */
    for (uint32_t i = 0; i < s_active_count; i++) {
        const sensor_dev_t *dev = s_caches[i].dev;
        if (!dev) continue;
        have |= dev->chan_mask;
        for (uint32_t ch = 0; ch < SENSOR_CHAN_MAX; ch++) {
            if (!(dev->chan_mask & (1u << ch))) continue;
            if (!sensor_chan_desc((sensor_chan_t)ch)->publish) continue;
            if (s_topic_count >= MQTTD_MAX_SOURCES) break;
            uint32_t idx = s_topic_count++;
            s_source_ctx[idx].dev = dev;
            s_source_ctx[idx].chan = (sensor_chan_t)ch;
            s_source_ctx[idx].tier = SENSOR_TIER_HW;
            ksnprintf(s_topic_names[idx], sizeof(s_topic_names[idx]),
                      "sensor/%s/%s", dev->name, sensor_chan_name((sensor_chan_t)ch));
            const mqttd_rule_t *rule = ch == SENSOR_CHAN_LUX ? &lux_rule
                                     : (ch == SENSOR_CHAN_ECO2 || ch == SENSOR_CHAN_TVOC ||
                                        ch == SENSOR_CHAN_CO || ch == SENSOR_CHAN_NO2 || ch == SENSOR_CHAN_NH3 ||
                                        ch == SENSOR_CHAN_CO2 || ch == SENSOR_CHAN_IAQ) ? &gas_rule
                                     : ch == SENSOR_CHAN_GAS_RES ? &res_rule
                                     : ch == SENSOR_CHAN_BATTERY ? &soc_rule
                                     : (ch == SENSOR_CHAN_VOLTAGE || ch == SENSOR_CHAN_CURRENT ||
                                        ch == SENSOR_CHAN_POWER) ? &pwr_rule : &env_rule;
            (void)mqttd_add_source(s_topic_names[idx], hub_chan_source,
                                   &s_source_ctx[idx], sensor_chan_decimals((sensor_chan_t)ch), rule);
        }
    }

    /* 2. Register derived/inferred channels: sensor/inferred/<metric> */
    static const sensor_chan_t inferred_chans[] = {
        SENSOR_CHAN_PRESSURE_MSL, SENSOR_CHAN_AH, SENSOR_CHAN_DEW_POINT, SENSOR_CHAN_IAQ
    };
    for (size_t k = 0; k < sizeof(inferred_chans)/sizeof(inferred_chans[0]); k++) {
        sensor_chan_t ch = inferred_chans[k];
        bool avail = false;
        if (ch == SENSOR_CHAN_PRESSURE_MSL && (have & (1u << SENSOR_CHAN_PRESSURE)) && s_have_altitude) avail = true;
        if ((ch == SENSOR_CHAN_AH || ch == SENSOR_CHAN_DEW_POINT) &&
            (have & (1u << SENSOR_CHAN_TEMP)) && (have & (1u << SENSOR_CHAN_HUMIDITY))) avail = true;
        if (ch == SENSOR_CHAN_IAQ && bme680_is_detected()) avail = true;

        if (avail && s_topic_count < MQTTD_MAX_SOURCES) {
            have |= (1u << ch);
            uint32_t idx = s_topic_count++;
            s_source_ctx[idx].dev = NULL;
            s_source_ctx[idx].chan = ch;
            s_source_ctx[idx].tier = SENSOR_TIER_INFERRED;
            ksnprintf(s_topic_names[idx], sizeof(s_topic_names[idx]),
                      "sensor/inferred/%s", sensor_chan_name(ch));
            const mqttd_rule_t *rule = (ch == SENSOR_CHAN_IAQ) ? &gas_rule : &env_rule;
            (void)mqttd_add_source(s_topic_names[idx], hub_chan_source,
                                   &s_source_ctx[idx], sensor_chan_decimals(ch), rule);
        }
    }

    /* 3. Register fused/consensus channels: sensor/fused/<metric> */
    for (uint32_t ch = 0; ch < SENSOR_CHAN_MAX; ch++) {
        /* Only physical channels (or true CO2) participate in fused consensus */
        if (ch == SENSOR_CHAN_PRESSURE_MSL || ch == SENSOR_CHAN_AH ||
            ch == SENSOR_CHAN_DEW_POINT || ch == SENSOR_CHAN_IAQ) continue;
        if (!(have & (1u << ch)) && !(ch == SENSOR_CHAN_CO2 && (have & (1u << SENSOR_CHAN_ECO2)))) continue;
        if (s_topic_count >= MQTTD_MAX_SOURCES) break;
        uint32_t idx = s_topic_count++;
        s_source_ctx[idx].dev = NULL;
        s_source_ctx[idx].chan = (sensor_chan_t)ch;
        s_source_ctx[idx].tier = SENSOR_TIER_FUSED;
        ksnprintf(s_topic_names[idx], sizeof(s_topic_names[idx]),
                  "sensor/fused/%s", sensor_chan_name((sensor_chan_t)ch));
        const mqttd_rule_t *rule = ch == SENSOR_CHAN_LUX ? &lux_rule
                                 : (ch == SENSOR_CHAN_ECO2 || ch == SENSOR_CHAN_TVOC ||
                                    ch == SENSOR_CHAN_CO || ch == SENSOR_CHAN_NO2 || ch == SENSOR_CHAN_NH3 ||
                                    ch == SENSOR_CHAN_CO2) ? &gas_rule
                                 : ch == SENSOR_CHAN_GAS_RES ? &res_rule : &env_rule;
        (void)mqttd_add_source(s_topic_names[idx], hub_chan_source,
                               &s_source_ctx[idx], sensor_chan_decimals((sensor_chan_t)ch), rule);
    }
}

/* The public calls, each under s_hub_lock (re-entrant: init applies a saved
 * calibration, which is itself a public call). */
void sensor_hub_altitude_reload(void) {
    ylock_acquire(&s_hub_lock);
    sensor_hub_altitude_reload_locked();
    ylock_release(&s_hub_lock);
}

bool sensor_hub_register(sensor_dev_t *dev) {
    ylock_acquire(&s_hub_lock);
    bool r = sensor_hub_register_locked(dev);
    ylock_release(&s_hub_lock);
    return r;
}

/* guarded by: chan endpoint lock */
static uint8_t g_sensor_chan_req[72];
static uint8_t g_sensor_chan_resp[128];
/* guarded by: s_hub_lock */
static bool    s_sensor_chan_registered;

static bool sensor_chan_by_name(const char *name, sensor_chan_t *out) {
    if (!name || !out) return false;
    for (int ch = 0; ch < (int)SENSOR_CHAN_MAX; ch++) {
        const char *cn = sensor_chan_name((sensor_chan_t)ch);
        if (cn && strcmp(cn, name) == 0) {
            *out = (sensor_chan_t)ch;
            return true;
        }
    }
    return false;
}

static void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static int sensor_chan_handler(void *ctx, const uint8_t *req, uint32_t req_len,
                               uint8_t *resp, uint32_t resp_max) {
    (void)ctx;
    if (req_len == 0 || resp_max == 0) return -1;
    uint8_t op = req[0];
    if (op == 'L') {
        uint32_t pos = 0;
        uint32_t n = sensor_hub_device_count();
        for (uint32_t i = 0; i < n; i++) {
            sensor_dev_t *d = sensor_hub_device_get(i);
            if (!d || !d->name) continue;
            size_t nl = strlen(d->name);
            if (pos + nl + 1u >= resp_max) break;
            memcpy(resp + pos, d->name, nl);
            pos += (uint32_t)nl;
            resp[pos++] = '\n';
        }
        return (int)pos;
    }
    if ((op == 'R' || op == 'F') && req_len >= 2 && resp_max >= 9) {
        char cname[32];
        uint32_t cl = req_len - 1u;
        if (cl >= sizeof(cname)) cl = sizeof(cname) - 1u;
        memcpy(cname, req + 1, cl);
        cname[cl] = '\0';
        sensor_chan_t ch = SENSOR_CHAN_TEMP;
        int32_t val = 0;
        uint32_t age = 0;
        bool ok = sensor_chan_by_name(cname, &ch) &&
                  (op == 'R' ? sensor_hub_get(ch, &val, &age)
                             : sensor_hub_get_filtered(ch, &val));
        resp[0] = ok ? 0u : 1u;
        put_le32(resp + 1, (uint32_t)val);
        put_le32(resp + 5, age);
        return 9;
    }
    if (op == 'D' && req_len >= 4 && resp_max >= 9) {
        const char *dname = (const char *)(req + 1);
        const char *nul1 = (const char *)memchr(dname, '\0', req_len - 1u);
        if (!nul1) return -1;
        size_t dlen = (size_t)(nul1 - dname);
        if (1u + dlen + 1u >= req_len) return -1;
        const char *cname = (const char *)(req + 1u + dlen + 1u);
        size_t rem = req_len - (1u + dlen + 1u);
        const char *nul2 = (const char *)memchr(cname, '\0', rem);
        size_t clen = nul2 ? (size_t)(nul2 - cname) : rem;
        char dbuf[32], cbuf[32];
        if (dlen >= sizeof(dbuf) || clen >= sizeof(cbuf)) return -1;
        memcpy(dbuf, dname, dlen); dbuf[dlen] = '\0';
        memcpy(cbuf, cname, clen); cbuf[clen] = '\0';
        sensor_chan_t ch = SENSOR_CHAN_TEMP;
        int32_t val = 0;
        uint32_t age = 0;
        bool ok = false;
        if (sensor_chan_by_name(cbuf, &ch)) {
            uint32_t n = sensor_hub_device_count();
            for (uint32_t i = 0; i < n; i++) {
                sensor_dev_t *d = sensor_hub_device_get(i);
                if (d && d->name && strcmp(d->name, dbuf) == 0) {
                    ok = sensor_hub_get_dev(d, ch, &val, &age);
                    break;
                }
            }
        }
        resp[0] = ok ? 0u : 1u;
        put_le32(resp + 1, (uint32_t)val);
        put_le32(resp + 5, age);
        return 9;
    }
    return -1;
}

void sensor_hub_init(void) {
    ylock_acquire(&s_hub_lock);
    sensor_hub_init_locked();
    bool do_reg = !s_sensor_chan_registered;
    s_sensor_chan_registered = true;
    ylock_release(&s_hub_lock);
    if (do_reg) {
        (void)chan_register("sensor", sensor_chan_handler, NULL,
                            g_sensor_chan_req, sizeof(g_sensor_chan_req),
                            g_sensor_chan_resp, sizeof(g_sensor_chan_resp));
    }
}

uint32_t sensor_hub_device_count(void) {
    ylock_acquire(&s_hub_lock);
    uint32_t r = sensor_hub_device_count_locked();
    ylock_release(&s_hub_lock);
    return r;
}

sensor_dev_t *sensor_hub_device_get(uint32_t idx) {
    ylock_acquire(&s_hub_lock);
    sensor_dev_t * r = sensor_hub_device_get_locked(idx);
    ylock_release(&s_hub_lock);
    return r;
}

void sensor_hub_sample_all(void) {
    ylock_acquire(&s_hub_lock);
    sensor_hub_sample_all_locked();
    ylock_release(&s_hub_lock);
}

bool sensor_hub_get_dev(const sensor_dev_t *dev, sensor_chan_t chan, int32_t *out_val, uint32_t *age_s) {
    ylock_acquire(&s_hub_lock);
    bool r = sensor_hub_get_dev_locked(dev, chan, out_val, age_s);
    ylock_release(&s_hub_lock);
    return r;
}

bool sensor_hub_get(sensor_chan_t chan, int32_t *out_val, uint32_t *age_s) {
    ylock_acquire(&s_hub_lock);
    bool r = sensor_hub_get_locked(chan, out_val, age_s);
    ylock_release(&s_hub_lock);
    return r;
}

bool sensor_hub_get_filtered(sensor_chan_t chan, int32_t *out_val) {
    ylock_acquire(&s_hub_lock);
    bool r = sensor_hub_get_filtered_locked(chan, out_val);
    ylock_release(&s_hub_lock);
    return r;
}

bool sensor_hub_get_origin(sensor_chan_t chan, sensor_origin_t *out) {
    ylock_acquire(&s_hub_lock);
    bool r = sensor_hub_get_origin_locked(chan, out);
    ylock_release(&s_hub_lock);
    return r;
}

void sensor_hub_print_status(void) {
    ylock_acquire(&s_hub_lock);
    sensor_hub_print_status_locked();
    ylock_release(&s_hub_lock);
}

bool sensor_hub_cal_get_current(sensor_cal_blob_t *out) {
    ylock_acquire(&s_hub_lock);
    bool r = sensor_hub_cal_get_current_locked(out);
    ylock_release(&s_hub_lock);
    return r;
}

bool sensor_hub_cal_apply(const sensor_cal_blob_t *cal) {
    ylock_acquire(&s_hub_lock);
    bool r = sensor_hub_cal_apply_locked(cal);
    ylock_release(&s_hub_lock);
    return r;
}

bool sensor_hub_cal_save(void) {
    ylock_acquire(&s_hub_lock);
    bool r = sensor_hub_cal_save_locked();
    ylock_release(&s_hub_lock);
    return r;
}

bool sensor_hub_cal_restore(void) {
    ylock_acquire(&s_hub_lock);
    bool r = sensor_hub_cal_restore_locked();
    ylock_release(&s_hub_lock);
    return r;
}

bool sensor_hub_cal_clear(void) {
    ylock_acquire(&s_hub_lock);
    bool r = sensor_hub_cal_clear_locked();
    ylock_release(&s_hub_lock);
    return r;
}

bool sensor_hub_cal_clear_dev(const char *dev_name) {
    ylock_acquire(&s_hub_lock);
    bool r = sensor_hub_cal_clear_dev_locked(dev_name);
    ylock_release(&s_hub_lock);
    return r;
}

bool sensor_hub_cal_eeprom_save(void) {
    ylock_acquire(&s_hub_lock);
    bool r = sensor_hub_cal_eeprom_save_locked();
    ylock_release(&s_hub_lock);
    return r;
}

bool sensor_hub_cal_eeprom_restore(void) {
    ylock_acquire(&s_hub_lock);
    bool r = sensor_hub_cal_eeprom_restore_locked();
    ylock_release(&s_hub_lock);
    return r;
}

bool sensor_hub_cal_eeprom_clear(void) {
    ylock_acquire(&s_hub_lock);
    bool r = sensor_hub_cal_eeprom_clear_locked();
    ylock_release(&s_hub_lock);
    return r;
}

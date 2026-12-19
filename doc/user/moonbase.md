# Moonbase Lambda: 2D Isometric Lunar Colony Simulation

[User Manual](index.md) > **Moonbase Lambda**

---

*Moonbase Lambda* is a freestanding 2D isometric lunar colony simulation and city-builder for LugalOS display workstations (**StarFive VisionFive 2** HDMI, **M5Stack Tab5**, **ESP32-P4-LCD-7B**) and the native Linux SDL3 host runner (`user/moonbase/`). It runs with zero floating-point instructions using 16.16 fixed-point math and packs sprite/texture assets into `/sd0/games/moonbase.pak`.

![Moonbase Lambda](../assets/screenshots/moonbase_lambda.png)

---

## 1. Launching Moonbase Lambda

From the LugalOS shell (`lsh`), run:

```text
lsh> moonbase          # Launch interactive game (or open from the Launcher)
lsh> moonbase bench    # Run scenario frame-time benchmarks (FPS, median/p95, busy %)
lsh> moonbase micro    # Run low-level isometric blitter micro-benchmarks
```

### Linux SDL3 Host Runner
```bash
make -C user/moonbase test
./user/moonbase/bin/moonbase_host            # Default LCD-7B profile (1024x600)
./user/moonbase/bin/moonbase_host --tab5     # Tab5 profile (1280x720)
./user/moonbase/bin/moonbase_host --seed=42  # Replay a specific map seed
```

---

## 2. Gameplay Overview (Act I & Act II)

Touch down at the lunar South Pole with an Expedition Lander and build a self-sustaining outpost across an accelerated 24-hour lunar day/night cycle (180 s per cycle):

* **Power Grid**: Structures receive power when adjacent to a powered building or power conduit (BFS solved from the Lander). Solar arrays charge cryogenic batteries by day to survive the lunar night.
* **Life Support**: Colonists draw 1 kg O2 and 2 L water per 30 s; pressurized structures add steady overhead (Lander 1 kg O2 / 2 L water per min, Habitat 5 kg / 10 L per min; standby depressurizes). Place Oxygen Extractors beside finite polar ice or basalt mare deposits.
* **Construction & Regolith**: Regolith Sinterers quarry adjacent regolith tiles into construction material. If depleted, the Lander can scoop up to 15 kg to prevent soft-locks.
* **Difficulty & Maps**: Choose `1` Cadet, `2` Engineer, or `3` Commander on the title page. Each run has a unique seed guaranteeing a landing apron and reachable ice deposit.
* **Act I Victory**: From day 4 with at least 6 crew, net-positive O2/water, and no blackout for a full lunar day. Continue into **Act II** with sintered foundations, hydrolox cryogenic storage, Starship landing pads, and Earth-Moon trade.

### Core Structure Catalog

| Structure | Footprint | Cost | Power | Notes |
| :--- | :---: | :---: | :---: | :--- |
| **Expedition Lander** | 1x1 | -- | +10 kW RTG (-5 kW load) | Houses 4 crew, 50 kWh battery; cannot be recycled |
| **Solar Array** | 1x1 | 10 kg | up to +30 kW (day) | Output tracks solar elevation |
| **Battery Bank** | 1x1 | 20 kg | -1 kW | Stores 250 kWh for the lunar night |
| **Habitat Dome** | 2x2 | 50 kg | -15 kW | Houses 8 additional crew; standby depressurizes |
| **Regolith Sinterer** | 1x1 | 15 kg | -20 kW | Quarries adjacent regolith into building mass |
| **Oxygen Extractor** | 1x1 | 25 kg | -25 kW | Extracts O2 and water from adjacent ice/mare |
| **Power Conduit** | 1x1 | 2 kg | 0 | Connects power grid islands |

---

## 3. Controls & Interaction

### Touch & Mouse
* **Select / Inspect**: Tap or click a tile or building.
* **Build / Standby / Recycle**: Tap ribbon buttons (`1:SOLAR`-`6:CABLE`, `E:STANDBY`, `R:RECYCLE`, `Z:UNDO`). Double-tap or double-press a build button to arm a brush.
* **Pan**: Drag on the map, scroll with the mouse wheel, or tap the bottom-right minimap.
* **Pause / Speed / Menu**: Right-hand ribbon controls (`ESC` opens the menu with Resume, Terrain mode, Restart, Quit).

### Keyboard
* **Arrow Keys / `WASD`**: Move tile selection along the isometric grid (`Shift`: 8 tiles).
* **`1`-`6`**: Build on selected tile (press twice for brush, `Enter` applies).
* **`E` / `R` / `Z`**: Toggle standby / recycle (50% refund) / undo last build or recycle.
* **`Tab` / `Enter` / `Space`**: Next building / toggle inspector / center view on selection (again: Lander).
* **`O` / `P` / `-` / `+` / `T` / `F`**: Objectives / pause / speed (1x-4x) / textured vs fast terrain / frame-time overlay.
* **`Esc` / `Q`**: Cancel brush or inspector, or open the menu (quit requires confirmation).

---

**Navigation:** [<- User Manual](index.md) | [Ceres Alpha ->](ceres.md) | [Documentation Index](../README.md)

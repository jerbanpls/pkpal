# Turnip Vulkan driver: third-party notice

The Android app carries this driver as `assets/gpu/turnip.zip`. It is not stored in this repository: `build_turnip.sh` fetches and builds it.

- What: Mesa's Turnip driver (Qualcomm Adreno, KGSL), built from source.
- Source: the fork https://github.com/whitebelyash/mesa-unified, branch `turnip/gen8`, pinned to commit
  `9c7e022677dfa3abb356c2b6732cbd2e25783d01` (Mesa plus patches by whitebelyash: Adreno 7xx/8xx device tables, a UBWC buffer-detection change,
  concurrent binning off, a `disable_gmem` property).
- Why this fork: on an Adreno 830 (Snapdragon 8 Elite) Mesa 26.3.1 and Mesa main draw static; this fork draws the game correctly.
- Licence: MIT (Mesa, Turnip, ir3, NIR, Vulkan runtime), Berkeley SoftFloat 3e (BSD-3-Clause), BLAKE3 (CC0-1.0 or Apache-2.0). The full texts, the
  copyright lines and the fork's patch list are generated into `assets/gpu/NOTICE.txt` by the build script and shipped in the app.
- Not shipped: any prebuilt community binary. Only the zip built by the script goes into the app.

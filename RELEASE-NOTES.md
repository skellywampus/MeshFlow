# MeshFlow M9 update — release candidate

This candidate improves map loading over Wi‑Fi and reduces pressure on the M9's internal memory. I moved more ordinary allocations to external RAM, staged map tile creation, and moved the tile worker's stack to external RAM. The map still uses cached tiles when available and downloads missing tiles one at a time. A low-memory guard prevents map startup when internal memory is critically low.

On my M9, a diagnostic build opened the map, panned and zoomed, and downloaded multiple OpenStreetMap tiles over Wi‑Fi. The capture showed about 20 KB of free internal RAM during tile loading, compared with 556 bytes in the previous failing capture. I removed the temporary heap diagnostics from this candidate. The clean image itself and long-term stability still need hardware testing; I have not established the full cause of every earlier memory failure.

Other changes since v0.1.2 include:

- A timezone setting with an approximate GPS-based choice in supported geographic areas. Check the selected timezone: geographic boundaries and daylight-saving rules are not fully modeled.
- Wi‑Fi and GPS controls, plus GPS power handling intended to allow light sleep between configured position searches. Always-on GPS and one-shot fixes retain their existing behavior.
- Home-screen long-press shortcuts for map settings and node filters.
- Clock updates that avoid double-counting the screen-off interval, with periodic reconciliation against the M9's hardware clock. Long-term clock accuracy needs testing.
- Radio interrupt, channel-scan, shared-bus, and transmit recovery changes. Radio operation resumed on my M9; wider receive and relay testing remains necessary. Frequency selection remains configurable and is not hardcoded.
- Charging-status and map tile loading corrections.

The `thinknode_m9-tft` production build passed. The packaged image replaces embedded local build-path prefixes with an equal-length generic prefix; its ESP32 checksum and validation hash were recalculated and verified. This sanitized image has not been flashed or hardware tested. The application image is **4,032,400 bytes**, leaving **30,832 bytes** in the observed 4,063,232-byte app partition. SHA-256: `ba3fd921bb96539eb23e6f0529aa93139a020ad5c9d2ccadb1cf01828fa7c601`.

Install `firmware.bin` as an application-only update using the [installation guide](INSTALLATION.md). This is not a factory image. The Meshtastic Web Flasher workflow remains unverified on my M9. Keep a recovery image and back up information you need to preserve. MeshFlow is experimental firmware for the Elecrow ThinkNode M9.

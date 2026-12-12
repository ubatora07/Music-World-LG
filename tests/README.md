# Music World replay tests

Configure the project with `-DMW_QA=ON` and build the `replay` target. The C++20 verifier uses the standard library for test data, CRC-32 and reporting. It runs without a window or an audio device.

```text
replay <game.pxo> <tests-dir> [easy|normal|hard|all] [0..10] [report-dir]

replay assets/game.pxo tests all 10 build/replay-report
```

A run defaults to all three campaigns. Use `easy 0` for a short check through the early gameplay snapshots, `all 1` through the first result in each difficulty, or `all 10` for all tracks, the ending and the unlocked mode menu.

The optional report directory receives one `*.actual.tsv` file per tested difficulty. A failed checkpoint also writes its framebuffer in little-endian RGB565 and binary PPM. Exit status 0 means a pass, 1 indicates mismatches, and 2 indicates invalid input or an execution error.

## Fixtures

* `easy.tsv`, `normal.tsv` and `hard.tsv` contain four integers per event. They are the completed frame count, X, Y and touch state (0 down, 1 up, 2 drag). The verifier submits events in file order before the next tick. Several events can fall on the same frame.
* `*.checks.tsv` records completed frame count, checkpoint name, elapsed milliseconds, scene, subscene, one-based stage, zero-based difficulty, Good, Perfect, combo, maximum combo, score and a hexadecimal CRC-32. The checksum covers all 192,000 native LCD bytes in screen order. Result checks are taken 90 frames after the result scene starts. Their reference images come from a separate recorded run.
* `hard-start.test-save` is an isolated 4,096-byte fixture produced by completing Normal in a fresh test profile. Hard is locked on a new game. Easy and Normal start without a profile. The verifier keeps saves in memory and never writes into a player's profile or the fixtures.
* The replay fixes the emulated clock to 12 December 2026. The recorded starting times were 22:06:39 for Easy and Normal and 22:12:32 for Hard. The clock affects some animation frames and the boss on track 9. The player uses the local clock during ordinary play.

The replay covers emulated touch input, timing, results and progression. It uses a silent audio callback, so real audio playback and input latency require separate desktop testing.

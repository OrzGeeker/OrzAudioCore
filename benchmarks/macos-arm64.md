# OrzAudioCore benchmark — macos-arm64

Generated 2026-11-30T13:47:45.175Z with 10s of audio per format (`orz_benchmark`).
Numbers are wall-clock on this host; compare only within the same machine class.

| Format | Duration | Input | Create | First chunk | Realtime | Seek |
|---|---:|---:|---:|---:|---:|---:|
| `sid` | 180.0s | 8 KiB | 9.6 ms | 2.29 ms | 24.3x | — |
| `rad` | 131.4s | 11 KiB | 3.0 ms | 0.46 ms | 109.9x | — |
| `hsc` | 133.6s | 11 KiB | 0.6 ms | 0.36 ms | 116.1x | — |
| `v2m` | 372.0s | 277 KiB | 0.5 ms | 0.35 ms | 119.3x | — |
| `d00` | 120.8s | 6 KiB | 4.3 ms | 0.35 ms | 123.0x | — |
| `amd` | 135.3s | 6 KiB | 1.3 ms | 0.37 ms | 126.0x | — |
| `it` | 146.4s | 74 KiB | 54.4 ms | 0.32 ms | 134.9x | 17.7 ms |
| `mo3` | 87.3s | 5 KiB | 49.8 ms | 0.24 ms | 150.9x | 5.1 ms |
| `fc13` | 76.8s | 35 KiB | 50.9 ms | 0.35 ms | 171.3x | 3.2 ms |
| `mtm` | 84.5s | 80 KiB | 48.0 ms | 0.24 ms | 188.7x | 3.4 ms |
| `fc14` | 359.0s | 66 KiB | 49.0 ms | 0.29 ms | 190.5x | 8.8 ms |
| `mod` | 87.0s | 89 KiB | 49.5 ms | 0.22 ms | 245.0x | 4.7 ms |
| `xm` | 138.2s | 96 KiB | 65.0 ms | 0.82 ms | 251.3x | 18.0 ms |
| `s3m` | 118.8s | 195 KiB | 48.6 ms | 0.23 ms | 253.0x | 1.2 ms |
| `spc` | 164.0s | 65 KiB | 0.4 ms | 0.02 ms | 279.4x | 91.9 ms |
| `mid` | 278.6s | 90 KiB | 0.5 ms | 0.04 ms | 602.6x | — |
| `ahx` | 120.0s | 5 KiB | 5.8 ms | 0.07 ms | 878.3x | — |
| `sap` | 84.7s | 5 KiB | 0.4 ms | 0.04 ms | 1880.8x | 7.9 ms |
| `nsf` | 158.0s | 36 KiB | 0.5 ms | 0.00 ms | 2513.2x | 10.1 ms (fast-forward) |
| `ym` | 172.8s | 2 KiB | 0.3 ms | 0.03 ms | 3239.4x | 19.5 ms (fast-forward) |
| `bp` | 190.1s | 74 KiB | 0.0 ms | 0.01 ms | 4537.2x | 27.0 ms (fast-forward) |
| `sc68` | 180.0s | 17 KiB | 73.4 ms | 0.00 ms | 50761.4x | 0.0 ms |

Skipped:

- `thx`: skipped (no .thx fixture in the pinned corpus; ahx covers the same ahx2play decoder)

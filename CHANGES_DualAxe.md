# DualAxe – changes compared to ESP-Miner v2.15.4

Base: bitaxeorg/ESP-Miner, tag `v2.15.4` (commit `d212a0f`).
Modified by: KBTechAndCrypto, December 2026. License: GPL-3.0 (unchanged).

## Added files

| File | Purpose |
|---|---|
| `components/stratum/dual_pool.c` | Validation of the dual-pool settings |
| `components/stratum/include/dual_pool.h` | Header for the above |
| `components/stratum/test/test_dual_pool.c` | Unit tests for the validation |
| `doc/dualaxe/*.png` | Screenshots for the README |
| `CHANGES_DualAxe.md`, `README.de.md` | This list, German short description |

## Changed files – firmware

| File | Change |
|---|---|
| `CMakeLists.txt` | Version string `v2.15.4-DualAxe` |
| `components/stratum/CMakeLists.txt` | Builds `dual_pool.c` |
| `components/stratum/include/mining.h` | `pool_id` per job |
| `components/stratum/include/stratum_api.h`, `stratum_api.c` | Stratum I/O buffers per pool slot |
| `main/global_state.h` | Per-pool connection state and statistics, dual-pool settings |
| `main/main.c` | Starts the second Stratum task in dual mode |
| `main/system.c`, `main/system.h` | Share and statistics accounting per pool |
| `main/nvs_config.c`, `main/nvs_config.h` | New settings `dual_pool`, `pool_balance` |
| `main/tasks/stratum_v1_task.c`, `stratum_v1_task.h` | Two connections, weighted job distribution, no fallback in dual mode |
| `main/tasks/create_jobs_task.c` | Jobs tagged with their pool |
| `main/tasks/asic_result_task.c` | Shares submitted to the pool that issued the job |
| `main/http_server/http_server.c` | Validation of dual-pool settings on save |
| `main/http_server/system_api_json.c` | New API fields and `poolStats[]` |
| `main/http_server/openapi.yaml` | API documentation of the new fields |

## Changed files – web interface (`main/http_server/axe-os/`)

| File | Change |
|---|---|
| `angular.json` | Style budget for components raised (8 kB / 10 kB) |
| `src/app/components/pool/pool.component.ts`, `.html` | Mining mode, Pool A/B selection, balance slider |
| `src/app/services/system.service.ts` | Dual-pool fields in the mock data |
| `src/app/components/home/home.component.ts`, `.html`, `.scss`, `.spec.ts` | Fixed dashboard layout in the AxeOS look, dual-pool cards, power bar scaled to the device's `maxPower`; Gridstack editing replaced by the fixed layout |
| `readme.md` | Original ESP-Miner README edited: title and DualAxe section (features, limitations, usage, installation, screenshots), release link in *Community* points to both projects, dual-pool API example added, upstream statistics badges removed |

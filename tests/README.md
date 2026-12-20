# Unit Tests

Production-linked C++23 unit tests directly `#include`-ing pure production headers (plus real `lua5.4` for `test_config_lua.cpp`).

## Run

```sh
./tests/run_tests.sh              # Default (-O2 -Wall -Wextra -Werror -pthread)
./tests/run_tests.sh --sanitize   # ASan + UBSan
./tests/run_tests.sh --tsan       # ThreadSanitizer (separate from ASan/UBSan)
./tests/smoke_hyprland.sh /path/to/libscrolloverview.so  # isolated headless Hyprland smoke test
```

`--sanitize` and `--tsan` are mutually exclusive. `--tsan` defaults `TSAN_OPTIONS` to `halt_on_error=1:second_deadlock_stack=1`.

## Suites

- `test_floors.cpp` — directly tests `FloorMath.hpp`:
  - `coordForWorkspaceId` / `workspaceIdFor` math and roundtrips
  - `uint32_t` workspace ID bounds and overflow rejection (including `stride=10, floor=429496731, slot=1`)
  - Non-positive and out-of-range input guards
  - `parseTargetAndSilent` and `resolveFloorTarget`
- `test_labels_cache.cpp` — directly tests `LruCache.hpp` and multithreaded `WorkspaceLabelsCore.hpp`:
  - Byte budget enforcement, LRU eviction, entry cap, move semantics, overflow guards, and strong exception safety
  - Lazy invalidation, exception recovery, bounded/deduplicated icon decode queue, stale decode discard across reload, and concurrent stress/idempotent shutdown
- `test_hook_manager.cpp` — directly tests `HookManagerCore.hpp`:
  - Hook & listener registration, empty/duplicate-key rejection
  - `enableGroup` atomic rollback on `false` return and mid-group exception
  - Idempotent group enable/disable, clears, and shutdown
  - Reverse-order teardown, `CRollbackGuard` rollback vs `commit()`, and plugin reload re-registration
- `test_overview_sessions.cpp` — directly tests `OverviewSessions.hpp` and `SwipeState.hpp`:
  - Swipe begin/update/end/cancel transitions, scale clamping/guards, `m_isSwiping` reset, and 0-delta close removal guard
  - Single-monitor and multi-monitor Alt+Tab session scoping and idempotent close
  - Cross-monitor drag session tracking, `< 2` pruning rule, Escape/cancel removal, monitor disconnect cleanup, rapid reopen, re-entrant `closeAll`, and `clearAll()` unload
- `test_config_lua.cpp` — directly tests `ConfigValidation.hpp` linked with real `lua5.4`/`lua`:
  - All dispatcher argument validators (`overview`, `navigate`, `window`, `floor`, `movetofloor`, `workspace`, `movetoworkspace`)
  - `invokeWithSafeLuaError` destroying C++ RAII sentinels before `lua_error()` longjmp (including embedded NUL preservation)
  - `pushBindActionClosure` capturing special characters verbatim and propagating Lua errors

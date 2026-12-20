# Unit Tests

Zero-dependency C++23 unit tests exercising pure production headers directly.

## Run

```sh
./tests/run_tests.sh
./tests/run_tests.sh --sanitize   # ASan + UBSan
```

## Suites

- `test_floors.cpp` — directly tests `FloorMath.hpp`:
  - `coordForWorkspaceId` / `workspaceIdFor` math and roundtrips
  - `uint32_t` workspace ID bounds and overflow rejection (including `stride=10, floor=429496731, slot=1`)
  - Non-positive and out-of-range input guards
  - `parseTargetAndSilent` and `resolveFloorTarget`
- `test_labels_cache.cpp` — directly tests `LruCache.hpp` (`CLruCache`):
  - Byte budget enforcement and LRU eviction order
  - Existing-key updates and oversized entry handling
  - Entry cap and `clear()` accounting

# AGENTS.md

Инструкции для работы с репозиторием `bird-overview` (C++23-плагин `scrolloverview` для Hyprland с 2D-этажами, режимом `Alt+Tab` hold-mode и подписями рабочих пространств).

## Стек и сборка

- **Стандарт и флаги**: C++23 (`-std=c++23`/`-std=c++2b -Wno-narrowing`), `-fno-gnu-unique` для GCC.
- **Зависимости (`pkg-config`)**: `hyprland`, `pixman-1`, `libdrm`, `pangocairo`, `librsvg-2.0`, `libinput`, `libudev`, `wayland-server`, `xkbcommon`, `lua5.4 >= 5.4` (или `lua`).
- **Сборка** (поддерживаются все три системы; `hyprpm` и `flake.nix` используют `Makefile`):
  ```bash
  make                                         # ./scrolloverview.so
  cmake -B build && cmake --build build -j     # build/libscrolloverview.so
  meson setup build && meson compile -C build  # build/libscrolloverview.so
  ```
- При добавлении нового `.cpp` файла обязательно добавить его в `Makefile` (`CMakeLists.txt` и `meson.build` используют glob `*.cpp`).
- После обновления Hyprland требуется полная пересборка плагина (`make clean && make`).
- `flake.nix` использует `nixpkgs.follows = "hyprland/nixpkgs"` для совпадения ABI и попадания в кэш `hyprland.cachix.org`.

## Архитектура

| Файл | Назначение |
| --- | --- |
| `main.cpp` | `PLUGIN_INIT` / `PLUGIN_EXIT`, диспетчеры (`overview`, `navigate`, `window`, `floor`, `movetofloor`, `workspace`, `movetoworkspace`), выборочное удаление жестов, привязка `eventfd` для `CWorkspaceLabels`. |
| `HookManagerCore.hpp`, `HookManager.hpp/.cpp` | RAII-реестр хуков и signal-листенеров (`EHookGroup`: `Persistent`, `OverviewActive`, `NativeDrag`), защита от дублей, атомарный откат групп и частичной инициализации, `noexcept`-выгрузка в обратном порядке. |
| `HyprlandCompat.hpp/.cpp` | Единственная точка изоляции внутренних API Hyprland: demangled-поиск символов (`findFnOrThrow` / `findOptionalFn`), обёртки над `protected` через указатели на члены наследника, изолированный `#define private public`. |
| `IOverview.hpp`, `OverviewSessions.hpp`, `OverviewManager.cpp` | Интерфейс и реестр активных обзоров, изолированные сессии `Alt+Tab` и cross-monitor drag (`< 2` правило очистки). |
| `SwipeState.hpp` | Чистая машина состояний свайп-жеста (`beginSwipeTransition`, `computeSwipeScale`, `finishSwipeTransition`, `cancelSwipeTransition`, guard для 0-delta закрытия). |
| `OverviewInternal.hpp` | Приватный заголовок, общий только для 5 модулей `CScrollOverview`. |
| `scrollOverview.hpp/.cpp` | Координация и жизненный цикл `CScrollOverview`, `close`, `reopen`, `setClosing`, общие `extern`-переменные, оверрайды видимости/анимаций/ввода. |
| `OverviewNavigation.cpp` | Выбор окон/воркспейсов, hit-testing, навигация по этажам и `Alt+Tab` stepping. |
| `OverviewDrag.cpp` | Drag & Drop (включая cross-monitor и нативный подхват), resize, pan. |
| `OverviewInput.cpp` | Клавиатура, мышь, ось прокрутки, submap, трекинг жестов и `onSwipe*`. |
| `OverviewRenderer.cpp` | Отрисовка обзора, обоев/виджетов, blur-кэша, подписей, планирование кадров и `invalidateLabels`. |
| `FloorMath.hpp`, `FloorManager.hpp/.cpp` | Чистая математика этажей/слотов с проверкой диапазона `1..UINT32_MAX`, память слотов по `(monitor, floor)`, временная вертикальная анимация `slidevert`. |
| `LruCache.hpp` | Некопируемый LRU-кеш с ограничением по числу записей и байтам, `noexcept` move, защитой от переполнения `size_t` и строгой гарантией исключений. |
| `WorkspaceLabelsCore.hpp`, `WorkspaceLabels.hpp/.cpp` | Ленивая асинхронная индексация `.desktop`/иконок, ограниченная фоновая очередь декодирования SVG/PNG (с сохранением последнего рабочего индекса при исключениях), `eventfd` wakeup в `wl_event_loop` для статичного обзора. |
| `ConfigValidation.hpp`, `Config.hpp/.cpp` | Валидаторы аргументов всех диспетчеров, безопасная обёртка ошибок Lua (`invokeWithSafeLuaError`, `pushBindActionClosure`), регистрация опций и per-monitor переопределений. |
| `Window.hpp/.cpp`, `DropIndicator.*`, `NativeDrag.*`, `OverviewPassElement.*`, `OverviewRender.*`, `OverviewGesture.*` | Рендер окон/декораций (`hyprbars`), индикатор drop-зоны, нативный drag, render pass элементы, обработка трекпад-жестов (включая `cancelled`). |

Чистые заголовки без зависимостей от Hyprland (`FloorMath.hpp`, `LruCache.hpp`, `WorkspaceLabelsCore.hpp`, `HookManagerCore.hpp`, `OverviewSessions.hpp`, `SwipeState.hpp`, `ConfigValidation.hpp`) напрямую подключаются в `tests/`.

## Тестирование и CI

```bash
./tests/run_tests.sh              # Release (-O2 -Wall -Wextra -Werror -pthread)
./tests/run_tests.sh --sanitize   # ASan + UBSan
./tests/run_tests.sh --tsan       # ThreadSanitizer (отдельно от ASan/UBSan)
./tests/smoke_hyprland.sh /path/to/libscrolloverview.so  # изолированный headless smoke-тест
```

- Workflow `.github/workflows/ci.yml`: `tests` (Release + ASan/UBSan), `tests-tsan` (`setarch -R`), `build-nix` (матрица Hyprland: `v0.57.2` обязательна, `v0.57.0` и `main` экспериментальны; `flake.lock` пересоздаётся под каждый ref).
- В `hyprpm.toml` добавлять `commit_pins` только для реально проверенных пар коммитов.

## Инварианты и правила

- **Стиль**: придерживаться `.clang-format` (4 пробела, без табов, лимит строки 180, `PointerAlignment: Left`, касты `sc<T>` / `rc<T>`).
- **Изоляция Hyprland**: `#define private public` допускается **только** в `HyprlandCompat.cpp` после pre-include STL-заголовков. Не добавлять `#define protected public` и жёсткие манглированные имена `_ZN...`.
- **Хуки и листенеры**: не вызывать `->hook()`/`->unhook()` и `HyprlandAPI::createFunctionHook`/`removeFunctionHook` вне `HookManager.cpp`. Все глобальные листенеры регистрировать через `CHookManager`.
- **Lua и исключения**: не вызывать `luaL_error()` / `lua_error()` при живых локальных C++-объектах — использовать `invokeWithSafeLuaError()` / `pushBindActionClosure()` из `ConfigValidation.hpp`.
- **Границы ID воркспейсов**: все вычисления `(floor, slot) -> workspace ID` проводить через `FloorMath.hpp` с проверкой `1..UINT32_MAX`. При отказе `focusWorkspaceInOverview()` переключаться на штатный `Config::Actions::changeWorkspace()`.
- **Жесты и жизненный цикл**: безусловно сбрасывать `m_isSwiping` при завершении, отмене, `reopen()` и `close()`. На `e.swipe->cancelled` / `e.pinch->cancelled` восстанавливать снимок без коммита выбора. Сессия `Alt+Tab` закрывает только участвующие мониторы. При выгрузке удалять только жесты, зарегистрированные плагином (`removeGesture()`).
- **Подписи и потоки**: `clearResolverCache()` должен оставаться ленивым (не запускать фоновый поток при выключенном `workspace_labels`). Все вызовы Hyprland, OpenGL, Pango и создание GPU-текстур выполнять строго в основном потоке; декодирование SVG/PNG и сканирование FS — в фоновом. Инвалидация текстур при `config.reloaded` обязана вызывать `makeEGLCurrent()`.
- **Alt+Tab и `Alt+Shift`**: `bird-overview` намеренно не перехватывает `Alt+Shift` (во избежание конфликта с `grp:alt_shift_toggle` и `ALT+SHIFT+1..0`); для этажей используются `alttab_floor` / `alttab_floor_prev`. Обход в `Alt+Tab` работает по схеме ping-pong (разворот направления на границах без wrap-around); сбрасывать `altTabHorizontalDir` / `altTabFloorDir` только при реальной смене `altTabMode` (`altTabMode != enabled`) и сбрасывать `altTabHorizontalDir = 1` при шаге по этажам.
- **Тесты и документация**: не заменять тесты реального кода моками-дубликатами; при изменении поведения, опций или сборки синхронно обновлять `README.md` и `docs/wiki/`.

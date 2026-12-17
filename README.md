# Mahjong Reviewer (локальный, GTK + akochan)

Локальная замена веб-сервису `mjai.ekyu.moe` для разбора логов Riichi Mahjong.
Интерфейс — нативный **C++/GTK3**, отчёт рисуется внутри приложения (без браузера
и без webview). Движок — **akochan** (открытый, без весов Mortal). Ядро разбора —
`mjai-reviewer` (Rust), вызывается как отдельный процесс.

## Что уже работает

- Два экрана: старт (drop-зона, недавние файлы) и рабочая область.
- Перетаскивание JSON-лога или готового отчёта в окно.
- Экран подготовки: игрок по нику, фильтр раздач, правила и дата из лога.
- Прогресс-бар по данным akochan: процент, раздача, ход, прошедшее время.
- Отчёт: фильтр `Все / Ошибки`, переход по ошибкам, счётчики в списке раздач.
- Компактные карточки: топ-3 варианта + фактический ход, остальные по кнопке.
- Колонки `Ход / Риск / EV / ΔEV` с пояснениями.
- Настоящие **плитки-картинки** (37 PNG-ассетов, рисуются из SVG).
- Горячие клавиши, запоминание размера окна и недавних файлов.
- Кнопка «Открыть отчёт…» для ранее сохранённого JSON.
- Всё офлайн, без браузера и webview.

## Быстрый запуск (Windows)

```bat
run-gui.bat
```

Скрипт добавляет `C:\msys64\mingw64\bin` в `PATH` (там GTK) и запускает
`gui\build\mahjong-reviewer-gtk.exe`.

### Переносимый бандл

```bash
bash scripts/package-windows.sh
```

Собирает `dist/` (~162 МБ): exe, все DLL GTK, `mjai-reviewer`, `akochan` с
`params`, PNG-плитки, схемы GSettings и gdk-pixbuf. Запуск: `dist\run.bat` —
`PATH` и установленный MSYS2 не нужны.

Либо вручную:

```powershell
$env:PATH = "C:\msys64\mingw64\bin;" + $env:PATH
gui\build\mahjong-reviewer-gtk.exe
```

## Интерфейс

**Старт.** Большая drop-зона: перетащите `tenhou.net/6` JSON или готовый
отчёт. Ниже — кнопки выбора файла и список недавних.

**Подготовка.** Показывает имя файла, правило, дату, список игроков по никам;
можно ограничить раздачи (`E1,E2.1`). Кнопка «Разобрать» (или `F5`).

**Разбор.** Прогресс-бар с процентом из akochan, текущей раздачей и ходом,
таймер, отмена (`Esc`), раскрываемый подробный лог.

**Отчёт.** Сводка, фильтр `Все / Ошибки`, кнопки перехода по ошибкам.
Слева раздачи (`E1`, `18/21`, число ошибок), справа карточки ходов:
рука, фууро, «Факт / Лучше», таблица `Ход / Риск / EV / ΔEV`; топ-3 варианта,
фактический ход и кнопка «Показать все N вариантов».

Клавиши: `Ctrl+O` — открыть лог, `Ctrl+,` — настройки, `←/→` — раздачи,
`N/P` — ошибки, `F5` — разобрать, `Esc` — отмена/назад.

## Входной формат

Приложение принимает только готовый **tenhou.net/6 JSON** — тот же формат,
что у логов Tenhou и у конвертеров вроде tensoul/userscript-выгрузок.
Добыча логов выполняется отдельно, вне приложения.

1. Подготовьте JSON-файл лога.
2. Перетащите его в окно, нажмите «Открыть лог JSON…» или передайте `--log FILE`.
3. Выберите игрока: 0 — Восток в E1, 1 — справа, 2 — напротив, 3 — слева.
4. «Разобрать».

Если файл не похож на tenhou.net/6 (`log` + `rule`/`ver`), имя игрока не
подставится, а разбор завершится ошибкой движка.

## Сборка

### Windows (MSYS2, MinGW-w64)

Пакеты:

```bash
pacman -S --needed mingw-w64-x86_64-{gcc,pkgconf,gtk3,boost,rust,cmake,ninja,libgomp}
```

Ядро:

```bash
cd third_party/mjai-reviewer
cargo build --release
```

Движок:

```bash
bash scripts/build-akochan.sh
```

GUI:

```bash
cd gui
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

### Linux

```bash
sudo apt install build-essential pkg-config libgtk-3-dev libboost-all-dev
# Rust: https://rustup.rs
cd third_party/mjai-reviewer && cargo build --release
cd ../akochan && make -f Makefile_Linux          # в ai_src и в корне
cd ../../gui && cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build
```

## Настройки

Файл: `%LOCALAPPDATA%\mahjong-reviewer\settings.ini` (Linux:
`~/.config/mahjong-reviewer/settings.ini`). В приложении — «Настройки путей и
потоков»: пути к ядру/движку и число потоков OpenMP.
Пути по умолчанию ищутся рядом с exe (`mjai-reviewer`, `third_party/...`),
а также в исходном дереве проекта.

Переопределение через окружение: `MR_REVIEWER`, `MR_AKOCHAN`, `MR_TACTICS`.

## Ограничения

- Только 4-игровой маджонг, стандартные правила.
- **Mortal не используется**: его обученные веса официально не публикуются,
  поэтому локальный Mortal невозможен без собственного файла весов.
- Akochan полностью открыт и работает офлайн, но слабее и медленнее
  (E1 ~1–2 минуты на CPU; ханчан — дольше).
- По умолчанию 1 поток OpenMP. На некоторых логах при `OMP_NUM_THREADS > 1`
  возможен `Assertion failed` в akochan; если нужно ускорение — увеличьте
  число потоков в настройках и проверьте конкретный лог.
- Логи нужно готовить отдельно: приложение не скачивает их из Tenhou или
  Mahjong Soul, а принимает готовый tenhou.net/6 JSON.

## Структура

```
third_party/mjai-reviewer   # ядро (Rust), upstream
third_party/akochan         # движок (C++), upstream + правки под современный Boost/GCC
gui/src                     # GTK-приложение
gui/assets/tiles            # SVG + PNG плитки (37 ассетов)
gui/third_party/nlohmann    # JSON-парсер (header-only)
scripts/build-akochan.sh    # сборка движка (Windows/MinGW)
scripts/build-linux.sh      # сборка под Linux
scripts/package-windows.sh  # переносимый dist/
scripts/rasterize-tiles.sh  # SVG → PNG для плиток
run-gui.bat                 # запуск на Windows
dist/                       # готовый переносимый бандл (после упаковки)
```

Исходники `mjai-reviewer` (Apache-2.0) и `akochan` используются как есть;
локальные правки akochan минимальны и нужны для сборки современными GCC/Boost
(`<cstdint>`, `io_context`, `make_address`, `buffers_begin`).

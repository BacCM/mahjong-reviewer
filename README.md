# Mahjong Reviewer (локальный, GTK + akochan)

Локальная замена веб-сервису `mjai.ekyu.moe` для разбора логов Riichi Mahjong.
Интерфейс — нативный **C++/GTK3**, отчёт рисуется внутри приложения (без браузера
и без webview). Движок — **akochan** (открытый, без весов Mortal). Ядро разбора —
`mjai-reviewer` (Rust), вызывается как отдельный процесс.

## Что уже работает

- Импорт `tenhou.net/6` JSON, HTML-отчётов и MJAI с парным tenhou.
- **Пакетная обработка** файлов/папок с кэшем уже разобранных игр.
- **Статистика**: сводка, таблица игр, график по раздачам.
- Автоопределение места игрока по нику из настроек.
- Два экрана: старт (drop-зона, недавние файлы) и рабочая область.
- Перетаскивание JSON/HTML, экран подготовки, прогресс-бар, фильтр ошибок.
- Компактные карточки: топ-3 варианта + фактический ход.
- Настоящие плитки-картинки (37 PNG-ассетов).
- Горячие клавиши и запоминание размера окна.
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

Собирает `dist/` (~164 МБ): exe, все DLL GTK, `mjai-reviewer`, `mr-import`,
`akochan` с `params`, PNG-плитки, схемы GSettings и gdk-pixbuf. Запуск:
`dist\run.bat` — `PATH` и установленный MSYS2 не нужны.

Либо вручную:

```powershell
$env:PATH = "C:\msys64\mingw64\bin;" + $env:PATH
gui\build\mahjong-reviewer-gtk.exe
```

## Интерфейс

**Основная.** Большая drop-зона: перетащите `tenhou.net/6` JSON или готовый
отчёт. Ниже — кнопки выбора файла и список недавних.

**Подготовка.** Показывает имя файла, правило, дату, список игроков по никам;
можно ограничить раздачи. `E2` — все хонба E2 (например, `E2.1`), `E2.1` —
конкретная хонба; пусто — все раздачи. Кнопка «Разобрать» (или `F5`).

**Разбор.** Прогресс-бар с процентом из akochan, текущей раздачей и ходом,
таймер, отмена (`Esc`), раскрываемый подробный лог.

**Отчёт.** Сводка, фильтр `Все / Ошибки`, кнопки перехода по ошибкам.
Слева раздачи (`E1`, `18/21`, число ошибок), справа карточки ходов:
рука, фууро, «Факт / Лучше», таблица `Ход / Риск / EV / ΔEV`; топ-3 варианта,
фактический ход и кнопка «Показать все N вариантов».

Клавиши: `Ctrl+O` — открыть лог, `Ctrl+,` — настройки, `←/→` — раздачи,
`N/P` — ошибки, `F5` — разобрать, `Esc` — отмена/назад.

## Входной формат

Приложение принимает:

- **tenhou.net/6 JSON** — напрямую;
- **HTML-отчёт mjai-reviewer** — из встроенного `iframe` tenhou.net/5
  извлекается лог через `mr-import from-html` (игрок определяется по `tw`);
- **MJAI `.jsonl`** — только если рядом лежит парный `<имя>.tenhou.json`;
  иначе конвертация не выполняется, чтобы не терять яку/фу/хан.

Добыча логов выполняется отдельно, вне приложения.

1. Перетащите файл в окно, нажмите «Открыть лог JSON…» или передайте `--log FILE`.
2. Проверьте игрока (или задайте свой ник в настройках).
3. «Разобрать».

## Настройка ника

В «Настройках» есть поле **Ваш ник в игре**. При открытии лога место игрока
определяется по имени: пробелы обрезаются, регистр не важен, сравнение Unicode.
Если ник не найден — приложение подскажет и оставит выбор вручную.
Для HTML-отчётов место берётся из `tw`, потому что имена в отчёте могут быть
анонимизированы.

Если файл не похож на tenhou.net/6 (`log` + `rule`/`ver`), имя игрока не
подставится, а разбор завершится ошибкой движка.

## Импорт HTML-отчётов

В отчёте mjai-reviewer на каждую раздачу есть iframe
`https://tenhou.net/5/?tw=N#json=...`. CLI собирает их в один tenhou-лог:

```bash
mr-import info report.html
mr-import from-html report.html -o log.tenhou.json
```

`info` печатает JSON с типом, числом раздач, именами и `player_id` (из `tw`).
GUI делает это автоматически при открытии `.html`.

Если отчёт сохранён с `--without-log-viewer`, iframe нет — импорт невозможен.

## Пакетная обработка и библиотека

Вкладка «Пакетная обработка» (или `mahjong-reviewer --batch`): добавьте
несколько файлов или папку
(рекурсивно). Поддерживаются `json`, `jsonl`, `html`. Очередь показывает
статусы `в кэше / разбирается / готово / ошибка / нужен игрок`, прогресс
каждого файла и общий прогресс. Файлы разбираются параллельно; число
разборов задаётся в настройках («Параллельных разборов», `0` = авто:
`min(4, число ядер)`). «Остановить» завершает всё дерево процессов,
включая akochan.

Уже разобранные игры кэшируются в
`~/mahjong-reviewer/library` (Windows: `%USERPROFILE%\mahjong-reviewer\library`;
переопределяется `MR_HOME` / `MR_LIBRARY`):

```
games/<sha256>.json    # метаданные и извлечённые метрики
reports/<sha256>.json  # полный отчёт mjai-reviewer
logs/html-<sha256>.tenhou.json # лог, извлечённый из HTML (по хэшу содержимого)
```

Ключ кэша — хэш tenhou-лога + игрок + фильтр раздач + настройки тактики.
Повторный запуск не вызывает akochan. Частичные разборы (`-k`) сохраняются,
но в общую статистику не входят.

CLI:

```bash
mr-batch add [--name НИК] [--player N] [--kyoku E2] [--jobs N] [--force] [--json] FILES/DIRS...
mr-batch adopt --log LOG --report REPORT --player N [--kyoku LIST]
mr-batch check --log LOG --player N [--kyoku LIST]
mr-batch list [--json]
mr-batch library [--json]
mr-batch stats [--name НИК] [--json]
```

`--jobs N` (по умолчанию `1`) запускает до `N` разборов одновременно.
События `--json` включают `progress` (процент, раздача, ход, этап) и
`active` — сколько файлов сейчас в работе. Ошибка одного файла не
останавливает остальные, а причина попадает в событие `error`.

Одиночный разбор проверяет кэш: если игра уже есть, приложение спрашивает
«Использовать кэш / Пересчитать / Отмена». При пересчёте запись и отчёт в
библиотеке обновляются (`mr-batch adopt`); статистика учитывает и одиночные,
и пакетные разборы.

Файлы без найденного игрока получают статус `нужен игрок` — пакет продолжает
остальные.

## Mahjong Soul

Кнопка «Mahjong Soul…» на странице пакетной обработки принимает ссылки
`?paipu=…` или UUID реплеев (по одной на строку), скачивает записи через
gateway Mahjong Soul и конвертирует их в tenhou.net/6, после чего ставит в
очередь разбора.

CLI:

```bash
mr-fetch majsoul [--library DIR] [--out FILE] URL|UUID|FILE...
mr-fetch majsoul --list
```

Для входа используется запасной аккаунт Yostar/Mahjong Soul; файлы лежат в
`~/mahjong-reviewer/` (Windows: `%USERPROFILE%\mahjong-reviewer\`,
переопределяется `MR_HOME`):

```
majsoul-token.txt   # Yostar token из US-MAJONGSOUL-account.token (websdk/cache)
majsoul-uid.txt     # Yostar UID (числовой ID)
majsoul-device.txt  # DeviceID из websdk/cache
amae-token.txt      # Bearer-токен amae-koromo (если используется API)
proxy.txt           # необязательно: http://user:pass@host:port
settings.ini        # настройки GUI (в т.ч. прокси, ID amae, глубина)
```

Старые данные из `%LOCALAPPDATA%\mahjong-reviewer\` при первом запуске
копируются в `~/mahjong-reviewer/` (старая папка остаётся как резервная копия).
Также поддерживаются переменные `MR_MAJSOUL_TOKEN`, `MR_MAJSOUL_UID`,
`MR_MAJSOUL_DEVICE`, `MR_AMAE_TOKEN`, `MR_PROXY` и `HTTPS_PROXY`.
Прокси также задаётся в «Настройках» GUI (поле «Прокси»); `mr-fetch` читает
`proxy.txt`, если переменные окружения не заданы.

Уже скачанные логи (`library/logs/majsoul-<uuid>.tenhou.json`) при повторном
запуске не перекачиваются: `mr-fetch` проверяет файл, пишет событие `skipped`
и не логинится в gateway, если качать нечего. Флаг `--force` перекачивает
файлы заново. Скачивание идёт с паузами между запросами; санма пока не
поддерживается. В GUI показывается подробный лог этапов, прошедшее время и
пульсация прогресса.

### Список игр основного аккаунта через userscript

Токен запасного аккаунта не даёт список чужих игр, поэтому UUID основного
аккаунта можно собрать в браузере:

1. Установите Tampermonkey (или совместимый менеджер userscript).
2. Добавьте скрипт `tools/majsoul-userscript/majsoul-history.user.js`.
3. Войдите в **основной** аккаунт Mahjong Soul, откройте историю игр и
   пролистайте её (чтобы подгрузились страницы).
4. В правом нижнем углу появится панель «Mahjong Soul: игр N» — нажмите
   «Скачать список», получится `majsoul-games.txt`.
5. В приложении: «Mahjong Soul…» → «Из файла…» → выберите `majsoul-games.txt`
   → «Скачать». Логи скачает запасной аккаунт и поставит их в очередь.

Скрипт не экспортирует токен основного аккаунта: он только перехватывает
WebSocket-ответы списка игр на странице.

### Список игр через индекс amae-koromo

Публичный индекс `amae-koromo.sapk.ch` тоже умеет отдавать список игр
игрока (`player_records`), но его API требует CAP-токен (`x-cap-token-required`)
и ограничивает частоту запросов. Есть два способа:

**A. Userscript на странице amae-koromo (без копирования токена)**
- Добавьте в Tampermonkey `tools/majsoul-userscript/amae-history.user.js`.
- Откройте страницу игрока на `amae-koromo.sapk.ch` (например
  `/player/120152999/9`) и полистайте список игр.
- Панель внизу покажет число найденных игр; «Скачать список» сохранит
  `majsoul-games.txt`, который выбирается в диалоге «Mahjong Soul…» → «Из файла…».

**B. Напрямую через API с Bearer-токеном**
- В DevTools → Сеть на странице amae-koromo найдите запрос
  `player_records` и скопируйте из заголовка `Authorization` значение после
  `Bearer ` в `~/mahjong-reviewer/amae-token.txt` (или передайте
  через `--amae-token` / `MR_AMAE_TOKEN`; токен короткоживущий).
- Затем:
  ```bash
  mr-fetch majsoul --amae-player 120152999 --count 20
  ```
  Команда получит UUID последних игр через `amae-koromo` и скачает их
  запасным аккаунтом.

В GUI диалог «Mahjong Soul…» содержит поля **«ID игрока amae-koromo»** и
**«Глубина (последних игр)»**, а также необязательное поле токена. Если ID
заполнен, приложение передаёт `--amae-player ID --count N`; введённые ID и
глубина запоминаются в `settings.ini` и подставляются при следующем открытии.
Ошибки скачивания и истёкший токен показываются в интерфейсе.

Без токена amae-koromo вернёт HTTP 429 с требованием CAPTCHA — приложение
покажет понятную ошибку.

## Навигация

Верхняя панель вкладок: **«Основная»**, **«База игр»**, **«Статистика»**,
**«Пакетная обработка»**; шестерёнка настроек справа. Вкладки остаются видны и
на экране анализа — можно переключаться между разделами, не закрывая отчёт
(во время идущего разбора переключение заблокировано). Кнопка «← …» в строке
под вкладками возвращает на исходную вкладку.

## База игр

Вкладка «База игр» (или `mahjong-reviewer --games`): таблица всех игр из
`~/mahjong-reviewer/library` — обработанных и ещё не разобранных логов.
Показывает дату, игрока, правило, источник (Mahjong Soul / HTML / Tenhou),
число раздач, рейтинг, Match%, ошибки, EV loss и статус
(`обработана / частичная / не разобрана`). Есть поиск и фильтр по статусу.

Двойной клик или «Открыть»: для обработанной игры открывается отчёт во
встроенном просмотрщике, для необработанного лога — экран подготовки к
разбору. Данные берутся из `mr-batch library --json`.

## Статистика

Вкладка «Статистика»: сводка (игры, решения, средний рейтинг, match%, ошибки,
EV loss), таблица игр и график match% по раздачам E1…N4. Считается по
`games/*.json` для указанного ника; частичные игры исключены.

Двойной клик по строке таблицы или кнопка «Открыть анализ» открывает отчёт
выбранной игры во встроенном просмотрщике. Кнопка «← Статистика» (или Esc)
возвращает обратно на вкладку статистики.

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

Импорт HTML:

```bash
bash scripts/build-mr-import.sh
```

Библиотека и статистика:

```bash
bash scripts/build-mr-batch.sh
```

`tools/mr-import/target/release/mr-import.exe` — CLI для `info` и `from-html`.
`tools/mr-batch/target/release/mr-batch.exe` — `add/list/stats`.

### Linux

```bash
sudo apt install build-essential pkg-config libgtk-3-dev libboost-all-dev
# Rust: https://rustup.rs
cd third_party/mjai-reviewer && cargo build --release
cd ../akochan && make -f Makefile_Linux          # в ai_src и в корне
cd ../../gui && cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build
cd ../tools/mr-import && cargo build --release
```

## Настройки

Файл: `~/mahjong-reviewer/settings.ini` (Windows:
`%USERPROFILE%\mahjong-reviewer\settings.ini`; переопределяется `MR_HOME`).
В приложении — «Настройки»: пути к ядру/движку, число потоков OpenMP,
параллельных разборов, ник, прокси. В `[options]` также хранятся `proxy`,
`amae_player`, `amae_depth`.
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
- Логи Tenhou нужно готовить отдельно; Mahjong Soul-реплеи можно скачивать
  через `mr-fetch` (см. раздел «Mahjong Soul»).

## Структура

```
third_party/mjai-reviewer   # ядро (Rust), upstream
third_party/akochan         # движок (C++), upstream + правки под современный Boost/GCC
gui/src                     # GTK-приложение
gui/assets/tiles            # SVG + PNG плитки (37 ассетов)
gui/third_party/nlohmann    # JSON-парсер (header-only)
tools/mr-import             # CLI: info / from-html (извлечение лога из HTML)
tools/mr-batch              # CLI: пакетный разбор, кэш, статистика
scripts/build-akochan.sh    # сборка движка (Windows/MinGW)
scripts/build-linux.sh      # сборка под Linux
scripts/build-mr-import.sh  # сборка mr-import
scripts/build-mr-batch.sh   # сборка mr-batch
scripts/package-windows.sh  # переносимый dist/
scripts/rasterize-tiles.sh  # SVG → PNG для плиток
run-gui.bat                 # запуск на Windows
dist/                       # готовый переносимый бандл (после упаковки)
```

Исходники `mjai-reviewer` (Apache-2.0) и `akochan` используются как есть;
локальные правки akochan минимальны и нужны для сборки современными GCC/Boost
(`<cstdint>`, `io_context`, `make_address`, `buffers_begin`).

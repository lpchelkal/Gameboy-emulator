# Game Boy Color Emulator

Эмулятор Game Boy и Game Boy Color для macOS и Linux. Ядро написано на C++20,
графический интерфейс использует SDL3 и Dear ImGui.

**Версия 0.9.0 · предварительная.** В эмуляторе есть поддержка геймпадов,
десять слотов для снимков на каждую игру, ускорение до 4× и встроенный отладчик.

## Запуск

Все команды выполняются из корня проекта, где лежит `CMakeLists.txt`.
Если вы только что клонировали репозиторий, сначала [соберите приложение](#сборка-из-исходников).

**macOS**

```sh
open ./build/release/gameboy-color.app
```

**Linux**

```sh
./build/release/gameboy-color
```

## Сборка из исходников

Понадобятся компилятор с поддержкой C++20 и CMake 3.24 или новее.
При первой сборке CMake скачает SDL3 и Dear ImGui.

- **macOS** — установите Xcode Command Line Tools (`xcode-select --install`)
  и CMake (через Homebrew — `brew install cmake`).
- **Debian и Ubuntu** — установите `build-essential`, `cmake`, `libssl-dev`
  и пакеты разработки для звука и оконной системы X11 или Wayland.

```sh
cmake -S . -B build/release -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build build/release --parallel
```

После сборки выполните [команду запуска для вашей системы](#запуск).

Для сборки без графического интерфейса добавьте `-DGB_DESKTOP=OFF` к первой команде.
Если установлен Ninja, доступны [пресеты CMake](CMakePresets.json)
`debug`, `release`, `tests` и `sanitizers`. Пресет `release` также использует `build/release/`.
При смене генератора CMake используйте новый каталог сборки.

## Как открыть игру

Перетащите файл `.gb` или `.gbc` в окно эмулятора или нажмите **Открыть игру…**.
Если системный диалог недоступен, выберите **Файл → Открыть по пути…**.
Эмулятор автоматически определит режим GB или GBC. Отдельный Boot ROM не нужен.

Игры в репозиторий не входят. Используйте собственную копию картриджа или
свободно распространяемую homebrew-игру. Архивы ZIP и 7z нужно предварительно
распаковать. Игры Game Boy Advance (`.gba`) не поддерживаются.

## Управление

| Клавиша или меню | Действие |
| --- | --- |
| Стрелки | Крестовина |
| X / Z | A / B |
| Правый Shift / Enter | Select / Start |
| Cmd+O (Mac), Ctrl+O (Linux) | Открыть ROM |
| P / F11 | Пауза или продолжение / полный экран |
| F5 / F9 | Сохранить / загрузить снимок в выбранном слоте |
| Снимки → Слот | Выбрать один из 10 слотов |
| Управление | Переназначить клавиши или кнопки подключённого геймпада |
| Эмуляция → Скорость / Громкость | Скорость 1×, 2×, 4× и громкость |
| Вид → Масштаб / Отладчик | Масштаб 1×–8× / отладчик |

На Mac для функциональных клавиш может понадобиться **Fn**.

Чтобы изменить раскладку, откройте **Управление → Клавиатура** или
**Управление → Геймпад**. Выберите действие, нажмите новую кнопку и сохраните
изменения. Если кнопка уже занята, назначения поменяются местами.
**Esc** отменяет выбор, а **По умолчанию** сбрасывает настройки текущей вкладки.

## Сохранения и снимки

**Сохранение в игре** работает как на картридже. Чтобы продолжить, откройте
тот же ROM и загрузите сохранение через меню игры. Файл `cartridge.sav` хранит
память картриджа и данные часов реального времени (RTC) в формате эмулятора.
Предыдущая копия остаётся в файле с расширением `.bak`.

**Снимок** позволяет вернуться к конкретному моменту даже в играх без функции
сохранения. Выберите слот в меню **Снимки**, нажмите **F5** для записи и **F9**
для загрузки. Файлы `slot-1.state` … `slot-10.state` привязаны к ROM.
Совместимость снимков с будущими версиями эмулятора не гарантируется.

| Система | Каталог игры |
| --- | --- |
| macOS | `~/Library/Application Support/GameBoyColor/<sha256>/` |
| Linux | `${XDG_DATA_HOME:-$HOME/.local/share}/gameboy-color/<sha256>/` |

Имя каталога — хеш SHA-256 содержимого ROM. Переменная окружения
`GB_EMULATOR_DATA` задаёт общий корневой каталог для всех игр.

## Тестирование

По умолчанию тесты отключены. Для проверки ядра соберите тесты в отдельном
каталоге без графического интерфейса. При первой настройке CMake скачает
GoogleTest. Тесты запускает только последняя команда.

```sh
cmake -S . -B build/tests -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON -DGB_DESKTOP=OFF
cmake --build build/tests --parallel
ctest --test-dir build/tests --output-on-failure
```

С Ninja можно использовать пресет `tests`. Для проверки с AddressSanitizer
и UndefinedBehaviorSanitizer используйте пресет `sanitizers` (тоже требует Ninja).

```sh
cmake --preset sanitizers
cmake --build --preset sanitizers --parallel
ctest --preset sanitizers
```

Контрольные ROM не входят в проект. Скрипт скачивает закреплённые версии
Blargg, Mooneye и Acid2, проверяет контрольные суммы и сравнивает кадры.
Для скрипта нужен Python с Pillow.

```sh
python3 tools/rom_checks.py build/release/gb-run
python3 tools/rom_checks.py build/release/gb-run --mooneye-full
```

Второй запуск включает аппаратно-специфичные тесты,
а также известные несовпадения. Консольная утилита поддерживает
`--frames`, `--steps`, `--trace`, `--ppm` и проверку вывода serial.
`gb-replay prepare START EXPECTED` формирует переносимый эталон.
`gb-replay verify START EXPECTED` загружает его и сверяет 300 кадров,
аудиопоток и состояние.

## Упаковка приложения

После сборки выполните `tools/package.sh build/release dist`. Скрипт создаёт
DMG на macOS или AppImage на Linux. Для AppImage нужна сборка с оконными
драйверами SDL. На macOS используется локальная подпись ad hoc без нотариализации.

## Справочные материалы

[Pan Docs](https://gbdev.io/pandocs/),
[SM83 SingleStepTests](https://github.com/SingleStepTests/sm83),
[Blargg](https://github.com/retrio/gb-test-roms),
[Mooneye](https://github.com/Gekkio/mooneye-test-suite),
[DMG Acid2](https://github.com/mattcurrie/dmg-acid2),
[CGB Acid2](https://github.com/mattcurrie/cgb-acid2).

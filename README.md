# SenseCore - исходники

Чит для CS:GO (legacy, x86) вместе с лоадером и форумом. Автор - finallyexploit
(yougame: finallyexploit, telegram: @finallyexploit).

## Что внутри

- `client/` - сам чит. C++17, x86, LuaJIT, меню на Dear ImGui.
- `loader/` - лоадер: получает подписанный тикет с форума, забирает зашифрованный payload,
  проверяет sha256 и инжектит dll в csgo.exe.
- `forum/` - FluxBB 1.5 (docroot `forum/forums/`) плюс API лоадера в `forum/api/`.
  Облачные конфиги и Lua (коды `CFG-`/`LUA-`) живут тут же, в таблицах `sc_cloud_*`.

## Что чужое, а что моё

Скелет клиента - слитый skeet/gamesense: меню, рендер, ESP, lag compensation, prediction.
Я его не переписывал, только почистил и вставил в свою обвязку.

Моё: резольвер, anti-aim, облачная система конфигов и Lua, связка лоадера с форумом
(тикеты, сессии, отзыв), базовая защита от кряка. Подробнее в `CREDITS.md`.

## Сборка

Чит:

```
cd client
powershell -ExecutionPolicy Bypass -File .\build.ps1 -ToolchainRoot <llvm-mingw> -Ninja <ninja.exe> -CMake <cmake.exe> -Jobs 4
```

На выходе `client/build/native-core-x86/bin/skeet_client.dll`.

Лоадер:

```
cd loader
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 6
```

На выходе `loader/build/loader.exe`.

Форум: PHP 7.4 и MySQL/MariaDB, docroot `forum/`, настройки БД в `forum/forums/config.php`.
Папку `vendor` (зависимости composer для Discord-авторизации) я в архив не клал - без
Discord-логина форум работает, если он нужен, ставь зависимости сам.

## Перед запуском

В коде вместо боевых значений стоят заглушки, их надо заменить своими:

- `loader/src/config.hpp` - `api_host` (`your.api.host`), `tls_spki_pin_sha256` и
  `server_ecdsa_p256_pubkey` (нули, вписать свои публичные ключи);
- `client/src/config_storage/cloud_provider.cpp` - `k_server_pubkey` (нули);
- `forum/forums/config.php` и `forum/api/*.php` - доступ к базе (`db_user`, `db_password`);
- `forum/forums/config.php` - `cookie_seed`.

Приватный ключ подписи лоадера в архив не входит и в публичном виде его быть не должно.

## Чего в релизе нет

- manual map: маппер написан (`loader/src/core/manual_map.hpp`), но в рабочем пути не используется.
  Лоадер по-прежнему кладёт payload в staging-файл и вызывает `LoadLibraryW`. Почему так - видно
  из кода: `GetModuleHandleEx(FROM_ADDRESS)` не находит модуль после ручного мапа, статический TLS
  не заводится для новых потоков, а с `Flags = 4` ловит дедлок под loader lock.
- анти-дампа нет;
- CS2 не поддерживается, только legacy CS:GO x86.

Исходники выложены для изучения. Не продавать. Автор не отвечает за то, как ты их используешь.

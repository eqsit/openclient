# OpenClient

OpenClient объединяет три профиля: KRX, NullClient и NRX. Настройки общих функций синхронизируются между совместимыми профилями.

Сборки для Windows и Linux — в [Releases](https://github.com/eqsit/openclient/releases).

## NullClient 4.2

The Null profile and the Null-derived features in NRX are adapted from
[NullClient v4.2](https://github.com/NullOpenSource/NullClient/tree/v4.2)
by [Jorse](https://github.com/aliumutidiz), revision
`b89ae299ee88d77c4077ba7c267a2b40e34255e4`.
This OpenClient adaptation integrates the standalone full edition into the
profile switcher. NRX shares settings with KRX and NullClient for the features
it uses from each profile.

The Null survival engine is GPL-3.0-or-later. Other original Null additions
remain under the zlib license. OpenClient binaries containing the combined
client are distributed under the GPLv3. See [LICENSE_NULL.txt](LICENSE_NULL.txt),
[LICENSE_GPLv3.txt](LICENSE_GPLv3.txt), and the upstream DDNet and third-party
notices in [license.txt](license.txt). The matching source archive and these
build instructions form part of the distribution.

Build with the [DDNet dependencies](docs/BUILDING.md):

```sh
git submodule update --init --recursive
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCLIENT_EXECUTABLE=OpenClient
cmake --build build --target game-client game-server
```

The Null features operate locally with the public release’s planner defaults.

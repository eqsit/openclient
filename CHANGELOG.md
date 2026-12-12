# Changes

## OpenClient v2.2 hotkey update

- Match KRX hotkey button height, spacing, contrast and key capture feedback in KRX and NRX. Empty bindings stay blank.
- Keep the modifier in a hotkey even when you release it before the letter.

## v2026.12.12.1

- Release held actions when a key is released in a menu, chat or the console. Ignore keyboard repeat for toggle binds.
- Validate a single TAS track when the dummy is absent. Collect completed flow field benchmarks even with the overlay hidden.
- Keep replay metadata during JSON conversion, back up the original and skip existing files. Respect the playing state and selected path in the TAS editor.
- Fix Quick Stop at ledges, Pilot follow updates, Fent jump costs and Avoid handling of death tiles and teleports.
- Fix close hook targets, Hook Ride angles, dummy target filtering and the original aim for a direct Auto Unfreeze hit.
- Keep TAS commands in the active profile. Preserve modifiers on NRX shortcuts and leave empty key fields blank.

## v2026.12.11.5

- Updated the NullClient profile and NRX components to NullClient 4.2.
- Updated the NRX settings layout and shared settings between compatible profiles.
- Added nickname filtering to the in-game player list.
- Rocket Save can switch to the grenade launcher and fire in one input packet when the current state permits it.
- Fixed crashes in Null Avoid and Fly mode and improved key binding controls.

## v2026.12.06.1

- Default to Vulkan in the Linux and Windows x86-64 packages. Keep OpenGL available.
- Reduce map and tuning copies in synchronous Avoid, Pilot, AutoEdge, and weapon prediction. Keep candidate order.
- Validate both TAS tracks concurrently during Remove Useless and avoid waiting for a queued task to start.
- Reuse Null Avoid workers and entity storage. Format Trace and Autopsy as JSON when saved.

## v2026.12.04.2

- Enable client ads in chat by default. Keep the saved switch value and the automatic 1–5 minute interval.

## v2026.12.04.1

- Rename the chat ad setting and add a configurable interval. The automatic interval still picks 1–5 minutes.

## v2026.12.04

- Restore input-helper order and correct Hook target selection, automatic fire timing, and shotgun aiming.
- Keep NRX rehook aiming and physical fire compatible with its shared input helpers.
- Use the actual Follow Player goal when deciding whether a teleporter can open in its flow field.
- Correct TAS freeze detection, rewind state, and recorded finish times.
- Use TAS-world positions in aim overlays and make Client ads opt-in by default.

## v2026.12.02.1

- Добавлена вкладка Other с Telegram @openclients и переключателем рекламы.
- Добавлена периодическая отправка ссылки на GitHub Releases в личные сообщения. Сохранённое значение настройки учитывается. Настройка общая для KRX, NullClient и NRX.

## v2026.12.02

- Добавлен профиль NRX с отдельными настройками, аимботом NullClient и режимом Fly.
- Во вкладке «Дамми» доступны Avoid Freeze, Serial Killer, лазерная авторазморозка и Dummy Fly. Avoid Freeze работает за пределами обзора основного персонажа.
- Исправлены ввод дамми в TAS, счётчик выстрелов Dummy Fly и горячие клавиши Blatant.

## v2026.12.01

- Исправлены Hook Aimbot, вероятность AutoShoot и задержки выстрела.
- Grenade Save учитывает отпускание Fire. Pilot обновляет поле при изменении препятствий, Blatant сохраняет порядок равных кандидатов.
- TAS ограничивает объём снимков. Prediction Benchmark можно остановить из меню. Flow Field Benchmark строит поле от финиша.

## v2026.11.29.1

- Fent останавливается после текущего расчёта. Spectate Scan передаёт запись в TAS.
- Pilot сохраняет метки Finish. Исправлены сброс AutoEdge, отпускание AutoDrag, углы Aimbot и возврат оружия после Grenade Save.

## 0.1.1 Preview

- Fix Fly mouse steering, held keys and releases through menus.
- Reset stale Pilot plans on reconnect/profile changes and remove the custom time budget.
- Add Serial killer behavior, target selection and main/dummy support.
- Add Warlist editing, persistence and commands.
- Add local Trace/Autopsy reports and clear/dump commands. Trace is enabled by its original default and can be disabled with `null_godmode_trace 0`.
- Simulate projectile trajectories with collisions, bounces and lifetimes.
- Restore original KRX labels and all 22 hotkey rows/commands.

Linux builds and native/input/UI checks passed. Windows is cross-built with dependency checks; runtime execution was not tested. Serial and report behavior remain a reconstruction with known differences from the original client.

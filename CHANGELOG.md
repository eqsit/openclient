# Changes

## Unreleased

- Fixed an extra jump on respawn when TAS auto-restarted a replay that ended with jump held.
- Rewinding and stepping forward after switching characters now keeps main and dummy inputs on the correct tracks. Switching between KRX and NRX preserves each profile’s recording.
- TAS now asks before overwriting an existing replay. Fent keeps the previous recording until it produces new input and flags incomplete routes.
- Fixed stuck fire and hook inputs when entering spectator mode, and stale automatic inputs when switching to NRX Fly.
- Auto Unfreeze and Auto Shotgun now enforce the same 1–100 point range in config files and in the menu.
- Auto Verify no longer freezes the client while waiting for a network response. Hiding the HUD or switching to Null stops Now Playing cover downloads.
- Fixed a startup crash with an invalid custom Discord ID. Disabling Discord activity now takes effect immediately.

## v2.4.3

- Saving a replay now rejects names already in use or queued for saving. Existing recordings are preserved.
- Fixed prediction clock resets and stale inputs when reconnecting a dummy or resynchronizing both characters.
- Fixed stale Auto Rehook state after switching characters in NRX and Null. Disconnecting a dummy no longer carries its fire counter over to the main character.
- Fake Aim no longer forces extra input packets when disabled in KRX and NRX.
- Matched slider ranges to saved settings, preserved random team selection (0), warned about conflicting NRX binds and corrected projectile trail opacity.

## v2.4.2

- Fixed quick clicks losing their aim to Anchor Hook or NRX defense. Anchor Hook now checks the hook and aim in the outgoing packet before counting a throw.
- Anchor Hook and Juke no longer treat your own dummy as an opponent.
- Fixed automatic shot backups overriding weapon pickups and empty-weapon switches.
- Null and NRX now save Juke, Anchor Hook, Hook Flicker and related binds separately. Existing shared values are used when no NRX override is saved.
- Restored legacy TAS autosave binds, including toggle, +toggle and reset. Existing autosave intervals are preserved.

## v2.4.1

- NRX now checks whether an incoming shot actually shortens survival before changing movement.
- NRX drops stale dodge movement when the player changes direction, jump or hook input.

- Fixed extra shots and weapon changes when leaving TAS.
- Fixed Forward with a dummy and replay startup from the wrong position.
- Restored the autosave toggle and kept existing interval settings.
- Adjusted rewind history to available system memory.

## v2.4.0

- NullClient now uses NRX boost timing and angle search with its own Avoid settings.
- Fixed stuck dummy inputs in NullClient, Anchor Hook on no-hook tiles and Juke with Hook Counter.
- NRX adds eight PvP hotkeys and checks defensive moves with Blatant.
- Rocket Save can now fire a tick before or after a manual hook in NRX.
- Updated grenade and shotgun boosts in NRX and NullClient. Switching to dummy keeps your hook held.

## v2.3.4

- Fixed Quick Stop overriding safe directions chosen by Blatant. Braking stays active.

## v2.3.3

- Updated KRX aiming, Rocket Save, Avoid, Pilot and FastInput. Fixed replay handling with dummy and updated the HUD. Existing settings are preserved.

## v2.3.2

- Added shared Tee profiles with Custom colors under Other.
- Updated NullClient weapon boost to account for each Avoid mode.
- Adjusted Blatant search order and KRX/NRX defaults while preserving existing settings.

## v2.3.1

### Auto weapon boost · NullClient and NRX

- Grenades are always available when boost is on. Shotgun ricochets are enabled by default and can be switched off separately. Hold left or right to choose the direction.
- Set the minimum speed (0–30) and grenade lead (1–8 ticks). Longer shots require steady movement. The search now checks ceiling edges and steps when the usual angles fail, and weighs travel distance and speed after impact.
- Turn on **Disable in combat/crowds** to adjust the crowd threshold, radius and delays after a hook, hammer hit or crowd. Turning it off hides those controls without disabling trajectory checks.
- NullClient uses the card switch. NRX has **Off / Always** and a key binding. Existing boost bindings still work. Manual weapon selection cancels a pending weapon return.

### Shared settings and interface

- **Other** now holds the shared War List and chat promotion settings for KRX, NullClient and NRX. Switching profiles no longer requires switching lists. NullClient also shows the shared War List indicator.
- Updated Russian translations and simplified the profile menus. Removed the separate tee preset controls and Avoid decision recorder.

## v2.3

### New

- Grenade Boost is now part of the public build for both NRX and Null. Each profile has its own settings and toggle bind; NRX also accepts modifier binds and inherits the Null value when unset.
- Grenade Boost affects only trajectories with a free path for the grenade: speed threshold on the ground or in the air, how many contacts slow it down, distance limits, and pauses after hooks, hammer hits or nearby players. The Lite mode keeps only short, simple trajectories. Boosts never take priority over manual input or other helpers, and the previous weapon is restored afterwards.
- Null shows the boost card as an expandable section under Survival. NRX shows it in the Other tab, next to the regular Rocket boost entry.
- Null: improved rescue angle checks use the actual shot and predicted flight; the stock Rocket Save and Avoid keep their own rules.

### Optimizations

- Optimized Null prediction and Avoid: forecasts are reused between ticks and rebuilt when a new projectile appears, path lines are cached and invalidated only when the map or tuning changes, simulations take cheap snapshots and checkpoints, and the planner skips unnecessary branches.
- Optimized parallel searches and input handling when several helpers run at the same time. Idle helpers and a disabled boost skip the heavy work.

### Fixes

- Null named profiles and Reset now keep all ten Grenade Boost settings, including Speed, Lite, Crowd, Radius, Crowd/Hammer/Hook pause, Contacts, Save and Auto.
- Keep shared dummy tuning edited in NRX after returning to Null, including sessions that started in NRX with a previously saved bank.
- Reset the physical Fire state after switching the dummy with Fire held, so boost continues to work after swapping back.
- Fix weapon scrolling binds and boost return when another helper holds the aim; the pending return still selects the weapon without changing hook or aim.
- Fix priority between helpers: regular boost yields to manual input and prioritized helpers; Null checks the original shot and does not re-aim a rocket save; NRX rechecks the rescue life time including a standing start.

### Interface

- Match KRX and NRX hotkey button height, spacing, contrast and key capture feedback in KRX and NRX. Empty bindings stay blank.
- Keep the modifier in a hotkey even when you release it before the letter.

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

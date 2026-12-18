# Passive buzzer sound effects implementation plan

> **For agentic workers:** Use subagent-driven-development for implementation and independent review. Preserve the existing uncommitted firmware work.

**Goal:** Play the approved nine short passive-buzzer effects for boot, physical keys, confirmed/failed operations and alarm transitions without delaying communication or UI work.

**Architecture:** Extend the existing `panel_buzzer.c` LEDC timer1/channel1 owner with static note tables and a bounded nonblocking timer sequencer. A small panel-only feedback policy observes fresh alarm words and UI terminal results; the shared keyboard dispatches panel effects only under `PANEL_FULL_DIRECT`. Keep the legacy direct firmware behavior intact.

**Tech stack:** ESP-IDF 5.5.4, C11, LEDC, esp_timer, deterministic GCC host harnesses.

## Chunk 1: Driver and sound API

- [ ] Add `esp32_modbus_panel/full/panel_sound.h`: `panel_sound_effect_t` with `PANEL_SOUND_BOOT`, `KEY`, `CONFIRM`, `BACK`, `SUCCESS`, `ERROR`, `WARNING`, `FAULT`, `RECOVERY`; expose `panel_sound_play(effect)` and `panel_sound_key(uint8_t)`.
- [ ] Extend `tests/buzzer_runtime_test.py` first; run it against the old driver and confirm missing sound API/behavior fails.
- [ ] Replace only the fixed-pulse implementation in `full/panel_buzzer.c`. Keep `direct_buzzer_*` compatibility, GPIO polarity, independent PWM timer, volume and fail-silent behavior. Start muted until the actual panel preferences are applied, so early keys cannot bypass saved mute. Tick advances one static pattern without blocking or allocating; fault > warning > result > boot > key. Equal-priority repeats do not restart an active effect. Muting clears pending state; restoring volume does not resurrect it. Preserve fixed 70ms compatibility pulse for factory requests, while `panel_sound_key` selects the approved key patterns.
- [ ] Verify all approved note durations/frequencies, late tick behavior, preemption, no replays, invalid IDs, disabled pin, init/PWM/timer failures and both polarities. Timer callback uses zero-wait lock and absolute deadlines to skip expired notes. Configuration mute/volume-zero target states must remain pending or atomic when lock acquisition fails, never silently lost.

## Chunk 2: Event policy and integration

- [ ] Add `full/panel_sound_feedback.h/.c` with a pure event policy if needed. Tests must exercise real policy code: new fault bits while already faulted, warning/fault priorities, no repeated steady alarm, stale/OTA snapshots do not falsely clear, genuine all-clear recovery, and UI result deduplication.
- [ ] Integrate the keyboard under `PANEL_FULL_DIRECT` in `esp32_direct/main/direct/direct_keys.c`, sound only on queued physical edges; long holds keep their existing repeat behavior without repeated sound.
- [ ] In `full/full_panel_runtime.inc`, play startup once after preferences have loaded and the initial display is ready. Distinguish actual local-save success/failure and Modbus `CONFIRMED` versus `PROTOCOL_ACCEPTED`, `PROCESSED`, `UNCERTAIN`, `REJECTED`. Do not create success sounds merely for ACK/submission. Keep old/pending commands from producing repeated tones after reentry.
- [ ] Observe fresh raw alarm words through the panel bus independently of the open page; preserve existing screen wake behavior. Include direct BMS warning/protection and retain each source's last valid state across stale/paused data. All-clear recovery requires fresh confirmation from every previously alarming source. Honor alarm enable/mute without replaying old alarms when reenabling. Apply the new policy from the single UI owner, preserving snapshot freshness.
- [ ] Register new production source in `full/component.cmake`; extend the host runner/native runtime harness as necessary to compile the real integration.
- [ ] Review requirement compliance before code quality; fix actionable issues and run targeted tests again.

## Chunk 3: Delivery

- [ ] Update `main/Kconfig.projbuild`, README, product UI notes and firmware packaging descriptions to describe the passive PWM sequencer and remove claims that every effect is fixed 70ms. Bump firmware version from 0.4.43 to 0.4.44.
- [ ] Run targeted sound/event tests, the complete `tests/run_host_tests.ps1`, and ESP-IDF full build. Normalize generated log encoding only after jobs finish.
- [ ] Run `tools/package_firmware.py --check`, verify binary embedded version and 0x20000 application offset, and report the resulting firmware file and physical validation limit.
- [ ] Do not flash hardware or deploy/push mixed pre-existing work. Mark checks and preserve a concise acceptance record.

**Host command:** `powershell.exe -NoProfile -File D:/CS_INV_WIFI/esp32_modbus_panel/tests/run_host_tests.ps1`.

**Build command:** export `D:/.espressif/v5.5.4/esp-idf/export.ps1`, then run `idf.py -B build_full -D SDKCONFIG=sdkconfig.full build` in `D:/CS_INV_WIFI/esp32_modbus_panel`.

# 面板组合键复位 Implementation Plan

> 本文记录初版方案。当前重启操作为 **↑ ↑ ↓ ↓ ← →**，最后按下「右」立即重启。详见[面板复位快捷操作设计](../specs/2026-12-04-panel-key-reset-shortcuts-design.md)。

> **For agentic workers:** REQUIRED: Use superpowers:subagent-driven-development (if subagents available) or superpowers:executing-plans to implement this plan. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 为面板增加 `KEY1+KEY5` 屏幕复位和 `KEY2+KEY6` 程序重启确认入口，且要求同时按住约 2 秒。

**Architecture:** 在共享 `direct_key_codec` 中识别并延迟上报组合键；在 `full_panel_runtime.inc` 的两个按键入口处拦截组合键，屏幕复位复用现有 LCD 恢复动作，程序重启复用现有确认页和 `esp_restart()`。现有 `KEY1+KEY6` 维护入口保持不变。

**Tech Stack:** C11、ESP-IDF 5.5.4、主机 GCC 回归、PowerShell 测试脚本。

---

## Chunk 1: 共享按键解码与保持门限

### Task 1: 先写失败的按键组合测试

**Files:**
- Modify: `esp32_modbus_panel/tests/key_layout_test.c`

- [ ] **Step 1: Write the failing test**

在现有 `KEY1+KEY6` 检查后增加：

```c
assert(direct_key_decode(0xa1ee) == DIRECT_KEY_LCD_RESET);
assert(direct_key_decode(0xa1dd) == DIRECT_KEY_RESTART);
assert(direct_key_decode(0xa1de) == DIRECT_KEY_ENTER_BACK);
direct_key_state_t combo = {0};
assert(direct_key_update(&combo, DIRECT_KEY_LCD_RESET, 0) == 0);
assert(!combo.press_edge);
assert(direct_key_update(&combo, DIRECT_KEY_LCD_RESET, 1999) == 0);
assert(direct_key_update(&combo, DIRECT_KEY_LCD_RESET, 2000) == DIRECT_KEY_LCD_RESET);
assert(combo.press_edge);
assert(direct_key_update(&combo, DIRECT_KEY_LCD_RESET, 2200) == 0);
assert(direct_key_update(&combo, DIRECT_KEY_NONE, 2220) == 0);
assert(direct_key_update(&combo, DIRECT_KEY_RESTART, 2240) == 0);
assert(direct_key_update(&combo, DIRECT_KEY_RESTART, 4240) == DIRECT_KEY_RESTART);
```

- [ ] **Step 2: Run test to verify it fails**

Run:

```powershell
Set-Location 'D:\CS_INV_WIFI\esp32_modbus_panel'
.\tests\run_host_tests.ps1
```

Expected: `key_layout` 编译失败，提示 `DIRECT_KEY_LCD_RESET` 或 `DIRECT_KEY_RESTART` 未定义。

### Task 2: 实现解码与门限

**Files:**
- Modify: `esp32_direct/main/direct/direct_key_codec.h`
- Modify: `esp32_direct/main/direct/direct_key_codec.c`

- [ ] **Step 3: Add key codes and hold state**

在 `direct_key_codec.h` 的新布局枚举中增加 `DIRECT_KEY_LCD_RESET = 8` 和 `DIRECT_KEY_RESTART = 9`，并在状态结构中加入组合键起始时间和已上报标记。

- [ ] **Step 4: Decode physical chords**

在新布局下增加：

```c
case 0xee: return DIRECT_KEY_LCD_RESET; /* KEY1+KEY5 */
case 0xdd: return DIRECT_KEY_RESTART;   /* KEY2+KEY6 */
```

组合键的按键掩码必须对应实际组成键，避免松开一侧被误判为新按键。

- [ ] **Step 5: Delay combo events by 2000 ms**

组合键首次出现时清零上报标记并返回 `0`；同一组合键保持达到 2000 ms 时返回一次并设置 `press_edge`；松开或变成单键时清除保持状态。使用无符号时间差处理计时器回绕。

- [ ] **Step 6: Run focused test**

Run: 运行 `tests/run_host_tests.ps1`。
Expected: `key_layout` 通过，现有 legacy key codec 测试仍通过。

## Chunk 2: 运行时动作映射

### Task 3: 添加运行时拦截

**Files:**
- Modify: `esp32_modbus_panel/full/full_panel_runtime.inc`

- [ ] **Step 7: Write the failing runtime assertion**

在 `esp32_modbus_panel/tests/native_runtime_test.py` 中增加一个独立按键入口断言：

```c
user_key(DIRECT_KEY_LCD_RESET);
assert(s_manual_recovery_pending);
user_key(DIRECT_KEY_RESTART);
assert(!s_modbus_active);
assert(s_ui.page == UI_FACTORY && s_ui.group == 1 && !s_ui.confirm);
```

运行 `native_runtime_test.py`，确认当前状态因新增按键未被运行时处理而失败。

- [ ] **Step 8: Intercept in local and Modbus key loops**

在两个按键循环中，完成唤醒检查后优先识别新增组合键：

- `DIRECT_KEY_LCD_RESET`：投递 `UI_ACT_LCD_RESET`；OTA 互斥仍由 `panel_action()` 处理。
- `DIRECT_KEY_RESTART`：OTA 忙时提示并忽略；否则退出 Modbus 页面并打开 `UI_FACTORY` 的“重启控制器”确认页。

不得把新增组合键继续传给普通 `direct_ui_key()`。

- [ ] **Step 9: Run runtime test**

Run: `tests/run_host_tests.ps1` 中的 `native_runtime` 用例。
Expected: 屏幕复位进入待恢复状态，程序重启进入确认页，OTA 路径不重启。

## Chunk 3: 文档和完整验证

### Task 4: 更新操作说明

**Files:**
- Modify: `esp32_modbus_panel/README.md`

- [ ] **Step 10: Document shortcuts**

在“面板按键与查看路径”补充两组组合键、2 秒保持、息屏唤醒和 OTA 互斥说明。

- [ ] **Step 11: Run full host regression**

Run:

```powershell
Set-Location 'D:\CS_INV_WIFI\esp32_modbus_panel'
.\tests\run_host_tests.ps1
```

Expected: 所有主机测试通过且无编译器警告。

- [ ] **Step 12: Build firmware**

Run the repository's existing full-panel build command, with a fresh output log.

Expected: ESP-IDF 构建成功，生成 `cs_inv_modbus_full.bin` 和对应 app 镜像。

## Verification Checklist

- [ ] `KEY1+KEY5` 解码为屏幕复位，`KEY2+KEY6` 解码为程序重启。
- [ ] 组合键保持 2 秒只上报一次，误触和松开不触发。
- [ ] `KEY1+KEY6` 维护入口不变。
- [ ] OTA 期间两类复位都不执行。
- [ ] 屏幕复位不修改设置，程序重启确认后才执行。
- [ ] 主机测试和固件构建通过；实板按键时序待验收。

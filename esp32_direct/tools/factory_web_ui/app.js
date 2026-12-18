"use strict";

const $ = (selector, root = document) => root.querySelector(selector);
const $$ = (selector, root = document) => [...root.querySelectorAll(selector)];
const field = (form, name) => form.elements.namedItem(name);
const token = $('meta[name="station-token"]')?.content;
const apiBase = $('meta[name="api-base"]')?.content || "";
const production = $("#production-form");
const metadata = $("#metadata-form");
const runtime = $("#runtime-form");
const snCorrection = $("#sn-correction-form");
const state = {
  bootstrap: null, job: null, seen: "", polling: false, page: "", device: null,
  preview: null, fault: null, archive: null, archiveLoaded: "", importFile: null
};
const browserSerial = navigator.serial && window.isSecureContext ? new WorkbenchSerial(navigator.serial) : null;
const browserMode = () => state.bootstrap?.runtime?.mode === "browser";
const stationLabel = () => `${browserMode() ? "在线工位" : "本机工位"} · v${state.bootstrap.version || "—"}`;
let relaySession;
let saveTimer;
let savingPreferences = Promise.resolve();
let switchingDirectory = false;
let metadataRequest = 0;
const names = {
  production: "生产", fault: "故障与返修",
  change: "设备变更", archive: "设备档案", catalog: "板卡与整机", data: "数据管理"
};
const productionFields = [
  "model", "device_model", "led_percent", "display_brightness", "display_timeout", "uart_wiring", "address", "baud", "parity",
  "hardware_code", "hw_controller", "hw_comm", "hw_system", "hw_dsp",
  "inverter_version", "expected_firmware", "batch", "work_order", "station_id", "operator", "remarks",
  "mqtt_host", "mqtt_port", "weather_forecast_url", "weather_city_url", "weather_location_url", "ota_origin"
];
const snFields = ["manufacturer_type", "site", "country", "grade", "year", "month", "customer_start", "sequence_start"];
const runtimeServerFields = ["mqtt_host", "mqtt_port", "weather_forecast_url", "weather_city_url", "weather_location_url", "ota_origin"];
const runtimeBusFields = ["address", "baud", "parity", "wiring"];
const runtimeDisplayFields = ["led_brightness", "display_brightness", "display_timeout"];
const runtimeFields = [...runtimeDisplayFields, ...runtimeBusFields, ...runtimeServerFields];
const metadataFields = {
  device_model: "设备型号",
  hw_controller: "面板硬件版本", hw_system: "整机硬件版本", hw_dsp: "逆变器板硬件版本",
  hw_comm: "通讯板硬件版本", inverter_version: "逆变器软件版本", batch: "生产批次",
  work_order: "工单号", station_id: "工位编号", inverter_model: "适用逆变器型号", remarks: "备注"
};
const faultLabels = {OPEN: "待处理", IN_REPAIR: "返修中", RETEST: "待复测", CLOSED: "已结案"};
const states = {PASS: "通过", FAIL: "失败", PENDING: "待验证", VERIFIED: "复核通过",
  IMPORTED: "已导入", FAILED: "失败", IN_PROGRESS: "生产中", RESERVED: "已分配"};

async function request(path, data, raw = false, extraHeaders = {}) {
  if (!token) throw new Error("工位会话初始化失败，请刷新工作台。");
  const headers = { "X-Station-Token": token, ...extraHeaders };
  const options = { headers, cache: "no-store" };
  if (data !== undefined) {
    options.method = "POST";
    headers["Content-Type"] = data instanceof Blob ? "application/octet-stream" : "application/json";
    options.body = data instanceof Blob ? data : JSON.stringify(data);
  }
  const response = await fetch(apiBase + path, options);
  if (raw && response.ok) return response.blob();
  const result = await response.json().catch(() => null);
  if (!response.ok || !result) {
    const error = new Error(result?.error || `工位请求失败（${response.status}）`);
    error.status = response.status;
    throw error;
  }
  return result;
}

function announce(text, error = false) {
  const notice = $("#feedback");
  notice.textContent = text || "";
  notice.classList.toggle("error", error);
  notice.hidden = !text;
}

function handle(id, action, event = "click") {
  $(id).addEventListener(event, async (event) => {
    event.preventDefault();
    try { await action(event); }
    catch (error) { announce(error.message || String(error), true); }
  });
}

function element(tag, text, className) {
  const node = document.createElement(tag);
  if (text !== undefined) node.textContent = text;
  if (className) node.className = className;
  return node;
}

function pairs(target, values) {
  target.replaceChildren();
  for (const [label, value, className] of values) {
    if (value !== "" && value !== null && value !== undefined) {
      target.append(element("dt", label, className), element("dd", String(value), className));
    }
  }
}

function options(select, values, current = select.value) {
  select.replaceChildren(...values.map((item) => {
    const pair = Array.isArray(item) ? item : [item, item];
    return new Option(pair[1], pair[0]);
  }));
  if ([...select.options].some((option) => option.value === String(current))) select.value = current;
}

function replaceFields(form, allowed, values) {
  for (const name of allowed) {
    const control = field(form, name);
    if (control && Object.hasOwn(values || {}, name)) control.value = values[name] ?? "";
  }
}

function formValues(form, names, keepEmpty = true) {
  return Object.fromEntries(names.flatMap((name) => {
    const control = field(form, name);
    const value = control?.value.trim() ?? "";
    return value || keepEmpty ? [[name, value]] : [];
  }));
}

function textToFile(blob, filename) {
  const url = URL.createObjectURL(blob);
  const link = element("a");
  link.href = url;
  link.download = filename;
  document.body.append(link);
  link.click();
  link.remove();
  setTimeout(() => URL.revokeObjectURL(url), 1500);
}

function useChoices() {
  const baud = [1200,2400,4800,9600,19200,38400,57600,115200];
  const flashBaud = [2000000,1000000,921600,460800,115200];
  const data = {
    wiring: [["1","直连 · 软件反相"],["2","硬件反相"]],
    parity: [["0","无校验"],["1","偶校验"],["2","奇校验"]],
    bauds: baud,
    "flash-bauds": flashBaud
  };
  for (const [key, values] of Object.entries(data)) {
    for (const select of $$(`[data-${key}]`)) {
      options(select, select.hasAttribute("data-optional") ? [["", "保留原设置"], ...values] : values);
    }
  }
}

function applyBootstrap(data, restore = true) {
  state.bootstrap = data;
  $("#station-connection").textContent = stationLabel();
  $("#connection-dot").className = "connection-dot online";
  $("#database-path").textContent = browserMode() ? "服务器共享档案、工单和返修记录" : data.data_dir || "";
  $("#station-directory-form").hidden = browserMode();
  field($("#station-directory-form"), "path").value = data.data_dir || "";
  $("#refresh-ports").textContent = browserMode() ? "选择 USB 串口" : "刷新串口";
  $("#browser-flash-note").hidden = !browserMode();
  for (const select of $$("[data-models]")) {
    options(select, select.hasAttribute("data-optional") ? [["","保留原设置"], ...data.models] : data.models);
  }
  for (const select of $$("[data-device-models]")) {
    options(select, [["", "未确定"], ...Object.entries(data.device_models || {})]);
  }
  const timeouts = (data.display_timeouts || []).map((label, index) => [index,label]);
  for (const select of $$("[data-timeouts]")) options(select, [["","保留原设置"], ...timeouts]);
  for (const [key, values] of Object.entries(data.sn_options || {})) options(field(production, key), values);
  refreshTemplateNames();
  refreshFirmwares();
  if (restore) {
    $("#sn-text").value = "";
    replaceFields(production, productionFields, data.defaults || {});
    replaceFields(production, snFields, data.sn_defaults || {});
    field(production, "source").value = "structured";
    field(production, "first_sn").value = "";
    field(production, "count").value = "1";
    field(production, "first_install").checked = false;
    field(production, "flash_baud").value = "2000000";
    applyPreferences(data.preferences || {});
  }
}

function refreshTemplateNames() {
  $("#production-templates").replaceChildren(...Object.keys(state.bootstrap.templates || {}).sort()
    .map((name) => new Option(name, name)));
}

function refreshFirmwares() {
  const library = state.bootstrap?.firmwares || [];
  const choices = library.map((item) => [item.id, [item.name, item.version].filter(Boolean).join(" · ")]);
  options($("#firmware-choice"), choices.length ? choices : [["","请先上传固件"]]);
  const maintenance = library.filter((item) => browserMode() || item.kind !== "merged")
    .map((item) => [item.id, [item.name, item.version].filter(Boolean).join(" · ")]);
  options($("#maintenance-firmware"), maintenance.length ? maintenance : [["","请先上传可维护固件"]]);
  updateFirmwareVersion();
}

function applyProductionSettings(settings) {
  const values = {...settings};
  if ([0,"0","固件默认"].includes(values.uart_wiring)) values.uart_wiring = 1;
  replaceFields(production, productionFields, values);
  factoryCatalog.productionVersions();
}

function timeoutFirmware() {
  return state.bootstrap?.firmwares?.find((image) => image.display_timeout_supported === true &&
    (browserMode() || image.kind !== "merged"));
}

function updateFirmwareVersion() {
  const chosen = $("#firmware-choice").value;
  const image = state.bootstrap?.firmwares?.find(({id}) => id === chosen);
  field(production, "expected_firmware").placeholder = image?.version || "选择固件后显示版本";
  const unsupported = image?.display_timeout_supported === false;
  const note = $("#production-timeout-note");
  const target = timeoutFirmware();
  note.hidden = !unsupported;
  note.textContent = unsupported ? `所选固件 ${image.version} 无法在烧录后写入息屏时间。` : "";
  $("#select-timeout-firmware").hidden = !unsupported || !target;
  if (target) $("#select-timeout-firmware").textContent = `改用 ${target.version}`;
}

function snPayload() {
  const modes = {structured: "fields", import: "text", range: "existing"};
  const source = modes[field(production, "source").value];
  return {
    source, fields: formValues(production, snFields),
    first_sn: field(production, "first_sn").value.trim(),
    count: Number(field(production, "count").value),
    text: source === "text" ? $("#sn-text").value : "",
    model: field(production, "model").value
  };
}

function formConfig() {
  const settings = formValues(production, productionFields, false);
  settings.device_model = field(production, "device_model").value;
  settings.display_timeout = field(production, "display_timeout").value;
  for (const key of ["led_percent", "display_brightness", "display_timeout", "uart_wiring", "address", "baud", "parity", "mqtt_port"]) {
    if (Object.hasOwn(settings, key) && settings[key] !== "") settings[key] = Number(settings[key]);
  }
  return {
    sn: snPayload(), settings, firmware: field(production, "firmware").value,
    board_version_id: Number($("#production-board-version").value) || null,
    first_install: field(production, "first_install").checked,
    flash_baud: Number(field(production, "flash_baud").value)
  };
}

function saveProductionPreferences() {
  clearTimeout(saveTimer);
  saveTimer = undefined;
  const config = formConfig();
  delete config.sn.text;
  delete config.board_version_id;
  savingPreferences = savingPreferences.catch(() => {}).then(() => request("/api/preferences", config));
  return savingPreferences;
}

function schedulePreferencesSave() {
  if (!state.bootstrap || switchingDirectory) return;
  clearTimeout(saveTimer);
  saveTimer = setTimeout(() => {
    saveProductionPreferences().catch((error) => announce(`自动保存工单失败：${error.message}`, true));
  }, 450);
}

function applyPreferences(data) {
  const source = {fields: "structured", text: "import", existing: "range"}[data.sn?.source];
  if (source) field(production, "source").value = source;
  applyProductionSettings(data.settings);
  replaceFields(production, snFields, data.sn?.fields || {});
  replaceFields(production, ["first_sn","count"], data.sn || {});
  if (typeof data.sn?.text === "string") $("#sn-text").value = data.sn.text;
  if ([...$("#firmware-choice").options].some(({value}) => value === data.firmware)) {
    $("#firmware-choice").value = data.firmware;
  }
  if (typeof data.first_install === "boolean") field(production, "first_install").checked = data.first_install;
  if (data.flash_baud !== undefined) replaceFields(production, ["flash_baud"], data);
  updateFirmwareVersion();
  switchSnMode();
}

function switchSnMode() {
  const source = field(production, "source").value;
  for (const group of $$("[data-sn-group]")) group.hidden = group.dataset.snGroup !== source;
  $("#sn-quantity").hidden = source === "import";
  field(production, "count").disabled = source === "import";
  clearPreview();
}

function clearPreview() {
  state.preview = null;
  pairs($("#production-preview"), [["当前工单", "填写参数后预览"]]);
  $("#preview-list").hidden = true;
  $("#preview-list").open = false;
  updateControls();
}

function updateControls() {
  const running = Boolean(state.job?.running);
  const producing = running && state.job.operation === "panel-production";
  const canResume = Boolean(state.job?.can_resume);
  const noUsb = state.bootstrap?.runtime?.usb_supported === false || (browserMode() && !browserSerial);
  const needsPort = browserMode() && !$("#station-port").value;
  $("#stop-production").hidden = !producing;
  $("#stop-production").disabled = Boolean(state.job?.stopping);
  $("#start-production").disabled = noUsb || needsPort || !state.preview || running || canResume;
  $("#single-production").disabled = noUsb || state.preview?.report.count !== 1 || running || canResume || !$("#station-port").value;
  $("#resume-production").hidden = !canResume || running;
  $("#resume-production").disabled = noUsb || needsPort;
  $("#abandon-production").hidden = $("#resume-production").hidden;
  $("#preview-production").disabled = producing || !state.bootstrap;
  $("#station-port").disabled = noUsb || running;
  const canSelectReplacement = browserMode() && producing && relaySession &&
    ["waiting","inspecting","verifying"].includes(state.job?.progress?.state);
  $("#refresh-ports").disabled = noUsb || (running && !canSelectReplacement);
  $("#read-device").disabled = noUsb || running || !$("#station-port").value;
  $("#read-rom").disabled = noUsb || running || !$("#station-port").value;
  const writingSettings = running && state.job.operation === "panel-settings";
  const deviceSupportsSettings = !noUsb && Boolean(state.device?.panel_usb_config_v1);
  for (const control of runtime.elements) {
    if (control.type !== "submit") control.disabled = writingSettings || !deviceSupportsSettings;
  }
  const timeout = field(runtime,"display_timeout");
  const timeoutSupported = Number.isInteger(state.device?.display_timeout);
  const timeoutUnavailable = deviceSupportsSettings && !timeoutSupported;
  if (!timeoutSupported) timeout.disabled = true;
  const placeholder = timeout.options[0];
  const placeholderLabel = timeoutUnavailable ? "需升级面板固件" : "保留原设置";
  if (placeholder && placeholder.textContent !== placeholderLabel) placeholder.textContent = placeholderLabel;
  const upgrade = timeoutFirmware();
  const timeoutNote = $("#runtime-timeout-note");
  timeoutNote.hidden = !timeoutUnavailable;
  timeoutNote.textContent = timeoutUnavailable
    ? `当前面板固件 ${state.device.firmware || "版本未知"} 不支持 USB 设置息屏时间。`
    : "";
  const upgradeButton = $("#open-timeout-upgrade");
  upgradeButton.hidden = !timeoutUnavailable || !upgrade;
  upgradeButton.disabled = running;
  if (upgrade) upgradeButton.textContent = `选择 ${upgrade.version} 更新`;
  $("button[type=submit]", runtime).disabled = running || !deviceSupportsSettings;
  $("#runtime-guidance").textContent = state.device?.identification_mode === "rom"
    ? "当前只读到芯片 MAC，尚未读取固件能力。请退出下载模式，正常启动后点击「识别设备」。"
    : state.device?.firmware && !state.device.panel_usb_config_v1
    ? "当前固件未报告 USB 直接写入能力，请核对固件版本。"
    : !state.device?.mac
    ? "统一版面板请先在「辅助设置 → USB 接口模式」选择「USB 调试模式」，重启后点击「识别设备」。"
    : "仅写入发生变化的参数，留空保留原设置。写入后请等待面板重启并读回复核。";
  $("button[type=submit]", $("#maintenance-form")).disabled = noUsb || needsPort || running || !state.device?.mac;
  field(snCorrection, "current_sn").value = state.device?.runtime_sn || "";
  $("button[type=submit]", snCorrection).disabled = noUsb || running || !state.device?.runtime_sn ||
    state.device?.panel_usb_sn_correction_v1 !== true;
  $("#step-edit").className = state.preview || producing ? "done" : "current";
  $("#step-preview").className = producing ? "done" : state.preview ? "current" : "";
  $("#step-run").className = producing ? "current" : "";
}

function currentPreview() {
  return state.preview?.config === JSON.stringify(formConfig());
}

async function previewProduction() {
  if (!production.reportValidity()) return;
  if ($("#production-board").value && !$("#production-board-version").value) throw new Error("请选择烧录板卡的版本。");
  const config = formConfig();
  const report = await request("/api/sn", config.sn);
  if (JSON.stringify(config) !== JSON.stringify(formConfig())) return;
  state.preview = {config: JSON.stringify(config), report};
  const image = state.bootstrap.firmwares?.find(({id}) => id === config.firmware);
  const summary = [["面板数量", report.count], ["首个 SN", report.first, "identifier"],
    ["末个 SN", report.last, "identifier"]];
  if (config.sn.source !== "text") {
    summary.push(report.count === 1 ? ["校验位", report.first.at(-1), "identifier"]
      : ["首个 / 末个校验位", `${report.first.at(-1)} / ${report.last.at(-1)}`, "identifier"]);
  }
  summary.push(["设备型号", state.bootstrap.device_models?.[config.settings.device_model] || "未确定"],
    ["固件版本", image?.version || "未选固件"], ["通讯板硬件版本", config.settings.hw_comm]);
  if (config.board_version_id) {
    summary.push(["烧录板卡", $("#production-board").selectedOptions[0].textContent],
      ["板卡版本", $("#production-board-version").selectedOptions[0].textContent]);
  }
  pairs($("#production-preview"), summary);
  $("#preview-list-title").textContent = report.rows.length < report.count ? "SN 明细 · 前 100 条" : "SN 明细";
  $("#preview-list-text").textContent = report.rows.map((row) =>
    [row.sn, row.model, row.mac].filter(Boolean).join("  ")).join("\n");
  $("#preview-list").hidden = !report.rows.length;
  updateControls();
}

async function startProduction(mode = "batch") {
  if (!currentPreview()) throw new Error("工单发生变化，请先重新预览。");
  const config = formConfig();
  if (!config.firmware) throw new Error("请选择要烧录的面板固件。");
  const first = config.first_install ? "\n已选首次装机 / 分区迁移，请确认工单所用固件。" : "";
  if (mode === "single") {
    const port = $("#station-port").value;
    if (state.preview.report.count !== 1 || !port) throw new Error("请选择串口，并先预览仅含一条 SN 的工单。");
    if (!window.confirm(`在 ${port} 生产 SN ${state.preview.report.first}？${first}`)) return;
    Object.assign(config, {mode, port, expected_mac: state.device?.port === port ? state.device.mac : ""});
  } else if (!window.confirm(`开始烧录 ${state.preview.report.count} 台面板？请只连接当前待生产的面板。${first}`)) return;
  const access = await productionAccess();
  await startJob("/api/production/start", {...config, ...access});
}

function setJob(job) {
  state.job = job;
  updateControls();
  const status = $("#worker-state");
  const progress = job?.progress || {};
  const productionJob = job?.operation === "panel-production";
  const activeFlash = job?.running ? progress.flash : null;
  const error = job?.error;
  const badge = error ? "操作失败" : job?.stopping ? "正在停止" : job?.running ? "执行中" :
    progress.state === "stopped" ? "已暂停" : job?.result ? "已完成" : "就绪";
  status.textContent = badge;
  status.className = "chip" + (error ? " bad" : job?.running || job?.result ? " good" : "");
  $("#worker-message").textContent = error || progress.message || job?.result?.message || job?.result?.next_step ||
    (job?.running && job.operation === "panel-settings" ? "正在核对参数并等待设备响应。请保持连接，等待重启读回。"
    : job?.running ? "正在执行设备操作，请等待。" : "暂无运行中的工单。");
  const bar = $("#worker-progress");
  bar.hidden = !productionJob && !activeFlash;
  if (activeFlash?.bytes_total) {
    bar.max = activeFlash.bytes_total;
    bar.value = activeFlash.bytes_done;
  } else if (activeFlash || !progress.total) {
    bar.removeAttribute("value");
  } else {
    bar.max = progress.total;
    bar.value = progress.completed || 0;
  }
  const endedAt = job?.finished_at ? Date.parse(job.finished_at) : Date.now();
  const elapsed = Math.max(0, Math.floor((endedAt - Date.parse(job?.started_at)) / 1000));
  const bytes = activeFlash?.bytes_total
    ? `${(activeFlash.bytes_done / 1048576).toFixed(2)} / ${(activeFlash.bytes_total / 1048576).toFixed(2)} MB · ${Math.floor(activeFlash.bytes_done * 100 / activeFlash.bytes_total)}%`
    : "";
  pairs($("#worker-detail"), [
    ["已完成设备", progress.total ? `${progress.completed || 0} / ${progress.total} 台` : ""],
    [activeFlash?.stage === "backup" ? "备份进度" : "写入进度", bytes],
    ["已用时间", job && Number.isFinite(elapsed) ? `${Math.floor(elapsed / 60)} 分 ${elapsed % 60} 秒` : ""],
    ["当前 SN", progress.sn, "identifier"], ["MAC", progress.mac], ["串口", progress.port]
  ]);
  $("#worker-log").hidden = !productionJob || !job?.result?.rows?.length;
  if (!$("#worker-log").hidden) {
    $("#worker-log-text").textContent = job.result.rows.map((row) =>
      [row.sn, row.mac, states[row.status] || row.status].filter(Boolean).join("  ")).join("\n");
  }
  if (job?.running || !job) return;
  const finished = `${job.operation}:${job.finished_at || job.started_at || ""}`;
  if (state.seen === finished) return;
  state.seen = finished;
  if (error) {
    announce(error, true);
    return;
  }
  const report = job.result || {};
  if (["inspect", "identify-rom"].includes(job.operation)) {
    if (report.port === $("#station-port").value && report.mac) {
      setDevice(report);
    }
  }
  const device = state.device;
  if (job.operation === "panel-settings" && report.after && device?.port === report.port &&
      device.mac === report.mac && device.runtime_sn === report.runtime_sn) {
    const values = (fields) => Object.fromEntries(
      fields.filter((name) => Object.hasOwn(report.after, name)).map((name) => [name, report.after[name]])
    );
    setDevice({
      ...device,
      ...values(runtimeDisplayFields),
      inverter: {...device.inverter, ...values(runtimeBusFields)},
      server_settings: {...device.server_settings, ...values(runtimeServerFields)}
    });
  }
  if (["flash", "panel-sn-correction"].includes(job.operation)) {
    setDevice(job.operation === "flash" && browserMode() && report.port === $("#station-port").value ? report : null);
  }
  announce(report.message || ({
    inspect: "设备识别完成。", "identify-rom": "芯片 MAC 读取完成。",
    "panel-settings": report.changed === false ? "参数与面板存储值一致，未重新写入或重启。" : "面板参数已写入并复核。", flash: "固件校验完成，请重新识别设备。",
    "panel-sn-correction": "SN 已更正并通过重启读回，请重新识别设备。", "panel-production": "工单已结束。"
  })[job.operation] || "设备操作已完成。");
  if (job.operation === "inspect" && state.page === "change" && state.device === report) {
    loadConnectedMetadata(report);
  }
  if (state.page === "archive") refreshArchives().catch((error) => announce(error.message, true));
  if (state.page === "fault") refreshFaults().catch((error) => announce(error.message, true));
}

async function refreshStatus() {
  if (state.polling) return;
  state.polling = true;
  try {
    const port = browserMode() ? $("#station-port").value : "";
    const {job} = await request(port ? `/api/status?port=${encodeURIComponent(port)}` : "/api/status");
    setJob(job);
    if (state.bootstrap) {
      $("#connection-dot").className = "connection-dot online";
      $("#station-connection").textContent = stationLabel();
    }
  } catch (error) {
    $("#connection-dot").className = "connection-dot offline";
    $("#station-connection").textContent = "工位已断开";
  } finally {
    state.polling = false;
  }
}

function setDevice(device) {
  state.device = device;
  $("#connected-device").textContent = browserMode() && !browserSerial
    ? "请用桌面版 Chrome 或 Edge 打开工位以连接 USB。"
    : device
    ? [device.runtime_sn || device.identity?.sn, device.mac, device.firmware].filter(Boolean).join(" · ")
    : browserMode() ? "插入面板，点击「选择 USB 串口」后识别设备。" : "选择设备后读取身份或芯片 MAC。";
  const values = device?.panel_usb_config_v1 ? {
    ...device.inverter, ...device.server_settings,
    led_brightness:device.led_brightness, display_brightness:device.display_brightness,
    display_timeout:device.display_timeout
  } : {};
  for (const name of runtimeFields) {
    field(runtime, name).value = values[name] ?? "";
  }
  field(runtime, "profile").value = "";
  updateControls();
}

async function refreshPorts(preferred = "") {
  const selector = $("#station-port");
  let ports;
  if (browserMode()) {
    ports = browserSerial ? await browserSerial.list() : [];
  } else {
    const response = await request("/api/ports");
    ports = response.ports.map(({port,label}) => [port, label ? `${port} · ${label}` : port]);
  }
  if (state.job?.running && !preferred) return;
  const previous = preferred || selector.value;
  const selected = ports.some(([port]) => port === previous) ? previous :
    ports.length === 1 ? ports[0][0] : "";
  options(selector, [["", "请选择"], ...ports], selected);
  if (!state.device || selector.value !== state.device.port) setDevice(null);
  else updateControls();
}

async function relaySerial(session) {
  if (relaySession !== session) return;
  const {port, key} = session;
  let running = state.job?.running;
  try {
    const status = await request(`/api/browser-serial?port=${encodeURIComponent(port)}&key=${key}`);
    const {command} = status;
    running = status.running;
    if (command && relaySession === session) {
      const address = {port, key, id:command.id};
      if (session.reply?.id !== command.id) {
        let result;
        let queuedProgress = Promise.resolve();
        try {
          result = await browserSerial.execute(command, {
            download: (index) => request(`/api/browser-flash-image?port=${port}&key=${key}&id=${command.id}&index=${index}`, undefined, true),
            progress(stage, written = 0, total = 0) {
              queuedProgress = queuedProgress.catch(() => {}).then(async () => {
                const update = await request("/api/browser-serial", {...address, progress:{stage,written,total}});
                if (!update.accepted) throw new Error("烧录工单已断开，请按当前工单续跑。");
              });
              return queuedProgress;
            },
          });
        } catch (error) {
          result = {error:String(error.message || error).slice(0, 500)};
        }
        session.reply = {...address, ...result};
      }
      await request("/api/browser-serial", session.reply);
    }
  } finally {
    if (relaySession === session && running) setTimeout(
      () => relaySerial(session).catch((error) => announce(error.message, true)), 150
    );
    else if (relaySession === session) relaySession = null;
  }
}

async function productionAccess() {
  if (!browserMode()) return {};
  const port = $("#station-port").value;
  const devicePort = port && await browserSerial.currentPort(port);
  if (!devicePort || !browserSerial.isNative(devicePort)) {
    throw new Error("生产需选择面板的 ESP32 原生 USB 串口。");
  }
  return {port};
}

async function startJob(path, payload) {
  const browserKey = browserMode() ? crypto.randomUUID().replaceAll("-", "") : undefined;
  const result = await request(path, {...payload, browser_key:browserKey});
  setJob(result);
  if (browserMode()) {
    relaySession = {port:payload.port, key:browserKey};
    relaySerial(relaySession).catch((error) => announce(error.message, true));
  }
}

async function operate(operation, payload = {}) {
  const port = $("#station-port").value;
  if (!port) throw new Error("请选择设备 USB 串口。");
  if (state.job?.running) throw new Error("工位正在执行设备操作，请稍后再试。");
  const device = state.device;
  if (operation !== "inspect" && operation !== "identify-rom" && !device?.mac) {
    throw new Error("请先识别设备并核对 MAC。");
  }
  const sn = device?.runtime_sn || "";
  await startJob("/api/operation", {
    operation, port, expected_mac: device?.mac || "", expected_sn: sn, ...payload
  });
  announce("工位正在执行设备操作。");
}

function tableButton(label, action) {
  const button = element("button", label);
  button.type = "button";
  button.addEventListener("click", async () => {
    try { await action(); }
    catch (error) { announce(error.message, true); }
  });
  return button;
}

function fillTable(body, rows, columnCount, emptyMessage) {
  body.replaceChildren();
  if (!rows.length) {
    const cell = element("td", emptyMessage, "muted");
    cell.colSpan = columnCount;
    const row = element("tr");
    row.append(cell);
    body.append(row);
    return;
  }
  for (const values of rows) {
    const row = element("tr");
    for (const value of values) {
      const cell = element("td");
      if (value instanceof Node) cell.append(value);
      else cell.textContent = value === undefined || value === "" ? "—" : String(value);
      row.append(cell);
    }
    body.append(row);
  }
}

async function refreshArchives() {
  const query = field($("#archive-search"), "query").value.trim();
  const queryString = new URLSearchParams({q:query, trash:$("#archive-trash").checked ? "1" : "0"});
  const report = await request(`/api/archives?${queryString}`);
  fillTable($("#archive-table"), report.items.map((item) => [
    item.sn, item.mac, state.bootstrap?.device_models?.[item.device_model] || item.device_model || "未填写",
    item.model, item.inverter_model || "—", item.remarks || "—", states[item.status] || item.status,
    tableButton("查看", () => loadArchive(item.sn))
  ]), 8, "没有符合条件的设备。");
  $("#archive-count").textContent = report.total > report.items.length
    ? `显示前 ${report.items.length} 台，共 ${report.total} 台。请输入更具体的关键词。`
    : `共 ${report.items.length} 台设备`;
}

async function loadArchive(sn) {
  const device = await request(`/api/device?sn=${encodeURIComponent(sn)}`);
  state.archive = device;
  const labels = {...metadataFields, hardware_code: "面板硬件代号", expected_firmware: "工单固件版本",
    board_model: "烧录板卡", board_version: "板卡版本",
    image_firmware: "烧录固件版本", actual_firmware: "面板运行固件", production_time: "生产时间",
    verified_at: "复核时间", led_brightness: "LED 亮度", display_brightness: "屏幕亮度", display_timeout: "自动息屏",
    address: "Modbus 地址", baud: "波特率", parity: "校验方式", wiring: "接线方式",
    operator: "操作员", detected_model: "识别到的逆变器"};
  $("#archive-detail-title").textContent = `设备资料 · ${device.sn}`;
  $("#archive-fault").hidden = $("#archive-change").hidden = device.trashed;
  $("#archive-visibility").textContent = device.trashed ? "恢复档案" : "移到回收站";
  pairs($("#archive-details"), [
    ["MAC", device.mac], ["通讯配置", device.model],
    ["设备状态", states[device.status] || device.status],
    ...Object.entries(labels).map(([key,label]) => {
      const value = device.details?.[key];
      if (key === "device_model") return [label, state.bootstrap?.device_models?.[value] || value || "未填写"];
      if (key === "display_timeout") return [label, value === "" || value == null ? "" : state.bootstrap?.display_timeouts?.[value]];
      return [label, (value == null || value === "") && ["inverter_model", "remarks"].includes(key) ? "未填写" : value];
    })
  ]);
  const timeline = $("#archive-timeline");
  timeline.replaceChildren();
  for (const event of device.timeline || []) {
    const item = element("article");
    item.append(element("strong", event.title || event.kind), element("br"));
    let date = new Date(event.time);
    item.append(element("time", Number.isNaN(date.getTime()) ? event.time : date.toLocaleString("zh-CN")));
    const failed = event.kind === "test" && event.details?.report?.overall === "FAIL" && event.id;
    if (event.details) {
      const detail = element("details");
      detail.append(element("summary", "查看记录明细"),
        element("pre", JSON.stringify(event.details, null, 2)));
      item.append(detail);
    }
    if (failed && !device.trashed) item.append(tableButton("从报告登记故障", () => openFault(device.sn, event.id)));
    timeline.append(item);
  }
  if (!timeline.children.length) timeline.append(element("p", "暂无操作记录。", "muted"));
  $("#archive-detail").hidden = false;
}

function openFault(sn, testId = "") {
  const form = $("#fault-create");
  field(form, "sn").value = sn;
  field(form, "test_id").value = testId;
  $("#fault-link").textContent = testId ? `本次故障将关联测试报告 ${testId}` : "";
  field($("#fault-search"), "sn").value = sn;
  navigate("fault");
}

async function refreshFaults() {
  const filter = field($("#fault-search"), "sn").value.trim();
  const {items} = await request(`/api/faults?sn=${encodeURIComponent(filter)}`);
  fillTable($("#fault-table"), items.map((item) => [
    item.sn, faultLabels[item.status] || item.status, item.symptom,
    item.status === "CLOSED" ? "" : tableButton("处理", () => selectFault(item))
  ]), 4, "暂无故障单。");
  if (state.fault) {
    const selected = items.find(({id}) => id === state.fault.id);
    if (selected && selected.status !== "CLOSED") selectFault(selected);
    else {
      state.fault = null;
      $("#fault-update").hidden = true;
    }
  }
}

function selectFault(item) {
  state.fault = item;
  const form = $("#fault-update");
  field(form, "fault_id").value = item.id;
  const status = field(form, "status");
  status.querySelector('option[value="OPEN"]').disabled = item.status !== "OPEN";
  status.value = item.status === "RETEST" ? "IN_REPAIR" : item.status;
  $("#fault-selected").textContent = `${item.sn} · ${faultLabels[item.status]} · ${item.symptom}`;
  form.hidden = false;
}

function invalidateMetadata() {
  metadataRequest += 1;
  state.archiveLoaded = "";
  $("#metadata-fields").disabled = true;
}

async function loadMetadata(device = null) {
  const snInput = field(metadata, "sn");
  const sn = snInput.value.trim();
  if (!sn) throw new Error("请输入设备 SN。");
  invalidateMetadata();
  const revision = metadataRequest;
  const stillSelected = () => revision === metadataRequest && snInput.value.trim() === sn &&
    (!device || state.device === device);
  let item;
  try {
    item = await request(`/api/device?sn=${encodeURIComponent(sn)}`);
  } catch (error) {
    if (stillSelected()) throw error;
    return;
  }
  if (!stillSelected()) return;
  if (device && (item.sn !== sn || item.mac !== device.mac)) {
    throw new Error("设备与档案的 SN 或 MAC 不一致，请重新识别。");
  }
  state.archiveLoaded = item.sn;
  snInput.value = item.sn;
  for (const name of Object.keys(metadataFields)) field(metadata, name).value = item.details?.[name] ?? "";
  $("#metadata-fields").disabled = false;
  announce(`已读取设备 ${item.sn} 的档案。`);
}

function loadConnectedMetadata(device) {
  const snInput = field(metadata, "sn");
  const sn = device.archive_sn || "";
  if (sn && snInput.value === sn && state.archiveLoaded === sn) return;
  snInput.value = sn;
  if (sn) loadMetadata(device).catch((error) => announce(error.message, true));
  else {
    invalidateMetadata();
    announce("设备已识别，尚未读到已生效的 SN。");
  }
}

async function readJson(file) {
  if (!file) return {};
  const content = await file.text();
  const values = JSON.parse(content.replace(/^\uFEFF/, ""));
  if (!values || typeof values !== "object" || Array.isArray(values)) throw new Error("请选择包含 JSON 对象的文件。");
  return values;
}

function route() {
  const hash = location.hash.slice(1);
  const page = Object.hasOwn(names, hash) ? hash : "production";
  state.page = page;
  const workerHome = page === "change" ? $("#maintenance-worker") : $("#production-worker");
  const worker = $("#worker-card");
  if (worker.parentElement !== workerHome) workerHome.append(worker);
  $("#page-title").textContent = names[page];
  for (const view of $$("[data-view]")) view.hidden = view.dataset.view !== page;
  for (const nav of $$("[data-page]")) {
    if (nav.dataset.page === page) nav.setAttribute("aria-current", "page");
    else nav.removeAttribute("aria-current");
  }
  if (state.bootstrap && page === "archive") refreshArchives().catch((error) => announce(error.message, true));
  if (state.bootstrap && page === "fault") refreshFaults().catch((error) => announce(error.message, true));
  if (state.bootstrap && page === "catalog") factoryCatalog.open().catch((error) => announce(error.message, true));
  if (state.bootstrap && page === "production") factoryCatalog.refreshChoices().catch((error) => announce(error.message, true));
  if (page === "change" && state.device?.archive_sn && !field(metadata, "sn").value.trim()) {
    loadConnectedMetadata(state.device);
  }
}

function navigate(page) {
  if (location.hash !== `#${page}`) {
    location.hash = page;
    window.scrollTo(0, 0);
  } else {
    route();
  }
}

function bindProduction() {
  $("#sn-source").addEventListener("change", () => { switchSnMode(); schedulePreferencesSave(); });
  $("#firmware-choice").addEventListener("change", () => { updateFirmwareVersion(); schedulePreferencesSave(); });
  handle("#select-timeout-firmware", () => {
    const image = timeoutFirmware();
    if (!image) return;
    $("#firmware-choice").value = image.id;
    updateFirmwareVersion();
    clearPreview();
    schedulePreferencesSave();
    field(production,"display_timeout").focus();
  });
  production.addEventListener("input", ({target}) => {
    if (target.id !== "template-name") {
      clearPreview();
      if (target.name || target.id === "sn-source") schedulePreferencesSave();
    }
  });
  handle("#sn-file", async ({target}) => {
    if (!target.files.length) return;
    $("#sn-text").value = await target.files[0].text();
    clearPreview();
  }, "change");
  handle("#preview-production", previewProduction);
  handle("#production-form", () => startProduction(), "submit");
  handle("#single-production", () => startProduction("single"));
  handle("#resume-production", async () => startJob("/api/production/resume", await productionAccess()));
  handle("#abandon-production", async () => {
    if (!window.confirm("结束这份工单的续跑？已完成的档案和已分配的 SN / MAC 会保留。")) return;
    setJob(await request("/api/production/abandon", {}));
  });
  handle("#stop-production", async () => {
    setJob(await request("/api/production/stop", {}));
  });
  handle("#save-preferences", async () => {
    if (switchingDirectory) throw new Error("请等待工位目录切换完成。");
    await saveProductionPreferences();
    announce("常用工单已保存。");
  });
  handle("#save-template", async () => {
    const name = $("#template-name").value.trim();
    if (!name) throw new Error("请输入模板名称。");
    if (Object.hasOwn(state.bootstrap.templates, name) && !window.confirm(`覆盖生产模板「${name}」？`)) return;
    const settings = formConfig().settings;
    for (const key of ["batch","work_order","station_id","operator","remarks"]) delete settings[key];
    await request("/api/templates", {name,settings});
    state.bootstrap.templates[name] = settings;
    refreshTemplateNames();
    announce(`生产模板「${name}」已保存。`);
  });
  handle("#apply-template", () => {
    const name = $("#template-name").value.trim();
    const saved = state.bootstrap.templates?.[name];
    if (!saved) throw new Error("请选择已保存的生产模板。");
    applyProductionSettings({device_model:"", display_timeout:"", ...saved});
    schedulePreferencesSave();
    clearPreview();
    announce(`已应用生产模板「${name}」。`);
  });
  handle("#upload-firmware", async () => {
    const file = $("#firmware-file").files[0];
    if (!file) throw new Error("请先选取固件文件。");
    const kind = $("#firmware-kind").value;
    const firmware = await request(`/api/firmware?name=${encodeURIComponent(file.name)}&kind=${kind}`, file);
    state.bootstrap.firmwares = [...state.bootstrap.firmwares.filter(({id}) => id !== firmware.id), firmware];
    refreshFirmwares();
    $("#firmware-choice").value = firmware.id;
    updateFirmwareVersion();
    $("#firmware-file").value = "";
    clearPreview();
    schedulePreferencesSave();
    announce(`固件已上传 · ${firmware.name} ${firmware.version}`);
  });
}

function bindArchives() {
  handle("#archive-search", refreshArchives, "submit");
  handle("#archive-trash", async () => {
    state.archive = null;
    $("#archive-detail").hidden = true;
    await refreshArchives();
  }, "change");
  handle("#archive-visibility", async () => {
    const device = state.archive;
    if (!device) return;
    const action = device.trashed ? "恢复档案" : "移到回收站";
    if (!window.confirm(`${action} ${device.sn}？板上 SN、MAC 和生产历史都会保留。`)) return;
    await request("/api/device/archive/visibility", {sn:device.sn, mac:device.mac, trashed:!device.trashed});
    state.archive = null;
    $("#archive-detail").hidden = true;
    await refreshArchives();
    announce(device.trashed ? "档案已恢复。" : "档案已移到回收站。");
  });
  handle("#search-current", async () => {
    const sn = state.device?.runtime_sn || state.device?.identity?.sn;
    if (!sn) throw new Error("请先读取设备 SN。");
    field($("#archive-search"), "query").value = sn;
    await refreshArchives();
  });
  handle("#archive-fault", () => openFault(state.archive.sn));
  handle("#archive-change", async () => {
    field(metadata, "sn").value = state.archive.sn;
    navigate("change");
    await loadMetadata();
  });
  handle("#fault-search", refreshFaults, "submit");
  handle("#fault-create", async () => {
    const form = $("#fault-create");
    const payload = formValues(form, ["sn","operator","symptom","test_id"], false);
    await request("/api/faults/create", payload);
    field(form, "symptom").value = "";
    field(form, "test_id").value = "";
    $("#fault-link").textContent = "";
    field($("#fault-search"), "sn").value = payload.sn;
    await refreshFaults();
    announce("故障单已创建。");
  }, "submit");
  handle("#fault-update", async () => {
    const form = $("#fault-update");
    const changes = formValues(form, ["note","status","operator"]);
    if (changes.status === "CLOSED" && !window.confirm("确认结案并保存本次处理说明？")) return;
    await request("/api/faults/update", {
      id: field(form, "fault_id").value, ...changes
    });
    field(form, "note").value = "";
    await refreshFaults();
    announce("处理记录已保存。");
  }, "submit");
}

function bindChanges() {
  handle("#open-timeout-upgrade", () => {
    const image = timeoutFirmware();
    if (!image || state.job?.running) return;
    const form = $("#maintenance-form");
    $("details",form).open = true;
    field(form,"firmware").value = image.id;
    field(form,"first_install").checked = false;
    field(form,"firmware").focus();
  });
  handle("#load-metadata", () => loadMetadata());
  field(metadata, "sn").addEventListener("input", invalidateMetadata);
  handle("#metadata-form", async () => {
    if (!state.archiveLoaded) throw new Error("请先读取要修改的设备档案。");
    await request("/api/device/archive", {sn: state.archiveLoaded,
      changes: formValues(metadata, Object.keys(metadataFields)), operator: field(metadata, "operator").value.trim()});
    announce("档案资料已保存。");
  }, "submit");
  handle("#runtime-form", async ({currentTarget: form}) => {
    const settings = formValues(form, runtimeFields, false);
    for (const key of [...runtimeDisplayFields,...runtimeBusFields,"mqtt_port"]) {
      if (Object.hasOwn(settings, key)) settings[key] = Number(settings[key]);
    }
    const model = field(form, "profile").value;
    const sn = state.device?.runtime_sn;
    if (!sn) throw new Error("请先识别当前面板并读取 SN。");
    if (!Object.keys(settings).length && !model) throw new Error("请至少填写一项需要修改的参数。");
    if (!window.confirm(`写入并复核设备 ${sn} 的面板参数？`)) return;
    await operate("panel-settings", {settings,model,operator:field(form,"operator").value.trim()});
  }, "submit");
  handle("#sn-correction-form", async ({currentTarget: form}) => {
    const current = state.device?.runtime_sn;
    const target = field(form, "target_sn").value.trim().toUpperCase();
    if (!current) throw new Error("请先识别当前设备。");
    if (!target) throw new Error("请输入新 SN。");
    if (!window.confirm(`将 ${current} 更正为 ${target}？面板会重启，旧 SN 将被停用并保留更正记录。`)) return;
    await operate("panel-sn-correction", {target_sn:target});
  }, "submit");
  handle("#maintenance-form", async ({currentTarget: form}) => {
    const firmware = field(form, "firmware").value;
    const first_install = field(form, "first_install").checked;
    if (!firmware) throw new Error("请选择可用于维护的面板固件。");
    const detail = first_install ? "\n已选首次装机 / 分区迁移，设备分区可能更新。" : "";
    if (!window.confirm(`为当前设备 ${state.device?.mac || ""} 更新固件并校验？${detail}`)) return;
    await operate("flash", {firmware,first_install,flash_baud: Number(field(form,"flash_baud").value)});
  }, "submit");
}

function clearImport() {
  state.importFile = null;
  $("#commit-import").disabled = true;
  $("#import-result").hidden = true;
}

async function importArchives(file, preview) {
  const report = await request(`/api/import?name=${encodeURIComponent(file.name)}&preview=${preview ? 1 : 0}`, file);
  const conflicts = report.conflicts || [];
  $("#import-result").hidden = false;
  $("#import-result").textContent = [
    `${preview ? "可新增" : "已新增"} ${report.added} 条 · 已有 ${report.existing} 条 · 冲突 ${conflicts.length} 条`,
    ...conflicts.map((conflict) => typeof conflict === "string" ? conflict : JSON.stringify(conflict))
  ].join("\n");
  state.importFile = preview && !conflicts.length ? file : null;
  $("#commit-import").disabled = !state.importFile;
}

function bindDataManagement() {
  handle("#backup-database", async () => textToFile(await request("/api/download?kind=db",undefined,true), "工位数据库.sqlite3"));
  handle("#export-csv", async () => textToFile(await request("/api/download?kind=csv",undefined,true), "硬件档案.csv"));
  $("#import-file").addEventListener("change", clearImport);
  handle("#preview-import", async () => {
    const file = $("#import-file").files[0];
    if (!file) throw new Error("请先选择档案文件。");
    await importArchives(file, true);
  });
  handle("#import-data", async () => {
    if (!state.importFile || state.importFile !== $("#import-file").files[0]) throw new Error("请先预览当前档案文件。");
    if (!window.confirm("确认将预览通过的档案合并到当前工位？")) return;
    await importArchives(state.importFile, false);
  }, "submit");
  handle("#station-directory-form", async ({currentTarget: form}) => {
    const path = field(form, "path").value.trim();
    if (!path || switchingDirectory || !window.confirm(`切换到工位目录 ${path}？`)) return;
    switchingDirectory = true;
    try {
      await (saveTimer === undefined ? savingPreferences.catch(() => {}) : saveProductionPreferences());
      applyBootstrap(await request("/api/directory", {path}));
    } finally {
      switchingDirectory = false;
    }
    setDevice(null);
    state.fault = null;
    state.archive = null;
    invalidateMetadata();
    $("#archive-detail").hidden = true;
    $("#fault-update").hidden = true;
    clearImport();
    setJob(null);
    await refreshPorts();
    announce("工位目录已切换。");
  }, "submit");
  handle("#export-config", () => {
    const config = formConfig();
    delete config.sn.text;
    delete config.board_version_id;
    textToFile(new Blob([JSON.stringify(config,null,2)], {type:"application/json"}), "生产表单配置.json");
  });
  handle("#import-config", async ({target}) => {
    if (!target.files.length) return;
    try {
      const config = await readJson(target.files[0]);
      if (!config.settings && !config.sn) throw new Error("请选择工作台导出的生产表单配置。");
      applyPreferences(config);
      schedulePreferencesSave();
      navigate("production");
      announce("已载入生产表单配置。请检查固件和 SN 后预览工单。");
    } finally {
      target.value = "";
    }
  }, "change");
}

async function initialize() {
  useChoices();
  if (window.matchMedia("(max-width: 760px)").matches) $("#runtime-disclosure").open = false;
  bindProduction();
  bindArchives();
  bindChanges();
  bindDataManagement();
  const updateModels = (products) => {
    for (const {code, name} of products) state.bootstrap.device_models[code] = `${code} · ${name}`;
    for (const select of $$('[data-device-models]')) {
      options(select, [["", "未确定"], ...Object.entries(state.bootstrap.device_models)]);
    }
  };
  const factoryCatalogOptions = { request, announce, options, element, textToFile, clearPreview, updateModels };
  factoryCatalog.bind(factoryCatalogOptions);
  handle("#refresh-ports", async () => {
    if (!browserMode()) return refreshPorts();
    const granted = await browserSerial.authorize();
    if (!granted) return;
    if (state.job?.running && relaySession) browserSerial.bind(relaySession.port, granted);
    else await refreshPorts(granted);
  });
  handle("#read-device", () => operate("inspect"));
  handle("#read-rom", () => operate("identify-rom"));
  $("#station-port").addEventListener("change", () => {
    setDevice(null);
  });
  window.addEventListener("hashchange", route);
  route();
  updateControls();
  applyBootstrap(await request("/api/bootstrap"));
  await refreshPorts();
  await refreshStatus();
  route();
  setInterval(refreshStatus, 1000);
  setInterval(() => {
    if (!state.job?.running) refreshPorts().catch(() => {});
  }, 4500);
  if (browserMode() && browserSerial) {
    for (const event of ["connect", "disconnect"]) {
      navigator.serial.addEventListener(event, () => {
        if (!state.job?.running) refreshPorts().catch((error) => announce(error.message, true));
      });
    }
  }
}

initialize().catch((error) => {
  $("#connection-dot").className = "connection-dot offline";
  $("#station-connection").textContent = "连接失败";
  announce(error.message, true);
});

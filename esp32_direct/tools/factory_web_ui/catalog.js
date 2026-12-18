"use strict";

const factoryCatalog = (() => {
  const kinds = {
    board: {schematic: "原理图", pcb: "PCB", placement: "贴片坐标", gerber: "Gerber", bom: "板卡 BOM", purchase: "元器件下单数据", other: "其它资料"},
    product: {structure: "结构件", wiring: "线材", supplier: "供应商资料", appearance: "外观图片", bom: "整机 BOM", registers: "软件地址定义", other: "其它资料"}
  };
  const find = (id) => document.getElementById(id);
  const input = (form, name) => find(form).elements.namedItem(name);
  const value = (form, name) => input(form, name).value;
  const selected = (id) => Number(find(id).value);
  let ui;
  let password = "";
  let data;
  let productionData;

  function privateRequest(path, payload, raw = false) {
    return ui.request(`/api/catalog/${path}`, payload, raw, password ? {"X-Catalog-Password": password} : {});
  }

  function choose(id, label, rows, current) {
    ui.options(find(id), [["", label], ...rows], current);
  }

  function productionVersions() {
    if (!productionData) return;
    const model = value("production-form", "device_model");
    const product = productionData.products.find(({code}) => code === model);
    const ids = new Set(productionData.parts.filter(({product_id}) => product_id === product?.id).map(({version_id}) => version_id));
    const versions = productionData.versions.filter(({id}) => !product || ids.has(id));
    const boardIds = new Set(versions.map(({board_id}) => board_id));
    choose("production-board", "未选择", productionData.boards.filter(({id}) => boardIds.has(id)).map(({id, model}) => [id, model]));
    const available = versions.filter(({board_id}) => board_id === selected("production-board"));
    choose("production-board-version", "未选择", available.map(({id, version}) => [id, version]));
    find("production-board").disabled = !boardIds.size;
    find("production-board-version").disabled = !available.length;
  }

  async function refreshChoices() {
    productionData = await ui.request("/api/catalog/choices");
    ui.updateModels(productionData.products);
    productionVersions();
  }

  function fill(form, values, locked = []) {
    for (const [name, text] of Object.entries(values)) {
      const field = input(form, name);
      field.value = text ?? "";
      if (field instanceof HTMLInputElement) field.readOnly = locked.includes(name);
      if (field instanceof HTMLSelectElement) field.disabled = locked.includes(name);
    }
  }

  function renderFiles(scope, owner) {
    const target = find(`catalog-${scope}-files`);
    target.hidden = !owner;
    target.replaceChildren();
    if (!owner) return;
    target.append(ui.element("h2", scope === "board" ? "板卡版本附件" : "整机附件"));
    const list = ui.element("ul", "", "catalog-files");
    const ownerKey = scope === "board" ? "board_version_id" : "product_id";
    for (const file of data.files.filter((item) => item[ownerKey] === owner)) {
      const item = ui.element("li");
      const button = ui.element("button", `${kinds[scope][file.kind]} · ${file.name}`);
      button.addEventListener("click", () => run(async () => {
        ui.textToFile(await privateRequest(`file?id=${file.id}`, undefined, true), file.name);
      }));
      item.append(button);
      list.append(item);
    }
    if (list.childElementCount) target.append(list);
    const form = ui.element("form", "", "button-row");
    const category = ui.element("select");
    category.setAttribute("aria-label", "附件类别");
    ui.options(category, Object.entries(kinds[scope]));
    const fileInput = ui.element("input");
    fileInput.type = "file";
    fileInput.setAttribute("aria-label", "附件文件");
    fileInput.required = true;
    const button = ui.element("button", "上传附件");
    form.append(category, fileInput, button);
    onSubmit(form, async () => {
      button.disabled = true;
      try {
        const file = fileInput.files[0];
        const query = new URLSearchParams({scope, owner, kind: category.value, name: file.name});
        await privateRequest(`file?${query}`, file);
        data = await privateRequest("private");
        if (form.isConnected) renderFiles(scope, owner);
        ui.announce("附件已存档");
      } finally {
        button.disabled = false;
      }
    });
    target.append(form);
  }

  function renderVersion() {
    const version = data.versions.find(({id}) => id === selected("catalog-version-choice"));
    fill("catalog-version", {version: version?.version, notes: version?.notes}, version ? ["version"] : []);
    renderFiles("board", version?.id);
    const form = find("catalog-orders");
    form.hidden = !version;
    form.reset();
    const list = find("catalog-orders-list");
    list.replaceChildren();
    for (const order of data.orders.filter(({version_id}) => version_id === version?.id)) {
      const row = ui.element("tr");
      for (const key of ["part", "supplier", "reference", "quantity", "notes"]) row.append(ui.element("td", String(order[key])));
      const edit = ui.element("button", "载入");
      edit.type = "button";
      edit.addEventListener("click", () => {
        const {part, supplier, reference, quantity, notes} = order;
        fill("catalog-orders", {part, supplier, reference, quantity, notes});
      });
      const action = ui.element("td");
      action.append(edit);
      row.append(action);
      list.append(row);
    }
  }

  function renderBoard(preferredVersion) {
    const board = data.boards.find(({id}) => id === selected("catalog-board-choice"));
    fill("catalog-board", {model: board?.model, notes: board?.notes}, board ? ["model"] : []);
    const versions = data.versions.filter(({board_id}) => board_id === board?.id);
    find("catalog-version").hidden = !board;
    choose("catalog-version-choice", "新增版本", versions.map(({id, version}) => [id, version]), preferredVersion);
    renderVersion();
  }

  function renderProduct() {
    const product = data.products.find(({id}) => id === selected("catalog-product-choice"));
    fill("catalog-product", {code: product?.code, name: product?.name, kind: product?.kind || "inverter",
      notes: product?.notes, supplier: product?.supplier}, product ? ["code", "kind"] : []);
    find("catalog-sync-status").textContent = !product ? "" : product.revision === product.synced_revision ? "已同步"
      : !data.sync_enabled ? "尚未配置管理后台同步" : product.sync_error || "待同步";
    const target = find("catalog-parts");
    target.replaceChildren();
    const boards = new Map(data.boards.map(({id, model}) => [id, model]));
    const quantities = new Map(data.parts.filter(({product_id}) => product_id === product?.id).map(({version_id, quantity}) => [version_id, quantity]));
    for (const version of data.versions) {
      const label = ui.element("label", `${boards.get(version.board_id)} · ${version.version}`);
      const quantity = ui.element("input");
      quantity.type = "number";
      quantity.min = "0";
      quantity.max = "9999";
      quantity.value = quantities.get(version.id) ?? "0";
      quantity.dataset.versionId = version.id;
      label.append(quantity);
      target.append(label);
    }
    if (!data.versions.length) target.append(ui.element("p", "请先登记至少一个板卡版本。", "muted"));
    renderFiles("product", product?.id);
  }

  async function open({board, version, product} = {}) {
    try {
      data = await privateRequest("private");
    } catch (error) {
      if (error.status !== 403) throw error;
      password = "";
      find("catalog-unlock").hidden = false;
      find("catalog-workspace").hidden = true;
      return false;
    }
    find("catalog-unlock").hidden = true;
    find("catalog-workspace").hidden = false;
    choose("catalog-board-choice", "新增板卡", data.boards.map(({id, model}) => [id, model]), board);
    choose("catalog-product-choice", "新增整机", data.products.map(({id, code, name}) => [id, `${code} · ${name}`]), product);
    renderBoard(version);
    renderProduct();
    return true;
  }

  function run(action) {
    action().catch((error) => ui.announce(error.message, true));
  }

  function onSubmit(form, submit) {
    form.addEventListener("submit", (event) => {
      event.preventDefault();
      run(submit);
    });
  }

  function bind(options) {
    ui = options;
    find("production-board").addEventListener("change", () => { productionVersions(); ui.clearPreview(); });
    find("production-board-version").addEventListener("change", ui.clearPreview);
    input("production-form", "device_model").addEventListener("change", productionVersions);
    find("catalog-board-choice").addEventListener("change", () => renderBoard(""));
    find("catalog-version-choice").addEventListener("change", renderVersion);
    find("catalog-product-choice").addEventListener("change", renderProduct);
    find("catalog-refresh").addEventListener("click", () => run(() => open()));
    onSubmit(find("catalog-unlock"), async () => {
      password = value("catalog-unlock", "password");
      find("catalog-unlock").reset();
      if (!await open()) throw new Error("资料管理口令无法通过验证。");
    });
    onSubmit(find("catalog-board"), async () => {
      const {id} = await privateRequest("boards", {id: selected("catalog-board-choice") || null,
        model: value("catalog-board", "model"), notes: value("catalog-board", "notes")});
      await open({board: id});
      ui.announce("板卡已保存");
    });
    onSubmit(find("catalog-version"), async () => {
      const {id} = await privateRequest("versions", {id: selected("catalog-version-choice") || null, board_id: selected("catalog-board-choice"),
        version: value("catalog-version", "version"), notes: value("catalog-version", "notes")});
      await open({version: id});
      ui.announce("板卡版本已保存");
    });
    onSubmit(find("catalog-product"), async () => {
      const boards = [...find("catalog-parts").querySelectorAll("[data-version-id]")]
        .filter(({value: quantity}) => Number(quantity) > 0)
        .map((field) => ({version_id: Number(field.dataset.versionId), quantity: Number(field.value)}));
      const {id} = await privateRequest("products", {id: selected("catalog-product-choice") || null,
        code: value("catalog-product", "code"), kind: value("catalog-product", "kind"),
        name: value("catalog-product", "name"), supplier: value("catalog-product", "supplier"), notes: value("catalog-product", "notes"), boards});
      await open({product: id});
      ui.announce("整机已保存，等待同步到管理后台");
    });
    onSubmit(find("catalog-orders"), async () => {
      const version = selected("catalog-version-choice");
      const values = Object.fromEntries(new FormData(find("catalog-orders")));
      await privateRequest("orders", {...values, version_id: version, quantity: Number(values.quantity)});
      await open({version});
      ui.announce("下单记录已保存");
    });
  }

  return {bind, open, refreshChoices, productionVersions};
})();

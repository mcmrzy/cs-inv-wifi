"use strict";

class WorkbenchSerial {
  constructor(serial) {
    this.serial = serial;
    this.ports = new Map();
    this.bindings = new Map();
    this.generations = new WeakMap();
    this.serial.addEventListener("disconnect", ({target, port}) => {
      const device = port || target;
      if (device && device !== this.serial) this.generations.set(device, crypto.randomUUID());
    });
  }

  async authorize() {
    try {
      return this.idFor(await this.serial.requestPort());
    } catch (error) {
      if (error.name !== "NotFoundError") throw error;
      return "";
    }
  }

  idFor(port) {
    for (const [id, known] of this.ports) {
      if (known === port) return id;
    }
    const id = "WEB-" + crypto.randomUUID().replaceAll("-", "");
    this.ports.set(id, port);
    return id;
  }

  async list() {
    const granted = (await this.serial.getPorts()).filter((port) => port.connected !== false);
    return granted.map((port, index) => {
      const {usbVendorId, usbProductId} = port.getInfo();
      const native = this.isNative(port);
      const usbId = usbVendorId === undefined || usbProductId === undefined ? "" :
        [usbVendorId, usbProductId].map((value) => value.toString(16).padStart(4, "0")).join(":");
      const label = native ? "ESP32 USB Serial/JTAG" : usbId || "串口";
      return [this.idFor(port), `${index + 1} · ${label}`];
    });
  }

  isNative(port) {
    const {usbVendorId, usbProductId} = port.getInfo();
    return usbVendorId === 0x303a && usbProductId === 0x1001;
  }

  bind(logicalPort, selected) {
    this.bindings.set(logicalPort, selected);
  }

  async currentPort(logicalPort) {
    const selected = this.bindings.get(logicalPort) || logicalPort;
    const known = this.ports.get(selected);
    const connected = (await this.serial.getPorts()).filter((port) => port.connected !== false);
    if (connected.includes(known)) return known;
    if (known && this.isNative(known) && connected.length === 1 && this.isNative(connected[0])) {
      this.bind(logicalPort, this.idFor(connected[0]));
      return connected[0];
    }
    return null;
  }

  async execute(command, {download, progress}) {
    const port = await this.currentPort(command.port);
    if (command.kind === "presence") {
      if (!port) return {result:{connection:null}};
      return {result:{connection:this.generations.get(port) || this.idFor(port), native:this.isNative(port)}};
    }
    if (!port || port.connected === false) throw new Error("设备已断开，请重新连接同一块面板。");
    if (command.kind === "identify-rom" || command.kind === "flash") {
      const flash = await import("./browser-flash.mjs");
      if (command.kind === "identify-rom") return {result:await flash.identifyRom(port)};
      return {result:await flash.flashFirmware(port, command, download, progress)};
    }
    if (command.kind !== "wire") throw new Error("未知串口操作，请刷新工位。");
    return {packet:await this.exchange(port, command)};
  }

  async exchange(port, command) {
    if (command.command === 24 || command.command === 25) {
      if (!this.isNative(port)) {
        throw new Error("参数写入和 SN 更正需要面板的 ESP32 原生 USB 接口。");
      }
    }
    await port.open({baudRate: 115200});
    let reader;
    let writer;
    let timeout;
    try {
      await port.setSignals({dataTerminalReady:false, requestToSend:false});
      reader = port.readable.getReader();
      writer = port.writable.getWriter();
      timeout = setTimeout(() => reader.cancel().catch(() => {}), command.timeout_ms);
      await writer.write(Uint8Array.from(atob(command.packet), (value) => value.charCodeAt(0)));
      return await this.readResponse(reader, command);
    } finally {
      clearTimeout(timeout);
      writer?.releaseLock();
      reader?.releaseLock();
      await port.close().catch(() => {});
    }
  }

  async readResponse(reader, command) {
    let buffer = new Uint8Array();
    for (;;) {
      const {done, value} = await reader.read();
      if (done) return null;
      const bytes = new Uint8Array(buffer.length + value.length);
      bytes.set(buffer);
      bytes.set(value, buffer.length);
      const view = new DataView(bytes.buffer);
      let pos = 0;
      for (; pos < bytes.length - 1; pos++) {
        if (bytes[pos] !== 0xc5 || bytes[pos + 1] !== 0x46) continue;
        if (bytes.length - pos < 10) break;
        const size = view.getUint16(pos + 8, true);
        if (bytes[pos + 2] !== 1 || size > 4096) continue;
        const end = pos + size + 14;
        if (end > bytes.length) break;
        if (bytes[pos + 3] === (command.command | 0x80) &&
            view.getUint32(pos + 4, true) === command.request_id &&
            this.crc32(bytes.subarray(pos + 2, end - 4)) === view.getUint32(end - 4, true)) {
          return btoa(String.fromCharCode(...bytes.subarray(pos, end)));
        }
        pos = end - 1;
      }
      buffer = bytes.slice(pos);
    }
  }

  crc32(bytes) {
    let crc = 0xffffffff;
    for (const value of bytes) {
      crc ^= value;
      for (let i = 0; i < 8; i++) crc = (crc >>> 1) ^ ((crc & 1) ? 0xedb88320 : 0);
    }
    return (crc ^ 0xffffffff) >>> 0;
  }
}

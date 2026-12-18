import { ESPLoader, Transport } from "./esptool-0.7.1.mjs";

const flashBytes = 0x400000;
const factoryAddress = 0x3f8000;
const factorySize = 0x8000;
const appAddresses = [0x20000, 0x1c0000];
const pause = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

async function withLoader(port, baud, action) {
  const transport = new Transport(port, false);
  const loader = new ESPLoader({transport, baudrate: baud});
  try {
    await loader.main();
    if (loader.chip.CHIP_NAME !== "ESP32-C3" || loader.secureDownloadMode) {
      throw new Error("请选择可读取身份的 ESP32-C3 面板。");
    }
    if (await loader.detectFlashSize() !== "4MB") {
      throw new Error("面板 Flash 容量须为 4 MB。");
    }
    const mac = (await loader.chip.readMac(loader)).toUpperCase();
    if (!/^(?:[0-9A-F]{2}:){5}[0-9A-F]{2}$/.test(mac) || mac === "00:00:00:00:00:00") {
      throw new Error("未读取到有效的芯片 MAC。");
    }
    return await action(loader, mac);
  } finally {
    await transport.disconnect().catch(() => {});
  }
}

async function restart(loader) {
  if (loader.isUsbJtagSerialPort()) {
    // ESP32-C3 native USB serial/JTAG uses the RTC watchdog, as in Espressif's esptool.
    const protect = 0x600080a8;
    await loader.writeReg(protect, 0x50d83aa1);
    await loader.writeReg(0x60008094, 2000);
    await loader.writeReg(0x60008090, 0xd0000102);
    await loader.writeReg(protect, 0).catch(() => {});
    await pause(500);
  } else {
    await loader.after("hard_reset");
  }
}

export function identifyRom(port) {
  return withLoader(port, 115200, (_, mac) => ({chip: "esp32c3", mac, flash_bytes: flashBytes}));
}

async function downloadSegments(plan, download) {
  return Promise.all(plan.segments.map(async (segment, index) => {
    const blob = await download(index);
    const data = new Uint8Array(await blob.arrayBuffer());
    const hash = [...new Uint8Array(await crypto.subtle.digest("SHA-256", data))]
      .map((byte) => byte.toString(16).padStart(2, "0")).join("");
    if (data.length !== segment.length || hash !== segment.sha256) {
      throw new Error("下载的固件与工单校验值不同，已停止烧录。");
    }
    return {data, address: segment.address};
  }));
}

async function checkInstalledImages(loader) {
  let blank = true;
  for (const address of appAddresses) {
    const image = await loader.readFlash(address, 352);
    if (image.length !== 352) throw new Error("芯片未返回完整的应用描述。");
    blank &&= image.every((byte) => byte === 0xff);
    if (image[0] === 0xe9) {
      const marker = [0x43, 0x53, 0x49, 0x56, 1, 0];
      const product = new TextDecoder().decode(image.slice(296)).split("\0", 1)[0];
      if (!marker.every((byte, i) => image[288 + i] === byte) || product !== "CS-MB-PANEL") {
        throw new Error("原有应用属于其他或未知产品，已停止烧录。");
      }
    }
  }
  return blank;
}

export async function flashFirmware(port, plan, download, progress) {
  await progress("connecting");
  const fileArray = await downloadSegments(plan, download);
  return withLoader(port, plan.baud, async (loader, mac) => {
    if (mac !== plan.mac) throw new Error("芯片 MAC 与工单绑定不同，已停止烧录。");
    const layout = await loader.flashMd5sum(0x8000, plan.layout_size);
    const blankApp = await checkInstalledImages(loader);
    const compatible = layout === plan.layout_md5;
    const blank = layout === plan.blank_layout_md5 && blankApp;
    const migrate = !compatible && !blank && plan.complete && plan.first_install;
    if (!compatible && !(plan.complete && blank) && !migrate) {
      throw new Error("分区与固件不匹配。请使用完整固件，确认后再执行首次装机或迁移。");
    }

    const nvs = await loader.flashMd5sum(0x9000, 0x6000);
    const factory = await loader.flashMd5sum(factoryAddress, factorySize);
    const writeOptions = {flashMode:"keep", flashFreq:"keep", flashSize:"keep", eraseAll:false, compress:true};
    if (migrate) {
      await progress("erase_region");
      const size = 0xa0000;
      await loader.writeFlash({...writeOptions,
        fileArray:[{address:0x360000, data:new Uint8Array(size).fill(0xff)}]});
      if (await loader.flashMd5sum(0x360000, size) !== plan.erased_region_md5) {
        throw new Error("旧分区迁移校验失败。");
      }
    }
    const total = fileArray.reduce((size, file) => size + file.data.length, 0);
    await progress("write", 0, total);
    let lastUpdate = 0;
    const completed = fileArray.map((_, index) =>
      fileArray.slice(0, index).reduce((size, file) => size + file.data.length, 0));
    await loader.writeFlash({...writeOptions, fileArray, reportProgress(index, written, compressed) {
      if (compressed && (written === compressed || Date.now() - lastUpdate >= 400)) {
        lastUpdate = Date.now();
        const bytes = completed[index] + Math.floor(fileArray[index].data.length * Math.min(1, written / compressed));
        progress("write", bytes, total).catch(() => {});
      }
    }});
    await progress("verify");
    for (const segment of plan.segments) {
      const padded = (segment.length + 3) & ~3;
      if (await loader.flashMd5sum(segment.address, padded) !== segment.md5) {
        throw new Error(`Flash 0x${segment.address.toString(16)} 写入校验失败。`);
      }
    }
    await progress("preservation");
    if (await loader.flashMd5sum(0x9000, 0x6000) !== nvs ||
        (!migrate && await loader.flashMd5sum(factoryAddress, factorySize) !== factory)) {
      throw new Error("用户设置或身份区校验不一致。");
    }
    await progress("restarting");
    await restart(loader);
    return {mac, verified:true};
  });
}

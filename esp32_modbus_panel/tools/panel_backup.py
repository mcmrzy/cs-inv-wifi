"""Read model-bound CS-MB-PANEL settings over USB. Restore previews unless --apply SN is supplied."""
import argparse
import json
import re
import struct
import sys
import time
from contextlib import closing
from datetime import datetime, timezone
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "esp32_direct" / "tools"))
import factory_tool as factory


# API 3 returns the normalized independent readback for these flags. Only
# non-electrical display preferences may ever reach the write command.
FLAGS = {
    "4125": "逆变器自动熄屏", "4131": "自动返回首页",
    "4127": "过温重启", "4128": "过载重启", "4129": "过载转旁路",
    "412a": "低功耗省电", "412b": "自动检测市电频率", "412c": "继电器后软启动",
    "412d": "电池开路警告", "4130": "逆变器蜂鸣静音", "4132": "主输入变化警告",
}
WRITABLE = {"4125", "4131"}
PROFILES = {1:"6KU", 2:"6KU Parallel", 4:"12KU", 5:"2KU", 7:"3KU"}
SCHEMA = "CS-MB-PANEL/usb-flags-v1"


def number(value, maximum=0xffffffff):
    if type(value) is not int or not 0 <= value <= maximum:
        raise ValueError("设备或备份的数值无效")
    return value


def inspect(client):
    board = client.request(1, timeout=3)
    inv = board.get("inverter") or {}
    sn = board.get("runtime_sn")
    model = PROFILES.get(number(inv.get("live_profile")))
    state = client.request(16, timeout=3)
    if (board.get("model") != "CS-MB-PANEL" or state.get("product") != "CS-MB-PANEL"
            or state.get("settings_api") != 3 or board.get("identity_pending_reboot") is not False
            or not isinstance(sn, str) or not re.fullmatch(r"[A-Z0-9]{16}", sn)
            or sn != board.get("saved_sn") or not model or inv.get("online") is not True
            or state.get("online") is not True or inv.get("active_model") != model
            or inv.get("candidate") != model or state.get("candidate") != model
            or state.get("model") != model):
        raise ValueError("设备身份、在线状态或现场机型未确认，请检查连接并等待机型识别完成")
    identity = dict(sn=sn, mac=factory.require_mac(board.get("mac")), model=model)
    for key, attr in (("station", "address"), ("id38", "id38"), ("id39", "id39")):
        identity[key] = number(state.get(key), 65535)
        if identity[key] != number(inv.get(attr), 65535):
            raise ValueError("设备地址或机型标识发生变化")
    if not 1 <= identity["station"] <= 247:
        raise ValueError("设备地址无效")
    regs = state.get("settings_registers")
    if not isinstance(regs, str) or not re.fullmatch(r"(?:[0-9a-fA-F]{4}){1,64}", regs):
        raise ValueError("设备未提供寄存器列表")
    supported = set(re.findall("....", regs.lower())).intersection(FLAGS)
    if not supported:
        raise ValueError("当前机型没有可备份的系统标志")
    return identity, number(state.get("context")), number(board.get("boot_session")), supported


def request(client, cmd, payload, context):
    # Never repeat command 18, even if its response is lost.
    deadline = time.monotonic() + 7
    while True:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError(f"USB 命令 {cmd} 等待超时")
        try:
            reply = client.request(cmd, payload, timeout=min(remaining, 2))
        except factory.FirmwareError as error:
            if (cmd, error.code) not in ((17, "READING"), (19, "PENDING")):
                raise
            reply = error.reply
        else:
            if number(reply.get("context")) != context:
                raise ValueError("设备上下文已经变化")
            return reply
        if number(reply.get("context")) != context:
            raise ValueError("等待读回期间设备上下文已经变化")
        time.sleep(0.2)


def read_flag(client, key, context, target=None):
    response = request(client, 17, struct.pack("<H", int(key, 16)), context)
    value = number(response.get("value"), 1)
    if target is not None and target != value and key in WRITABLE:
        bits = response.get("option_bits")
        if (response.get("editable") is not True or not isinstance(bits, str)
                or not re.fullmatch("[0-3]", bits) or not int(bits, 16) & (1 << target)):
            raise ValueError(f"设备不允许修改 {key} 为 {target}")
    return value


def recheck(client, original):
    if inspect(client) != original:
        raise ValueError("设备、启动会话、寄存器或通信上下文发生变化")


def capture(client):
    session = inspect(client)
    identity, context, _, supported = session
    settings = {key: read_flag(client, key, context) for key in FLAGS if key in supported}
    recheck(client, session)
    return dict(schema=SCHEMA, device=identity, captured_at=datetime.now(timezone.utc).isoformat(),
                settings=settings)


def restore(client, backup, apply_sn=None, report=None):
    session = inspect(client)
    identity, context, _, supported = session
    if (not isinstance(backup, dict) or backup.get("schema") != SCHEMA
            or backup.get("device") != identity):
        raise ValueError("备份格式、SN、MAC、机型标识或设备地址不匹配")
    settings = backup.get("settings")
    if not isinstance(settings, dict) or set(settings) != supported:
        raise ValueError("寄存器集合与当前设备不兼容")
    if apply_sn is not None and apply_sn != identity["sn"]:
        raise ValueError("请核对确认 SN")
    diff = []
    for key in FLAGS:
        if key not in settings:
            continue
        target = number(settings[key], 1)
        current = read_flag(client, key, context, target if apply_sn else None)
        if current != target:
            diff.append((key, current, target))
    recheck(client, session)
    if report:
        report(diff)
    if apply_sn is None:
        return diff
    for key, old, new in diff:
        if key not in WRITABLE:
            continue
        recheck(client, session)
        if read_flag(client, key, context, new) != old:
            raise ValueError(f"{key} 当前值已改变")
        payload = struct.pack("<HHHI", int(key, 16), new, old, context)
        ack = request(client, 18, payload, context)
        sequence = number(ack.get("sequence"))
        receipt = request(client, 19, struct.pack("<I", sequence), context)
        if (receipt.get("state") != 5 or number(receipt.get("exception")) != 0
                or number(receipt.get("value"), 1) != new
                or read_flag(client, key, context) != new):
            raise ValueError(f"{key} 回执或独立回读未确认")
        recheck(client, session)
    return diff


def show_diff(diff):
    if not diff:
        print("未发现差异")
    for key, current, target in diff:
        mode = "可恢复项" if key in WRITABLE else "仅对照"
        print(f"{key} {FLAGS[key]}  当前 {current}  备份 {target}  {mode}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True)
    commands = parser.add_subparsers(dest="action", required=True)
    commands.add_parser("backup").add_argument("file", type=Path)
    preview = commands.add_parser("restore")
    preview.add_argument("file", type=Path)
    preview.add_argument("--apply", metavar="SN", help="写入显示偏好，需输入设备完整 SN")
    args = parser.parse_args()
    try:
        with closing(factory.Client(args.port)) as client:
            if args.action == "backup":
                data = capture(client)
                with args.file.open("x", encoding="utf-8") as file:
                    json.dump(data, file, indent=2, ensure_ascii=False)
                print(f"已保存 {len(data['settings'])} 项，设备 {data['device']['sn']}")
            else:
                data = json.loads(args.file.read_text(encoding="utf-8-sig"))
                diff = restore(client, data, args.apply, show_diff)
                if args.apply is None:
                    print("只读预览，未写入")
                else:
                    print(f"独立回读确认 {sum(key in WRITABLE for key, _, _ in diff)} 项")
    except (ValueError, OSError, RuntimeError, ImportError) as error:
        parser.exit(1, f"已停止。{error}\n如已提交写入，请先重新预览核对结果。\n")


if __name__ == "__main__":
    main()

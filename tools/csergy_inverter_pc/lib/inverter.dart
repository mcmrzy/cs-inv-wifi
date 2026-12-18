import 'dart:typed_data';

import 'connection.dart';

typedef UsbRequest =
    Future<Map<String, Object?>> Function(int command, List<int> payload);

enum SettingGroup {
  output('输出与模式'),
  battery('充电与电池'),
  equalize('均衡充电'),
  dualOutput('双路输出'),
  parallel('并机设置'),
  generator('发电机'),
  bms('BMS通信'),
  system('系统功能');

  const SettingGroup(this.label);
  final String label;
}

enum InverterSetting {
  voltage('输出电压', 0x4100, SettingGroup.output),
  frequency('输出频率', 0x4101, SettingGroup.output),
  outputPriority('输出优先级', 0x4102, SettingGroup.output),
  inputRange('输入范围', 0x4103, SettingGroup.output),
  chargePriority('充电优先级', 0x4104, SettingGroup.battery),
  maxCharge('最大充电电流', 0x4106, SettingGroup.battery),
  batteryType('电池类型', 0x4107, SettingGroup.battery),
  batteryAlarm('电池低压告警点', 0x4108, SettingGroup.battery, 'V', 10),
  absorption('恒压点', 0x410a, SettingGroup.battery, 'V', 10),
  floatVoltage('浮充点', 0x410b, SettingGroup.battery, 'V', 10),
  parallelMode('并机模式', 0x4110, SettingGroup.parallel),
  equalizeEnable('均衡充电使能', 0x4112, SettingGroup.equalize),
  equalizeVoltage('均衡电压', 0x4113, SettingGroup.equalize, 'V', 10),
  equalizeTime('均衡充电时间', 0x4114, SettingGroup.equalize, 'min'),
  equalizeDelay('均衡延时时间', 0x4115, SettingGroup.equalize, 'min'),
  equalizeDays('均衡间隔天数', 0x4116, SettingGroup.equalize, '天'),
  output2Cutoff('第二路输出截止电压', 0x4118, SettingGroup.dualOutput, 'V', 10),
  output2Time('第二路输出时间', 0x4119, SettingGroup.dualOutput, 'min'),
  generator('发电机使能', 0x411a, SettingGroup.generator),
  batteryProtocol('逆变器电池协议', 0x411e, SettingGroup.bms),
  shutdownSoc('低电量关机', 0x4120, SettingGroup.battery, '%'),
  toBatterySoc('转电池电量', 0x4121, SettingGroup.battery, '%'),
  toGridSoc('转市电电量', 0x4122, SettingGroup.battery, '%'),
  autoSleep('逆变器自动熄屏', 0x4125, SettingGroup.system),
  hotRestart('过温重启', 0x4127, SettingGroup.system),
  overloadRestart('过载重启', 0x4128, SettingGroup.system),
  overloadBypass('过载转旁路', 0x4129, SettingGroup.system),
  energySaving('低功耗省电', 0x412a, SettingGroup.system),
  autoGridFrequency('自动检测市电频率', 0x412b, SettingGroup.system),
  relaySoftStart('继电器后软启动', 0x412c, SettingGroup.system),
  batteryOpenAlarm('电池开路警告', 0x412d, SettingGroup.system),
  mute('逆变器蜂鸣静音', 0x4130, SettingGroup.system),
  autoHome('自动返回首页', 0x4131, SettingGroup.system),
  inputChangeAlarm('主输入变化警告', 0x4132, SettingGroup.system);

  const InverterSetting(
    this.label,
    this.address,
    this.group, [
    this.unit = '',
    this.divisor = 1,
  ]);
  final String label, unit;
  final int address, divisor;
  final SettingGroup group;

  bool get legacy =>
      const {frequency, outputPriority, chargePriority}.contains(this);

  bool available(String? model, bool expanded) =>
      legacy ||
      expanded &&
          switch (this) {
            maxCharge || batteryProtocol => model == '3KU',
            parallelMode => model == '12KU' || model == '6KU Parallel',
            _ => true,
          };

  String format(int value, String? model) {
    if (choices(model)[value] case final caption?) return caption;
    if (value == 0xfff1) return '关闭';
    if (value == 0xfff2) return '不限时间';
    if (this == maxCharge) return '${value == 0 ? 2 : value * 10} A';
    if (unit.isEmpty && value <= 1) return value == 1 ? '开启' : '关闭';
    if (unit.isEmpty) return '代码 $value';
    return '${(value / divisor).toStringAsFixed(divisor == 1 ? 0 : 1)} $unit';
  }

  Map<int, String> choices(String? model) => switch (this) {
    voltage => const {0: '208 V', 1: '220 V', 2: '230 V', 3: '240 V'},
    inputRange => const {0: '宽电压范围', 1: '窄电压范围', 2: '发电机输入'},
    batteryType => {
      0: '铅酸',
      1: '注水铅酸',
      2: model == '3KU' ? '锂电池' : '三元锂',
      3: model == '3KU' ? '胶体铅酸' : '磷酸铁锂',
      4: '自定义',
    },
    parallelMode => const {
      0: '单机',
      1: '单相并机',
      2: '三相 A 相',
      3: '三相 B 相',
      4: '三相 C 相',
    },
    batteryProtocol => const {
      0: '关闭',
      1: 'CVTE',
      2: '古瑞瓦特 GRO',
      3: '日月元 VOL',
      4: '派能 PYL',
      5: '铁塔 IRON',
      6: '沛城 PAC',
    },
    generator when model == '3KU' => const {0: '开启', 1: '关闭'},
    frequency => const {50: '50 Hz', 60: '60 Hz'},
    outputPriority => {
      0: '市电优先',
      1: model == '3KU' ? '光伏优先' : '光伏、市电、电池',
      2: '光伏、电池、市电',
      if (model != null && model != '3KU') 3: '发电机优先（MKS）',
    },
    chargePriority => {
      0: '光伏与市电',
      1: '仅光伏',
      2: '光伏优先',
      if (model == '3KU') 3: '市电优先',
    },
    _ => const {},
  };

  int? fromWire(int? raw) => this == frequency
      ? switch (raw) {
          0 => 50,
          1 => 60,
          _ => null,
        }
      : raw;

  int toWire(int value) => this == frequency ? (value == 60 ? 1 : 0) : value;

  bool hasIndependentReadback(String model, int value) =>
      this != chargePriority || model != '3KU' || value != 3;
}

final class PanelResponseError extends StateError {
  PanelResponseError(this.code) : super(Inverter.errorText(code));
  final Object? code;
}

typedef SettingReading = ({
  int? value,
  int context,
  bool editable,
  String? display,
  String? restriction,
  List<int>? options,
});

class Inverter {
  Inverter(this.request);
  final UsbRequest request;

  static String errorText(Object? result) => switch (result) {
    'NOT_READY' => '面板通信服务还在初始化',
    'INVERTER_OFFLINE' => 'USB 已连接，逆变器通信离线',
    'NOT_EDITABLE' => '当前机型或运行状态不允许修改',
    'POWER_STATE_CHANGED' => '当前输出状态已变化或暂不允许控制，请先刷新状态。',
    'BUSY' => '设备正在处理其他操作，请稍后手动重试',
    'CONTEXT_CHANGED' || 'VALUE_CHANGED' => '机型或当前值已变化，请重新读取',
    'SETTING_UNAVAILABLE' => '当前机型未提供这项设置的独立读回。',
    'INVERTER_READ_TIMEOUT' => '面板已应答，但逆变器未返回该参数，请稍后重试。',
    'NO_READBACK' => '逆变器未返回可核对的当前值，请检查机型和运行状态。',
    'UNSUPPORTED' => '面板固件版本过低，请升级到 0.4.78 或更新版本后重试。',
    _ => '设备返回 $result',
  };

  void _requireOk(Map<String, Object?> response) {
    if (response['result'] != 'OK') {
      throw PanelResponseError(response['result']);
    }
  }

  Future<Map<String, Object?>> snapshot() async {
    final response = await request(16, const []);
    _requireOk(response);
    if (response['product'] != 'CS-MB-PANEL') {
      throw StateError('请选择 CS-MB-PANEL 的 USB 串口');
    }
    return response;
  }

  Future<SettingReading> readSetting(InverterSetting setting) async {
    final payload = ByteData(2)..setUint16(0, setting.address, Endian.little);
    final bytes = payload.buffer.asUint8List();
    final wait = Stopwatch()..start();
    var missedReply = false;
    for (var attempt = 0; attempt < 16; attempt++) {
      Map<String, Object?> response;
      try {
        response = await request(17, bytes);
      } on UsbTransportError {
        if (missedReply) rethrow;
        // Request 17 only reads the selected setting. Request 18 is never replayed.
        missedReply = true;
        continue;
      }
      final result = response['result'];
      if (result == 'OK') {
        return (
          value: setting.fromWire(response['value'] as int?),
          context: response['context'] as int,
          editable: response['editable'] == true,
          display: response['display'] as String?,
          restriction: response['restriction'] as String?,
          options: switch (response['option_bits']) {
            final String bits => _decodeOptions(
              setting,
              bits,
              response['option_off'] == true,
              response['option_unlimited'] == true,
            ),
            _ => null,
          },
        );
      }
      if (result != 'READING') _requireOk(response);
      if (wait.elapsedMilliseconds >= 4500) break;
      await Future<void>.delayed(const Duration(milliseconds: 250));
    }
    throw StateError('面板尚未读回当前值，请稍后再读。');
  }

  static Set<int>? settingRegisters(Map<String, Object?> snapshot) {
    final encoded = snapshot['settings_registers'];
    if (encoded is! String) return null;
    return {
      for (var index = 0; index + 4 <= encoded.length; index += 4)
        ?int.tryParse(encoded.substring(index, index + 4), radix: 16),
    };
  }

  static List<int> _decodeOptions(
    InverterSetting setting,
    String bits,
    bool off,
    bool unlimited,
  ) {
    final values = <int>[];
    for (var index = 0; index < bits.length && index < 226; index++) {
      final digit = int.tryParse(bits[index], radix: 16) ?? 0;
      for (var bit = 0; bit < 4; bit++) {
        if (digit & (1 << bit) == 0) continue;
        if (setting.fromWire(index * 4 + bit) case final value?) {
          values.add(value);
        }
      }
    }
    if (off) values.add(0xfff1);
    if (unlimited) values.add(0xfff2);
    return values;
  }

  Future<String> saveSetting(
    InverterSetting setting,
    int target,
    int current,
    int context,
    String model, {
    List<int>? permitted,
  }) async {
    final allowed =
        permitted?.contains(target) ??
        setting.choices(model).containsKey(target);
    if (!allowed || !setting.hasIndependentReadback(model, target)) {
      throw ArgumentError.value(target);
    }
    final caption = setting.format(target, model);
    final payload = ByteData(10)
      ..setUint16(0, setting.address, Endian.little)
      ..setUint16(2, setting.toWire(target), Endian.little)
      ..setUint16(4, setting.toWire(current), Endian.little)
      ..setUint32(6, context, Endian.little);
    Map<String, Object?> ack;
    try {
      ack = await request(18, payload.buffer.asUint8List());
    } catch (_) {
      return '设置结果未确认 · 面板应答未收到';
    }
    if (ack['result'] == 'UNCHANGED') return '当前已是 $caption';
    _requireOk(ack);
    try {
      final response = await _waitForReceipt(
        ack,
        context,
        const Duration(milliseconds: 4400),
      );
      final actual = setting.fromWire(response?['value'] as int?);
      final shown = actual == null ? null : setting.format(actual, model);
      return switch (response?['state']) {
        5 when actual == target => '设置已生效 · $caption',
        4 when shown != null => '回读不一致 · 当前 $shown',
        7 => '逆变器拒绝设置',
        8 => '设备已受理 · 当前值未确认',
        _ => '设置结果未确认 · 未取得回读',
      };
    } on PanelResponseError catch (error) {
      if (error.code == 'CONTEXT_CHANGED') return '设置结果未确认 · 设备连接已变化';
    } on UsbTransportError {
      // A lost receipt cannot establish the result of an already queued write.
    }
    return '设置结果未确认 · 未取得回读';
  }

  Future<({bool confirmed, String message})> controlOutput({
    required bool enable,
    required int context,
  }) async {
    final payload = ByteData(5)
      ..setUint8(0, enable ? 1 : 2)
      ..setUint32(1, context, Endian.little);
    Map<String, Object?> ack;
    try {
      ack = await request(20, payload.buffer.asUint8List());
    } on UsbTransportError {
      return (confirmed: false, message: '未收到操作应答，结果待确认，请检查当前输出状态。');
    }
    _requireOk(ack);
    try {
      final result = await _waitForReceipt(
        ack,
        context,
        const Duration(seconds: 15),
      );
      return switch (result?['state']) {
        5 => (confirmed: true, message: enable ? '已验证交流输出建立。' : '已验证交流输出停止。'),
        7 => (confirmed: false, message: '逆变器拒绝操作，或执行前输出条件已变化。'),
        _ => (confirmed: false, message: '输出结果待确认，请检查当前输出状态。'),
      };
    } on PanelResponseError {
      return (confirmed: false, message: '通信状态已变化，输出结果待确认。');
    } on UsbTransportError {
      return (confirmed: false, message: '未收到操作回执，输出结果待确认。');
    }
  }

  Future<Map<String, Object?>?> _waitForReceipt(
    Map<String, Object?> ack,
    int context,
    Duration timeout,
  ) async {
    final sequence = ack['sequence'];
    if (sequence is! int) return null;
    final bytes = (ByteData(
      4,
    )..setUint32(0, sequence, Endian.little)).buffer.asUint8List();
    final wait = Stopwatch()..start();
    var missedReply = false;
    for (var attempt = 0; attempt < 70 && wait.elapsed < timeout; attempt++) {
      await Future<void>.delayed(const Duration(milliseconds: 220));
      Map<String, Object?> response;
      try {
        response = await request(19, bytes);
      } on UsbTransportError {
        if (missedReply) rethrow;
        missedReply = true;
        continue;
      }
      if (response['result'] == 'BUSY') continue;
      if (response['context'] != context) {
        throw PanelResponseError('CONTEXT_CHANGED');
      }
      if (response['result'] == 'PENDING') continue;
      _requireOk(response);
      return response;
    }
    return null;
  }

  static Map<String, String> measurements(Map<String, Object?> snapshot) {
    const states = [
      '上电',
      '初始化',
      '待机',
      '市电旁路',
      '光伏',
      '电池',
      '发电机',
      '故障',
      '关机',
      '测试',
      '升级',
    ];
    const labels = {
      'grid_v': ('市电电压', 'V'),
      'grid_w': ('市电功率', 'W'),
      'output_v': ('负载电压', 'V'),
      'output_w': ('负载功率', 'W'),
      'battery_v': ('电池电压', 'V'),
      'pv_w': ('光伏功率', 'W'),
      'grid_a': ('市电电流', 'A'),
      'grid_hz': ('市电频率', 'Hz'),
      'output_a': ('负载电流', 'A'),
      'output_hz': ('输出频率', 'Hz'),
      'output_va': ('负载视在功率', 'VA'),
      'output_pct': ('负载比例', '%'),
      'battery_a': ('电池电流', 'A'),
      'battery_pct': ('电池电量', '%'),
      'battery_w': ('电池功率', 'W'),
      'pv1_v': ('光伏 1 电压', 'V'),
      'pv1_a': ('光伏 1 电流', 'A'),
      'pv1_w': ('光伏 1 功率', 'W'),
      'pv2_v': ('光伏 2 电压', 'V'),
      'pv2_a': ('光伏 2 电流', 'A'),
      'pv2_w': ('光伏 2 功率', 'W'),
      'pv_day': ('今日发电量', 'kWh'),
      'pv_total': ('累计发电量', 'kWh'),
      'inverter_c': ('逆变器温度', '℃'),
    };
    return {
      if (snapshot['state'] case final int state
          when state >= 0 && state < states.length)
        '运行模式': states[state],
      for (final entry in labels.entries)
        if (snapshot[entry.key] case final num value)
          entry.value.$1:
              '${value.toStringAsFixed(switch (entry.value.$2) {
                'W' || 'VA' => 0,
                'A' || 'Hz' => 2,
                _ => 1,
              })} ${entry.value.$2}',
    };
  }
}

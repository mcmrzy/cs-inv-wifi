// Fault and warning bit order follows the panel alarm view.
const _faults = [
  "市电软启失败",
  "母线过压",
  "母线欠压",
  "电池过流",
  "过温",
  "电池过压",
  "电池软启故障",
  "母线短路",
  "逆变软启故障",
  "逆变过压",
  "逆变欠压",
  "逆变短路",
  "负功保护",
  "过载故障",
  "机型不匹配",
  "无引导程序",
  "程序烧录中",
  "光伏反接",
  "并机序号异常",
  "并机通信异常",
  "并机电池压差",
  "并机市电压差",
  "并机频率差",
  "并机设置缺相",
  "并机同步丢失",
  "BMS故障",
  "MCU故障",
  "保留位",
  "逆变负载异常",
  "PV过压",
  "保留位",
  "保留位",
];
const _warnings = [
  "电池未接",
  "电池欠压",
  "电池低压",
  "充电器短路",
  "保留位",
  "电池过充",
  "BMS丢失",
  "过温预留",
  "风扇堵转",
  "存储故障",
  "过载",
  "发电机波形",
  "PV能量弱",
  "并机同步丢失",
  "并机设置缺相",
  "并机版本",
  "并机通信异常",
  "并机压差频差",
  "低SOC关机",
  "低SOC告警",
  "并机电池压差",
  "电池短路",
  "电池低于启动",
  "发电机过载",
  "发电机欠压",
  "发电机过压",
  "CT连接异常",
  "市电不稳定",
  "电表通信失败",
  "保留位",
  "保留位",
  "保留位",
];
const _faults3ku = {
  0: "母线软启故障",
  3: "硬件过流 DC/DC",
  6: "母线IP软启故障",
  15: "认证错误",
  16: "屏幕Flash故障",
  17: "光伏硬件过流",
  23: "并机输出参数不同",
  27: "热敏电阻开路",
  28: "逆变硬件过流",
  29: "保留位",
};
const _warnings3ku = {
  7: "过温",
  11: "发电机掉电",
  14: "并机配置不兼容",
  20: "保留位",
  21: "保留位",
  22: "电池辅助电源故障",
  23: "保留位",
  24: "保留位",
  25: "保留位",
  26: "保留位",
  27: "保留位",
  28: "保留位",
};

(int, List<(String, String)>) activeAlarms(Map<String, Object?> snapshot) {
  const keys = ['fault_1', 'fault_2', 'warn_1', 'warn_2'];
  final is3ku = snapshot['model'] == '3KU';
  var known = 0;
  final active = <(String, String)>[];
  for (var i = 0; i < keys.length; i++) {
    final mask = snapshot[keys[i]];
    if (mask is! int) continue;
    known++;
    final fault = i < 2;
    for (var bit = 0; bit < 16; bit++) {
      if (mask & (1 << bit) == 0) continue;
      final index = (i % 2) * 16 + bit;
      final override = is3ku
          ? (fault ? _faults3ku : _warnings3ku)[index]
          : null;
      final name = override ?? (fault ? _faults : _warnings)[index];
      final code =
          '${fault ? 'F' : 'W'}${(index + 1).toString().padLeft(2, '0')}';
      active.add((code, name));
    }
  }
  return (known, active);
}

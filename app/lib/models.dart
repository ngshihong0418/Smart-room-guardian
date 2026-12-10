// models.dart - Smart Room Guardian node state parsed from RainMaker node_details

class Dev {
  static const climate = 'Room Climate';
  static const light = 'Room Light';
  static const alarm = 'Thermal Alarm';
}

class NodeState {
  final String id;
  final String name;
  final String type;
  final String fwVersion;
  final bool online;
  final Map<String, dynamic> params;
  final List<String> devices;

  NodeState({
    required this.id,
    required this.name,
    required this.type,
    required this.fwVersion,
    required this.online,
    required this.params,
    required this.devices,
  });

  factory NodeState.fromJson(Map<String, dynamic> j) {
    final config = (j['config'] as Map?) ?? const {};
    final info = (config['info'] as Map?) ?? const {};
    final status = (j['status'] as Map?) ?? const {};
    final conn = (status['connectivity'] as Map?) ?? const {};
    final devs = ((config['devices'] as List?) ?? const [])
        .whereType<Map>()
        .map((d) => d['name']?.toString() ?? '')
        .where((n) => n.isNotEmpty)
        .toList();
    return NodeState(
      id: j['id']?.toString() ?? '',
      name: info['name']?.toString() ?? 'Unnamed node',
      type: info['type']?.toString() ?? '',
      fwVersion: info['fw_version']?.toString() ?? '?',
      online: conn['connected'] == true,
      params: Map<String, dynamic>.from((j['params'] as Map?) ?? const {}),
      devices: devs,
    );
  }

  /// True when this node exposes the three Smart Room Guardian devices.
  bool get isGuardian =>
      devices.contains(Dev.climate) && devices.contains(Dev.light) && devices.contains(Dev.alarm);

  dynamic raw(String device, String param) => (params[device] as Map?)?[param];

  double? number(String device, String param) {
    final v = raw(device, param);
    return v is num ? v.toDouble() : null;
  }

  bool? flag(String device, String param) {
    final v = raw(device, param);
    return v is bool ? v : null;
  }

  String? text(String device, String param) => raw(device, param)?.toString();

  // ---- convenience
  double? get temperature => number(Dev.climate, 'Temperature');
  double? get humidity => number(Dev.climate, 'Humidity');
  double? get ambient => number(Dev.climate, 'Ambient Light');
  bool get lightPower => flag(Dev.light, 'Power') ?? false;
  int get brightness => number(Dev.light, 'Brightness')?.round() ?? 0;
  bool get autoMode => flag(Dev.light, 'Auto Mode') ?? false;
  bool get armed => flag(Dev.alarm, 'Power') ?? false;
  bool get testBuzzer => flag(Dev.alarm, 'Test Buzzer') ?? false;
  String get alarmStatus => text(Dev.alarm, 'Status') ?? (armed ? 'ARMED' : 'DISARMED');
  bool get triggered => alarmStatus.startsWith('TRIGGERED');
}

class Sample {
  final DateTime t;
  final double? temp;
  final double? hum;
  final double? light;
  Sample(this.t, this.temp, this.hum, this.light);
}

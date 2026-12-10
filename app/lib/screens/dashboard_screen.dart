// dashboard_screen.dart - live dashboard and controls for the Smart Room Guardian node
//
// - Polls the RainMaker cloud every 5 s (paused while the app is in background)
// - Climate tiles + 10-minute history chart (temperature, humidity, ambient light)
// - Room Light: Power, Brightness, Auto Mode
// - Thermal Alarm: Arm/Disarm, Test Buzzer, live status with in-app alert on TRIGGERED / cleared
// - Optimistic UI: a control shows the new value at once, until the device confirms it

import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import '../models.dart';
import '../rainmaker_api.dart';
import '../widgets/history_chart.dart';
import 'login_screen.dart';

class DashboardScreen extends StatefulWidget {
  const DashboardScreen({super.key});

  @override
  State<DashboardScreen> createState() => _DashboardScreenState();
}

class _Override {
  final dynamic value;
  final DateTime until;
  _Override(this.value) : until = DateTime.now().add(const Duration(seconds: 8));
}

class _DashboardScreenState extends State<DashboardScreen> with WidgetsBindingObserver {
  static const _pollPeriod = Duration(seconds: 5);
  static const _historyLength = 120; // 120 x 5 s = 10 minutes

  final _api = RainMakerApi.instance;
  final List<Sample> _history = [];
  final Map<String, _Override> _overrides = {};

  List<NodeState> _nodes = [];
  String? _selectedId;
  Timer? _timer;
  bool _loading = true;
  String? _error;
  DateTime? _lastUpdate;
  bool? _wasTriggered;
  double? _dragBrightness;

  NodeState? get _node {
    if (_nodes.isEmpty) return null;
    return _nodes.firstWhere((n) => n.id == _selectedId, orElse: () => _nodes.first);
  }

  // ------------------------------------------------------------ lifecycle
  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
    _refresh();
    _startPolling();
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    _timer?.cancel();
    super.dispose();
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    if (state == AppLifecycleState.resumed) {
      _refresh();
      _startPolling();
    } else if (state == AppLifecycleState.paused) {
      _timer?.cancel();
    }
  }

  void _startPolling() {
    _timer?.cancel();
    _timer = Timer.periodic(_pollPeriod, (_) => _refresh());
  }

  // ------------------------------------------------------------ data
  Future<void> _refresh() async {
    try {
      final nodes = await _api.getNodes();
      if (!mounted) return;
      nodes.sort((a, b) => (b.isGuardian ? 1 : 0) - (a.isGuardian ? 1 : 0));
      setState(() {
        _nodes = nodes;
        _selectedId ??= nodes.isNotEmpty ? nodes.first.id : null;
        _loading = false;
        _error = null;
        _lastUpdate = DateTime.now();
        final n = _node;
        if (n != null) {
          _history.add(Sample(DateTime.now(), n.temperature, n.humidity, n.ambient));
          if (_history.length > _historyLength) _history.removeAt(0);
        }
      });
      _checkAlarmTransition();
    } on ApiException catch (e) {
      if (!mounted) return;
      if (e.status == 401) {
        await _logout();
        return;
      }
      setState(() {
        _loading = false;
        _error = e.message;
      });
    } catch (e) {
      if (!mounted) return;
      setState(() {
        _loading = false;
        _error = 'Network error: $e';
      });
    }
  }

  void _checkAlarmTransition() {
    final n = _node;
    if (n == null) return;
    final now = n.triggered;
    if (_wasTriggered != null && now != _wasTriggered) {
      HapticFeedback.heavyImpact();
      final cs = Theme.of(context).colorScheme;
      ScaffoldMessenger.of(context).showSnackBar(SnackBar(
        backgroundColor: now ? cs.error : Colors.green.shade700,
        duration: const Duration(seconds: 6),
        content: Text(now
            ? 'THERMAL ALARM: ${_fmt(n.temperature, 1)} °C, ${_fmt(n.humidity, 1)} % RH'
            : 'Thermal alarm cleared, room back to normal'),
      ));
    }
    _wasTriggered = now;
  }

  /// Current value with optimistic override (key = "Device.Param").
  T _val<T>(String device, String param, T cloudValue) {
    final key = '$device.$param';
    final o = _overrides[key];
    if (o == null) return cloudValue;
    if (DateTime.now().isAfter(o.until) || o.value == cloudValue) {
      _overrides.remove(key);
      return cloudValue;
    }
    return o.value as T;
  }

  Future<void> _set(String device, String param, dynamic value) async {
    final n = _node;
    if (n == null) return;
    setState(() => _overrides['$device.$param'] = _Override(value));
    try {
      await _api.setParams(n.id, {
        device: {param: value}
      });
      Future.delayed(const Duration(milliseconds: 1500), _refresh);
    } catch (e) {
      if (!mounted) return;
      setState(() => _overrides.remove('$device.$param'));
      ScaffoldMessenger.of(context).showSnackBar(SnackBar(content: Text('Could not send command: $e')));
    }
  }

  Future<void> _logout() async {
    _timer?.cancel();
    await _api.logout();
    if (!mounted) return;
    Navigator.of(context).pushReplacement(MaterialPageRoute(builder: (_) => const LoginScreen()));
  }

  static String _fmt(double? v, int digits) => v == null ? '--' : v.toStringAsFixed(digits);

  // ------------------------------------------------------------ UI
  @override
  Widget build(BuildContext context) {
    final n = _node;
    return Scaffold(
      appBar: AppBar(
        title: Text(n?.name ?? 'Smart Room Guardian'),
        actions: [
          if (n != null) _OnlineChip(online: n.online),
          IconButton(onPressed: _refresh, icon: const Icon(Icons.refresh), tooltip: 'Refresh'),
          PopupMenuButton<String>(
            onSelected: (v) {
              if (v == 'logout') {
                _logout();
              } else {
                setState(() {
                  _selectedId = v;
                  _history.clear();
                  _wasTriggered = null;
                });
                _refresh();
              }
            },
            itemBuilder: (_) => [
              for (final node in _nodes)
                PopupMenuItem(
                    value: node.id,
                    child: Text('${node.name} (${node.id.length > 6 ? node.id.substring(0, 6) : node.id}…)')),
              const PopupMenuDivider(),
              const PopupMenuItem(value: 'logout', child: Text('Log out')),
            ],
          ),
        ],
      ),
      body: _loading
          ? const Center(child: CircularProgressIndicator())
          : RefreshIndicator(
              onRefresh: _refresh,
              child: n == null ? _empty() : _content(n),
            ),
    );
  }

  Widget _empty() => ListView(
        padding: const EdgeInsets.all(24),
        children: [
          const SizedBox(height: 80),
          const Icon(Icons.devices_other, size: 64),
          const SizedBox(height: 16),
          Text(_error ?? 'No nodes on this account. Add the device in the ESP RainMaker app first.',
              textAlign: TextAlign.center),
        ],
      );

  Widget _content(NodeState n) {
    final cs = Theme.of(context).colorScheme;
    final power = _val(Dev.light, 'Power', n.lightPower);
    final auto = _val(Dev.light, 'Auto Mode', n.autoMode);
    final bri = _dragBrightness ?? _val<num>(Dev.light, 'Brightness', n.brightness).toDouble();
    final armed = _val(Dev.alarm, 'Power', n.armed);
    final testing = _val(Dev.alarm, 'Test Buzzer', n.testBuzzer);

    return ListView(
      padding: const EdgeInsets.fromLTRB(16, 8, 16, 32),
      children: [
        if (_error != null)
          Padding(
            padding: const EdgeInsets.only(bottom: 12),
            child: Text('Last update failed: $_error', style: TextStyle(color: cs.error)),
          ),
        if (!n.online)
          const _Banner(
            icon: Icons.cloud_off,
            color: Colors.grey,
            title: 'Device offline',
            subtitle: 'Showing last known values. The device keeps sensing and controlling locally.',
          ),
        _AlarmBanner(status: n.alarmStatus, armed: armed),
        const SizedBox(height: 12),

        // ---------------- climate tiles
        Row(children: [
          Expanded(
            child: _MetricTile(
              icon: Icons.thermostat,
              label: 'Temperature',
              value: _fmt(n.temperature, 1),
              unit: '°C',
              fraction: ((n.temperature ?? 15) - 15) / 30,
              alert: (n.temperature ?? 0) > 35,
              footnote: 'Alarm > 35 °C',
            ),
          ),
          const SizedBox(width: 8),
          Expanded(
            child: _MetricTile(
              icon: Icons.water_drop,
              label: 'Humidity',
              value: _fmt(n.humidity, 1),
              unit: '%',
              fraction: ((n.humidity ?? 30) - 30) / 70,
              alert: (n.humidity ?? 0) > 80,
              footnote: 'Alarm > 80 %',
            ),
          ),
          const SizedBox(width: 8),
          Expanded(
            child: _MetricTile(
              icon: Icons.wb_sunny,
              label: 'Ambient',
              value: _fmt(n.ambient, 0),
              unit: '%',
              fraction: (n.ambient ?? 0) / 100,
              alert: false,
              footnote: 'Auto on < 45 %',
            ),
          ),
        ]),
        const SizedBox(height: 12),

        // ---------------- history
        Card(
          child: Padding(
            padding: const EdgeInsets.fromLTRB(12, 16, 16, 12),
            child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
              Text('Last 10 minutes', style: Theme.of(context).textTheme.titleMedium),
              const SizedBox(height: 4),
              Text('Sampled by this app every 5 s', style: TextStyle(color: cs.onSurfaceVariant, fontSize: 13)),
              const SizedBox(height: 12),
              SizedBox(height: 200, child: HistoryChart(samples: _history)),
            ]),
          ),
        ),
        const SizedBox(height: 12),

        // ---------------- room light
        Card(
          child: Padding(
            padding: const EdgeInsets.all(16),
            child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
              Row(children: [
                Icon(Icons.lightbulb, color: power ? Colors.amber : cs.onSurfaceVariant, size: 28),
                const SizedBox(width: 12),
                Expanded(child: Text('Room Light', style: Theme.of(context).textTheme.titleMedium)),
                Chip(label: Text(auto ? 'AUTO' : 'MANUAL')),
                const SizedBox(width: 8),
                Switch(value: power, onChanged: n.online ? (v) => _set(Dev.light, 'Power', v) : null),
              ]),
              const SizedBox(height: 8),
              Row(children: [
                const Icon(Icons.brightness_low, size: 20),
                Expanded(
                  child: Slider(
                    value: bri.clamp(0, 100),
                    min: 0,
                    max: 100,
                    divisions: 20,
                    label: '${bri.round()} %',
                    onChanged: n.online ? (v) => setState(() => _dragBrightness = v) : null,
                    onChangeEnd: (v) {
                      setState(() => _dragBrightness = null);
                      _set(Dev.light, 'Brightness', v.round());
                    },
                  ),
                ),
                SizedBox(width: 48, child: Text('${bri.round()} %', textAlign: TextAlign.end)),
              ]),
              SwitchListTile(
                contentPadding: EdgeInsets.zero,
                title: const Text('Auto Mode'),
                subtitle: const Text('Follows the LDR. Any manual change turns it off.'),
                value: auto,
                onChanged: n.online ? (v) => _set(Dev.light, 'Auto Mode', v) : null,
              ),
            ]),
          ),
        ),
        const SizedBox(height: 12),

        // ---------------- thermal alarm
        Card(
          child: Padding(
            padding: const EdgeInsets.all(16),
            child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
              Row(children: [
                Icon(Icons.local_fire_department, color: n.triggered ? cs.error : cs.onSurfaceVariant, size: 28),
                const SizedBox(width: 12),
                Expanded(child: Text('Thermal Alarm', style: Theme.of(context).textTheme.titleMedium)),
                Switch(value: armed, onChanged: n.online ? (v) => _set(Dev.alarm, 'Power', v) : null),
              ]),
              const SizedBox(height: 4),
              Text(
                'Triggers above 35 °C or 80 % RH and clears below 34 °C and 78 %. '
                'Short-press the device button to silence the buzzer.',
                style: TextStyle(color: cs.onSurfaceVariant),
              ),
              const SizedBox(height: 12),
              OutlinedButton.icon(
                onPressed: n.online && !testing ? () => _set(Dev.alarm, 'Test Buzzer', true) : null,
                icon: const Icon(Icons.volume_up),
                label: Text(testing ? 'Buzzer test running (3 s)…' : 'Test buzzer'),
              ),
            ]),
          ),
        ),
        const SizedBox(height: 12),

        // ---------------- device info
        Card(
          child: Padding(
            padding: const EdgeInsets.all(16),
            child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
              Text('Device', style: Theme.of(context).textTheme.titleMedium),
              const SizedBox(height: 8),
              _InfoRow('Node ID', n.id),
              _InfoRow('Type', n.type.isEmpty ? '--' : n.type),
              _InfoRow('Firmware', 'v${n.fwVersion} (OTA via RainMaker dashboard)'),
              _InfoRow('Connection', n.online ? 'Online' : 'Offline'),
              _InfoRow('Last update',
                  _lastUpdate == null ? '--' : TimeOfDay.fromDateTime(_lastUpdate!).format(context)),
            ]),
          ),
        ),
      ],
    );
  }
}

// ============================================================ widgets
class _OnlineChip extends StatelessWidget {
  final bool online;
  const _OnlineChip({required this.online});

  @override
  Widget build(BuildContext context) => Padding(
        padding: const EdgeInsets.only(right: 4),
        child: Row(mainAxisSize: MainAxisSize.min, children: [
          Icon(Icons.circle, size: 10, color: online ? Colors.green : Colors.grey),
          const SizedBox(width: 4),
          Text(online ? 'Online' : 'Offline', style: const TextStyle(fontSize: 13)),
        ]),
      );
}

class _Banner extends StatelessWidget {
  final IconData icon;
  final Color color;
  final String title;
  final String subtitle;
  const _Banner({required this.icon, required this.color, required this.title, required this.subtitle});

  @override
  Widget build(BuildContext context) => Container(
        margin: const EdgeInsets.only(bottom: 12),
        padding: const EdgeInsets.all(16),
        decoration: BoxDecoration(color: color, borderRadius: BorderRadius.circular(16)),
        child: Row(children: [
          Icon(icon, color: Colors.white, size: 32),
          const SizedBox(width: 16),
          Expanded(
            child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
              Text(title,
                  style: const TextStyle(color: Colors.white, fontSize: 18, fontWeight: FontWeight.w700)),
              const SizedBox(height: 2),
              Text(subtitle, style: const TextStyle(color: Colors.white)),
            ]),
          ),
        ]),
      );
}

class _AlarmBanner extends StatelessWidget {
  final String status;
  final bool armed;
  const _AlarmBanner({required this.status, required this.armed});

  @override
  Widget build(BuildContext context) {
    if (status.startsWith('TRIGGERED')) {
      return const _Banner(
        icon: Icons.warning_amber,
        color: Color(0xFFE8251A),
        title: 'THERMAL ALARM TRIGGERED',
        subtitle: 'Temperature or humidity above the limit. Buzzer active on the device.',
      );
    }
    return _Banner(
      icon: armed ? Icons.verified_user : Icons.shield_outlined,
      color: armed ? const Color(0xFF1240E0) : Colors.blueGrey,
      title: armed ? 'Alarm armed' : 'Alarm disarmed',
      subtitle: armed ? 'Room conditions normal' : 'No buzzer or alerts while disarmed',
    );
  }
}

class _MetricTile extends StatelessWidget {
  final IconData icon;
  final String label;
  final String value;
  final String unit;
  final double fraction;
  final bool alert;
  final String footnote;
  const _MetricTile({
    required this.icon,
    required this.label,
    required this.value,
    required this.unit,
    required this.fraction,
    required this.alert,
    required this.footnote,
  });

  @override
  Widget build(BuildContext context) {
    final cs = Theme.of(context).colorScheme;
    final color = alert ? cs.error : cs.primary;
    return Card(
      child: Padding(
        padding: const EdgeInsets.all(12),
        child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
          Row(children: [
            Icon(icon, size: 18, color: color),
            const SizedBox(width: 4),
            Flexible(child: Text(label, overflow: TextOverflow.ellipsis, style: const TextStyle(fontSize: 13))),
          ]),
          const SizedBox(height: 8),
          FittedBox(
            fit: BoxFit.scaleDown,
            alignment: Alignment.centerLeft,
            child: Text.rich(TextSpan(children: [
              TextSpan(
                  text: value,
                  style: TextStyle(fontSize: 28, fontWeight: FontWeight.w700, color: alert ? cs.error : null)),
              TextSpan(text: ' $unit', style: const TextStyle(fontSize: 14)),
            ])),
          ),
          const SizedBox(height: 8),
          LinearProgressIndicator(
            value: fraction.clamp(0.0, 1.0),
            color: color,
            minHeight: 6,
            borderRadius: BorderRadius.circular(3),
          ),
          const SizedBox(height: 6),
          Text(footnote, style: TextStyle(fontSize: 12, color: cs.onSurfaceVariant)),
        ]),
      ),
    );
  }
}

class _InfoRow extends StatelessWidget {
  final String label;
  final String value;
  const _InfoRow(this.label, this.value);

  @override
  Widget build(BuildContext context) => Padding(
        padding: const EdgeInsets.symmetric(vertical: 3),
        child: Row(crossAxisAlignment: CrossAxisAlignment.start, children: [
          SizedBox(
              width: 100,
              child: Text(label, style: TextStyle(color: Theme.of(context).colorScheme.onSurfaceVariant))),
          Expanded(child: SelectableText(value)),
        ]),
      );
}

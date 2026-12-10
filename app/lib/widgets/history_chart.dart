// history_chart.dart - temperature, humidity and ambient light over the last 10 minutes

import 'package:fl_chart/fl_chart.dart';
import 'package:flutter/material.dart';

import '../models.dart';

class HistoryChart extends StatelessWidget {
  final List<Sample> samples;
  const HistoryChart({super.key, required this.samples});

  static const _tempColor = Color(0xFFE8251A);
  static const _humColor = Color(0xFF1240E0);
  static const _lightColor = Color(0xFFF2A900);

  @override
  Widget build(BuildContext context) {
    if (samples.length < 2) {
      return const Center(child: Text('Collecting data…'));
    }
    final t0 = samples.first.t;
    double x(Sample s) => s.t.difference(t0).inSeconds / 60.0; // minutes

    List<FlSpot> spots(double? Function(Sample) pick) => [
          for (final s in samples)
            if (pick(s) != null) FlSpot(x(s), pick(s)!.clamp(0, 100).toDouble()),
        ];

    LineChartBarData line(List<FlSpot> pts, Color c) => LineChartBarData(
          spots: pts,
          isCurved: true,
          preventCurveOverShooting: true,
          color: c,
          barWidth: 2.5,
          dotData: const FlDotData(show: false),
        );

    final grid = Theme.of(context).colorScheme.outlineVariant;
    return Column(children: [
      Expanded(
        child: LineChart(
          LineChartData(
            minY: 0,
            maxY: 100,
            minX: 0,
            maxX: x(samples.last) < 1 ? 1 : x(samples.last),
            lineBarsData: [
              line(spots((s) => s.temp), _tempColor),
              line(spots((s) => s.hum), _humColor),
              line(spots((s) => s.light), _lightColor),
            ],
            gridData: FlGridData(
              drawVerticalLine: false,
              horizontalInterval: 25,
              getDrawingHorizontalLine: (_) => FlLine(color: grid, strokeWidth: 1),
            ),
            borderData: FlBorderData(show: false),
            titlesData: FlTitlesData(
              topTitles: const AxisTitles(sideTitles: SideTitles(showTitles: false)),
              rightTitles: const AxisTitles(sideTitles: SideTitles(showTitles: false)),
              leftTitles: AxisTitles(
                sideTitles: SideTitles(
                  showTitles: true,
                  reservedSize: 32,
                  interval: 25,
                  getTitlesWidget: (v, meta) => Text(v.toInt().toString(), style: const TextStyle(fontSize: 11)),
                ),
              ),
              bottomTitles: AxisTitles(
                sideTitles: SideTitles(
                  showTitles: true,
                  reservedSize: 22,
                  interval: 2,
                  getTitlesWidget: (v, meta) =>
                      Text('${v.toInt()} min', style: const TextStyle(fontSize: 11)),
                ),
              ),
            ),
          ),
        ),
      ),
      const SizedBox(height: 8),
      const Wrap(spacing: 16, children: [
        _Legend(color: _tempColor, text: 'Temperature °C'),
        _Legend(color: _humColor, text: 'Humidity %'),
        _Legend(color: _lightColor, text: 'Ambient light %'),
      ]),
    ]);
  }
}

class _Legend extends StatelessWidget {
  final Color color;
  final String text;
  const _Legend({required this.color, required this.text});

  @override
  Widget build(BuildContext context) => Row(mainAxisSize: MainAxisSize.min, children: [
        Container(width: 12, height: 3, color: color),
        const SizedBox(width: 6),
        Text(text, style: const TextStyle(fontSize: 12)),
      ]);
}

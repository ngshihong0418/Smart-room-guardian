// main.dart - Smart Room Guardian companion app (EGB 4143 RTES IoT Project 2 bonus)

import 'package:flutter/material.dart';

import 'rainmaker_api.dart';
import 'screens/dashboard_screen.dart';
import 'screens/login_screen.dart';

Future<void> main() async {
  WidgetsFlutterBinding.ensureInitialized();
  await RainMakerApi.instance.load();
  runApp(const SmartRoomApp());
}

class SmartRoomApp extends StatelessWidget {
  const SmartRoomApp({super.key});

  static const Color brand = Color(0xFF1240E0);

  @override
  Widget build(BuildContext context) {
    ThemeData theme(Brightness b) => ThemeData(
          useMaterial3: true,
          colorScheme: ColorScheme.fromSeed(seedColor: brand, brightness: b),
        );
    return MaterialApp(
      title: 'Smart Room Guardian',
      debugShowCheckedModeBanner: false,
      theme: theme(Brightness.light),
      darkTheme: theme(Brightness.dark),
      home: RainMakerApi.instance.isLoggedIn ? const DashboardScreen() : const LoginScreen(),
    );
  }
}

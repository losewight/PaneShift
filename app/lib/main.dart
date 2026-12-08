// Compatibility across Flutter 3.47 (local) and 3.50+ (CI deprecates flutter/material.dart in favor of material_ui).
// ignore: deprecated_member_use
import 'package:flutter/material.dart';
import 'package:paneshift/ui/home_page.dart';

void main() {
  runApp(const PaneShiftApp());
}

class PaneShiftApp extends StatelessWidget {
  const PaneShiftApp({super.key, this.autoStart = false});

  final bool autoStart;

  @override
  Widget build(BuildContext context) {
    return MaterialApp(
      title: 'PaneShift',
      debugShowCheckedModeBanner: false,
      theme: ThemeData(
        colorScheme: ColorScheme.fromSeed(
          seedColor: Colors.teal,
          brightness: Brightness.dark,
        ),
        useMaterial3: true,
      ),
      home: HomePage(autoStart: autoStart),
    );
  }
}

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

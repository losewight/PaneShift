import 'package:flutter_test/flutter_test.dart';
import 'package:paneshift/main.dart';

void main() {
  testWidgets('PaneShiftApp renders Phase 0 console shell', (
    WidgetTester tester,
  ) async {
    await tester.pumpWidget(const PaneShiftApp(autoStart: false));

    expect(find.text('PaneShift Phase 0 Console (Zero FFI)'), findsOneWidget);
    expect(find.text('启动并鉴权连接'), findsOneWidget);
    expect(find.text('阻塞 Dart 主线程 500ms'), findsOneWidget);
  });
}

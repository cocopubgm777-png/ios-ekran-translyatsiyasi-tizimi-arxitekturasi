import ReplayKit
import SwiftUI

@main
struct MirrorHostApp: App {
    var body: some Scene {
        WindowGroup { ContentView() }
    }
}

struct ContentView: View {
    var body: some View {
        VStack(spacing: 24) {
            Text("iPhone Mirror")
                .font(.largeTitle.bold())

            VStack(alignment: .leading, spacing: 10) {
                Text("1. iPhone'ni kompyuterga USB kabel bilan ulang.")
                Text("2. Kompyuterda iphone-mirror.exe ni ishga tushiring.")
                Text("3. Pastdagi tugmani bosing, \u{201C}MirrorBroadcast\u{201D}ni tanlab, \u{201C}Start Broadcast\u{201D}ni bosing.")
                Text("To'xtatish: ekran tepasidagi qizil belgini bosing.")
                    .foregroundStyle(.secondary)
            }
            .font(.body)
            .frame(maxWidth: .infinity, alignment: .leading)

            BroadcastButton()
                .frame(width: 80, height: 80)
                .background(Circle().fill(Color.accentColor.opacity(0.15)))
        }
        .padding(24)
    }
}

/// The system broadcast picker; it is the only way to start a
/// screen broadcast of the whole phone.
struct BroadcastButton: UIViewRepresentable {
    func makeUIView(context: Context) -> RPSystemBroadcastPickerView {
        let picker = RPSystemBroadcastPickerView(frame: CGRect(x: 0, y: 0, width: 80, height: 80))
        picker.showsMicrophoneButton = false
        if let id = Bundle.main.bundleIdentifier {
            picker.preferredExtension = id + ".broadcast"
        }
        return picker
    }

    func updateUIView(_ uiView: RPSystemBroadcastPickerView, context: Context) {}
}

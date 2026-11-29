import SwiftUI

@main
struct CineviewApp: App {
    var body: some Scene {
        WindowGroup {
            CineviewWebViewRepresentable()
                .ignoresSafeArea()
                .preferredColorScheme(.dark)
        }
    }
}

struct CineviewWebViewRepresentable: UIViewControllerRepresentable {
    func makeUIViewController(context: Context) -> ViewController {
        return ViewController()
    }

    func updateUIViewController(_ uiViewController: ViewController, context: Context) {}
}

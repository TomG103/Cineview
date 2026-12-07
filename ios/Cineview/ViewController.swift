import AVFoundation
import Photos
import UIKit
import WebKit

final class ViewController: UIViewController, WKUIDelegate, WKNavigationDelegate, WKScriptMessageHandler {
    private var webView: WKWebView!

    override var prefersStatusBarHidden: Bool { true }
    override var prefersHomeIndicatorAutoHidden: Bool { true }
    override var preferredScreenEdgesDeferringSystemGestures: UIRectEdge { .all }

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = UIColor(red: 0.024, green: 0.031, blue: 0.047, alpha: 1.0)

        let config = WKWebViewConfiguration()
        config.allowsInlineMediaPlayback = true
        config.mediaTypesRequiringUserActionForPlayback = []

        let contentController = WKUserContentController()
        contentController.add(self, name: "cineview")

        let bridgeScript = """
        window.CineviewNative = {
          getDeviceName: function() { return "\(UIDevice.current.model) (\(UIDevice.current.systemName) \(UIDevice.current.systemVersion))"; },
          getCameraListJson: function() { return \(escapedCameraMetadataJson()); },
          getSafeInsetsJson: function() { return \(escapedSafeInsetsJson()); }
        };
        """
        contentController.addUserScript(WKUserScript(source: bridgeScript, injectionTime: .atDocumentStart, forMainFrameOnly: true))
        config.userContentController = contentController

        webView = WKWebView(frame: view.bounds, configuration: config)
        webView.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        webView.isOpaque = false
        webView.backgroundColor = view.backgroundColor
        webView.scrollView.bounces = false
        webView.scrollView.contentInsetAdjustmentBehavior = .never
        webView.uiDelegate = self
        webView.navigationDelegate = self
        view.addSubview(webView)

        AVCaptureDevice.requestAccess(for: .video) { _ in
            DispatchQueue.main.async {
                if let url = Bundle.main.url(forResource: "index", withExtension: "html", subdirectory: "www") {
                    self.webView.loadFileURL(url, allowingReadAccessTo: url.deletingLastPathComponent())
                }
            }
        }
    }

    override func viewDidAppear(_ animated: Bool) {
        super.viewDidAppear(animated)
        setNeedsUpdateOfScreenEdgesDeferringSystemGestures()
        setNeedsUpdateOfHomeIndicatorAutoHidden()
        pushSafeInsetsToWeb()
    }

    override func viewSafeAreaInsetsDidChange() {
        super.viewSafeAreaInsetsDidChange()
        pushSafeInsetsToWeb()
    }

    private func pushSafeInsetsToWeb() {
        let i = view.safeAreaInsets
        let js = String(
            format: "window.CineviewApplySafeInsets && window.CineviewApplySafeInsets(%.1f, %.1f, %.1f, %.1f);",
            Double(i.top), Double(i.right), Double(i.bottom), Double(i.left)
        )
        webView?.evaluateJavaScript(js, completionHandler: nil)
    }

    private func escapedSafeInsetsJson() -> String {
        let i = view.safeAreaInsets
        let dict: [String: Double] = [
            "top": Double(i.top),
            "right": Double(i.right),
            "bottom": Double(i.bottom),
            "left": Double(i.left),
        ]
        guard let data = try? JSONSerialization.data(withJSONObject: dict),
              let jsonStr = String(data: data, encoding: .utf8) else {
            return "\"{\\\"top\\\":0,\\\"right\\\":0,\\\"bottom\\\":0,\\\"left\\\":0}\""
        }
        let escaped = jsonStr
            .replacingOccurrences(of: "\\", with: "\\\\")
            .replacingOccurrences(of: "\"", with: "\\\"")
        return "\"\(escaped)\""
    }

    private func escapedCameraMetadataJson() -> String {
        let types: [AVCaptureDevice.DeviceType] = [
            .builtInUltraWideCamera,
            .builtInWideAngleCamera,
            .builtInTelephotoCamera,
        ]
        let session = AVCaptureDevice.DiscoverySession(deviceTypes: types, mediaType: .video, position: .back)
        var arr: [[String: Any]] = []
        for dev in session.devices {
            let fov = Double(dev.activeFormat.videoFieldOfView)
            let rad = fov * .pi / 180.0
            let eq35 = rad > 0.05 ? (36.0 / (2.0 * tan(rad / 2.0))) : 24.0
            arr.append([
                "id": dev.uniqueID,
                "label": dev.localizedName,
                "equiv35mm": eq35,
            ])
        }
        guard let data = try? JSONSerialization.data(withJSONObject: arr),
              let jsonStr = String(data: data, encoding: .utf8) else {
            return "\"[]\""
        }
        let escaped = jsonStr
            .replacingOccurrences(of: "\\", with: "\\\\")
            .replacingOccurrences(of: "\"", with: "\\\"")
        return "\"\(escaped)\""
    }

    func webView(
        _ webView: WKWebView,
        decidePolicyFor navigationAction: WKNavigationAction,
        decisionHandler: @escaping (WKNavigationActionPolicy) -> Void
    ) {
        guard let url = navigationAction.request.url else {
            decisionHandler(.cancel)
            return
        }
        let bundleWWW = Bundle.main.resourceURL?.appendingPathComponent("www", isDirectory: true).standardizedFileURL
        if url.isFileURL,
           let allowedRoot = bundleWWW?.path,
           url.standardizedFileURL.path.hasPrefix(allowedRoot) {
            decisionHandler(.allow)
        } else {
            decisionHandler(.cancel)
        }
    }

    @available(iOS 15.0, *)
    func webView(
        _ webView: WKWebView,
        requestMediaCapturePermissionFor origin: WKSecurityOrigin,
        initiatedByFrame frame: WKFrameInfo,
        type: WKMediaCaptureType,
        decisionHandler: @escaping (WKPermissionDecision) -> Void
    ) {
        if frame.isMainFrame && type == .camera && (origin.protocol == "file" || origin.host.isEmpty) {
            decisionHandler(.grant)
        } else {
            decisionHandler(.deny)
        }
    }

    func userContentController(_ userContentController: WKUserContentController, didReceive message: WKScriptMessage) {
        guard message.frameInfo.isMainFrame,
              let body = message.body as? [String: Any],
              let action = body["action"] as? String,
              action == "savePhoto",
              let dataUrl = body["dataUrl"] as? String,
              dataUrl.utf8.count <= 32 * 1024 * 1024 else { return }

        let base64 = dataUrl.components(separatedBy: ",").last ?? dataUrl
        guard let imgData = Data(base64Encoded: base64),
              let image = UIImage(data: imgData) else { return }

        PHPhotoLibrary.requestAuthorization(for: .addOnly) { status in
            guard status == .authorized || status == .limited else { return }
            PHPhotoLibrary.shared().performChanges({
                PHAssetChangeRequest.creationRequestForAsset(from: image)
            })
        }
    }
}

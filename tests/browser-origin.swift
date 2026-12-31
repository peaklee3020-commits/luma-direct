// Invoked by the Rust HTTPS tests with idle and occupied hosts. Use the
// actual WebKit networking stack, not a mock fetch or the user's browser.
import AppKit
import Security
import WebKit

struct Fixture: Decodable {
    let port: UInt16
    let token: String
    let certificate: [UInt8]
    let busy: Bool
}

final class Navigation: NSObject, WKNavigationDelegate {
    let fixture: Fixture
    var loaded = false
    init(_ fixture: Fixture) { self.fixture = fixture }

    func webView(
        _ view: WKWebView, didReceive challenge: URLAuthenticationChallenge,
        completionHandler: @escaping (URLSession.AuthChallengeDisposition, URLCredential?) -> Void
    ) {
        let site = challenge.protectionSpace
        guard site.host == "127.0.0.1", site.port == Int(fixture.port),
            site.authenticationMethod == NSURLAuthenticationMethodServerTrust,
            let trust = site.serverTrust, let chain = SecTrustCopyCertificateChain(trust) as? [SecCertificate],
            let leaf = chain.first, (SecCertificateCopyData(leaf) as Data) == Data(fixture.certificate)
        else {
            completionHandler(.cancelAuthenticationChallenge, nil)
            return
        }
        completionHandler(.useCredential, URLCredential(trust: trust))
    }

    func webView(_ view: WKWebView, didFinish navigation: WKNavigation!) { loaded = true }
}

let input = FileHandle.standardInput.readDataToEndOfFile()
let fixture = try JSONDecoder().decode(Fixture.self, from: input)
guard fixture.port > 0, fixture.token.range(of: "^[0-9a-f]{64}$", options: .regularExpression) != nil
else { exit(1) }

NSApplication.shared.setActivationPolicy(.prohibited)
let config = WKWebViewConfiguration()
config.websiteDataStore = .nonPersistent()
let web = WKWebView(frame: CGRect(x: 0, y: 0, width: 390, height: 844), configuration: config)
let navigation = Navigation(fixture)
web.navigationDelegate = navigation
let url = URL(string: "https://127.0.0.1:\(fixture.port)/#\(fixture.token)")!
web.load(URLRequest(url: url))

var result = ""
var checking = false
let deadline = Date().addingTimeInterval(12)
while result.isEmpty && Date() < deadline {
    _ = RunLoop.current.run(mode: .default, before: Date().addingTimeInterval(0.03))
    if !navigation.loaded || checking { continue }
    checking = true
    web.evaluateJavaScript("""
        (() => {
            const indicator = document.querySelector('#indicator');
            if (indicator.classList.contains('error')) return 'error';
            const waiting = indicator.classList.contains('busy');
            if (!waiting && !indicator.classList.contains('ok')) return '';
            const quality = document.querySelector('#qualitySelect');
            const connect = document.querySelector('#connect');
            if (location.hash || !document.querySelector('#viewer').hidden ||
                document.querySelector('#options').hidden || !quality.offsetWidth ||
                !connect.offsetWidth || connect.disabled !== waiting) return 'unexpected';
            const options = [...quality.options].filter(item => !item.disabled).map(item => item.value);
            if (!['1920','2560','3840'].every(size => options.includes(size))) return 'quality';
            return waiting ? 'waiting' : 'ready';
        })()
        """) { value, _ in
        result = value as? String ?? "error"
        checking = false
    }
}
guard result == (fixture.busy ? "waiting" : "ready") else {
    fputs("WebKit did not show the expected verified page (\(result))\n", stderr)
    exit(1)
}

// From the repository root, run: swift tests/browser-webkit.swift
// Offline WebKit layout check. The real Chrome suite covers the network,
// native touch dispatch and the receiving ends of the input channel.
import AppKit
import Foundation
import WebKit

func fail(_ message: String) -> Never {
    fputs("FAIL " + message + "\n", stderr)
    exit(1)
}
func file(_ name: String) throws -> String {
    try String(contentsOfFile: "core/src/browser/client/" + name, encoding: .utf8)
}
let css = try file("app.css") + "\n" + file("controls.css")
// Keep the WKWebView offscreen and replace only the session entry point.
let setup = """
    Object.defineProperty(document,'hidden',{get:()=>false});
    Object.defineProperties(video,{videoWidth:{value:1920},videoHeight:{value:1080}});
    active={ready:true,paused:false,readOnly:false,dc:{readyState:"open",bufferedAmount:0,send:()=>{}}};
    view.hidden=false;
    view.classList.remove('waiting');
    mouse.access(true);
    window.keyboardFixture=(mac)=>{deck.access(true,mac); layout();};
    window.keyboardFixture(true);
    """
let original = try file("app.js")
guard original.contains("\nidentify();\n})();") else { fail("Client entry changed") }
let app = original.replacingOccurrences(of: "\nidentify();\n})();", with: "\n" + setup + "\n})();")
let js = (try ["gestures.js", "mouse.js", "controls.js", "detail.js", "paths.js"].map(file) + [app]).joined(
    separator: "\n;\n")
let page = try file("index.html")
    .replacingOccurrences(of: "<link rel=\"stylesheet\" href=\"/app.css\">", with: "<style>" + css + "</style>")
    .replacingOccurrences(
        of: "<script defer src=\"/app.js\"></script>",
        with: "<script>onerror=(s,u,l)=>window.fault=s+' '+l</script>"
    )
    .replacingOccurrences(of: "</body>", with: "<script>" + js + "</script></body>")
let program = NSApplication.shared
program.setActivationPolicy(.prohibited)
let config = WKWebViewConfiguration()
config.websiteDataStore = .nonPersistent()
let web = WKWebView(frame: CGRect(x: 0, y: 0, width: 806, height: 372), configuration: config)
web.loadHTMLString(page, baseURL: nil)
func tick(_ seconds: TimeInterval) {
    let end = Date().addingTimeInterval(seconds)
    while Date() < end { RunLoop.current.run(mode: .default, before: end) }
}
func evalJS(_ code: String) -> String {
    var done = false
    var result = ""
    web.evaluateJavaScript(code) { val, err in
        if let err = err { fail(String(describing: err)) }
        result = String(describing: val ?? "-")
        done = true
    }
    let end = Date().addingTimeInterval(5)
    while !done && Date() < end { tick(0.015) }
    if !done { fail("WebKit timeout") }
    return result
}
let end = Date().addingTimeInterval(10)
while web.isLoading && Date() < end { tick(0.03) }
tick(0.2)
let loaded = evalJS("window.fault||typeof window.keyboardFixture")
if loaded != "function" { fail("WebKit load " + loaded) }
var sizes = [
    (806, 372), (844, 390), (390, 844), (932, 430), (568, 320), (320, 568),
    (1024, 768), (740, 360), (667, 375), (1280, 800), (760, 360), (768, 1024),
    (560, 340), (600, 390), (1024, 640), (1151, 720), (806, 372),
]
if CommandLine.arguments.contains("--sweep") {
    // Include both sides of the nav, keyboard and mouse breakpoints.
    let widths = [
        320, 349, 368, 376, 388, 389, 390, 421, 430, 488, 500, 540, 541, 544, 557, 559, 560, 562, 567, 576,
        640, 653, 667, 685, 693, 720, 721, 730, 754, 759, 760, 761, 765, 795, 800, 806, 844, 846, 847, 920,
        945, 960, 985, 990, 991, 1000, 1019, 1039, 1040, 1041, 1090, 1149, 1150, 1151, 1280, 1366, 1792, 1920,
    ]
    for w in widths {
        for (aspect, minimumHeight) in [(0.51, 320), (0.75, 360), (1.67, 568)] {
            let h = max(minimumHeight, Int(Double(w) * aspect))
            if h <= 1400 { sizes.append((w, h)) }
        }
    }
}
let script = """
    (()=>{
        const $=s=>document.querySelector(s), rect=s=>$(s).getBoundingClientRect();
        const keys=$('#deck'), handle=$('#moveDeck'), toggle=$('#keyboard');
        const movie=()=>JSON.stringify(['#picture','#pointer','#surface','#mousePanel'].map(s=>{
            const r=rect(s);return [r.x,r.y,r.width,r.height]
        }));
        function bounds(){
            const kb=rect('.deck-inner');
            if(kb.x<-.75||kb.y<-.75||kb.right>innerWidth+.75||kb.bottom>innerHeight+.75) return 'out of window '+JSON.stringify(kb);
            for(const b of document.querySelectorAll('#viewer button')) {
                const r=b.getBoundingClientRect();
                if(!r.width||!r.height)continue;
                if(r.x<-.75||r.y<-.75||r.right>innerWidth+.75||r.bottom>innerHeight+.75)
                    return 'bounds '+(b.id||b.dataset.key);
                if (b.dataset.key && b.scrollWidth>b.clientWidth+1) return 'label '+b.dataset.key+' '+b.scrollWidth+'/'+b.clientWidth;
            }
            if(innerWidth>innerHeight){
                const view=rect('#surface');
                if(kb.y<view.y-.75||kb.bottom>view.bottom+.75)return 'obstructed';
                if(rect('#moveDeck').width<24)return 'grip';
            } else if(kb.y<rect('#surface').bottom-.75) return 'portrait overlap';
            return '';
        }
        if(!window.keyboardFixture || window.fault) return 'fixture failed';
        const landscape=innerWidth>innerHeight;
        const issues=[];
        window.keyboardFixture(mac);
        if(!keys.hidden)issues.push(bounds());
        if(!keys.hidden)$('#hideDeck').click();
        const before=movie();
        toggle.click();
        if(keys.hidden || rect('#picture').width<100) return 'open failed';
        if(keys.dataset.platform!==(mac?'mac':'win'))return 'wrong platform';
        if(landscape&&movie()!==before)return 'resized at open '+movie()+' != '+before;
        issues.push(bounds());
        for(const b of document.querySelectorAll('#layers button')){
            b.click();issues.push(bounds());
        }
        if(landscape){
            const origin=rect('.deck-inner').top;
            handle.click();
            if(Math.abs(rect('.deck-inner').top-origin)<30)issues.push('flip failed');
            issues.push(bounds());
            // Place the keyboard at either extreme before rotation.
            // Untrusted synthetic events have no OS pointer to capture.
            handle.setPointerCapture=()=>{};
            const pointer=(type,x,y)=>handle.dispatchEvent(new PointerEvent(type,{clientX:x,clientY:y,
                  pointerId:1,isPrimary:true,pointerType:'touch',button:0,bubbles:true,cancelable:true}));
            const grip=rect('#moveDeck');
            const x=grip.left+grip.width/2,y=grip.top+grip.height/2;
            pointer('pointerdown',x,y);
            pointer('pointermove',mac?innerWidth:1,mac?1:innerHeight-1);
            pointer('pointerup',mac?innerWidth:1,mac?1:innerHeight-1);
            issues.push(bounds());
            if(movie()!==before)return 'moved at flip';
        }
        $('#hideDeck').click();
        if(!keys.hidden||movie()!==before)return 'close geometry '+movie()+' != '+before;
        toggle.click();
        return issues.filter(Boolean).join(', ')||'OK';
    })()
    """
var failures = 0
for mac in [true, false] {
    for (w, h) in sizes {
        web.frame = CGRect(x: 0, y: 0, width: w, height: h)
        tick(0.09)
        let actual = evalJS("[innerWidth,innerHeight].join('x')")
        let result = evalJS("{const mac=" + (mac ? "true" : "false") + ";" + script + "}")
        if result != "OK" || actual != String(w) + "x" + String(h) {
            print(mac ? "mac" : "win", w, h, actual, result)
            failures += 1
        }
    }
}
if failures > 0 { fail("WebKit layout checks failed: " + String(failures)) }
print(
    "PASS WebKit floating keyboard, edges, orientation and viewport geometry in both layouts,", sizes.count * 2,
    "checks")

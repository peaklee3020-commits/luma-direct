// No network, user preferences, clipboard, or desktop access. The dashboard
// consumes explicit device rows and transfer counters from its host window.
#define LUMA_UI_TEST 1
#include "../native/shared/dashboard.hpp"
#include "../native/shared/web-ui.hpp"
#include <cassert>
#include <cstdio>
using namespace luma;
using namespace luma::ui;
int main() {
    assert(networkPreference(false, false) == 0);
    assert(networkPreference(false, true) == LD_UDP_ONLY);
    assert(networkPreference(true, false) == LD_TCP_ONLY);
    assert(networkPreference(true, true) == LD_TCP_ONLY);
    for (unsigned i = 0; i < std::size(networkModes); ++i) {
        auto mode = networkModes[i];
        assert(networkIndex(mode.flags | LD_FILES | LD_MAP) == i);
        assert(networkMode(mode.flags | LD_VIEW_ONLY).flags == mode.flags);
    }
    for (const auto& profile : profiles) {
        assert(!desktopColorRequested(profile, false, false));
        assert(!desktopColorRequested(profile, false, true));
        assert(desktopColorRequested(profile, true, false) == (profile.fps <= 60));
        assert(desktopColorRequested(profile, true, true) ==
               (profile.fps <= 60 && profile.maxEdge >= 2560));
    }
    LDStats web{};
    assert(std::string(transportLabel(1)) == "UDP" && std::string(transportLabel(2)) == "TCP");
    web.transport = 3;
    web.rejoins = 1;
    assert(recoveryNotice(web, true, true) == "已恢复 WebRTC 连接");
    {
        const std::string original = "100.90.12.35 · 组网地址 · UDP / QUIC";
        LDStats s{};
        s.transport = 1;
        s.netbird = 2;
        assert(routeCaption(s, original) == original && routeDetails(s) == "NetBird 中继");
        s.routes = 1;
        assert(routeDetails(s).find("自动选路") != std::string::npos);
        assert(routeDetails(s).find("RTT") == std::string::npos);
        s.routes = 2;
        s.route = 1;
        s.switches = 1;
        s.origin_rtt_us = 12649;
        s.route_rtt_us = 540;
        auto caption = routeCaption(s, original);
        auto detail = routeDetails(s);
        assert(caption.find("局域网直连 · 自动选路") != std::string::npos);
        assert(caption.find("100.90.") == std::string::npos && caption.find("UDP") != std::string::npos);
        assert(detail.find("NetBird") == std::string::npos && detail.find("原路 RTT 12.6 ms") != std::string::npos);
        assert(detail.find("当前 RTT 0.5 ms") != std::string::npos);
        assert(detail.find("切换 1 次") != std::string::npos);
        s.route = 2;
        s.origin_rtt_us = 0;
        s.route_rtt_us = 4;
        s.netbird = 1;
        assert(routeCaption(s, original).find("组网直连") != std::string::npos);
        assert(routeDetails(s).find("NetBird") == std::string::npos);
        assert(routeDetails(s).find("原路 RTT") == std::string::npos);
        assert(routeDetails(s).find("<0.1 ms") != std::string::npos);
        s.route = 3;
        assert(routeCaption(s, original).find("公网直连 · Luma 自动打洞") != std::string::npos);
        assert(routeDetails(s).find("NetBird") == std::string::npos);
        s.transport = 2;
        s.route = 4;
        s.path_rtt_ms = 16;
        assert(routeCaption(s, original) == "TCP 兜底");
        assert(std::string(transportLabel(s.transport, s.route)) == "TCP 兜底");
        assert(routeDetails(s).find("TCP 兜底") == 0 && routeDetails(s).find("NetBird") == std::string::npos);
        assert(routeDetails(s).find("当前 RTT") != std::string::npos);
        assert(std::string(pathRttLabel(s)) == "QUIC 数据包往返");
        s.route = 0;
        assert(!*pathRttLabel(s));
        assert(std::string(transportLabel(s.transport, s.route)) == "TCP");
        s.route = 5;
        s.transport = 1;
        assert(routeCaption(s, original) == "组网中继 · UDP");
        assert(routeDetails(s).find("组网中继") == 0 && routeDetails(s).find("直连") == std::string::npos);
        assert(routeDetails(s).find("NetBird") == std::string::npos);
        assert(std::string(pathRttLabel(s)) == "QUIC 往返");
        s.route = 0;
        assert(routeCaption(s, original) == original && routeDetails(s).find("NetBird P2P") != std::string::npos);
        assert(routeDetails(s).find("打洞") == std::string::npos);
        s.transport = 3;
        s.route = 4;
        assert(routeDetails(s).empty() && routeCaption(s, "WebRTC") == "WebRTC");
        assert(!*pathRttLabel(s) && std::string(transportLabel(s.transport, s.route)) == "WebRTC");
        puts("PASS automatic route labels, measured RTT and return to the original transport");
    }
    LDStats opening{};
    opening.modern = 1;
    opening.first_percent = 41;
    assert(recoveryNotice(opening, false, false) == "正在接收首帧  ·  41%");
    assert(recoveryNotice(opening, true, false) == "正在发送首帧  ·  41%");
    opening.silence_ms = 2000;
    assert(recoveryNotice(opening, false, false).find("无响应") != std::string::npos);
    assert(browserFeedback(web, true).find("0 FPS") == std::string::npos);
    web.viewer_work_us = 2350;
    web.viewer_decoded = 50;
    web.viewer_fps = 48;
    auto monitor = browserFeedback(web, false);
    assert(monitor.find("显示 48 FPS") != std::string::npos &&
           monitor.find("解码 50 FPS") != std::string::npos);
    assert(monitor.find("平均解码 2.4 ms") != std::string::npos);
    Directory devices;
    auto mac = localItem({0xc0a80124, 3245, LD_MAC, 0});
    auto windows = localItem({0xc0a80125, 8571, LD_WINDOWS, LD_TCP_ONLY | LD_VIEW_ONLY});
    auto vpn = overlayItem({"100.90.12.35", "Studio", 1, 1});
    auto relay = overlayItem({"100.90.12.38", "dev", 2, 0});
    // The connected peer can be a controller that never enabled sharing.
    // Merge only for the life of the session, without granting trust or
    // replacing its actual discovery / heartbeat evidence.
    {
        Directory d;
        const auto peer = "100.90.12.35";
        const auto other = "192.168.1.36";
        d.setConnections("100.90.12.35 · VPN · UDP / QUIC", "");
        d.refresh({mac, vpn}, {}, {peer}, {});
        assert(d.total() == 2 && d.at(0)->source.ip == peer && d.at(0)->incoming && !d.at(0)->outgoing &&
               d.at(0)->connected() && d.at(0)->status() == "已连接");
        assert(d.at(0)->source.label == vpn.label && d.at(0)->trusted && d.online() == 1 &&
               !d.at(0)->source.authenticated);
        d.filter(Filter::Online, "");
        assert(d.count() == 1);
        d.setConnections("WebRTC · #4 浏览器 · 预览 · 100.90.12.35", "192.168.1.36:49327");
        d.refresh({}, {other}, {}, {});
        assert(d.total() == 2 && d.online() == 2 && d.count() == 2 && d.find(peer)->incoming &&
               !d.find(peer)->recent && !d.find(peer)->trusted && d.find(other)->outgoing);
        d.setConnections("::ffff:100.90.12.35", "100.90.12.35:49327");
        d.refresh({}, {}, {}, {});
        assert(d.online() == 1 && d.total() == 1 && d.at(0)->incoming && d.at(0)->outgoing);
        d.setConnections("", "");
        d.refresh({vpn}, {other}, {}, {});
        assert(d.total() == 2 && !d.online() && !d.count() && !d.find(peer)->connected());
        d.setConnections("WebRTC · #1 do not index this name · 2001:db8::1", "[2001:db8::1]:49327");
        d.refresh({}, {}, {}, {});
        assert(d.total() == 1 && d.at(0)->incoming && d.at(0)->outgoing);
        d.setConnections("WebRTC · #1 missing address", "");
        d.refresh({}, {}, {}, {});
        assert(d.total() == 0);
        puts("PASS active sessions merge, suppress stale availability and restore discovery on hangup");
    }
    // Announcements and VPN connectivity yield candidates, never an online badge.
    devices.refresh({mac, windows, vpn, relay}, {}, {});
    assert(!devices.online() && !vpn.online && !mac.online);
    assert(vpn.name.find("在线") == std::string::npos);
    devices.filter(Filter::Online, "");
    assert(!devices.count() && devices.total() == 4);
    devices.filter(Filter::Lan, "");
    assert(devices.count() == 2 && !devices.at(0)->live());
    devices.filter(Filter::All, "");
    LDHeartbeatEntry answer{"100.90.12.35", LD_CHECKING, 0, 0};
    applyHeartbeat(vpn, answer);
    devices.refresh({vpn}, {}, {});
    assert(!devices.online() && devices.at(0)->status().find("检测中") != std::string::npos);
    answer.state = LD_RESPONDING;
    applyHeartbeat(vpn, answer);
    assert(!vpn.online); // Invalid platform.
    answer.platform = LD_WINDOWS;
    answer.flags = LD_TCP_ONLY | LD_VIEW_ONLY;
    applyHeartbeat(relay, answer);
    assert(!relay.online); // Wrong address.
    applyHeartbeat(vpn, answer);
    devices.refresh({vpn, relay}, {}, {});
    assert(devices.online() == 1 && devices.at(0)->live() && !devices.at(1)->live());
    assert(vpn.tcp && vpn.viewOnly && !vpn.authenticated && vpn.platform == LD_WINDOWS);
    assert(devices.at(0)->status().find("在线") != std::string::npos);
    devices.filter(Filter::Online, "");
    assert(devices.count() == 1 && devices.at(0)->source == vpn);
    devices.refresh({vpn}, {}, {vpn.ip});
    assert(!devices.count()); // Public reply cannot authenticate a saved peer.
    vpn.authenticated = true;
    devices.refresh({vpn}, {}, {vpn.ip});
    assert(devices.count() == 1 && devices.online() == 1);
    vpn.authenticated = false;
    answer.state = LD_UNANSWERED;
    applyHeartbeat(vpn, answer);
    devices.refresh({vpn}, {}, {});
    assert(!vpn.online && !devices.online() && !devices.count());
    devices.filter(Filter::All, "");
    assert(devices.at(0)->status().find("未响应") != std::string::npos);
    applyHeartbeat(relay, {"100.90.12.38", LD_UNANSWERED, 0, 0});
    applyHeartbeat(mac, {"192.168.1.36", LD_RESPONDING, LD_MAC, 0});
    applyHeartbeat(windows, {"192.168.1.37", LD_RESPONDING, LD_WINDOWS, LD_TCP_ONLY | LD_VIEW_ONLY});
    {
        assert(connectionPort(true, "", "") == LD_PORT);
        assert(connectionPort(false, "192.168.1.36", "") == 0);
        assert(connectionPort(false, "192.168.1.36", "192.168.1.37") == 0);
        assert(connectionPort(false, "192.168.1.36:49327", "192.168.1.36") == 49326);
        assert(connectionPort(false, "192.168.1.36:51001", "192.168.1.36") == 0);
        assert(connectionPort(false, "[fd00::A]:49327", "fd00::a") == 49326);
        assert(isLocalTarget(" 192.168.1.20:49327 "));
        assert(isLocalTarget("[::ffff:100.64.0.10]:49327"));
        assert(isLocalTarget("::1") && isLocalTarget("127.0.0.1"));
        assert(!isLocalTarget("127.0.0.1:58122"));
        Directory merged;
        auto own = localItem({0xc0a80114, 4554, LD_MAC, 0});
        auto selfVpn = overlayItem({"100.64.0.10", "self", 1, 1});
        merged.refresh(
            {mac, own, selfVpn, vpn},
            {"192.168.1.36:49327", "100.90.12.35:49327", "192.168.1.20:49327", "127.0.0.1", "100.64.0.10"},
            {"100.90.12.35"});
        assert(merged.total() == 2 && merged.at(0)->recent && merged.at(0)->live());
        assert(merged.at(1)->recent && merged.at(1)->trusted);
        auto verified = vpn;
        verified.authenticated = true;
        merged.refresh({verified}, {"100.90.12.35:49327"}, {"100.90.12.35"});
        merged.filter(Filter::Recent, "");
        assert(merged.count() == 1 && merged.at(0)->live());
        merged.refresh({}, {"100.90.12.35:49327"}, {"100.90.12.35"});
        assert(merged.count() == 1 && !merged.at(0)->live() && merged.at(0)->trusted);
    }
    devices.refresh({mac, windows, vpn, relay}, {"192.168.1.36", "10.0.3.5:50327"},
                    {"100.90.12.35", "192.168.1.38"});
    assert(devices.count() == 6);
    assert(devices.at(0)->live() && devices.at(0)->recent);
    assert(devices.at(1)->source.tcp && devices.at(1)->source.viewOnly);
    assert(devices.at(2)->trusted && !devices.at(2)->live());
    assert(devices.at(2)->status().find("在线") == std::string::npos);
    assert(devices.at(3)->status().find("未响应") != std::string::npos);
    assert(devices.online() == 2);
    assert(devices.at(4)->source.ip == "10.0.3.5:50327" && !devices.at(4)->live());
    devices.filter(Filter::Vpn, "studio");
    assert(devices.count() == 1 && devices.at(0)->source.label == "Studio");
    devices.filter(Filter::Trusted, "");
    assert(devices.count() == 2 && !devices.at(2));
    devices.filter(Filter::Lan, "Windows");
    assert(devices.count() == 1 && devices.at(0)->source.ip == windows.ip);
    const auto snapshot = devices.at(0)->source;
    devices.refresh({mac, vpn, relay}, {}, {});
    assert(!devices.at(0) && !devices.contains(snapshot));
    std::vector<LanItem> hosts;
    for (unsigned i = 0; i < 254; ++i)
        hosts.push_back(localItem({0x0a000001 + i, i + 1000, LD_MAC, 0}));
    devices.refresh(hosts, {}, {});
    devices.filter(Filter::All, "");
    devices.capacity(4);
    assert(devices.pages() == 64);
    // Resizing should keep the selected VPN peer in sight, without sending
    // a user who is browsing another page back to the selection.
    const auto choice = devices.at(3)->source.ip;
    devices.capacity(2, choice);
    assert(devices.page() == 1 && devices.at(1)->source.ip == choice);
    devices.advance(1);
    devices.capacity(4, choice);
    assert(devices.page() == 1 && devices.at(0)->source.ip != choice);
    for (unsigned i = 0; i < 80; ++i)
        devices.advance(1);
    assert(devices.page() == 63 && devices.at(1) && !devices.at(2));
    devices.refresh({mac}, {}, {});
    assert(devices.page() == 0 && devices.at(0) && !devices.at(1));
    for (int width : {860, 957, 1080, 1280, 1728, 2160}) {
        for (int h : {540, 621, 720, 1024, 1440}) {
            Layout d(width, h);
            assert(d.capacity() >= 2 && d.capacity() <= maxTiles);
            assert(d.navWidth + 2 * d.gutter + d.mainWidth == width);
            assert(d.tile(0).w >= 275);
            for (unsigned i = 0; i < d.capacity(); ++i) {
                auto r = d.tile(i);
                assert(r.x >= d.x && r.y >= d.grid && r.x + r.w <= d.right && r.y + r.h <= h - 68);
                assert(r.w >= 275 && r.h >= 116);
            }
        }
    }
    LDFileInfo f{};
    assert(!FilePanel(f, 0, false).canAct());
    f.state = LD_FILES_AVAILABLE;
    f.total_bytes = 1024 * 1024;
    f.entries = 2;
    assert(!FilePanel(f, LD_FILES, false).canAct());
    unsigned both = LD_CLIP | LD_FILES;
    assert(FilePanel(f, both, true).canAct());
    assert(!FilePanel(f, both | LD_VIEW_ONLY, false).canAct());
    f.state = LD_FILES_OFFERED;
    assert(FilePanel(f, both, false).canAct());
    assert(!FilePanel(f, both, true).canAct());
    f.state = LD_FILES_SENDING;
    f.done_bytes = 999999999;
    assert(FilePanel(f, both, true).progress() == 100 && FilePanel(f, both, false).canCancel());
    f.state = LD_FILES_FAILED;
    assert(!FilePanel(f, both, true).canCancel());
    f.total_bytes = f.done_bytes = 0;
    for (auto state : {LD_FILES_CUT_READY, LD_FILES_MOVED, LD_FILES_KEPT, LD_FILES_SAVED, LD_FILES_SUPERSEDED}) {
        f.state = state;
        auto p = FilePanel(f, both, true);
        assert(p.progress() == 100 && !p.canAct() && !p.canCancel());
        assert(std::string(p.status()) != "等待复制文件");
        if (state == LD_FILES_MOVED)
            assert(p.details().find("剪切备份") != std::string::npos);
        if (state == LD_FILES_KEPT)
            assert(p.details().find("剪切备份") == std::string::npos);
        if (state == LD_FILES_SAVED || state == LD_FILES_SUPERSEDED) {
            assert(p.incoming() == (state == LD_FILES_SAVED));
            assert(std::string(p.status()).find("可粘贴") == std::string::npos);
        }
    }
    puts("PASS native dashboard device sources, trust, search, paging, responsive layout, file permissions");
}

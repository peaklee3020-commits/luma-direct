#pragma once
// Both roles share a dashboard and credential store. Each connection keeps
// its own transport, workers, cancellation, progress, and reconnect events.
void App::switchControls() {
    if (exitAfter)
        return;
    refreshTray();
    bool listening = sharing(), viewing = bool(outbound.link);
    EnableWindow(control(Host), !inbound.closing);
    EnableWindow(control(Connect), !outbound.closing);
    chrome::label(control(Host), retrying ? L"暂停等待" : listening ? L"停止共享" : L"开始共享");
    chrome::label(control(Connect), outbound.live ? L"断开连接" : viewing ? L"取消连接" : L"直连");
    for (int id : {Addresses, ViewOnly, AnnounceLan})
        EnableWindow(control(id), !listening);
    for (int id : {Access, WebAccess, Prefs})
        EnableWindow(control(id), editingAllowed());
    for (int id : {Peer, Method, FindLan})
        EnableWindow(control(id), !viewing);
    EnableWindow(control(Pin), !viewing && method() != LD_TRUSTED);
    EnableWindow(control(Request), !viewing && method() != LD_TRUSTED && bool(vault));
    EnableWindow(control(CopyPIN), ready && !inbound.live && !inbound.closing && !pin.empty());
    refresh();
    syncHome();
}
void App::settingsChanged() {
    if (exitAfter || inbound.closing || !sharing())
        return;
    if (retrying) {
        if (locked)
            return;
        KillTimer(home, retryId);
        retrying = false;
        begin(true, true);
        return;
    }
    if (!tryRebind() && pendingRebind)
        notice(inbound, L"共享设置已保存，等待当前连接结束后生效。");
}
bool App::tryRebind() {
    if (!inbound.link || inbound.closing || exitAfter)
        return false;
    const auto wanted = options.request(true, Button_GetCheck(control(ViewOnly)) == BST_CHECKED);
    pendingRebind = wanted.flags != listenFlags || utf8(options.target) != listenTarget ||
                    bindingKey() != bindKey || (!bindKey.empty() && resolveBinding(bindKey) != listenIP);
    checkBind = Clock::now() + (pendingRebind ? 500ms : 3000ms);
    // A session may be authenticating before the UI sees approval or LIVE.
    // Reserve the idle service atomically, then release and replace it.
    if (pendingRebind)
        beacon.reset();
    if (!pendingRebind || !ready || inbound.live || approval || locked || !ld_prepare_rebind(inbound.link->s))
        return false;
    pendingRebind = false;
    retryDelay = 1;
    finish(inbound, L"正在应用共享配置，恢复等待时更新临时码。");
    return true;
}
void App::begin(bool host, bool resuming) {
    auto& slot = host ? inbound : outbound;
    auto& other = host ? outbound : inbound;
    if (exitAfter || slot.closing)
        return;
    if (host && retrying) {
        KillTimer(home, retryId);
        retrying = false;
        switchControls();
        notice(inbound, L"已停止等待连接。点击「开始共享」可恢复。");
        return;
    }
    if (slot.link) {
        finish(slot, host ? (enabled(vault) ? L"无人值守已暂停。点击「开始共享」或重新打开应用可恢复。"
                                            : L"本机共享已关闭")
                          : L"已断开远程桌面");
        return;
    }
    auto peer = utf8(host ? options.target : text(control(Peer)));
    if (!host && inbound.active() && !peer.empty() &&
        ui::sessionEndpoint(inbound.origin) == endpointKey(peer)) {
        notice(slot, L"此设备已连接到本机，请选择其他设备。");
        return;
    }
    if (!host && (peer.empty() || isLocalTarget(peer))) {
        notice(slot, peer.empty() ? L"请填写对方 IP 地址" : L"请填写另一台设备的地址，无法连接本机共享。",
               true);
        return;
    }
    unsigned login = host ? unsigned(LD_PIN) : method();
    wstring code = host ? to_wstring(ld_pin()) : rawText(control(Pin));
    if (login == LD_PIN) {
        std::erase(code, L' ');
        std::erase(code, L'-');
        if (code.size() != 8 || code.find_first_not_of(L"0123456789") != wstring::npos) {
            notice(slot, L"请输入 8 位数字配对码", true);
            return;
        }
    }
    if (login == LD_TRUSTED) {
        if (!vault) {
            notice(slot, L"无法读取信任设备", true);
            return;
        }
        code.clear();
    } else if (!host && Button_GetCheck(control(Request)))
        login |= LD_REQUEST;
    auto cfg = options.request(host, Button_GetCheck(control(ViewOnly)) == BST_CHECKED);
    if (host) {
        bindKey = bindingKey();
        auto resolved = resolveBinding(bindKey);
        if (!resolved) {
            auto name = wide(networkTitle(bindKey));
            if ((enabled(vault) || resuming) && SetTimer(home, retryId, 2500, nullptr)) {
                retrying = true;
                switchControls();
                notice(slot, L"正在等待 " + name + L" 上线，暂未开放共享。可在「访问管理」更改网卡。");
            } else
                notice(slot, name + L" 未就绪。请先连接该网卡或更改共享网卡。", true);
            return;
        }
        listenIP = *resolved;
        listenTarget = peer;
        listenFlags = cfg.flags;
        pendingRebind = false;
        checkBind = Clock::now() + 3s;
    }
    // Never bridge two peers through the system clipboard. Keep the first
    // live owner until its worker has drained, including temporary outages.
    slot.busyClipboard = (cfg.flags & LD_CLIP) && other.ownsClipboard();
    if (slot.busyClipboard)
        cfg.flags &= ~(LD_CLIP | LD_FILES);
    auto value = utf8(code);
    auto port = connectionPort(host, peer, utf8(options.target));
    auto s = ld_connect_preferred(host, peer.c_str(), port, value.c_str(), cfg, vault.get(), login,
                                  host && !listenIP.empty() ? listenIP.c_str() : nullptr);
    SecureZeroMemory(value.data(), value.size());
    if (!host)
        SecureZeroMemory(code.data(), code.size() * sizeof(wchar_t));
    if (!s) {
        notice(slot,
               (login & 3) == LD_PASSWORD ? L"固定密码需 6 至 128 个字符，请核对输入"
                                          : L"无法创建连接，请检查地址和参数",
               true);
        return;
    }
    if (filesWindow && (!fileOwner || fileOwner == &slot || !fileOwner->active()))
        DestroyWindow(filesWindow);
    if (host) {
        ready = locked = canTrust = false;
        beacon.reset();
        retryDelay = 0;
        pin = std::move(code);
    } else {
        SetWindowTextW(control(Pin), L"");
    }
    slot.features = 0;
    slot.enrolled = slot.live = slot.readonly = slot.recovering = slot.enrollFailed = false;
    slot.stats.clear();
    slot.summary.clear();
    slot.peer = wide(peer);
    slot.destination = endpointKey(peer);
    slot.lastStats = slot.rejoined = {};
    slot.link = std::make_shared<Link>(s);
    slot.link->smoothing = !host && options.smoothing;
    slot.jobs = std::make_shared<Jobs>();
    slot.jobs->link = slot.link;
    // A space-bar press must not follow Connect into its destructive role.
    if (GetFocus() == control(host ? Host : Connect))
        SetFocus(home);
    notice(slot, host ? L"正在准备共享…" : L"正在连接…");
    switchControls();
    if (!SetTimer(home, tickId, 50, nullptr))
        finish(slot, L"无法启动连接计时器", true);
}
void App::finish(SessionSlot& slot, wstring reason, bool error) {
    if (!slot.link || slot.closing)
        return;
    slot.closing = true;
    pendingAutoPark &= ~(slot.hosting ? 1u : 2u);
    if (filesWindow && fileOwner == &slot)
        DestroyWindow(filesWindow);
    if (slot.hosting) {
        sharedPointerOrigin = sharedInputOrigin;
        closeSharedPanel();
        resetHomePress();
        showHostStats = searchSelected = false;
        previewDevice.clear();
        pageDelta = 0;
        beacon.reset();
        if (escapeKey) {
            UnregisterHotKey(home, 901);
            escapeKey = false;
        }
        if (approval)
            closeApproval();
        pin.clear();
    } else {
        release();
        // D3D still owns the child until Present drains. Hide it immediately.
        if (viewer) {
            ShowWindow(viewer, SW_HIDE);
            if (!exitAfter && !homeParked && !approval && (!IsWindowVisible(home) || IsIconic(home)))
                ShowWindow(home, SW_RESTORE);
        }
    }
    slot.link->cancel();
    notice(slot, std::move(reason), error);
    if (!slot.jobs->count)
        closed(slot);
    else
        switchControls();
}
void App::closed(SessionSlot& slot) {
    if (slot.jobs && slot.jobs->count)
        return;
    if (!slot.hosting) {
        if (viewer)
            DestroyWindow(viewer);
        viewer = video = reconnect = nullptr;
        fullscreen = surfaceFocused = viewerParked = preferViewer = false;
        homeAutoParkedForViewer = false;
        viewport.nativePixels = false;
        videoW = videoH = 0;
        displays = {};
        displayBusy = false;
    } else {
        ready = pendingRebind = false;
        listenIP.clear();
        listenTarget.clear();
    }
    if (slot.watchingClipboard) {
        RemoveClipboardFormatListener(home);
        slot.watchingClipboard = false;
    }
    slot.link.reset();
    slot.jobs.reset();
    slot.live = slot.closing = slot.recovering = false;
    slot.features = 0;
    slot.quality = {};
    slot.stats.clear();
    slot.summary.clear();
    slot.busyClipboard = false;
    if (!inbound.link && !outbound.link) {
        KillTimer(home, tickId);
        if (exitAfter)
            DestroyWindow(home);
    }
    if (exitAfter)
        return;
    if (!slot.hosting) {
        if (slot.enrolled)
            SendMessageW(control(Method), CB_SETCURSEL, LD_TRUSTED, 0);
        changeMethod();
    } else if (retryDelay) {
        auto delay = std::exchange(retryDelay, 0u);
        retrying = SetTimer(home, retryId, delay, nullptr) != 0;
        if (retrying) {
            auto reason = delay == 1    ? slot.notice
                          : slot.failed ? slot.notice + L"。共享将恢复等待"
                                        : L"会话结束，本机将继续等待连接";
            notice(slot, locked ? L"连续验证失败，60 秒后自动恢复等待" : reason, locked || slot.failed);
        } else
            notice(slot, L"无法自动恢复，请点击开始共享", true);
    } else if (!outbound.link && !slot.notice.empty())
        message(slot.notice, slot.failed);
    updateMode();
    switchControls();
}
void App::quit() {
    if (exitAfter)
        return;
    exitAfter = true;
    if (activeSettings)
        EndDialog(activeSettings, IDCANCEL);
    KillTimer(home, retryId);
    retrying = false;
    retryDelay = 0;
    if (!inbound.link && !outbound.link)
        DestroyWindow(home);
    else {
        finish(inbound, L"正在停止共享…");
        finish(outbound, L"正在断开远程桌面…");
    }
}
void App::closeApproval() {
    auto dialog = std::exchange(approval, nullptr);
    if (!editing)
        EnableWindow(home, TRUE);
    if (activeSettings)
        EnableWindow(activeSettings, TRUE);
    if (dialog)
        DestroyWindow(dialog);
    if (activeSettings && !exitAfter)
        SetForegroundWindow(activeSettings);
    refreshTray();
}
void App::connected(SessionSlot& slot, const LDEvent& e) {
    if (slot.live)
        return;
    slot.live = true;
    slot.started = Clock::now();
    slot.stats = L"正在等待首帧…";
    slot.readonly = e.config.flags & LD_VIEW_ONLY;
    slot.features = e.config.flags;
    slot.quality = {e.config.max_edge, e.config.fps, e.config.mbps};
    slot.origin = e.text;
    slot.updateRoute(ld_stats(slot.link->s));
    auto& other = slot.hosting ? outbound : inbound;
    // Both connections can finish negotiating in the same event-loop turn.
    // The later one must never start a worker, access a file or run F5.
    if ((slot.features & LD_CLIP) && (slot.busyClipboard || other.ownsClipboard())) {
        slot.busyClipboard = true;
        slot.features &= ~(LD_CLIP | LD_FILES);
    }
    auto mediaConfig = e.config;
    mediaConfig.flags = slot.features;
    auto op = slot.jobs;
    if (slot.features & LD_AUDIO) {
        ++op->count;
        std::thread([op, isHost = slot.hosting] {
            soundWorker(op->link, isHost);
            --op->count;
        }).detach();
    }
    if (slot.features & LD_CLIP) {
        ++op->count;
#if !defined(LUMA_VAULT_TEST) && !defined(LUMA_UI_TEST)
        // The home window stays alive in the tray. Only the session that
        // negotiated clipboard ownership subscribes. Polling remains a fallback.
        slot.watchingClipboard = AddClipboardFormatListener(home) != FALSE;
#endif
        const auto version = GetClipboardSequenceNumber();
        if (!slot.hosting) {
            ld_copy_observed(op->link->s, version, 0);
            op->link->pasteKey = [](LDSession* s, LDInput i) {
                ld_input_at_copy(s, i, GetClipboardSequenceNumber());
            };
        }
        std::thread([op, owner = home, version] {
            clipboardWorker(op->link, owner, version);
            --op->count;
        }).detach();
    }
    Error error = [op](std::string text) {
        std::lock_guard guard(op->lock);
        op->problem = std::move(text);
    };
    if (slot.hosting) {
        pin.clear();
        escapeKey = RegisterHotKey(home, 901, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, VK_F9);
        ++op->count;
        std::thread([op, cfg = mediaConfig, error] {
            capture(op->link, cfg, error);
            --op->count;
        }).detach();
        if (!slot.readonly) {
            renewPointerOrigin();
            ++op->count;
            std::thread([op] {
                inject(op->link);
                --op->count;
            }).detach();
        }
    } else {
        remember(text(control(Peer)));
        openViewer(slot.viewerTitle());
        if (!viewer || !video) {
            finish(slot, L"无法打开视频窗口", true);
            return;
        }
        ++op->count;
        std::thread([op, cfg = mediaConfig, error, window = video] {
            playback(op->link, cfg, window, error);
            --op->count;
        }).detach();
    }
    notice(slot, (slot.hosting ? L"本机共享   /   " : L"远程桌面   /   ") + slot.peer +
                     (slot.hosting && escapeKey ? L"   /   Ctrl + Shift + F9 停止共享" : L""));
    switchControls();
    pendingAutoPark |= slot.hosting ? 1u : 2u;
    autoPark();
}
void App::tick() {
    if (homePress.target && Clock::now() - homePress.started > (homePress.hit == HTCAPTION ? 30s : 3s))
        resetHomePress();
    for (auto* slot : {&inbound, &outbound}) {
        if (slot->closing)
            closed(*slot);
        else if (slot->link)
            pollSession(*slot);
    }
    autoPark();
}
void App::pollSession(SessionSlot& slot) {
    auto& link = slot.link;
    const bool hosting = slot.hosting;
    LDEvent e{};
    while (link && !slot.closing && ld_poll(link->s, &e)) {
        switch (e.kind) {
        case LD_LOCKOUT:
            if (hosting)
                locked = true;
            break;
        case LD_ENROLLED:
            if (!enroll(vault, link)) {
                slot.enrollFailed = true;
                notice(slot, L"信任未保存，下次仍需验证。当前连接继续。", true);
                break;
            }
            slot.enrollFailed = false;
            slot.enrolled = true;
            ++enrollment;
            syncHome();
            break;
        case LD_NEW_PIN:
            if (!hosting)
                break;
            pin = wide(e.text);
            dirty(rect(30, metrics.localTop() + 108, metrics.navWidth - 104, 31));
            break;
        case LD_READY:
            if (!hosting)
                break;
            ready = true;
            switchControls();
            if (!listenTarget.empty() && Button_GetCheck(control(AnnounceLan))) {
                notice(slot,
                       L"共享入口已限制来源 IP。如需被发现，请清空「性能与键鼠」里的手动打洞地址。");
                break;
            }
            notice(slot, wide(e.text) + (enabled(vault) ? L"   ·   无人值守等待中，临时码每 5 分钟更新"
                                                        : L"   ·   临时码每 5 分钟更新"));
            break;
        case LD_INFO:
            notice(slot, wide(e.text));
            break;
        case LD_APPROVE:
            if (!hosting || approval) {
                finish(slot, L"收到无效授权请求，已安全断开。", true);
                return;
            }
            for (int id : {Access, WebAccess, Prefs})
                EnableWindow(control(id), FALSE);
            consent = wide(e.text) + ((e.config.flags & LD_VIEW_ONLY)
                                          ? L" 请求查看本机主屏幕。对方无法操作键盘和鼠标。"
                                          : L" 请求查看主屏幕并操作本机键盘和鼠标。请仅允许可信任的设备。");
            if (e.config.flags & LD_AUDIO)
                consent += L" 将传输系统声音。";
            if ((e.config.flags & LD_CLIP) && outbound.ownsClipboard())
                consent += L" 另一路会话已占用剪贴板，本次共享将停用文件与剪贴板同步。";
            else if (e.config.flags & LD_CLIP)
                consent += L" 将同步双向剪贴板。";
            if ((e.config.flags & LD_FILES) && !outbound.ownsClipboard())
                consent += L" 将自动同步新复制或剪切的文件及文件夹。";
            canTrust = e.config.flags & LD_CAN_TRUST;
            if (canTrust)
                consent += L"\r\n\r\n若选择“允许并信任”，该设备以后可免密访问，无需你再次确认。";
            // Iconic owners suppress their popups. A standalone prompt
            // stays reachable even in the native settings message loop.
            approval = CreateDialogW(
                instance, MAKEINTRESOURCEW(CONSENT),
                editing || homeParked || IsIconic(home) || !IsWindowVisible(home) ? nullptr : home,
                consentProc);
            if (!approval) {
                ended(slot, L"无法显示授权窗口，已安全断开", true);
                return;
            }
            EnableWindow(home, FALSE);
            if (activeSettings)
                EnableWindow(activeSettings, FALSE);
            ShowWindow(approval, SW_SHOW);
            SetWindowPos(approval, HWND_TOP, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_SHOWWINDOW);
            refreshTray();
            SetForegroundWindow(approval);
            FlashWindow(approval, TRUE);
            break;
        case LD_LIVE:
            connected(slot, e);
            break;
        case LD_RECONNECTING:
            if (hosting) {
                sharedPointerOrigin = sharedInputOrigin;
                closeSharedPanel();
                resetHomePress();
                searchSelected = false;
            }
            slot.recovering = true;
            refreshTray();
            slot.lastStats = {};
            break;
        case LD_RESUMED:
            if (hosting && !slot.readonly)
                renewPointerOrigin();
            slot.recovering = false;
            refreshTray();
            slot.rejoined = slot.started = Clock::now();
            slot.lastStats = {};
            slot.origin = e.text;
            reloadDevices();
            break;
        case LD_END:
            ended(slot, wide(e.text), strcmp(e.text, "已断开") != 0);
            return;
        }
    }
    if (link && hosting && ready && !slot.live && !slot.closing && !approval &&
        (pendingRebind || !bindKey.empty()) && Clock::now() >= checkBind && tryRebind())
        return;
    if (link && hosting && ready && !slot.live && !slot.closing && !approval && !pendingRebind &&
        (Button_GetCheck(control(AnnounceLan)) || enabled(vault))) {
        bool publish = listenTarget.empty() && Button_GetCheck(control(AnnounceLan));
        const auto policy = L"UDP + TCP · 由控制端选择";
        auto was = beacon.sent;
        bool first = !beacon.tag;
        beacon.advertise(LD_WINDOWS, listenFlags & LD_VIEW_ONLY, vault.get(), publish,
                         listenIP, listenTarget);
        if (first && !listenIP.empty())
            notice(slot, L"共享入口   ·   " + wide(listenIP) + L"   /   " + policy);
        else if (publish && (first || was != beacon.sent)) {
            if (beacon.sent)
                notice(slot, L"局域网可见   ·   " + wide(lanAlias(LD_WINDOWS, beacon.tag)) + L"   /   " + policy +
                                 (enabled(vault) ? L"   /   无人值守，临时码每 5 分钟更新"
                                                 : L"   /   临时码每 5 分钟更新"));
            else
                notice(slot, L"正在等待。未检测到可用的局域网，请用 IP 连接或检查本地网络权限。");
        }
    }
    if (hosting && (slot.live || approval || pendingRebind ||
                    (!Button_GetCheck(control(AnnounceLan)) && !enabled(vault))))
        beacon.reset();
    if (!link || !slot.live || slot.closing)
        return;
    std::string problem;
    {
        std::lock_guard guard(slot.jobs->lock);
        problem = slot.jobs->problem;
    }
    if (!problem.empty()) {
        ended(slot, wide(problem), true);
        return;
    }
    if (!hosting && viewer) {
        refreshDisplays();
        if (videoW != link->width || videoH != link->height)
            layout();
    }
    auto now = Clock::now();
    if (now - slot.lastStats < 500ms)
        return;
    slot.lastStats = now;
    auto st = ld_stats(link->s);
    if (slot.updateRoute(st) && !hosting && viewer)
        SetWindowTextW(viewer, slot.viewerTitle().c_str());
    auto recovery = wide(recoveryNotice(st, hosting, now - slot.rejoined < 3s));
    if (!hosting && reconnect) {
        if (recovery.empty())
            ShowWindow(reconnect, SW_HIDE);
        else {
            SetWindowTextW(reconnect, recovery.c_str());
            SetWindowPos(reconnect, HWND_TOP, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        }
    }
    if (!recovery.empty())
        notice(slot, recovery);
    else if (!hosting && slot.notice != L"远程桌面   /   " + slot.peer)
        notice(slot, L"远程桌面   /   " + slot.peer);
    if (st.recovering || (st.modern && st.silence_ms >= 1450))
        return;
    if (!link->width) {
        if (now - slot.started > 18s)
            ended(slot, L"未收到画面，请检查主屏幕或尝试 1080p H.264", true);
        return;
    }
    const wchar_t* path = L"";
    switch (link->path.load()) {
    case VideoPath::Hardware:
        path = L" 硬件";
        break;
    case VideoPath::D3D11:
        path = L" D3D11";
        break;
    case VideoPath::OpenH264:
        path = L" OpenH264";
        break;
    case VideoPath::MediaFoundation:
        path = L" MF";
        break;
    default:
        break;
    }
    link->sampleRates();
    std::wostringstream os;
    if (auto protocol = transportLabel(st.transport, st.route); *protocol)
        os << wide(protocol) << L" · ";
    os << link->width.load() << L" × " << link->height.load() << L" · "
       << (link->exact              ? L"RGB 原色"
           : link->codec == LD_HEVC ? L"HEVC"
                                    : L"H.264")
       << (link->exact ? L"" : path);
    if (hosting)
        os << L" · 采集 " << link->hz.captured << L" / 发 " << st.fps << L" FPS";
    else {
        if (link->compatibility)
            os << L" · 兼容显示";
        os << L" · 收 " << st.fps << L" / 显示 " << link->hz.presented << L" FPS";
        if (link->gameMode)
            os << L" · 游戏";
        else if (!link->smoothing)
            os << L" · F9 关";
        else if (link->hz.generated)
            os << L" · 补 " << link->hz.generated;
        else
            os << L" · F9 自动";
    }
    os << L" · " << std::fixed << std::setprecision(1) << st.kbps / 1000. << L" Mbps · ";
    if (st.rtt_ms)
        os << st.rtt_ms << L" ms RTT";
    else
        os << L"测量 RTT 中";
    if (slot.features & LD_AUDIO) {
        if (link->soundState == 2)
            os << L"  ·  声音不可用";
        else if (hosting)
            os << L"  ·  系统声音";
    }
    if (slot.enrolled)
        os << L"  ·  已信任";
    slot.stats = os.str();
    if (slot.enrollFailed)
        slot.stats = L"信任未保存，下次仍需验证  ·  " + slot.stats;
    if (slot.features & LD_CLIP)
        slot.stats = wide(copyStatus(link, hosting)) + L"  ·  " + slot.stats;
    else if (slot.busyClipboard)
        slot.stats = L"剪贴板占用中  ·  " + slot.stats;
    else if (!hosting && !slot.readonly)
        slot.stats = (options.copy ? L"未连接剪贴板  ·  " : L"剪贴板已关  ·  ") + slot.stats;
    // Name the child video surface for assistive technology. Count successful
    // presentation calls separately from received frames.
    if (!hosting && viewer && video) {
        auto label = slot.stats + L"   ·   已解码 " + to_wstring(link->decoded.load()) +
                     L" 帧   ·   已提交 " + to_wstring(link->presented.load()) + L" 帧   ·   其中补帧 " +
                     to_wstring(link->generated.load()) + L" 帧   ·   丢弃 " + to_wstring(st.dropped) +
                     L" 帧   ·   最大间隔 " + to_wstring(st.gap_ms) + L" ms";
        SetWindowTextW(video, label.c_str());
        slot.summary = label +
                       (link->compatibility ? L"\r\n兼容显示 · CPU 转色" : L"\r\n自动显示 · 优先 GPU 转色") +
                       L"   ·   跳过异常帧 " + to_wstring(link->skippedVideo.load()) + L"   ·   解码回退 " +
                       to_wstring(link->videoFallbacks.load());
        if (link->filtered && !link->compatibility) {
            slot.summary += L"   ·   GPU 高质量缩放";
            if (link->exact) {
                std::wostringstream bytes;
                bytes << L"\r\n最近一帧原色上传 " << std::fixed << std::setprecision(2)
                      << link->textureBytes.load() / 1048576. << L" MiB";
                slot.summary += bytes.str();
            }
        }
    }
    if (hosting && st.transport == 3) {
        slot.summary = wide(ui::browserFeedback(st, slot.readonly));
    } else if (hosting && st.modern) {
        std::wostringstream feedback;
        feedback << L"对端解码 " << st.viewer_decoded << L" FPS  ·  显示 " << st.viewer_fps
                 << L" FPS  ·  其中补帧 " << st.viewer_generated << L" FPS";
        feedback << L"  ·  收帧至提交显示 " << std::fixed << std::setprecision(1) << st.viewer_work_us / 1000.
                 << L" ms";
        slot.summary = feedback.str();
    } else if (hosting)
        slot.summary = L"";
    if (st.modern && (hosting || (viewer && video)) && (st.transport == 1 || st.transport == 2)) {
        std::wostringstream path;
        path << L"\r\n";
        if (auto routes = routeDetails(st); !routes.empty())
            path << wide(routes) << L"\r\n";
        if (auto label = pathRttLabel(st); *label)
            path << wide(label) << L" " << st.path_rtt_ms << L" ms  ·  ";
        if (st.rtt_ms)
            path << L"应用往返 " << st.rtt_ms << L" ms  ·  ";
        path << L"无损原色 " << st.rgb_fps << L" FPS";
        if (!hosting && st.viewer_fps)
            path << L"  ·  收帧至提交显示 " << std::fixed << std::setprecision(1) << st.viewer_work_us / 1000.
                 << L" ms";
        slot.summary += path.str();
    }
    if (hosting && recovery.empty())
        notice(slot, L"正在共享   ·   " + slot.peer +
                         (escapeKey ? L"   /   Ctrl + Shift + F9 停止共享" : L"") + L"   /   " + slot.stats);
    else if (!hosting && viewer && !fullscreen) {
        RECT r{};
        GetClientRect(viewer, &r);
        r.top = r.bottom - vpx(44);
        InvalidateRect(viewer, &r, FALSE);
    }
    if (!hosting && !IsIconic(home))
        dirtyRemote();
}

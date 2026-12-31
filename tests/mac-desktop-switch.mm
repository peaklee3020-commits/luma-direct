// This translation unit includes the production manager, stream, directory,
// virtual-display owner, pointer target and input loop. All outside effects
// are replaced before they are compiled. See scripts/test-desktop-switch.sh.
#include "desktop-fixture.hpp"

static void pump() {
    @autoreleasepool {
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, .005, true);
    }
}
static void waitFor(const char* what, auto ready) {
    auto deadline = luma::Clock::now() + 6s;
    while (!ready()) {
        if (luma::Clock::now() >= deadline) {
            fprintf(stderr,
                    "Timeout waiting for %s (active %u, started %u, retired %u, announced %u, error %s)\n",
                    what, host->current, host->started, host->retired, host->announced, host->error.c_str());
            abort();
        }
        pump();
    }
}
static void drainReady() {
    bool completed = false;
    auto p = &completed;
    dispatch_async(dispatch_get_main_queue(), ^{
      *p = true;
    });
    waitFor("main queue callbacks", [&] { return completed; });
}
struct Session : LDSession {
    luma::Connection link;
    unsigned originalWidth = 0, originalScale = 0;
    LDDesktop* manager = nil;
    Session() {
        assert(!host);
        host = this;
        link = std::make_shared<luma::Link>(this);
    }
    void start(unsigned edge, bool readonly = false, unsigned fps = 60) {
        originalWidth = main.width;
        originalScale = main.scale;
        LDConfig cfg{LD_MAC, edge, fps, 60, LD_AVC, readonly ? unsigned(LD_VIEW_ONLY) : 0u};
        auto fail = [this](std::string reason) {
            assert(!reason.empty());
            error = std::move(reason);
        };
        manager = [[LDDesktop alloc] initWithLink:link settings:cfg error:fail];
        assert(!created && !started && !announced);
        [manager start];
    }
    void expect(Screen& target, unsigned w) {
        waitFor("selected stream", [&] { return current == target.id || !error.empty(); });
        assert(error.empty() && width == w && height == w * target.aspect / 16);
        assert(started == retired + 1 && encoders == 1);
        if (multi) {
            auto end = list.displays + list.count;
            auto it = std::find_if(list.displays, end, [&](auto row) { return row.id == list.active; });
            assert(it != end && it->id != current && it->width == target.width &&
                   it->height == target.height());
            assert(!(it->flags & LD_DISPLAY_VIRTUAL));
            assert(bool(it->flags & LD_DISPLAY_MAIN) == (target.id == CGMainDisplayID()));
        }
        drainReady();
    }
    void resumeCapture() {
        assert(resume);
        holdStart = false;
        resume(nil);
        resume = nil;
        drainReady();
    }
    void status(SCFrameStatus state) {
        CVPixelBufferRef pixel = nullptr;
        assert(!CVPixelBufferCreate(nullptr, 16, 16, kCVPixelFormatType_32BGRA, nullptr, &pixel));
        CMVideoFormatDescriptionRef format = nullptr;
        assert(!CMVideoFormatDescriptionCreateForImageBuffer(nullptr, pixel, &format));
        CMSampleBufferRef sample = nullptr;
        CMSampleTimingInfo timing{CMTimeMake(1, 60), kCMTimeZero, kCMTimeInvalid};
        assert(!CMSampleBufferCreateReadyWithImageBuffer(nullptr, pixel, format, &timing, &sample));
        auto attachments = (__bridge NSArray*)CMSampleBufferGetSampleAttachmentsArray(sample, true);
        attachments.firstObject[SCStreamFrameInfoStatus] = @(state);
        assert(output && stream);
        [(LDDisplayStream*)output stream:stream didOutputSampleBuffer:sample ofType:SCStreamOutputTypeScreen];
        CFRelease(sample);
        CFRelease(format);
        CVPixelBufferRelease(pixel);
    }
    void interruption(NSInteger errorCode) {
        assert(output && stream);
        [(LDDisplayStream*)output stream:stream
                        didStopWithError:[NSError errorWithDomain:SCStreamErrorDomain
                                                             code:errorCode
                                                         userInfo:nil]];
    }
    ~Session() {
        [manager stop];
        [manager stop];
        link->cancel();
        manager = nil;
        link.reset();
        // ScreenCaptureKit can acknowledge stop on the main queue after
        // the transport releases its last reference.
        waitFor("all session leases released", [&] { return freed.load() && retired == started; });
        assert(!current && retired == started && !encoders && !extra.width && created == removed);
        assert(!idleLease && !wakeLease);
        assert(main.width == originalWidth && main.scale == originalScale);
        host = nullptr;
    }
};

static void asleepAtConnect() {
    for (bool web : {false, true}) {
        Session s;
        s.web = web;
        s.holdWake = s.asleep = true;
        s.side.width = 0;
        s.start(web ? 3840 : 1920);
        drainReady();
        assert(s.error.empty() && !s.started && !s.created && !s.announced);
        assert(s.idleLease && s.wakeRequests == 1 && !s.polls);
        s.asleep = false;
        s.expect(web ? s.extra : s.main, web ? 3840 : 1920);
        assert(s.wakeRequests == 1 && s.idleLease);
        assert(s.send({LD_MOVE, 0, 0}) == 1);
    }
    {
        Session s;
        s.asleep = s.holdWake = true;
        s.start(2560);
        [s.manager stop];
        assert(!s.wakeLease && !s.idleLease);
        s.asleep = false;
        auto until = luma::Clock::now() + 350ms;
        while (luma::Clock::now() < until)
            pump();
        assert(!s.started && !s.created && s.error.empty());
    }
    {
        Session s;
        s.denyPower = true;
        s.start(1920);
        s.expect(s.main, 1920);
        assert(!s.wakeRequests);
    }
    puts("PASS asleep at connect, delayed display wake before 4K, cancel, power denial and release");
}

static void headlessStart() {
    for (auto edge : {1280u, 1920u, 2560u, 3840u}) {
        Session s;
        s.main.width = s.side.width = 0;
        s.web = edge == 2560;
        s.start(edge);
        s.expect(s.extra, edge);
        assert(s.created == 1 && !s.mirrored && !s.commits && s.list.count == 1);
        assert(s.extra.scale == (edge >= 2560 ? 2u : 1u));
        assert(s.send({LD_MOVE, 65535, 65535}) == 1);
        assert(s.last().position.x == edge / s.extra.scale - 1);
        assert(s.last().position.y == s.height / s.extra.scale - 1);
        [s.manager stop];
        assert(s.removed == 1 && !s.idleLease);
    }
    {
        Session s;
        s.main.width = s.side.width = 0;
        s.start(1920);
        s.expect(s.extra, 1920);
        s.main.width = 1920;
        [s.manager refresh:0];
        s.expect(s.main, 1920);
        assert(s.removed == 1 && s.list.count == 1);
        s.main.width = 0;
        [s.manager refresh:0];
        s.expect(s.extra, 1920);
        assert(s.created == 2 && s.list.count == 1);
    }
    {
        Session s;
        s.permit = false;
        s.main.width = s.side.width = 0;
        s.start(1920);
        assert(!s.error.empty() && !s.created && !s.idleLease && !s.wakeRequests);
    }
    puts("PASS headless main 720p to 4K, physical hotplug and removal, no monitor before permission");
}

static void sleepWhileConnected() {
    for (auto state : {SCFrameStatusBlank, SCFrameStatusStopped, SCFrameStatusSuspended, SCFrameStatusIdle}) {
        Session s;
        s.side.width = 0;
        s.start(state == SCFrameStatusStopped ? 3840 : 1920);
        bool hidpi = state == SCFrameStatusStopped;
        s.expect(hidpi ? s.extra : s.main, hidpi ? 3840 : 1920);
        auto original = s.list.active;
        s.status(SCFrameStatusIdle);
        drainReady();
        assert(!s.retired && !s.wakeRequests && s.error.empty());
        assert(s.send({LD_BUTTON, 1, 1}) == 1);
        s.holdWake = true;
        if (state != SCFrameStatusIdle)
            s.status(state); // The stop sample can precede the sleep notification.
        s.asleep = true;
        [s.manager refresh:0];
        drainReady();
        assert(s.error.empty() && s.idleLease && !s.removed);
        waitFor("sleep recovery gate", [&] { return s.wakeRequests == 1 && !s.current; });
        assert(s.send({LD_BUTTON, 1, 1}) == 2 && s.last().type == kCGEventLeftMouseUp);
        assert(s.send({LD_KEY, 4, 1}) == 2);
        s.asleep = false;
        waitFor("same session after sleep", [&] { return s.started == 2; });
        s.expect(hidpi ? s.extra : s.main, hidpi ? 3840 : 1920);
        assert(s.list.active == original && s.wakeRequests == 1 && s.created == unsigned(hidpi));
        assert(s.send({LD_MOVE, 65535, 0}) == 3 && s.last().position.x == 1919);
    }
    for (auto error : {SCStreamErrorUserStopped, SCStreamErrorUserDeclined}) {
        Session s;
        s.start(3840);
        s.expect(s.extra, 3840);
        s.asleep = true;
        s.status(SCFrameStatusStopped);
        s.interruption(error);
        waitFor("capture explicitly stopped", [&] { return !s.error.empty(); });
        auto until = luma::Clock::now() + 380ms;
        while (luma::Clock::now() < until)
            pump();
        assert(s.started == 1 && !s.wakeRequests && !s.removed);
    }
    puts("PASS sleep on blank, stopped, suspended or scan, input gated, 4K retained, explicit stop honored");
}

static void wakeRaces() {
    {
        Session s;
        s.holdStart = true;
        s.start(1920);
        waitFor("first start", [&] { return bool(s.resume); });
        s.asleep = s.holdWake = true;
        s.holdStart = false;
        s.resume([NSError errorWithDomain:SCStreamErrorDomain code:SCStreamErrorFailedToStart userInfo:nil]);
        s.resume = nil;
        waitFor("sleep during startup", [&] { return !s.error.empty() || (s.wakeRequests && !s.current); });
        assert(s.error.empty() && s.wakeRequests == 1 && !s.created);
        s.asleep = false;
        s.expect(s.main, 1920);
        assert(s.started == 2);
    }
    {
        Session s;
        s.start(1920);
        s.expect(s.main, 1920);
        s.holdInput = true;
        s.next = {LD_KEY, 4, 1};
        s.input.release();
        assert(s.inputTaken.try_acquire_for(2s));
        s.asleep = true;
        s.status(SCFrameStatusStopped);
        waitFor("wake to same source", [&] { return s.started == 2; });
        s.expect(s.main, 1920);
        s.releaseInput.release();
        assert(s.delivered.try_acquire_for(2s));
        assert(s.send({LD_MOVE, 0, 0}) == 1 && s.last().type == kCGEventMouseMoved);
    }
    {
        Session s;
        s.start(1920);
        s.expect(s.main, 1920);
        for (unsigned i = 0; i < 2; ++i) {
            s.status(SCFrameStatusBlank);
            waitFor("attempt after blank", [&] { return s.started == 2 + i; });
            s.expect(s.main, 1920);
        }
        s.status(SCFrameStatusBlank);
        auto until = luma::Clock::now() + 1250ms;
        while (luma::Clock::now() < until)
            pump();
        assert(s.error.empty() && s.started == 3 && !s.current && s.waitingFrames);
        s.permit = false;
        waitFor("permission withdrawal while waiting", [&] { return !s.error.empty(); });
        assert(s.started == 3);
    }
    puts("PASS startup sleep, same-screen stale key, bounded blank retries, permission withdrawal");
}

static void delayedWake() {
    Session s;
    s.side.width = 0;
    s.asleep = s.holdWake = true;
    s.start(1920);
    auto until = luma::Clock::now() + 2300ms;
    while (luma::Clock::now() < until)
        pump();
    assert(s.error.empty() && s.waitingFrames == 1 && s.link->width && !s.current && !s.created);
    assert(s.wakeRequests == 1 && !s.encoders && !s.send({LD_BUTTON, 1, 1}));
    s.asleep = false;
    s.expect(s.main, 1920);
    assert(s.send({LD_MOVE, 0, 0}) == 1);
    puts("PASS long wake sends an intra picture, idles without encoder, drops blind input, resumes");
}

static void switchScreens(unsigned edge, bool web, unsigned rate) {
    Session s;
    s.web = web;
    auto original = bounds(s.main.id);
    auto side = bounds(s.side.id);
    s.start(edge, false, rate);
    s.expect(s.extra, edge);
    assert(s.extra.width == 3840 && s.extra.height() == 2160 && s.extra.scale == 2);
    assert(CGRectEqualToRect(original, bounds(s.extra.id)) && CGRectEqualToRect(side, bounds(s.side.id)));
    assert(s.created == 1 && s.modes == 1 && s.hz == (rate > 60 ? 120u : 60u));
    assert(s.mirrored && s.list.count == 2 && s.list.displays[0].flags == LD_DISPLAY_MAIN);
    const auto primary = s.list.displays[0].id, secondary = s.list.displays[1].id;
    assert(s.list.active == primary && primary != secondary && !s.list.displays[1].flags);
    assert(s.send({LD_MOVE, 0, 0}) == 1 && s.last().position.x == 0);
    assert(s.send({LD_MOVE, 65535, 65535}) == 2);
    assert(s.last().position.x == 1919 && s.last().position.y == 1079);
    assert(s.send({LD_BUTTON, 1, 1}) == 3 && s.last().type == kCGEventLeftMouseDown);
    s.holdStart = true;
    s.selected = secondary;
    waitFor("pending secondary stream", [&] { return bool(s.resume); });
    assert(s.current == s.side.id && s.list.active == secondary);
    assert(s.send({LD_MOVE, 0, 0}) == 4 && s.last().type == kCGEventLeftMouseUp);
    assert(s.last().position.x == 1919);
    assert(s.send({LD_BUTTON, 1, 1}) == 4 && s.send({LD_KEY, 4, 1}) == 4);
    s.resumeCapture();
    s.expect(s.side, 1920);
    assert(s.send({LD_MOVE, 0, 0}) == 5 && s.last().position.x == -1920);
    assert(s.send({LD_DELTA, 9999, 9999}) == 6 && s.last().position.x == -1 && s.last().position.y == 1079);
    s.selected = primary;
    s.expect(s.extra, edge);
    assert(s.list.active == primary && s.announced == 3 && s.created == 1 && !s.removed);
    assert(s.send({LD_MOVE, 65535, 0}) == 7 && s.last().position.x == 1919);
    printf("PASS %up %s, high-resolution main + original secondary, no helper tab, correct input\n", s.height,
           web ? "WebRTC" : "native");
}

static void primaryOnly() {
    {
        Session s;
        s.side.width = 0;
        s.start(2560);
        s.expect(s.extra, 2560);
        assert(s.mirrored && s.list.count == 1 && s.list.displays[0].flags == LD_DISPLAY_MAIN);
        assert(s.send({LD_MOVE, 65535, 65535}) == 1 && s.last().position.x == 1919);
        [s.manager stop];
        assert(s.removed == 1);
        assert(!s.mirrored && s.commits == 1 && s.main.width == 1920);
    }
    {
        Session s;
        s.nativeWidth = 3840;
        s.start(2560);
        s.expect(s.main, 2560);
        assert(s.main.width == 3840 && s.main.scale == 2 && bounds(s.main.id).size.width == 1920);
        assert(!s.created && s.commits == 1 && s.list.count == 2 &&
               s.list.displays[0].flags == LD_DISPLAY_MAIN);
        [s.manager stop];
        waitFor("restore native mode", [&] { return s.commits == 2; });
        assert(s.main.width == 1920);
    }
    {
        Session s;
        s.nativeWidth = 3840;
        s.start(3840);
        s.expect(s.main, 3840);
        s.main.width = 1600;
        s.main.scale = 1;
        [s.manager refresh:0];
        waitFor("user mode change", [&] { return s.started == 2; });
        s.expect(s.main, 1600);
        [s.manager stop];
        waitFor("release after user change", [&] { return s.retired == 2; });
        assert(s.main.width == 1600 && s.commits == 1);
        s.main.width = 1920;
    }
    puts("PASS one main only, native high mode without helper, user changes preserved and restore");
}

static void retainedLayout() {
    for (auto edge : {2560u, 3840u}) {
        Session s;
        s.main.aspect = 10;
        auto original = bounds(s.main.id);
        s.start(edge);
        s.expect(s.extra, edge);
        assert(s.extra.width == 3840 && s.extra.height() == 2400 && s.extra.scale == 2);
        assert(CGRectEqualToRect(original, bounds(s.extra.id)));
        assert(s.width == edge && s.height == (edge == 2560 ? 1600 : 2400));
        assert(s.send({LD_MOVE, 65535, 65535}) == 1);
        assert(CGPointEqualToPoint(s.last().position, CGPointMake(1919, 1199)));
    }
    for (auto edge : {2560u, 3840u}) {
        Session s;
        s.main.width = 3200;
        s.main.scale = 2;
        s.main.aspect = 10;
        s.start(edge);
        s.expect(s.main, std::min(3200u, edge));
        assert(!s.created && !s.commits && s.list.displays[0].flags == LD_DISPLAY_MAIN);
        assert(s.send({LD_MOVE, 65535, 65535}) == 1);
        assert(CGPointEqualToPoint(s.last().position, CGPointMake(1599, 999)));
    }
    {
        Session s;
        s.main.width = 3840;
        s.start(2560);
        s.expect(s.main, 2560);
        assert(!s.created && !s.commits && s.main.scale == 1);
    }
    {
        Session s;
        s.main.width = 1600;
        s.main.aspect = 10;
        s.start(3840);
        s.expect(s.extra, 3200);
        assert(s.extra.width == 3200 && s.height == 2000);
        assert(CGRectEqualToRect(bounds(s.main.id), bounds(s.extra.id)));
    }
    puts("PASS 16:10 layout retained, reuse Retina and large native screens, no upscaling");
}

static void shiftedSecondary() {
    for (auto insertion : {Insertion::Shift, Insertion::WrongOrigin, Insertion::Resize}) {
        Session s;
        s.side.x = 1920;
        s.insertion = insertion;
        s.start(2560);
        if (insertion == Insertion::Shift) {
            s.expect(s.extra, 2560);
            assert(s.mirrored && s.commits == 1 && s.side.x == 1920);
            s.selected = s.list.displays[1].id;
            s.expect(s.side, 1920);
            assert(s.send({LD_MOVE, 0, 0}) == 1 && s.last().position.x == 1920);
        } else {
            s.expect(s.main, 1920);
            assert(!s.mirrored && s.removed == 1 && s.side.x == 1920);
            assert(s.list.displays[0].flags == (LD_DISPLAY_MAIN | LD_DISPLAY_UNAVAILABLE));
            assert(!s.canceled && s.commits == unsigned(insertion == Insertion::WrongOrigin));
            if (insertion == Insertion::Resize)
                assert(s.side.width == 1600 && s.list.displays[1].width == 1600);
        }
    }
    puts("PASS temporary shift of a secondary, strict position check and concurrent resize");
}

static void mirrorFailures() {
    for (unsigned test = 0; test < 5; ++test) {
        Session s;
        s.refuseMirror = test == 0;
        s.refuseCommit = test == 1;
        s.wrongSize = test == 2;
        s.alreadyMirrored = test == 3;
        s.wrongPoints = test == 4;
        s.start(2560, true);
        s.expect(s.main, 1920);
        assert(!s.mirrored && !s.extra.width && s.removed == s.created && s.list.count == 2);
        assert(s.list.displays[0].flags == (LD_DISPLAY_MAIN | LD_DISPLAY_UNAVAILABLE));
        if (test == 0)
            assert(s.canceled == 1 && !s.commits);
        if (test == 3)
            assert(!s.created && !s.commits);
    }
    Session s;
    s.start(2560);
    s.expect(s.extra, 2560);
    s.mirrored = false;
    s.extra.x = 1920;
    [s.manager refresh:0];
    s.expect(s.main, 1920);
    assert(!s.extra.width && s.commits == 1 && s.list.count == 2 &&
           s.list.displays[0].flags == (LD_DISPLAY_MAIN | LD_DISPLAY_UNAVAILABLE));
    puts("PASS refused mirror, failed commit, wrong output, pre-existing mirror, user unmirror");
}

static void legacyAndViewOnly() {
    {
        Session s;
        s.multi = false;
        s.start(3840, true);
        s.expect(s.main, 1920);
        assert(!s.created && !s.modes && !s.announced && !s.polls);
    }
    {
        Session s;
        s.start(1920, true);
        s.expect(s.main, 1920);
        assert(!s.created && s.list.count == 2);
        s.selected = s.list.displays[1].id;
        s.expect(s.side, 1920);
        assert(!s.polls && !s.created);
    }
    puts("PASS legacy single-screen fallback, 1080p and read-only selection without an input thread");
}

static void topology() {
    Session s;
    s.start(1920);
    s.expect(s.main, 1920);
    unsigned main = s.list.active, side = s.list.displays[1].id;
    s.side.width = 0;
    [s.manager refresh:0];
    assert(s.list.count == 1 && s.list.active == main && s.started == 1);
    s.side.width = 1920;
    [s.manager refresh:0];
    assert(s.list.count == 2 && s.list.displays[1].id != side && s.started == 1 && !s.retired);
    s.selected = s.list.displays[1].id;
    s.expect(s.side, 1920);
    auto token = s.list.active;
    s.side.width = 3840;
    [s.manager refresh:0];
    waitFor("resized source", [&] { return s.started == 3; });
    s.expect(s.side, 1920);
    assert(s.list.active == token);
    // Stop routing input to a disconnected screen immediately, even before
    // the next directory scan makes the main screen active again.
    assert(s.send({LD_MOVE, 0, 0}) == 1);
    s.side.width = 0;
    assert(s.send({LD_BUTTON, 1, 1}) == 1);
    [s.manager refresh:0];
    s.expect(s.main, 1920);
    assert(s.list.count == 1 && s.list.active == main);
    assert(s.send({LD_MOVE, 0, 0}) == 2 && s.last().position.x == 0);
    puts("PASS topology-only updates, fresh reconnect token, resize, negotiated capture limit and unplug");
}

static void firstClick() {
    Session s;
    s.start(1920);
    s.expect(s.main, 1920);
    assert(s.send({LD_BUTTON, 1, 1}) == 1 && s.last().type == kCGEventLeftMouseDown);
    assert(s.send({LD_BUTTON, 1, 0}) == 2 && s.last().type == kCGEventLeftMouseUp);
    s.holdStart = true;
    s.selected = s.list.displays[1].id;
    waitFor("secondary before first click", [&] { return bool(s.resume); });
    assert(s.send({LD_MOVE, 0, 0}) == 2);
    s.resumeCapture();
    assert(s.send({LD_BUTTON, 1, 1}) == 3 && s.last().type == kCGEventLeftMouseDown &&
           s.last().position.x < 0);
    assert(s.send({LD_BUTTON, 1, 0}) == 4 && s.last().type == kCGEventLeftMouseUp);
    puts("PASS first click without prior motion after startup and after leaving the closed input gate");
}
static void interruptedInput(bool returnToOrigin) {
    Session s;
    s.start(1920);
    s.expect(s.main, 1920);
    assert(s.send({LD_MOVE, 1, 1}) == 1);
    // Suspend the input worker after it has dequeued a click for the old
    // display, but before it reacquires the pointer target lock.
    const auto original = s.revision.load();
    s.holdInput = true;
    s.next = {LD_BUTTON, 1, 1};
    s.input.release();
    assert(s.inputTaken.try_acquire_for(2s));
    s.selected = s.list.displays[1].id;
    s.expect(s.side, 1920);
    if (returnToOrigin) {
        s.selected = s.list.displays[0].id;
        s.expect(s.main, 1920);
    }
    assert(s.revision == original + (returnToOrigin ? 2u : 1u));
    s.releaseInput.release();
    assert(s.delivered.try_acquire_for(2s));
    assert(s.send({LD_MOVE, 0, 0}) == 2 && s.last().type == kCGEventMouseMoved);
    assert(s.last().position.x == (returnToOrigin ? 0 : -1920));
    puts(returnToOrigin ? "PASS old click rejected after switching away and back to the original ID"
                        : "PASS old click rejected across a complete switch");
}
static void unavailable() {
    for (unsigned i = 0; i < 3; ++i) {
        Session s;
        s.available = i != 0;
        s.accept = i != 1;
        s.rejectVirtual = i == 2;
        s.start(3840, true);
        s.expect(s.main, 1920);
        assert(s.list.count == 2 && s.list.active == s.list.displays[0].id);
        assert(s.list.displays[0].flags == (LD_DISPLAY_MAIN | LD_DISPLAY_UNAVAILABLE));
        assert(!s.extra.width && s.removed == s.created && s.created == unsigned(i == 2));
        assert(!s.polls && s.started == 1 + s.created);
    }
    puts("PASS missing virtual driver, rejected settings and stream-start failure fall back to main");
}

static void reconnectWhileRetiring() {
    Session s;
    s.delayedRemoval = true;
    s.start(2560, true);
    s.expect(s.extra, 2560);
    [s.manager stop];
    waitFor("old stream stopped", [&] { return !s.current; });
    assert(s.removed && s.extra.width == 3840 && s.extra.scale == 2);
    LDConfig config{LD_MAC, 3840, 60, 60, LD_AVC, LD_VIEW_ONLY};
    s.manager = [[LDDesktop alloc] initWithLink:s.link settings:config error:[](std::string) { abort(); }];
    [s.manager start];
    auto until = luma::Clock::now() + 125ms;
    while (luma::Clock::now() < until)
        pump();
    assert(!s.current && s.started == 1 && s.created == 1 && s.announced == 1);
    s.extra.width = 0;
    s.delayedRemoval = false;
    s.expect(s.extra, 3840);
    assert(s.list.count == 2 && s.list.displays[0].flags == LD_DISPLAY_MAIN && s.created == 2);
    puts("PASS 2K to 4K reconnect waits for the previous display to disappear");
}
static void secondaryStartupFailure() {
    Session s;
    s.rejectSide = true;
    s.start(1920);
    s.expect(s.main, 1920);
    const auto main = s.list.active;
    s.selected = s.list.displays[1].id;
    waitFor("rejected secondary rollback", [&] { return s.started >= 3 || !s.error.empty(); });
    assert(s.error.empty() && s.list.active == main);
    s.expect(s.main, 1920);
    assert(s.send({LD_MOVE, 0, 0}) == 1 && s.last().position.x == 0);
    puts("PASS failed physical secondary start restores the main stream and input on the same session");
}

static void stopDuringStartup() {
    {
        Session s;
        s.start(2560);
        assert(s.created && !s.started && !s.announced);
        [s.manager stop];
        assert(s.removed);
    }
    {
        Session s;
        s.hiddenVirtual = true;
        s.start(3840);
        waitFor("content enumeration", [&] { return s.enumerated > 0; });
        [s.manager stop];
        s.hiddenVirtual = false;
        auto until = luma::Clock::now() + 120ms;
        while (luma::Clock::now() < until)
            pump();
        assert(s.enumerated == 1 && s.removed && !s.started && !s.announced && !s.polls);
    }
    {
        Session s;
        s.holdStart = true;
        s.start(2560);
        waitFor("held start", [&] { return bool(s.resume); });
        s.link->cancel();
        [s.manager stop];
        waitFor("retire before callback", [&] { return s.removed > 0 && !s.current; });
        assert(!s.current && !s.polls);
        s.resumeCapture();
        assert(!s.polls && !s.current && s.error.empty());
    }
    {
        Session s;
        s.deny = true;
        s.start(2560);
        waitFor("rejected directory", [&] { return !s.error.empty(); });
        assert(!s.started && !s.polls && !s.announced);
    }
    puts("PASS idempotent stop during mode selection, enumeration, delayed stream start and publish denial");
}

static void spotlight() {
    Session s;
    s.start(1920);
    s.expect(s.main, 1920);
    unsigned total = 0;
    auto check = [&](int hid, bool down, CGKeyCode key, CGEventFlags flags) {
        assert(s.send({LD_KEY, hid, down}) == ++total);
        auto event = s.last();
        assert(event.type == (down ? kCGEventKeyDown : kCGEventKeyUp));
        assert(event.key == key && event.flags == flags && !(event.flags & kCGEventFlagMaskControl));
    };
    for (auto modifier : {227, 231}) {
        CGKeyCode key = modifier == 227 ? 55 : 54;
        check(modifier, true, key, kCGEventFlagMaskCommand);
        check(44, true, 49, kCGEventFlagMaskCommand);
        check(44, false, 49, kCGEventFlagMaskCommand);
        // C and V can share a held modifier. Neither an IME action nor a
        // release may consume Command between the two editing shortcuts.
        check(6, true, 8, kCGEventFlagMaskCommand);
        check(6, false, 8, kCGEventFlagMaskCommand);
        check(25, true, 9, kCGEventFlagMaskCommand);
        check(25, false, 9, kCGEventFlagMaskCommand);
        check(modifier, false, key, 0);
    }
    puts("PASS left/right Command + Space, C and V, exact Command mask and release without Control");
}

static void deniedCapture() {
    Session s;
    s.start(2560);
    s.expect(s.extra, 2560);
    s.permit = false;
    s.selected = s.list.displays[1].id;
    waitFor("permission denial", [&] { return !s.error.empty(); });
    // Do not implicitly retry the primary screen after a permission denial.
    assert(!s.current && s.started == 1 && s.retired == 1 && s.enumerated == 2);
    assert(!s.send({LD_BUTTON, 1, 1}));
    puts("PASS permission withdrawal blocks fallback and pending input");
}
static void stuckMode() {
    Session s;
    s.slowMode = true;
    s.delayedRemoval = true;
    s.start(3840, true);
    s.expect(s.main, 1920);
    assert(!s.modes && !s.commits && s.created == 1 && s.removed == 1 && s.extra.width == 1920);
    // The WindowServer may still enumerate a virtual display for a short
    // interval after its owner was released. Never offer it as a real screen.
    [s.manager refresh:0];
    assert(s.list.count == 2 && (s.list.displays[0].flags & LD_DISPLAY_UNAVAILABLE));
    s.extra.width = 0;
    [s.manager refresh:0];
    assert(s.started == 1 && s.announced == 1);
    puts("PASS bounded mode discovery, fallback and suppression of a retiring virtual display");
}
int main() {
    @autoreleasepool {
        asleepAtConnect();
        headlessStart();
        sleepWhileConnected();
        wakeRaces();
        delayedWake();
        switchScreens(2560, false, 120);
        switchScreens(3840, true, 60);
        primaryOnly();
        retainedLayout();
        shiftedSecondary();
        mirrorFailures();
        legacyAndViewOnly();
        reconnectWhileRetiring();
        topology();
        unavailable();
        stopDuringStartup();
        firstClick();
        secondaryStartupFailure();
        interruptedInput(false);
        interruptedInput(true);
        spotlight();
        deniedCapture();
        stuckMode();
    }
}

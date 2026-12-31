// Only CoreText in memory. Never opens the user's display, settings or sound
// devices. The temporary 127.0.0.1 link lives for one child process.
#define main localTextTest
#include "desktop-text.mm"
#undef main
#include "quality-common.hpp"
#include "browser-refresh.hpp"
#include "browser-input.hpp"
#include <sys/stat.h>

// Tile the original 12-14 point CoreText test at native pixels. A resized
// 1080p frame would not exercise a true 2160p encoder/decoder.
static CVPixelBufferRef tiled(const Page& src, luma::Size bounds, CVPixelBufferPoolRef pool) {
    if (bounds.w == W)
        return picture(src);
    CVPixelBufferRef pb = nullptr;
    assert(CVPixelBufferPoolCreatePixelBuffer(nullptr, pool, &pb) == kCVReturnSuccess);
    assert(CVPixelBufferLockBaseAddress(pb, 0) == noErr);
    auto dst = static_cast<uint8_t*>(CVPixelBufferGetBaseAddress(pb));
    for (unsigned y = 0; y < bounds.h; ++y) {
        auto row = dst + y * CVPixelBufferGetBytesPerRow(pb);
        for (unsigned x = 0; x < bounds.w; x += W)
            memcpy(row + x * 4, src.data() + (y % H) * W, std::min<unsigned>(W, bounds.w - x) * 4);
    }
    CVPixelBufferUnlockBaseAddress(pb, 0);
    return pb;
}

static int exercise(const Vault& v, bool view, unsigned pass) {
    @autoreleasepool {
        unsigned edge = getenv("LUMA_BROWSER_EDGE") ? atoi(getenv("LUMA_BROWSER_EDGE")) : W;
        assert(edge == W || edge == 2560 || edge == 3840);
        luma::Size actual{edge, edge * 9 / 16};
        auto cfg = config(LD_MAC,2,100,LD_AVC,LD_MAP|LD_ADAPTIVE|LD_AUDIO|LD_SHARP|LD_FILES|LD_CLIP);
        if (getenv("LUMA_BROWSER_CAP")) cfg.mbps=std::clamp<unsigned>(atoi(getenv("LUMA_BROWSER_CAP")),12,100);
        BrowserRefresh refresh(view);
        BrowserInputProbe probe(LD_MAC);
        auto c = std::make_shared<Link>(ld_connect_bound(1, "", 59327, std::to_string(ld_pin()).c_str(), cfg,
                                                         refresh.initial(v), LD_PIN, "127.0.0.1"));
        assert(c->s);
        quality::wait(c,LD_READY);
        refresh.ready(c->s, v);
        auto base = textPage();
        bool detail = getenv("LUMA_BROWSER_DETAIL") && view;
        bool compare = getenv("LUMA_BROWSER_SAMPLE") || detail;
        if (compare) quality::write("target/browser-reference.bgra",base.data());
        if (!pass) {
            char token[65]{};
            assert(ld_web_token(v.get(),0,token,sizeof token)==64);
            printf("TOKEN %s\n",token);
            fflush(stdout);
            for (volatile char &ch:token) ch=0;
        }
        auto live=quality::wait(c,LD_LIVE);
        cfg=live.config;
        assert(strstr(live.text,"WebRTC") && ld_stats(c->s).transport==3);
        assert(cfg.max_edge==edge && cfg.fps==60 && cfg.codec==LD_AVC);
        assert(bool(cfg.flags & LD_VIEW_ONLY)==view && bool(cfg.flags & LD_AUDIO)==!view);
        assert(!(cfg.flags & (LD_FILES|LD_CLIP)));
        assert(cfg.flags & LD_SHARP);
        std::atomic<unsigned> sent=0;
        unsigned audio=0,mouse=0,keyCount=0,ime=0,pos=0,shown=0,decoded=0;
        unsigned encoderWait=0, transportWait=0, late=0;
        Encoder enc([&](const Bytes& b,unsigned codec,bool key){
            if (ld_video(c->s,b.data(),b.size(),actual.w,actual.h,codec,key)) ++sent;
        });
        assert(enc.prepare(actual,cfg,!getenv("LUMA_BROWSER_BASELINE")));
        NSDictionary* attrs = @{
            (__bridge id)kCVPixelBufferIOSurfacePropertiesKey : @{},
            (__bridge id)kCVPixelBufferWidthKey : @(actual.w),
            (__bridge id)kCVPixelBufferHeightKey : @(actual.h),
            (__bridge id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA)
        };
        CVPixelBufferPoolRef pool=nullptr;
        assert(CVPixelBufferPoolCreate(nullptr,nullptr,(__bridge CFDictionaryRef)attrs,&pool)==kCVReturnSuccess);
        auto holder=std::unique_ptr<__CVPixelBufferPool,decltype(&CVPixelBufferPoolRelease)>(pool,CVPixelBufferPoolRelease);
        bool latency = getenv("LUMA_BROWSER_LATENCY") && !view && !pass;
        auto p=base;
        auto start=Clock::now();
        auto audioAt=start;
        auto duration=getenv("LUMA_BROWSER_SOAK_SECONDS");
        int soak=duration && !view && !pass ? std::clamp(atoi(duration),0,3600) : 0;
        for (int i=0;i<1800+60*soak;++i){
            @autoreleasepool {
                auto slot=start+std::chrono::microseconds(i*1000000ll/60);
                std::this_thread::sleep_until(slot);
                refresh.tick(c->s);
                LDEvent ev{};
                while (ld_poll(c->s,&ev)) {
                    assert(ev.kind!=LD_APPROVE);
                    if (ev.kind==LD_END) {
                        refresh.checkEnd(ev);
                        probe.check(!view && !pass,cfg.platform);
                        enc.flush();
                        fprintf(stderr,"Mac WebRTC %s: %u frames, %u Opus, %u mouse, %u key, %u IME, peak displayed/decode %u/%u fps\n",
                            view ? "view" : "control",sent.load(),audio,mouse,keyCount,ime,shown,decoded);
                        fprintf(stderr,"Mac slots missed: encoder %u, transport %u, late %u\n",encoderWait,transportWait,late);
                        assert(sent>40 && shown && decoded);
                        if (view) assert(!audio && !mouse && !keyCount && !ime && !pos);
                        else if (pass) assert(audio>40 && !mouse && !keyCount && !ime);
                        else assert(audio>40 && mouse==(latency?34:2) && keyCount==2 && ime==1 && pos);
                        return 0;
                    }
                }
                for (;;) {
                    Media m;
                    if (ld_receive(c->s,&m,0)!=1) break;
                    auto input=m.input;
                    if(input.kind==LD_RESET) continue;
                    assert(!view);
                    if(probe.consume(input)) continue;
                    if(input.kind==LD_BUTTON && input.x==1){assert(input.y==!(mouse%2)); ++mouse;}
                    if(input.kind==LD_KEY && input.x==4){assert(input.y==!keyCount);++keyCount;}
                    if(input.kind==LD_IME) ++ime;
                    if(input.kind==LD_MOVE && abs(input.x-32768)<180 && abs(input.y-32768)<180) ++pos;
                }
                auto stats=ld_stats(c->s);
                if (getenv("LUMA_BROWSER_PROFILE") && i%60==59) {
                    fprintf(stderr,"period %u sent=%u fps=%u display=%u decode=%u rtt=%u kbps=%u budget=%u pending=%u blocked=%u missed_e=%u n=%u hw=%d\n",unsigned(i/60)+1,sent.load(),stats.fps,stats.viewer_fps,stats.viewer_decoded,stats.rtt_ms,stats.kbps,stats.target_kbps,stats.pending,stats.blocked_ms,encoderWait,transportWait,int(enc.hardware()));
                }
                shown=std::max(shown,stats.viewer_fps);
                decoded=std::max(decoded,stats.viewer_decoded);
                while (!view && Clock::now()>=audioAt){
                    const uint8_t silence[]={0xf4,0xff,0xfe};
                    if (ld_audio_send(c->s,audio,silence,sizeof silence)) ++audio;
                    audioAt+=10ms;
                }
                if (detail && i>=60 && i<270) {
                    if (i==90) {
                        assert(enc.idle());
                        auto still=tiled(p,actual,pool);
                        assert(CVPixelBufferLockBaseAddress(still,kCVPixelBufferLock_ReadOnly)==kCVReturnSuccess);
                        ld_still(c->s,static_cast<const uint8_t*>(CVPixelBufferGetBaseAddress(still)),
                                 CVPixelBufferGetBytesPerRow(still),actual.w,actual.h);
                        CVPixelBufferUnlockBaseAddress(still,kCVPixelBufferLock_ReadOnly);
                        CVPixelBufferRelease(still);
                    }
                    continue;
                }
                // Match the production capture path: retry the current surface
                // if a credit is due during this slot, never queue a stale frame.
                if (Clock::now()>slot+16ms) { ++late; continue; }
                unsigned request=0;
                do {
                    if (enc.ready() && (request=ld_wants_frame(c->s))) break;
                    std::this_thread::sleep_for(2ms);
                }while (Clock::now()<slot+10ms);
                if (!request) {
                    if (enc.ready()) ++transportWait;
                    else ++encoderWait;
                } else {
                    if (detail && i<60) p=base;
                    else if (compare) caret(p,i);
                    else quality::draw(p,base,i%quality::count);
                    // Synthetic input-to-presentation benchmark. The marker
                    // does not change until the host sees the button release.
                    if (latency) {
                        for (int row=0; row<48; ++row)
                            std::fill_n(p.data()+W*row,48,(mouse/2)%2 ? 0xffffffffu : 0xff000000u);
                    }
                    auto pb=tiled(p,actual,pool);
                    assert(enc.submit(pb,CMTimeMake(i,60),request==2,stats.target_kbps));
                    CVPixelBufferRelease(pb);
                }
            }
        }
        enc.flush();
        return 1;
    }
}

int main(int argc, char** argv) {
    @autoreleasepool {
        struct stat pipeInfo{};
        if (argc != 2 || (strcmp(argv[1], "view") && strcmp(argv[1], "control")) ||
            fstat(1, &pipeInfo) || (!S_ISFIFO(pipeInfo.st_mode) && !S_ISSOCK(pipeInfo.st_mode)))
            return 2;
        const bool view = !strcmp(argv[1], "view");
        Vault v(ld_vault_open(nullptr, 0));
        assert(v && ld_web_add(v.get(), "工作室的 Mac", view));
        auto code=exercise(v,view,0);
        if (!code && !view && getenv("LUMA_BROWSER_RECOVER")) {
            std::this_thread::sleep_for(350ms);
            return exercise(v,view,1);
        }
        return code;
    }
}

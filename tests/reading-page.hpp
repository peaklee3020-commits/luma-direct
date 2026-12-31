#pragma once
// Generate more than two pages of distinct lines inside fixed sidebars.
// No rows wrap from one end to the other.
struct ReadingPage {
    int top = quality::px(58), bottom = H - quality::px(104);
    int left = quality::px(303), right = W - quality::px(242);
    int width = right - left, height = bottom - top + quality::px(6 * 360) + 4;
    Page text;
    ReadingPage() : text(width * height, 0xff161616) {
        CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        auto ctx =
            CGBitmapContextCreate(text.data(), width, height, 8, width * 4, space,
                                  unsigned(kCGImageAlphaPremultipliedFirst) | kCGBitmapByteOrder32Little);
        assert(ctx);
        double density = double(W) / 1920;
        CGContextScaleCTM(ctx, density, density);
        uint32_t state = 8523;
        auto random = [&] {
            state = state * 1664525U + 1013904223U;
            return state >> 8;
        };
        NSString* alphabet =
            @"一二三四五六七八九十核对连接设备屏幕菜单字符行号代码输入显示当前变更流畅颜色文章排版测试文档列"
            @"表按钮滚动更新传输窗口状态大小开关检查收发时间。合成图像页面独立结果。";
        for (int i = 0; i < 160; ++i) {
            @autoreleasepool {
                auto msg = [NSMutableString stringWithFormat:@"%03d    key[%08x] =  ", i, random()];
                unsigned n = 23 + random() % 47;
                for (unsigned j = 0; j < n; ++j)
                    [msg appendFormat:@"%C", [alphabet characterAtIndex:random() % alphabet.length]];
                auto font = CTFontCreateWithName(CFSTR("PingFangSC-Regular"), 12 + i % 3, nullptr);
                auto color = i % 7 == 0 ? CGColorCreateSRGB(.3, .8, .6, 1)
                                        : (i % 3 == 0 ? CGColorCreateSRGB(.45, .65, 1, 1)
                                                      : CGColorCreateSRGB(.94, .94, .94, 1));
                NSDictionary* style = @{
                    (__bridge id)kCTFontAttributeName : (__bridge id)font,
                    (__bridge id)kCTForegroundColorAttributeName : (__bridge id)color
                };
                auto line = CTLineCreateWithAttributedString(
                    (__bridge CFAttributedStringRef)
                        [[NSAttributedString alloc] initWithString:msg attributes:style]);
                CGContextSetTextPosition(ctx, 25. + i % 7 * 10, height / density - 22 - i * 22);
                CTLineDraw(line, ctx);
                CFRelease(line);
                CGColorRelease(color);
                CFRelease(font);
            }
        }
        CGContextRelease(ctx);
        CGColorSpaceRelease(space);
    }
    void paint(Page& frame, const Page& base, unsigned tick) const {
        // Alternate vertical scrolling and stationary text with a moving caret.
        int t = tick % 1440;
        int off = quality::px(6 * std::clamp(t < 1080 ? t - 360 : 1440 - t, 0, 360));
        if (!tick)
            frame = base;
        for (int y = top; y < bottom; ++y)
            memcpy(frame.data() + y * W + left, text.data() + (y - top + off) * width, width * 4);
        caret(frame, int(tick));
    }
};

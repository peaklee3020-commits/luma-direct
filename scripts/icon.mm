#import <AppKit/AppKit.h>
// Rasterize the same two opposed arrows used in the app's navigation.
int main() {
    @autoreleasepool {
        for (int size = 16; size <= 1024; size *= 2) {
            NSBitmapImageRep* bmp = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:nullptr
                                                                            pixelsWide:size
                                                                            pixelsHigh:size
                                                                         bitsPerSample:8
                                                                       samplesPerPixel:4
                                                                              hasAlpha:YES
                                                                              isPlanar:NO
                                                                        colorSpaceName:NSDeviceRGBColorSpace
                                                                           bytesPerRow:0
                                                                          bitsPerPixel:0];
            [NSGraphicsContext saveGraphicsState];
            [NSGraphicsContext setCurrentContext:[NSGraphicsContext graphicsContextWithBitmapImageRep:bmp]];
            NSAffineTransform* t = [NSAffineTransform transform];
            [t scaleBy:size / 100.];
            [t concat];
            NSBezierPath* bg = [NSBezierPath bezierPathWithRoundedRect:NSMakeRect(5, 5, 90, 90)
                                                               xRadius:21
                                                               yRadius:21];
            auto gradient = [[NSGradient alloc]
                initWithStartingColor:[NSColor colorWithSRGBRed:.085 green:.24 blue:.29 alpha:1]
                          endingColor:[NSColor colorWithSRGBRed:.018 green:.083 blue:.145 alpha:1]];
            [gradient drawInBezierPath:bg angle:-80];
            for (int i = 0; i < 2; i++) {
                auto line = [NSBezierPath bezierPath];
                line.lineCapStyle = NSLineCapStyleRound;
                line.lineJoinStyle = NSLineJoinStyleRound;
                line.lineWidth = 8;
                [line moveToPoint:NSMakePoint(27, 54)];
                [line lineToPoint:NSMakePoint(35, 64)];
                [line lineToPoint:NSMakePoint(69, 64)];
                [line moveToPoint:NSMakePoint(58, 75)];
                [line lineToPoint:NSMakePoint(69, 64)];
                [line lineToPoint:NSMakePoint(58, 53)];
                [(i ? [NSColor colorWithSRGBRed:.27 green:.94 blue:.76 alpha:1]
                    : NSColor.whiteColor) setStroke];
                [line stroke];
                t = [NSAffineTransform transform];
                [t translateXBy:100 yBy:100];
                [t rotateByDegrees:180];
                [t concat];
            }
            [NSGraphicsContext restoreGraphicsState];
            auto data = [bmp representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
            if (![data writeToFile:[NSString stringWithFormat:@"target/icons/%d.png", size] atomically:YES])
                return 1;
        }
    }
}

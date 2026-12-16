// SPDX-License-Identifier: BSD-2-Clause-Patent
// y700hello: a test client for WindowServer's first frame. One borderless window over the whole screen, above the shield windows,
// with a colour gradient and a line of text: smooth colours and letters that only a real compositor puts there. No titlebar, no
// shadow, no visual effect view, so Core Animation's software renderer never meets a blurred backdrop. Started by launchd as root.
#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>

@interface Y700View : NSView
@end

@implementation Y700View
- (BOOL)isOpaque { return YES; }
- (void)drawRect:(NSRect)dirty
{
    NSRect b = self.bounds;
    NSGradient *g = [[NSGradient alloc] initWithStartingColor:[NSColor colorWithSRGBRed:0.95 green:0.45 blue:0.10 alpha:1]
                                                 endingColor:[NSColor colorWithSRGBRed:0.05 green:0.20 blue:0.55 alpha:1]];
    [g drawInRect:b angle:90];
    CGFloat size = MAX(16, MIN(b.size.width, b.size.height) / 12);
    NSDictionary *a = @{NSFontAttributeName: [NSFont boldSystemFontOfSize:size], NSForegroundColorAttributeName: NSColor.whiteColor};
    NSString *text = @"Y700 · WindowServer";
    NSSize t = [text sizeWithAttributes:a];
    [text drawAtPoint:NSMakePoint((b.size.width - t.width) / 2, (b.size.height - t.height) / 2) withAttributes:a];
    fprintf(stderr, "y700hello: drew %.0fx%.0f, text %.0fx%.0f\n", b.size.width, b.size.height, t.width, t.height);
}
@end

int main(void)
{
    @autoreleasepool {
        fprintf(stderr, "y700hello: start\n");
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        NSScreen *s = NSScreen.mainScreen;
        NSRect f = s ? s.frame : NSMakeRect(0, 0, 800, 600);
        fprintf(stderr, "y700hello: %lu screen(s), using %.0fx%.0f\n", (unsigned long)NSScreen.screens.count, f.size.width, f.size.height);
        NSWindow *w = [[NSWindow alloc] initWithContentRect:f styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:NO];
        w.level = CGShieldingWindowLevel() + 1;
        w.opaque = YES;
        w.hasShadow = NO;
        w.backgroundColor = NSColor.blackColor;
        w.contentView = [[Y700View alloc] initWithFrame:NSMakeRect(0, 0, f.size.width, f.size.height)];
        [w orderFrontRegardless];
        fprintf(stderr, "y700hello: window %ld ordered front at level %ld\n", (long)w.windowNumber, (long)w.level);
        [NSApp run];
    }
    return 0;
}

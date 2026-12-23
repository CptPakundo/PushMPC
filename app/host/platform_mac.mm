// macOS part of the host (platform.h): an AppKit window around WKWebView. What Linux and macOS share: platform_posix.h.
#import <Cocoa/Cocoa.h>
#include <dispatch/dispatch.h>
#include <fcntl.h>
#include <stdexcept>
#include <unistd.h>
#include "../../engine/include/pushmpc/pm_names.h"
#include "platform.h"
#include "platform_posix.h"
#include "tray_menu.h"

namespace {
using pm::app::TrayItem;
constexpr CGFloat kWidth = 960, kHeight = 720, kIconSide = 18;   // the menu bar's own measure
NSWindow* g_wnd = nil;
dispatch_source_t g_listen = nil, g_store = nil;
std::function<void()> g_again, g_closed, g_start;
std::function<std::vector<TrayItem>()> g_menu;
std::function<void(const TrayItem&)> g_pick;
std::vector<TrayItem> g_rows;   // as the open menu shows them
NSStatusItem* g_icon = nil;

NSString* Words(const char* s) { return [NSString stringWithUTF8String:s]; }
void Forward()
{
    if (pm::app::os::Hidden() || !g_wnd) return;
    [NSApp activateIgnoringOtherApps:YES];
    [g_wnd makeKeyAndOrderFront:nil];
}
void Closed()
{
    [g_wnd orderOut:nil];
    if (g_closed) g_closed();
}
}  // namespace

// the window only hides: the web view in it goes first, then Close takes the window. Quit (the menu, the Dock, a log-out) ends the program
// where it stands: every change is saved when it is made
@interface PmHost : NSObject <NSApplicationDelegate, NSWindowDelegate, NSMenuDelegate>
@end
@implementation PmHost
- (BOOL)windowShouldClose:(NSWindow*)w { Closed(); return NO; }
- (BOOL)applicationShouldHandleReopen:(NSApplication*)app hasVisibleWindows:(BOOL)any { if (g_start) g_start(); return NO; }   // a second start from the Finder or the Dock
- (void)pick:(NSMenuItem*)i { const TrayItem x = g_rows[size_t([i tag])]; g_pick(x); }
- (void)menuNeedsUpdate:(NSMenu*)menu   // the icon's menu, asked for anew each time it opens
{
    g_rows = g_menu();
    [menu removeAllItems];
    NSMenu* sub = nil;
    for (size_t i = 0; i < g_rows.size(); ++i) {
        const TrayItem& r = g_rows[i];
        if (!r.menu.empty() && (!sub || ![[sub title] isEqualToString:Words(r.menu.c_str())])) {
            sub = [[NSMenu alloc] initWithTitle:Words(r.menu.c_str())];
            [[menu addItemWithTitle:Words(r.menu.c_str()) action:nullptr keyEquivalent:@""] setSubmenu:sub];
        }
        NSMenuItem* one = [(r.menu.empty() ? menu : sub) addItemWithTitle:Words(r.text.c_str()) action:@selector(pick:) keyEquivalent:@""];
        [one setTarget:self];
        [one setTag:NSInteger(i)];
        [one setState:r.mark > 0 ? NSControlStateValueOn : NSControlStateValueOff];
    }
}
@end

namespace {
PmHost* g_host = nil;

// a Mac program's keys are its menu's: without these rows no copy, no paste, no Cmd+W and no Cmd+Q
void MakeMenu()
{
    struct Row { const char* menu; NSString* title; SEL does; NSString* key; };
    NSString* quit = [@"Quit " stringByAppendingString:Words(pm::names::kTrayTipA)];
    const Row rows[] = {
        { pm::names::kTrayTipA, quit, @selector(terminate:), @"q" },
        { "Edit", @"Cut", @selector(cut:), @"x" }, { "Edit", @"Copy", @selector(copy:), @"c" },
        { "Edit", @"Paste", @selector(paste:), @"v" }, { "Edit", @"Select All", @selector(selectAll:), @"a" },
        { "Window", @"Minimize", @selector(performMiniaturize:), @"m" }, { "Window", @"Close", @selector(performClose:), @"w" },
    };
    NSMenu *bar = [[NSMenu alloc] initWithTitle:@""], *menu = nil;
    for (const Row& r : rows) {
        if (!menu || ![[menu title] isEqualToString:Words(r.menu)]) {
            menu = [[NSMenu alloc] initWithTitle:Words(r.menu)];
            [[bar addItemWithTitle:Words(r.menu) action:nullptr keyEquivalent:@""] setSubmenu:menu];
        }
        [menu addItemWithTitle:r.title action:r.does keyEquivalent:r.key];
    }
    [NSApp setMainMenu:bar];
}
dispatch_source_t Watch(dispatch_source_type_t type, int fd, unsigned long what, void (^f)(void))
{
    dispatch_source_t s = dispatch_source_create(type, uintptr_t(fd), what, dispatch_get_main_queue());
    dispatch_source_set_event_handler(s, f);
    dispatch_resume(s);
    return s;
}
void MakeApp()   // once: the program as the system knows it
{
    if (g_host) return;
    [NSApplication sharedApplication];
    g_host = [[PmHost alloc] init];
    [NSApp setDelegate:g_host];
    MakeMenu();
}
}  // namespace

namespace pm { namespace app { namespace os {

void* MakeWindow()
{
    MakeApp();
    [NSApp setActivationPolicy:Hidden() ? NSApplicationActivationPolicyProhibited : NSApplicationActivationPolicyRegular];
    g_wnd = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, kWidth, kHeight)
                                        styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
                                          backing:NSBackingStoreBuffered defer:NO];
    if (!g_wnd) throw std::runtime_error("no window");
    [g_wnd setReleasedWhenClosed:NO];
    [g_wnd setTitle:Words(names::kTrayTipA)];
    [g_wnd setDelegate:g_host];
    [g_wnd center];
    return (__bridge void*)g_wnd;
}
void Fill(void*) {}   // the view is the window's content
void Show() { Forward(); }
void OnClosed(std::function<void()> f) { g_closed = std::move(f); }
void Close()   // out of the Dock too: what may stay is the icon beside the clock
{
    [g_wnd setDelegate:nil];
    [g_wnd close];
    g_wnd = nil;
    if (!Hidden()) [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
}
void OnStart(std::function<void()> f)
{
    g_start = std::move(f);
    MakeApp();
    if (!g_listen && Listener() >= 0) g_listen = Watch(DISPATCH_SOURCE_TYPE_READ, Listener(), 0, ^{ if (Told() && g_start) g_start(); });
}
void Loop() { [NSApp run]; }
void EndLoop()
{
    if (g_closed) { g_closed(); return; }
    [NSApp stop:nil];   // looked at after an event: one is given
    [NSApp postEvent:[NSEvent otherEventWithType:NSEventTypeApplicationDefined location:NSZeroPoint modifierFlags:0 timestamp:0 windowNumber:0 context:nil subtype:0 data1:0 data2:0] atStart:YES];
}
void Post(std::function<void()> f) { dispatch_async(dispatch_get_main_queue(), ^{ f(); }); }
bool TrayOn(std::function<std::vector<TrayItem>()> menu, std::function<void(const TrayItem&)> pick)
{
    g_menu = std::move(menu); g_pick = std::move(pick);
    MakeApp();
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
    g_icon = [[NSStatusBar systemStatusBar] statusItemWithLength:NSSquareStatusItemLength];
    [g_icon setAutosaveName:Words(names::kTrayAutosaveMacA)];
    NSImage* logo = [[NSApp applicationIconImage] copy];
    [logo setSize:NSMakeSize(kIconSide, kIconSide)];
    [[g_icon button] setImage:logo];
    [[g_icon button] setToolTip:Words(names::kTrayTipA)];
    NSMenu* m = [[NSMenu alloc] initWithTitle:@""];
    [m setDelegate:g_host];
    [g_icon setMenu:m];
    return true;
}
void TrayOff() { if (g_icon) [[NSStatusBar systemStatusBar] removeStatusItem:g_icon]; g_icon = nil; }
void OnReadAgain(std::function<void()> f)
{
    if (g_store) { dispatch_source_cancel(g_store); g_store = nil; }
    g_again = std::move(f);
    if (!g_again) return;
    const int folder = ::open(SettingsFolder().c_str(), O_EVTONLY | O_CLOEXEC);   // the folder: a save replaces the file
    if (folder >= 0) {
        g_store = Watch(DISPATCH_SOURCE_TYPE_VNODE, folder, DISPATCH_VNODE_WRITE, ^{ if (SettingsChanged() && g_again) g_again(); });
        dispatch_source_set_cancel_handler(g_store, ^{ ::close(folder); });
    }
    SettingsChanged();   // from here on
}
bool Copy(const std::string& text)
{
    NSPasteboard* p = [NSPasteboard generalPasteboard];
    [p clearContents];
    return [p setString:Words(text.c_str()) forType:NSPasteboardTypeString];
}
void Fail(const std::string& why)
{
    const std::string text = "The window could not open: " + why;
    NSLog(@"%@", Words(text.c_str()));
    if (Hidden()) return;
    NSAlert* a = [[NSAlert alloc] init];
    [a setMessageText:Words(text.c_str())];
    [a runModal];
}

} } }  // namespace pm::app::os

// Linux part of the host (platform.h): a GTK 3 window around WebKitGTK's view (the system's own libraries: integrations/linux/setup.sh
// names the packages). What Linux and macOS share: platform_posix.h.
#include <clocale>
#include <dlfcn.h>
#include <filesystem>
#include <stdexcept>
#include <gtk/gtk.h>
#include <glib-unix.h>
#include "../../engine/include/pushmpc/pm_names.h"
#include "platform.h"
#include "platform_posix.h"
#include "tray_menu.h"

namespace pm { namespace app { namespace os {
namespace {
constexpr int kWidth = 960, kHeight = 720;
GtkWidget* g_wnd = nullptr;
GFileMonitor* g_store = nullptr;
guint g_listen = 0;
bool g_end = false;
std::function<void()> g_again, g_closed, g_start;
std::function<std::vector<TrayItem>()> g_menu;
std::function<void(const TrayItem&)> g_pick;

gboolean OnTold(gint, GIOCondition, gpointer)
{
    if (Told() && g_start) g_start();
    return G_SOURCE_CONTINUE;
}
// the window only hides: the web view in it goes first, then Close takes the window
gboolean OnDelete(GtkWidget* w, GdkEvent*, gpointer)
{
    gtk_widget_hide(w);
    if (g_closed) g_closed();
    return TRUE;
}

// the icon beside the clock, by the desktop's own tray library (loaded when there: without it the app has a window only)
struct AppIndicator;
struct TrayLibrary {
    void* lib = nullptr;
    AppIndicator* (*make)(const char* id, const char* icon, int category) = nullptr;
    void (*status)(AppIndicator*, int) = nullptr;
    void (*menu)(AppIndicator*, GtkMenu*) = nullptr;
    bool Load()
    {
        for (const char* n : { "libayatana-appindicator3.so.1", "libappindicator3.so.1" }) if (!lib) lib = ::dlopen(n, RTLD_NOW | RTLD_LOCAL);
        const auto get = [&](auto& f, const char* n) { f = lib ? reinterpret_cast<std::remove_reference_t<decltype(f)>>(::dlsym(lib, n)) : nullptr; return f != nullptr; };
        return get(make, "app_indicator_new") && get(status, "app_indicator_set_status") && get(menu, "app_indicator_set_menu");
    }
} g_tray;
constexpr int kApplication = 0, kActive = 1;   // app-indicator.h: the category, the status
AppIndicator* g_icon = nullptr;

void OnPick(GtkMenuItem* i, gpointer) { const TrayItem x = *static_cast<const TrayItem*>(g_object_get_data(G_OBJECT(i), "row")); g_pick(x); }
void FillTray()   // the desktop keeps a copy of the menu: made anew when a setting changed
{
    GtkWidget *menu = gtk_menu_new(), *sub = nullptr;
    std::string in;
    for (const TrayItem& r : g_menu()) {
        GtkWidget* i = r.mark < 0 ? gtk_menu_item_new_with_label(r.text.c_str()) : gtk_check_menu_item_new_with_label(r.text.c_str());
        if (r.mark >= 0) { gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(i), r.mark > 0); gtk_check_menu_item_set_draw_as_radio(GTK_CHECK_MENU_ITEM(i), !r.menu.empty()); }
        g_object_set_data_full(G_OBJECT(i), "row", new TrayItem(r), [](gpointer p) { delete static_cast<TrayItem*>(p); });
        g_signal_connect(i, "activate", G_CALLBACK(OnPick), nullptr);
        if (!r.menu.empty() && in != r.menu) {
            GtkWidget* head = gtk_menu_item_new_with_label(r.menu.c_str());
            gtk_menu_item_set_submenu(GTK_MENU_ITEM(head), sub = gtk_menu_new());
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), head);
        }
        in = r.menu;
        gtk_menu_shell_append(GTK_MENU_SHELL(in.empty() ? menu : sub), i);
    }
    gtk_widget_show_all(menu);
    g_tray.menu(g_icon, GTK_MENU(menu));
}
void OnStore(GFileMonitor*, GFile*, GFile*, GFileMonitorEvent, gpointer)
{
    if (!SettingsChanged()) return;
    if (g_icon) FillTray();
    if (g_again) g_again();
}
void WatchStore()   // while the window or the icon shows a setting
{
    if (!g_again && !g_icon) { g_clear_object(&g_store); return; }
    if (g_store) return;
    GFile* folder = g_file_new_for_path(SettingsFolder().c_str());   // the folder: a save replaces the file
    g_store = g_file_monitor_directory(folder, G_FILE_MONITOR_NONE, nullptr, nullptr);
    g_object_unref(folder);
    if (g_store) g_signal_connect(g_store, "changed", G_CALLBACK(OnStore), nullptr);
    SettingsChanged();   // from here on
}
bool Desk()   // the toolkit, once: false = no desktop
{
    static const bool there = [] {
        g_set_prgname(names::kAppExeLinuxA);   // the desktop finds the window's entry (kAppDesktopLinux) by it
        gdk_set_program_class(names::kAppExeLinuxA);
        const bool ok = gtk_init_check(nullptr, nullptr);
        std::setlocale(LC_NUMERIC, "C");   // GTK takes the desktop's language for the whole program; settings, presets and the page's JSON write a point
        return ok;
    }();
    return there;
}
bool HasTray()   // who shows the icons says so on the session's bus
{
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (!bus) return false;
    GVariant* r = g_dbus_connection_call_sync(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner",
        g_variant_new("(s)", "org.kde.StatusNotifierWatcher"), G_VARIANT_TYPE("(b)"), G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr);
    gboolean is = FALSE;
    if (r) { g_variant_get(r, "(b)", &is); g_variant_unref(r); }
    g_object_unref(bus);
    return is;
}
// The desktop's own word for dark or light, now and at each change, for the window and the web view in it (GTK 3 does not read it by itself). It
// comes from the desktop's settings portal (GNOME, KDE and others); without one GTK's theme decides
constexpr const char *kPortal = "org.freedesktop.portal.Desktop", *kPortalAt = "/org/freedesktop/portal/desktop", *kPortalSettings = "org.freedesktop.portal.Settings",
                     *kLook = "org.freedesktop.appearance", *kScheme = "color-scheme";
void TakeLook(GVariant* v)   // a number in one wrapping or two; 1 = dark
{
    GVariant* in = g_variant_ref(v);
    while (g_variant_is_of_type(in, G_VARIANT_TYPE_VARIANT)) { GVariant* inner = g_variant_get_variant(in); g_variant_unref(in); in = inner; }
    if (g_variant_is_of_type(in, G_VARIANT_TYPE_UINT32)) g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", gboolean(g_variant_get_uint32(in) == 1), nullptr);
    g_variant_unref(in);
}
void FollowLook()
{
    constexpr int kWaitMs = 1000;   // a portal that hangs does not hold the window
    static GDBusConnection* const bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (!bus) return;
    static const guint told = g_dbus_connection_signal_subscribe(bus, kPortal, kPortalSettings, "SettingChanged", kPortalAt, kLook, G_DBUS_SIGNAL_FLAGS_NONE,
        [](GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar*, GVariant* said, gpointer) {
            GVariant *key = g_variant_get_child_value(said, 1), *v = g_variant_get_child_value(said, 2);
            if (!g_strcmp0(g_variant_get_string(key, nullptr), kScheme)) TakeLook(v);
            g_variant_unref(key); g_variant_unref(v);
        }, nullptr, nullptr);
    (void)told;
    GVariant* r = g_dbus_connection_call_sync(bus, kPortal, kPortalAt, kPortalSettings, "Read", g_variant_new("(ss)", kLook, kScheme), G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, kWaitMs, nullptr, nullptr);
    if (!r) return;
    GVariant* v = g_variant_get_child_value(r, 0);
    TakeLook(v);
    g_variant_unref(v); g_variant_unref(r);
}
}  // namespace

void* MakeWindow()
{
    if (!Desk()) throw std::runtime_error("there is no desktop to open a window on");
    FollowLook();
    g_wnd = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(g_wnd), names::kTrayTipA);
    gtk_window_set_icon_name(GTK_WINDOW(g_wnd), names::kAppExeLinuxA);
    gtk_window_set_default_size(GTK_WINDOW(g_wnd), kWidth, kHeight);
    g_signal_connect(g_wnd, "delete-event", G_CALLBACK(OnDelete), nullptr);
    return g_wnd;
}
void Fill(void*) {}   // a GTK window gives its one child all of its room
void Show() { if (!Hidden()) gtk_window_present(GTK_WINDOW(g_wnd)); }
void OnClosed(std::function<void()> f) { g_closed = std::move(f); }
void Close() { if (g_wnd) gtk_widget_destroy(g_wnd); g_wnd = nullptr; }
void OnReadAgain(std::function<void()> f)
{
    g_again = std::move(f);
    WatchStore();
}
void OnStart(std::function<void()> f)
{
    g_start = std::move(f);
    if (!g_listen && Listener() >= 0) g_listen = g_unix_fd_add(Listener(), G_IO_IN, OnTold, nullptr);
}
void Loop() { for (g_end = false; !g_end;) g_main_context_iteration(nullptr, TRUE); }
void EndLoop() { if (g_closed) g_closed(); else g_end = true; }
void Post(std::function<void()> f)
{
    g_idle_add_full(G_PRIORITY_DEFAULT, [](gpointer p) -> gboolean { (*static_cast<std::function<void()>*>(p))(); return G_SOURCE_REMOVE; },
        new std::function<void()>(std::move(f)), [](gpointer p) { delete static_cast<std::function<void()>*>(p); });
}
bool TrayOn(std::function<std::vector<TrayItem>()> menu, std::function<void(const TrayItem&)> pick)
{
    if (!Desk() || !HasTray() || !g_tray.Load()) return false;
    g_menu = std::move(menu); g_pick = std::move(pick);
    std::error_code e;
    const std::filesystem::path own = std::filesystem::read_symlink("/proc/self/exe", e).replace_extension("png");   // the picture beside the program, else the installed icon's name
    g_icon = g_tray.make(names::kTraySniIdLinuxA, std::filesystem::exists(own, e) ? own.c_str() : names::kAppExeLinuxA, kApplication);
    FillTray();
    g_tray.status(g_icon, kActive);
    WatchStore();
    return true;
}
void TrayOff()
{
    if (g_icon) g_object_unref(g_icon);
    g_icon = nullptr;
    WatchStore();
}
bool Copy(const std::string& text)
{
    if (!Desk()) return false;
    GtkClipboard* c = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
    gtk_clipboard_set_text(c, text.data(), int(text.size()));
    gtk_clipboard_set_can_store(c, nullptr, 0); gtk_clipboard_store(c);   // it stays when the app ends, where the desktop keeps one
    return true;
}
void Fail(const std::string& why)
{
    const std::string text = "The window could not open: " + why;
    g_printerr("%s\n", text.c_str());
    if (Hidden() || !Desk()) return;
    GtkWidget* d = gtk_message_dialog_new(nullptr, GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", text.c_str());
    gtk_window_set_title(GTK_WINDOW(d), names::kTrayTipA);
    gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
}

} } }  // namespace pm::app::os

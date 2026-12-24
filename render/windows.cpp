// shaderpaper-render on Windows: draws one shader behind the desktop icons of
// every monitor. ANGLE runs its OpenGL ES 3 on Direct3D 11.
//
// It is also the small service behind the app's Stop and Start at login
// (--service VERB FILE): Windows has no per-user service manager to ask.

#include "shader.h"

#include <windows.h>

#include <dwmapi.h>
#include <shellapi.h>
#include <wtsapi32.h>

#include <EGL/eglext_angle.h>
#include <QDir>
#include <QStringList>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace {

const wchar_t *const kRunning = L"Local\\ShaderpaperRunning";
const wchar_t *const kStop = L"Local\\ShaderpaperStop";
const wchar_t *const kLoginKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
const wchar_t *const kLoginValue = L"Shaderpaper";

// ---- EGL ----------------------------------------------------------------

bool startEgl(Egl *egl) {
    const EGLAttrib platform[] = {EGL_PLATFORM_ANGLE_TYPE_ANGLE, EGL_PLATFORM_ANGLE_TYPE_D3D11_ANGLE, EGL_NONE};
    egl->display = eglGetPlatformDisplay(EGL_PLATFORM_ANGLE_ANGLE, nullptr, platform);
    if (!eglInitialize(egl->display, nullptr, nullptr) || !eglBindAPI(EGL_OPENGL_ES_API))
        return false;
    const EGLint want[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_RED_SIZE, 8,
                           EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
    EGLint count = 0;
    if (!eglChooseConfig(egl->display, want, &egl->config, 1, &count) || !count)
        return false;
    // WebGL starts every variable at zero, and shaders come to depend on it.
    const EGLint zeroed[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_ROBUST_RESOURCE_INITIALIZATION_ANGLE, EGL_TRUE, EGL_NONE};
    const EGLint plain[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE};
    egl->context = eglCreateContext(egl->display, egl->config, EGL_NO_CONTEXT, zeroed);
    if (egl->context == EGL_NO_CONTEXT)
        egl->context = eglCreateContext(egl->display, egl->config, EGL_NO_CONTEXT, plain);
    return egl->context != EGL_NO_CONTEXT
        && eglMakeCurrent(egl->display, EGL_NO_SURFACE, EGL_NO_SURFACE, egl->context);
}

// ---- Desktop ------------------------------------------------------------

// Where in Explorer's desktop a wallpaper goes.
struct Desktop {
    HWND parent = nullptr;
    HWND icons = nullptr; // Set when the wallpaper is this window's sibling, and goes right below it.
};

Desktop findDesktop() {
    Desktop desktop;
    const HWND progman = FindWindowW(L"Progman", nullptr);
    if (!progman)
        return desktop;
    // Asks Explorer to split the icons from the wallpaper, as it does itself
    // to fade from one wallpaper to the next.
    DWORD_PTR ignored;
    SendMessageTimeoutW(progman, 0x052C, 0xD, 0, SMTO_NORMAL, 1000, &ignored);
    SendMessageTimeoutW(progman, 0x052C, 0xD, 1, SMTO_NORMAL, 1000, &ignored);
    // Since Windows 11 24H2 both layers are children of Progman.
    const HWND icons = FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr);
    if (icons && (GetWindowLongPtrW(progman, GWL_EXSTYLE) & WS_EX_NOREDIRECTIONBITMAP)) {
        desktop.parent = progman;
        desktop.icons = icons;
        return desktop;
    }
    // Before that, the icons move to a window of their own, and the one after
    // it is an empty layer above the wallpaper.
    EnumWindows(
        [](HWND window, LPARAM data) -> BOOL {
            if (!FindWindowExW(window, nullptr, L"SHELLDLL_DefView", nullptr))
                return TRUE;
            if (const HWND worker = FindWindowExW(nullptr, window, L"WorkerW", nullptr))
                reinterpret_cast<Desktop *>(data)->parent = worker;
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&desktop));
    if (!desktop.parent && icons) {
        desktop.parent = progman;
        desktop.icons = icons;
    }
    return desktop;
}

struct Screen {
    RECT area{};
    HWND window = nullptr;
    EGLSurface egl = EGL_NO_SURFACE;
    Canvas canvas;
    GLuint picture = 0, target = 0; // The shader's image when it is drawn smaller than the monitor.
    double due = 0;
    bool covered = false;
};

// Whether a window hides everything behind it on a monitor.
BOOL CALLBACK markCovered(HWND window, LPARAM data) {
    if (!IsWindowVisible(window) || IsIconic(window))
        return TRUE;
    // Overlays (screen recorders, graphics drivers) span the screen but are
    // see-through, and a window on another virtual desktop is "cloaked".
    if (GetWindowLongPtrW(window, GWL_EXSTYLE) & (WS_EX_TRANSPARENT | WS_EX_LAYERED | WS_EX_NOACTIVATE))
        return TRUE;
    DWORD cloaked = 0;
    DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof cloaked);
    wchar_t name[64] = {};
    GetClassNameW(window, name, 64);
    if (cloaked || !wcscmp(name, L"Progman") || !wcscmp(name, L"WorkerW") || !wcsncmp(name, L"Shaderpaper", 11))
        return TRUE;
    RECT rect;
    GetWindowRect(window, &rect);
    const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONULL);
    for (auto &screen : *reinterpret_cast<std::vector<std::unique_ptr<Screen>> *>(data)) {
        const RECT &area = screen->area;
        const POINT middle{(area.left + area.right) / 2, (area.top + area.bottom) / 2};
        const bool full = rect.left <= area.left && rect.top <= area.top && rect.right >= area.right
            && rect.bottom >= area.bottom;
        if (full || (IsZoomed(window) && MonitorFromPoint(middle, MONITOR_DEFAULTTONULL) == monitor))
            screen->covered = true;
    }
    return TRUE;
}

// ---- Wallpaper ----------------------------------------------------------

struct Wallpaper {
    Egl egl;
    Shader shader;
    std::vector<std::unique_ptr<Screen>> screens;
    double fps = 30, scale = 1, start = 0;
    bool inWindow = false; // --window: an ordinary window, to try a shader in.
    bool rebuild = true, locked = false, displayOff = false, quitting = false, lost = false;

    bool open();
    void close();
    void draw(Screen &screen);
};

LRESULT CALLBACK watch(HWND window, UINT message, WPARAM w, LPARAM l) {
    static const UINT taskbar = RegisterWindowMessageW(L"TaskbarCreated");
    auto *app = reinterpret_cast<Wallpaper *>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (app) {
        // Explorer restarted and took the wallpaper with it, or the monitors changed.
        if (message == taskbar || message == WM_DISPLAYCHANGE)
            app->rebuild = true;
        else if (message == WM_WTSSESSION_CHANGE && (w == WTS_SESSION_LOCK || w == WTS_SESSION_UNLOCK))
            app->locked = w == WTS_SESSION_LOCK;
        else if (message == WM_POWERBROADCAST && w == PBT_POWERSETTINGCHANGE)
            app->displayOff = reinterpret_cast<POWERBROADCAST_SETTING *>(l)->Data[0] == 0;
        else if (message == WM_ENDSESSION && w)
            app->quitting = true;
    }
    return DefWindowProcW(window, message, w, l);
}

LRESULT CALLBACK paint(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_ERASEBKGND)
        return 1;
    if (message == WM_CLOSE) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, w, l);
}

bool Wallpaper::open() {
    close();
    Desktop desktop;
    if (!inWindow) {
        desktop = findDesktop();
        if (!desktop.parent)
            return false;
        EnumDisplayMonitors(
            nullptr, nullptr,
            [](HMONITOR, HDC, LPRECT area, LPARAM data) -> BOOL {
                auto screen = std::make_unique<Screen>();
                screen->area = *area;
                reinterpret_cast<Wallpaper *>(data)->screens.push_back(std::move(screen));
                return TRUE;
            },
            reinterpret_cast<LPARAM>(this));
    } else {
        screens.push_back(std::make_unique<Screen>());
        screens.back()->area = {0, 0, 960, 540};
    }
    for (auto &screen : screens) {
        const int width = screen->area.right - screen->area.left, height = screen->area.bottom - screen->area.top;
        if (inWindow) {
            screen->window = CreateWindowExW(0, L"ShaderpaperScreen", L"Shaderpaper", WS_POPUP | WS_VISIBLE, 0, 0, width,
                                             height, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        } else {
            // The parent spans all monitors, with its corner at the leftmost and topmost.
            POINT corner{screen->area.left, screen->area.top};
            ScreenToClient(desktop.parent, &corner);
            // Next to the icons the desktop is composed layer by layer, and
            // only a layered window takes part.
            screen->window = CreateWindowExW(desktop.icons ? WS_EX_LAYERED : 0, L"ShaderpaperScreen", L"Shaderpaper",
                                             WS_POPUP, 0, 0, width, height, nullptr, nullptr, GetModuleHandleW(nullptr),
                                             nullptr);
            SetWindowLongPtrW(screen->window, GWL_STYLE, WS_CHILD | WS_DISABLED);
            if (!SetParent(screen->window, desktop.parent)) {
                close();
                return false;
            }
            if (desktop.icons)
                SetLayeredWindowAttributes(screen->window, 0, 255, LWA_ALPHA);
            SetWindowPos(screen->window, desktop.icons ? desktop.icons : HWND_TOP, corner.x, corner.y, width, height,
                         SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_FRAMECHANGED);
            // Explorer's own wallpaper layer belongs below this one.
            if (desktop.icons)
                if (const HWND worker = FindWindowExW(desktop.parent, nullptr, L"WorkerW", nullptr))
                    SetWindowPos(worker, screen->window, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
        }
        // That desktop also ignores what an ordinary swap chain shows: frames
        // only appear on it when they arrive through DirectComposition.
        const EGLint composed[] = {EGL_DIRECT_COMPOSITION_ANGLE, desktop.icons ? EGL_TRUE : EGL_FALSE, EGL_NONE};
        screen->egl = eglCreateWindowSurface(egl.display, egl.config, screen->window, composed);
        if (screen->egl == EGL_NO_SURFACE) {
            close();
            return false;
        }
        eglMakeCurrent(egl.display, screen->egl, screen->egl, egl.context);
        // A timer paces the drawing; swapping must not block too.
        eglSwapInterval(egl.display, 0);
        const int w = std::max(1, int(std::lround(width * scale))), h = std::max(1, int(std::lround(height * scale)));
        screen->canvas.resize(shader, w, h);
        if (w != width || h != height) {
            glGenTextures(1, &screen->picture);
            glBindTexture(GL_TEXTURE_2D, screen->picture);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
            glGenFramebuffers(1, &screen->target);
            glBindFramebuffer(GL_FRAMEBUFFER, screen->target);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, screen->picture, 0);
        }
    }
    return !screens.empty();
}

void Wallpaper::close() {
    for (auto &screen : screens) {
        if (screen->egl != EGL_NO_SURFACE) {
            eglMakeCurrent(egl.display, EGL_NO_SURFACE, EGL_NO_SURFACE, egl.context);
            screen->canvas.release();
            glDeleteTextures(1, &screen->picture);
            glDeleteFramebuffers(1, &screen->target);
            eglDestroySurface(egl.display, screen->egl);
        }
        if (IsWindow(screen->window))
            DestroyWindow(screen->window);
    }
    screens.clear();
}

void Wallpaper::draw(Screen &screen) {
    eglMakeCurrent(egl.display, screen.egl, screen.egl, egl.context);
    screen.canvas.draw(shader, now() - start, float(fps), screen.target);
    if (screen.target) {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, screen.target);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        glBlitFramebuffer(0, 0, screen.canvas.width, screen.canvas.height, 0, 0, screen.area.right - screen.area.left,
                          screen.area.bottom - screen.area.top, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    }
    // A driver update or a crash takes the graphics device away, and with it
    // everything made on it.
    if (!eglSwapBuffers(egl.display, screen.egl) && eglGetError() == EGL_CONTEXT_LOST)
        quitting = lost = true;
    // Keep to the schedule, but never try to catch up after a pause.
    screen.due = std::max(screen.due + 1 / fps, now());
}

int run(const QJsonObject &json, bool inWindow) {
    HANDLE running = nullptr, stop = nullptr;
    if (!inWindow) {
        running = CreateMutexW(nullptr, FALSE, kRunning);
        if (GetLastError() == ERROR_ALREADY_EXISTS)
            return fail("The live wallpaper is already running");
        stop = CreateEventW(nullptr, TRUE, FALSE, kStop);
        ResetEvent(stop);
    }
    Wallpaper app;
    app.inWindow = inWindow;
    app.fps = std::clamp(json["fps"].toDouble(30), 1.0, 240.0);
    app.scale = std::clamp(json["scale"].toDouble(1), 0.1, 1.0);
    if (!startEgl(&app.egl))
        return fail("Could not start OpenGL ES 3");
    QString error;
    if (!buildShader(json, &app.shader, &error))
        return fail(error);
    app.start = now();

    WNDCLASSEXW screens{};
    screens.cbSize = sizeof screens;
    screens.lpfnWndProc = paint;
    screens.hInstance = GetModuleHandleW(nullptr);
    screens.lpszClassName = L"ShaderpaperScreen";
    RegisterClassExW(&screens);
    WNDCLASSEXW watcher = screens;
    watcher.lpfnWndProc = watch;
    watcher.lpszClassName = L"ShaderpaperWatcher";
    RegisterClassExW(&watcher);
    // A top-level window that never shows: only those hear about Explorer
    // restarting and monitors changing.
    const HWND ears = CreateWindowExW(WS_EX_TOOLWINDOW, L"ShaderpaperWatcher", L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                                      screens.hInstance, nullptr);
    SetWindowLongPtrW(ears, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&app));
    WTSRegisterSessionNotification(ears, NOTIFY_FOR_THIS_SESSION);
    RegisterPowerSettingNotification(ears, &GUID_CONSOLE_DISPLAY_STATE, DEVICE_NOTIFY_WINDOW_HANDLE);

    // An ordinary timer is only good to 16 ms, which stutters at 60 fps.
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer)
        timer = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
    HANDLE handles[] = {timer, stop};
    double look = 0;
    int refused = 0;
    while (!app.quitting) {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT)
                app.quitting = true;
            DispatchMessageW(&message);
        }
        if (now() >= look) {
            look = now() + 0.5;
            for (auto &screen : app.screens)
                app.rebuild = app.rebuild || !IsWindow(screen->window);
            if (app.rebuild) {
                // At login, and while Explorer restarts, the desktop may take
                // a while to be there.
                app.rebuild = !app.open();
                if (app.rebuild && ++refused > 120)
                    return fail("Could not find the Windows desktop to draw on");
                if (!app.rebuild) {
                    refused = 0;
                    fprintf(stderr, "Drawing on %s at %g fps\n", reinterpret_cast<const char *>(glGetString(GL_RENDERER)),
                            app.fps);
                    fflush(stderr);
                }
            }
            for (auto &screen : app.screens)
                screen->covered = false;
            if (!inWindow)
                EnumWindows(markCovered, reinterpret_cast<LPARAM>(&app.screens));
        }
        double next = look;
        if (!app.locked && !app.displayOff) {
            for (auto &screen : app.screens) {
                if (screen->covered || !IsWindow(screen->window))
                    continue;
                if (screen->due - now() <= 0.0005)
                    app.draw(*screen);
                next = std::min(next, screen->due);
            }
        }
        LARGE_INTEGER wait;
        wait.QuadPart = -std::max<LONGLONG>(1, LONGLONG((next - now()) * 1e7));
        SetWaitableTimer(timer, &wait, 0, nullptr, nullptr, FALSE);
        if (MsgWaitForMultipleObjects(stop ? 2 : 1, handles, FALSE, INFINITE, QS_ALLINPUT) == WAIT_OBJECT_0 + 1)
            app.quitting = true;
    }
    app.close();
    // Has Explorer paint the ordinary wallpaper again.
    if (!inWindow)
        SystemParametersInfoW(SPI_SETDESKWALLPAPER, 0, nullptr, 0);
    if (running)
        CloseHandle(running);
    if (app.lost && !inWindow) {
        // Start over in a new process with the same arguments.
        STARTUPINFOW startup{};
        startup.cb = sizeof startup;
        PROCESS_INFORMATION process{};
        std::wstring command = GetCommandLineW();
        Sleep(2000);
        CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, DETACHED_PROCESS, nullptr, nullptr, &startup, &process);
    }
    return 0;
}

// ---- Service ------------------------------------------------------------

bool isRunning() {
    const HANDLE running = OpenMutexW(SYNCHRONIZE, FALSE, kRunning);
    if (running)
        CloseHandle(running);
    return running;
}

bool stopRunning() {
    if (const HANDLE stop = OpenEventW(EVENT_MODIFY_STATE, FALSE, kStop)) {
        SetEvent(stop);
        CloseHandle(stop);
    }
    for (int i = 0; i < 100 && isRunning(); ++i)
        Sleep(50);
    return !isRunning();
}

std::wstring wallpaperCommand(const QString &file) {
    wchar_t self[32768];
    GetModuleFileNameW(nullptr, self, 32768);
    return L"\"" + std::wstring(self) + L"\" \"" + QDir::toNativeSeparators(file).toStdWString() + L"\"";
}

int service(const QString &verb, const QString &file) {
    if (verb == "is-active") {
        puts(isRunning() ? "active" : "inactive");
        return isRunning() ? 0 : 3;
    }
    if (verb == "stop")
        return stopRunning() ? 0 : fail("The live wallpaper did not stop");
    if (verb == "restart") {
        if (!stopRunning())
            return fail("The live wallpaper did not stop");
        std::wstring command = wallpaperCommand(file);
        STARTUPINFOW startup{};
        startup.cb = sizeof startup;
        PROCESS_INFORMATION process{};
        if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, DETACHED_PROCESS | BELOW_NORMAL_PRIORITY_CLASS,
                            nullptr, nullptr, &startup, &process))
            return fail("Could not start the live wallpaper");
        // Still there after a moment means it found the desktop and drew.
        const bool ended = WaitForSingleObject(process.hProcess, 1500) == WAIT_OBJECT_0;
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        return ended ? fail("The live wallpaper ended right after it started") : 0;
    }
    if (verb == "is-enabled") {
        const bool on = RegGetValueW(HKEY_CURRENT_USER, kLoginKey, kLoginValue, RRF_RT_REG_SZ, nullptr, nullptr, nullptr)
            == ERROR_SUCCESS;
        puts(on ? "enabled" : "disabled");
        return on ? 0 : 1;
    }
    if (verb == "enable") {
        const std::wstring command = wallpaperCommand(file);
        return RegSetKeyValueW(HKEY_CURRENT_USER, kLoginKey, kLoginValue, REG_SZ, command.c_str(),
                               DWORD((command.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS
            ? 0
            : fail("Could not set the live wallpaper to start at login");
    }
    if (verb == "disable") {
        const LSTATUS status = RegDeleteKeyValueW(HKEY_CURRENT_USER, kLoginKey, kLoginValue);
        return status == ERROR_SUCCESS || status == ERROR_FILE_NOT_FOUND
            ? 0
            : fail("Could not stop the live wallpaper from starting at login");
    }
    return fail("Unknown service verb: " + verb);
}

} // namespace

int main() {
    // Physical pixels on every monitor, whatever its scaling.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // The arguments main() gets lose any letter outside the system's code page.
    int count = 0;
    wchar_t **wide = CommandLineToArgvW(GetCommandLineW(), &count);
    QStringList arguments;
    for (int i = 1; i < count; ++i)
        arguments << QString::fromWCharArray(wide[i]);
    LocalFree(wide);

    const QString mode = arguments.value(0);
    if (mode == "--service" && arguments.size() >= 2)
        return service(arguments[1], arguments.value(2));
    const bool checking = mode == "--check", inWindow = mode == "--window";
    if (arguments.size() != (checking ? 4 : inWindow ? 2 : 1))
        return fail("Usage: shaderpaper-render FILE\n       shaderpaper-render --window FILE\n"
                    "       shaderpaper-render --check FILE WIDTH HEIGHT\n       shaderpaper-render --service VERB FILE");
    const QString path = arguments[checking || inWindow ? 1 : 0];
    const QJsonObject json = readShader(path);
    if (json.isEmpty())
        return fail("Could not read " + path);
    if (checking) {
        Egl egl;
        if (!startEgl(&egl))
            return fail("Could not start OpenGL ES 3");
        return check(json, std::max(1, arguments[2].toInt()), std::max(1, arguments[3].toInt()));
    }
    return run(json, inWindow);
}

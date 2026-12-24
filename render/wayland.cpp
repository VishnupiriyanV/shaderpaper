// shaderpaper-render: draws one Shadertoy-style shader behind the windows of
// every monitor, or with --check compiles and times it without a window.
// It is separate from the app so that nothing but this runs day to day.

#include "shader.h"

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-egl.h>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <memory>
#include <vector>

#include "viewporter-client-protocol.h"
#define namespace namespace_ // The protocol names an argument with a C++ keyword.
#include "wlr-layer-shell-client-protocol.h"
#undef namespace

namespace {

volatile sig_atomic_t quitting = 0;

// ---- EGL ----------------------------------------------------------------

// On a laptop with two GPUs, NVIDIA's EGL is listed first and would keep the
// power-hungry card awake. Prefer Mesa when an Intel or AMD GPU can do it.
void preferIntegratedGpu() {
    const QByteArray mesa = "/usr/share/glvnd/egl_vendor.d/50_mesa.json";
    if (qEnvironmentVariableIsSet("__EGL_VENDOR_LIBRARY_FILENAMES") || !QFile::exists(mesa))
        return;
    for (const QString &card : QDir("/sys/class/drm").entryList({"card?"})) {
        QFile vendor("/sys/class/drm/" + card + "/device/vendor");
        if (!vendor.open(QIODevice::ReadOnly))
            continue;
        const QByteArray id = vendor.readAll().trimmed();
        if (id == "0x8086" || id == "0x1002") {
            qputenv("__EGL_VENDOR_LIBRARY_FILENAMES", mesa);
            return;
        }
    }
}

bool startEgl(Egl *egl, EGLenum platform, void *native) {
    egl->display = eglGetPlatformDisplay(platform, native, nullptr);
    if (!eglInitialize(egl->display, nullptr, nullptr) || !eglBindAPI(EGL_OPENGL_ES_API))
        return false;
    const EGLint want[] = {EGL_SURFACE_TYPE, native ? EGL_WINDOW_BIT : 0, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
                           EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 0, EGL_NONE};
    EGLint count = 0;
    if (!eglChooseConfig(egl->display, want, &egl->config, 1, &count) || !count)
        return false;
    // Low priority, so a heavy shader gives way to the desktop itself.
    const EGLint attributes[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_PRIORITY_LEVEL_IMG,
                                 EGL_CONTEXT_PRIORITY_LOW_IMG, EGL_NONE};
    egl->context = eglCreateContext(egl->display, egl->config, EGL_NO_CONTEXT, attributes);
    return egl->context != EGL_NO_CONTEXT
        && eglMakeCurrent(egl->display, EGL_NO_SURFACE, EGL_NO_SURFACE, egl->context);
}

// ---- Hyprland -----------------------------------------------------------

int hyprlandSocket(const char *name) {
    const QByteArray path = qgetenv("XDG_RUNTIME_DIR") + "/hypr/" + qgetenv("HYPRLAND_INSTANCE_SIGNATURE") + "/" + name;
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (!qEnvironmentVariableIsSet("HYPRLAND_INSTANCE_SIGNATURE") || path.size() >= int(sizeof address.sun_path))
        return -1;
    memcpy(address.sun_path, path.constData(), path.size());
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (connect(fd, reinterpret_cast<sockaddr *>(&address), sizeof address) == 0)
        return fd;
    close(fd);
    return -1;
}

QJsonArray askHyprland(const char *request) {
    const int fd = hyprlandSocket(".socket.sock");
    if (fd < 0)
        return {};
    QByteArray answer;
    if (write(fd, request, strlen(request)) > 0) {
        char buffer[4096];
        pollfd wait{fd, POLLIN, 0};
        ssize_t got;
        while (poll(&wait, 1, 500) > 0 && (got = read(fd, buffer, sizeof buffer)) > 0)
            answer.append(buffer, got);
    }
    close(fd);
    return QJsonDocument::fromJson(answer).array();
}

// The monitors whose visible workspace has a truly fullscreen window. A
// maximized one doesn't count: Omarchy's windows are see-through.
QStringList coveredMonitors() {
    QStringList covered;
    const QJsonArray clients = askHyprland("j/clients");
    for (const QJsonValue monitor : askHyprland("j/monitors")) {
        const int workspace = monitor["activeWorkspace"]["id"].toInt();
        for (const QJsonValue client : clients)
            if (client["workspace"]["id"].toInt() == workspace && client["fullscreen"].toInt() >= 2)
                covered << monitor["name"].toString();
    }
    return covered;
}

// ---- Wallpaper ----------------------------------------------------------

struct Wallpaper;

struct Output {
    Wallpaper *app;
    uint32_t id;
    wl_output *output;
    QString name;
    int modeWidth = 0, modeHeight = 0, transform = 0;
    wl_surface *surface = nullptr;
    zwlr_layer_surface_v1 *layer = nullptr;
    wp_viewport *viewport = nullptr;
    wl_egl_window *window = nullptr;
    EGLSurface egl = EGL_NO_SURFACE;
    wl_callback *callback = nullptr;
    Canvas canvas;
    int width = 0, height = 0;
    double due = 0;
    bool covered = false;
};

struct Wallpaper {
    wl_display *display = nullptr;
    wl_compositor *compositor = nullptr;
    wp_viewporter *viewporter = nullptr;
    zwlr_layer_shell_v1 *shell = nullptr;
    std::vector<std::unique_ptr<Output>> outputs;
    Egl egl;
    Shader shader;
    double fps = 30, scale = 1, start = 0;

    void draw(Output &out);
    void open(Output &out);
    void closeOutput(Output &out);
};

const wl_callback_listener frameListener = {[](void *data, wl_callback *callback, uint32_t) {
    wl_callback_destroy(callback);
    static_cast<Output *>(data)->callback = nullptr;
}};

void Wallpaper::draw(Output &out) {
    eglMakeCurrent(egl.display, out.egl, out.egl, egl.context);
    out.canvas.draw(shader, now() - start, float(fps), 0);
    out.callback = wl_surface_frame(out.surface);
    wl_callback_add_listener(out.callback, &frameListener, &out);
    eglSwapBuffers(egl.display, out.egl);
    // Keep to the schedule, but never try to catch up after a pause.
    out.due = std::max(out.due + 1 / fps, now());
}

const zwlr_layer_surface_v1_listener layerListener = {
    [](void *data, zwlr_layer_surface_v1 *layer, uint32_t serial, uint32_t width, uint32_t height) {
        auto &out = *static_cast<Output *>(data);
        auto &app = *out.app;
        zwlr_layer_surface_v1_ack_configure(layer, serial);
        out.width = int(width);
        out.height = int(height);
        // Draw in the monitor's own pixels times the chosen render scale, and
        // let the compositor stretch that over the whole monitor.
        const bool turned = out.transform & 1;
        const double fullWidth = turned ? out.modeHeight : out.modeWidth;
        const double fullHeight = turned ? out.modeWidth : out.modeHeight;
        const int w = std::max(1, int(std::lround(fullWidth * app.scale)));
        const int h = std::max(1, int(std::lround(fullHeight * app.scale)));
        wp_viewport_set_destination(out.viewport, out.width, out.height);
        wl_region *region = wl_compositor_create_region(app.compositor);
        wl_region_add(region, 0, 0, out.width, out.height);
        wl_surface_set_opaque_region(out.surface, region);
        wl_region_destroy(region);
        if (!out.window) {
            out.window = wl_egl_window_create(out.surface, w, h);
            out.egl = eglCreatePlatformWindowSurface(app.egl.display, app.egl.config, out.window, nullptr);
            eglMakeCurrent(app.egl.display, out.egl, out.egl, app.egl.context);
            // Frame callbacks pace the drawing; swapping must not block too.
            eglSwapInterval(app.egl.display, 0);
        } else {
            wl_egl_window_resize(out.window, w, h, 0, 0);
            eglMakeCurrent(app.egl.display, out.egl, out.egl, app.egl.context);
        }
        out.canvas.resize(app.shader, w, h);
        if (out.callback) {
            wl_callback_destroy(out.callback);
            out.callback = nullptr;
        }
        app.draw(out);
    },
    [](void *data, zwlr_layer_surface_v1 *) {
        auto *out = static_cast<Output *>(data);
        out->app->closeOutput(*out);
    }};

void Wallpaper::open(Output &out) {
    if (out.surface || !out.modeWidth)
        return;
    out.surface = wl_compositor_create_surface(compositor);
    out.viewport = wp_viewporter_get_viewport(viewporter, out.surface);
    // One layer above Omarchy's own background, which stays as it is and
    // shows again as soon as this program ends.
    out.layer = zwlr_layer_shell_v1_get_layer_surface(shell, out.surface, out.output, ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM,
                                                      "shaderpaper");
    zwlr_layer_surface_v1_add_listener(out.layer, &layerListener, &out);
    zwlr_layer_surface_v1_set_anchor(out.layer, 15);
    zwlr_layer_surface_v1_set_exclusive_zone(out.layer, -1);
    // Clicks fall through to the desktop.
    wl_region *nothing = wl_compositor_create_region(compositor);
    wl_surface_set_input_region(out.surface, nothing);
    wl_region_destroy(nothing);
    wl_surface_commit(out.surface);
}

void Wallpaper::closeOutput(Output &out) {
    if (!out.surface)
        return;
    if (out.callback)
        wl_callback_destroy(out.callback);
    if (out.egl != EGL_NO_SURFACE) {
        eglMakeCurrent(egl.display, out.egl, out.egl, egl.context);
        out.canvas.release();
        eglMakeCurrent(egl.display, EGL_NO_SURFACE, EGL_NO_SURFACE, egl.context);
        eglDestroySurface(egl.display, out.egl);
        wl_egl_window_destroy(out.window);
    }
    wp_viewport_destroy(out.viewport);
    zwlr_layer_surface_v1_destroy(out.layer);
    wl_surface_destroy(out.surface);
    out.callback = nullptr;
    out.egl = EGL_NO_SURFACE;
    out.window = nullptr;
    out.viewport = nullptr;
    out.layer = nullptr;
    out.surface = nullptr;
    out.canvas = Canvas();
}

const wl_output_listener outputListener = {
    [](void *data, wl_output *, int32_t, int32_t, int32_t, int32_t, int32_t, const char *, const char *,
       int32_t transform) { static_cast<Output *>(data)->transform = transform; },
    [](void *data, wl_output *, uint32_t flags, int32_t width, int32_t height, int32_t) {
        if (flags & WL_OUTPUT_MODE_CURRENT) {
            static_cast<Output *>(data)->modeWidth = width;
            static_cast<Output *>(data)->modeHeight = height;
        }
    },
    [](void *data, wl_output *) {
        auto *out = static_cast<Output *>(data);
        out->app->open(*out);
    },
    [](void *, wl_output *, int32_t) {},
    [](void *data, wl_output *, const char *name) { static_cast<Output *>(data)->name = name; },
    [](void *, wl_output *, const char *) {}};

const wl_registry_listener registryListener = {
    [](void *data, wl_registry *registry, uint32_t id, const char *interface, uint32_t) {
        auto &app = *static_cast<Wallpaper *>(data);
        const QByteArray name = interface;
        if (name == wl_compositor_interface.name) {
            app.compositor = static_cast<wl_compositor *>(wl_registry_bind(registry, id, &wl_compositor_interface, 4));
        } else if (name == wp_viewporter_interface.name) {
            app.viewporter = static_cast<wp_viewporter *>(wl_registry_bind(registry, id, &wp_viewporter_interface, 1));
        } else if (name == zwlr_layer_shell_v1_interface.name) {
            app.shell =
                static_cast<zwlr_layer_shell_v1 *>(wl_registry_bind(registry, id, &zwlr_layer_shell_v1_interface, 1));
        } else if (name == wl_output_interface.name) {
            auto out = std::make_unique<Output>();
            out->app = &app;
            out->id = id;
            out->output = static_cast<wl_output *>(wl_registry_bind(registry, id, &wl_output_interface, 4));
            wl_output_add_listener(out->output, &outputListener, out.get());
            app.outputs.push_back(std::move(out));
        }
    },
    [](void *data, wl_registry *, uint32_t id) {
        auto &app = *static_cast<Wallpaper *>(data);
        for (auto it = app.outputs.begin(); it != app.outputs.end(); ++it) {
            if ((*it)->id == id) {
                app.closeOutput(**it);
                wl_output_release((*it)->output);
                app.outputs.erase(it);
                return;
            }
        }
    }};

int run(const QJsonObject &json) {
    Wallpaper app;
    app.fps = std::clamp(json["fps"].toDouble(30), 1.0, 240.0);
    app.scale = std::clamp(json["scale"].toDouble(1), 0.1, 1.0);
    app.display = wl_display_connect(nullptr);
    if (!app.display)
        return fail("Could not reach the Wayland compositor");
    if (!startEgl(&app.egl, EGL_PLATFORM_WAYLAND_KHR, app.display))
        return fail("Could not start OpenGL ES 3");
    fprintf(stderr, "Drawing on %s at %g fps\n", reinterpret_cast<const char *>(glGetString(GL_RENDERER)), app.fps);
    QString error;
    if (!buildShader(json, &app.shader, &error))
        return fail(error);
    app.start = now();

    wl_registry *registry = wl_display_get_registry(app.display);
    wl_registry_add_listener(registry, &registryListener, &app);
    // The outputs open their surfaces in the second round trip, once every
    // global is known.
    wl_display_roundtrip(app.display);
    if (!app.compositor || !app.viewporter || !app.shell)
        return fail("This compositor has no layer shell, so there is nowhere to draw a wallpaper");

    const int events = hyprlandSocket(".socket2.sock");
    pollfd fds[2] = {{wl_display_get_fd(app.display), POLLIN, 0}, {events, POLLIN, 0}};
    bool look = events >= 0;
    while (!quitting) {
        if (look) {
            look = false;
            const QStringList covered = coveredMonitors();
            for (auto &out : app.outputs)
                out->covered = covered.contains(out->name);
        }
        // Draw what is due, and sleep until the next frame that will be. An
        // output still waiting for its callback isn't being shown: no timer.
        double wait = -1;
        for (auto &out : app.outputs) {
            if (out->egl == EGL_NO_SURFACE || out->callback || out->covered)
                continue;
            const double left = out->due - now();
            if (left <= 0.0005)
                app.draw(*out);
            else
                wait = wait < 0 ? left : std::min(wait, left);
        }
        while (wl_display_prepare_read(app.display) != 0)
            wl_display_dispatch_pending(app.display);
        wl_display_flush(app.display);
        fds[0].revents = fds[1].revents = 0;
        const int ready = poll(fds, 2, wait < 0 ? -1 : int(std::ceil(wait * 1000)));
        if (ready > 0 && (fds[0].revents & POLLIN))
            wl_display_read_events(app.display);
        else
            wl_display_cancel_read(app.display);
        if (wl_display_dispatch_pending(app.display) < 0 || (fds[0].revents & (POLLHUP | POLLERR)))
            return fail("The Wayland compositor went away");
        if (fds[1].revents) {
            char buffer[4096];
            const ssize_t got = read(events, buffer, sizeof buffer);
            if (got <= 0)
                fds[1].fd = -1;
            const QByteArray text(buffer, std::max<ssize_t>(got, 0));
            // Titles and focus change all the time; only these can change
            // what is fullscreen on a visible workspace.
            for (const char *event : {"fullscreen>>", "workspace>>", "openwindow>>", "closewindow>>", "movewindow>>",
                                      "focusedmon>>", "activespecial>>"})
                look = look || text.contains(event);
        }
    }
    for (auto &out : app.outputs)
        app.closeOutput(*out);
    wl_display_roundtrip(app.display);
    return 0;
}

} // namespace

int main(int argc, char **argv) {
    // WebGL starts every variable at zero, and shaders come to depend on it.
    qputenv("glsl_zero_init", "true");
    preferIntegratedGpu();
    const bool checking = argc > 1 && QByteArray(argv[1]) == "--check";
    if (argc != (checking ? 5 : 2))
        return fail("Usage: shaderpaper-render FILE\n       shaderpaper-render --check FILE WIDTH HEIGHT");
    const QString path = QString::fromLocal8Bit(argv[checking ? 2 : 1]);
    const QJsonObject json = readShader(path);
    if (json.isEmpty())
        return fail("Could not read " + path);
    if (checking) {
        Egl egl;
        if (!startEgl(&egl, EGL_PLATFORM_SURFACELESS_MESA, nullptr))
            return fail("Could not start OpenGL ES 3");
        return check(json, std::max(1, atoi(argv[3])), std::max(1, atoi(argv[4])));
    }

    struct sigaction action{};
    action.sa_handler = [](int) { quitting = 1; };
    sigaction(SIGTERM, &action, nullptr);
    sigaction(SIGINT, &action, nullptr);
    return run(json);
}

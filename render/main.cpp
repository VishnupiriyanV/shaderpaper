// shaderpaper-render: draws one Shadertoy-style shader behind the windows of
// every monitor, or with --check compiles and times it without a window.
// It is separate from the app so that nothing but this runs day to day.

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl32.h>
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
#include <QRegularExpression>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <ctime>
#include <memory>
#include <random>
#include <vector>

#include "viewporter-client-protocol.h"
#define namespace namespace_ // The protocol names an argument with a C++ keyword.
#include "wlr-layer-shell-client-protocol.h"
#undef namespace

namespace {

volatile sig_atomic_t quitting = 0;

double now() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

// ---- Shader -------------------------------------------------------------

const char *const kPasses[] = {"Buffer A", "Buffer B", "Buffer C", "Buffer D", "Image"};
constexpr int kImage = 4;

struct Pass {
    GLuint program = 0;
    int channel[4] = {-1, -1, -1, -1}; // 0-3 a buffer, 4 colour noise, 5 grey noise, -1 nothing
    GLint resolution, time, delta, rate, frame, mouse, date, sampleRate, channelTime, channelResolution;
};

struct Shader {
    Pass pass[5];
    GLuint noise = 0, grey = 0, black = 0;
};

const char *const kHeader = R"(#version 300 es
precision highp float;
precision highp int;
precision highp sampler2D;
uniform vec3 iResolution;
uniform float iTime, iTimeDelta, iFrameRate, iSampleRate;
uniform int iFrame;
uniform vec4 iMouse, iDate;
uniform float iChannelTime[4];
uniform vec3 iChannelResolution[4];
uniform sampler2D iChannel0, iChannel1, iChannel2, iChannel3;
out vec4 shaderpaper_out;
)";

GLuint compile(GLenum type, const QByteArray &source, QString *log) {
    const GLuint shader = glCreateShader(type);
    const char *text = source.constData();
    glShaderSource(shader, 1, &text, nullptr);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char buffer[8192] = {};
        glGetShaderInfoLog(shader, sizeof buffer, nullptr, buffer);
        *log = QString::fromUtf8(buffer);
    }
    return shader;
}

// Mesa writes "2:14(7): error: …", where the first number is the source given
// in #line: 1 is Common, 2 the pass. Say it the way the app's tabs do.
QString readable(const QString &log, const QString &pass) {
    static const QRegularExpression place(R"(^(\d+):(\d+)\(\d+\): )");
    QStringList lines;
    for (const QString &line : log.split('\n', Qt::SkipEmptyParts)) {
        const auto match = place.match(line);
        if (!match.hasMatch()) {
            lines << pass + ": " + line;
            continue;
        }
        const QString where = match.captured(1) == "1" ? QStringLiteral("Common") : pass;
        lines << where + " line " + match.captured(2) + ": " + line.mid(match.capturedLength());
    }
    return lines.mid(0, 6).join('\n');
}

GLuint texture(int width, int height, GLint format, GLenum type, const void *data, GLint filter, GLint wrap) {
    GLuint id;
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glTexImage2D(GL_TEXTURE_2D, 0, format, width, height, 0, GL_RGBA, type, data);
    if (filter == GL_LINEAR_MIPMAP_LINEAR)
        glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
    return id;
}

GLuint noiseTexture(bool grey) {
    constexpr int size = 256;
    std::mt19937 random(grey ? 7 : 42);
    std::vector<unsigned char> first(size * size), second(size * size), pixels(size * size * 4);
    for (auto &value : first)
        value = random() & 255;
    for (auto &value : second)
        value = random() & 255;
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const int at = y * size + x;
            // Shadertoy's noise stores red as green shifted by (37, 17), and
            // many shaders rely on it to read 3D noise with one lookup.
            const int shifted = ((y + 17) & 255) * size + ((x + 37) & 255);
            pixels[at * 4] = grey ? first[at] : first[shifted];
            pixels[at * 4 + 1] = first[at];
            pixels[at * 4 + 2] = grey ? first[at] : second[shifted];
            pixels[at * 4 + 3] = grey ? 255 : second[at];
        }
    }
    return texture(size, size, GL_RGBA8, GL_UNSIGNED_BYTE, pixels.data(), GL_LINEAR_MIPMAP_LINEAR, GL_REPEAT);
}

int channelSource(const QString &name) {
    if (name.size() == 1 && name[0] >= 'A' && name[0] <= 'D')
        return name[0].unicode() - 'A';
    return name == "noise" ? 4 : name == "grey" ? 5 : -1;
}

bool buildShader(const QJsonObject &json, Shader *shader, QString *error) {
    const QJsonObject code = json["passes"].toObject();
    const QByteArray common = code["Common"].toString().toUtf8();
    const GLuint vertex = compile(GL_VERTEX_SHADER,
                                  "#version 300 es\nvoid main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);"
                                  "gl_Position=vec4(p*2.0-1.0,0.0,1.0);}",
                                  error);
    for (int i = 0; i < 5; ++i) {
        const QString name = kPasses[i];
        const QByteArray text = code[name].toString().toUtf8();
        if (text.trimmed().isEmpty()) {
            if (i != kImage)
                continue;
            *error = "Image: there is no code to run";
            return false;
        }
        // The Image pass is opaque whatever alpha the shader leaves behind.
        const QByteArray source = QByteArray(kHeader) + "#line 1 1\n" + common + "\n#line 1 2\n" + text
            + "\n#line 1 3\nvoid main(){vec4 shaderpaper_c=vec4(0.0,0.0,0.0,1.0);"
              "mainImage(shaderpaper_c,gl_FragCoord.xy);shaderpaper_out="
            + (i == kImage ? "vec4(shaderpaper_c.rgb,1.0)" : "shaderpaper_c") + ";}\n";
        QString log;
        const GLuint fragment = compile(GL_FRAGMENT_SHADER, source, &log);
        if (!log.isEmpty()) {
            *error = readable(log, name);
            return false;
        }
        Pass &pass = shader->pass[i];
        pass.program = glCreateProgram();
        glAttachShader(pass.program, vertex);
        glAttachShader(pass.program, fragment);
        glLinkProgram(pass.program);
        GLint ok = 0;
        glGetProgramiv(pass.program, GL_LINK_STATUS, &ok);
        if (!ok) {
            char buffer[4096] = {};
            glGetProgramInfoLog(pass.program, sizeof buffer, nullptr, buffer);
            *error = readable(QString::fromUtf8(buffer), name);
            return false;
        }
        auto at = [&](const char *uniform) { return glGetUniformLocation(pass.program, uniform); };
        pass.resolution = at("iResolution");
        pass.time = at("iTime");
        pass.delta = at("iTimeDelta");
        pass.rate = at("iFrameRate");
        pass.frame = at("iFrame");
        pass.mouse = at("iMouse");
        pass.date = at("iDate");
        pass.sampleRate = at("iSampleRate");
        pass.channelTime = at("iChannelTime");
        pass.channelResolution = at("iChannelResolution");
        glUseProgram(pass.program);
        const QJsonArray channels = json["channels"].toObject()[name].toArray();
        for (int c = 0; c < 4; ++c) {
            pass.channel[c] = channelSource(channels[c].toString());
            glUniform1i(at(QByteArray("iChannel" + QByteArray::number(c)).constData()), c);
        }
    }
    shader->noise = noiseTexture(false);
    shader->grey = noiseTexture(true);
    const unsigned char black[4] = {0, 0, 0, 255};
    shader->black = texture(1, 1, GL_RGBA8, GL_UNSIGNED_BYTE, black, GL_NEAREST, GL_REPEAT);
    return true;
}

// The buffers of one monitor. Each has two textures, so a buffer can read its
// own previous frame while it draws the next.
struct Canvas {
    int width = 0, height = 0, frame = 0;
    GLuint textures[4][2] = {}, framebuffers[4][2] = {};
    int latest[4] = {};
    double lastTime = 0;

    void release() {
        for (int i = 0; i < 4; ++i) {
            glDeleteTextures(2, textures[i]);
            glDeleteFramebuffers(2, framebuffers[i]);
            textures[i][0] = textures[i][1] = framebuffers[i][0] = framebuffers[i][1] = 0;
        }
    }

    void resize(const Shader &shader, int w, int h) {
        if (w == width && h == height)
            return;
        release();
        width = w;
        height = h;
        frame = 0;
        for (int i = 0; i < 4; ++i) {
            if (!shader.pass[i].program)
                continue;
            for (int side = 0; side < 2; ++side) {
                textures[i][side] = texture(w, h, GL_RGBA32F, GL_FLOAT, nullptr, GL_LINEAR, GL_CLAMP_TO_EDGE);
                glGenFramebuffers(1, &framebuffers[i][side]);
                glBindFramebuffer(GL_FRAMEBUFFER, framebuffers[i][side]);
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[i][side], 0);
                glClearColor(0, 0, 0, 0);
                glClear(GL_COLOR_BUFFER_BIT);
            }
        }
    }

    void draw(const Shader &shader, double time, float rate, GLuint target) {
        const float delta = frame ? float(time - lastTime) : 1.0f / rate;
        lastTime = time;
        const time_t clock = std::time(nullptr);
        std::tm local{};
        localtime_r(&clock, &local);
        glViewport(0, 0, width, height);
        glDisable(GL_BLEND);
        glDisable(GL_DEPTH_TEST);
        for (int i = 0; i < 5; ++i) {
            const Pass &pass = shader.pass[i];
            if (!pass.program)
                continue;
            glUseProgram(pass.program);
            float sizes[12] = {}, times[4] = {};
            for (int c = 0; c < 4; ++c) {
                const int source = pass.channel[c];
                GLuint id = shader.black;
                float w = 1, h = 1;
                if (source >= 4) {
                    id = source == 4 ? shader.noise : shader.grey;
                    w = h = 256;
                } else if (source >= 0 && textures[source][0]) {
                    id = textures[source][latest[source]];
                    w = float(width);
                    h = float(height);
                }
                glActiveTexture(GL_TEXTURE0 + c);
                glBindTexture(GL_TEXTURE_2D, id);
                sizes[c * 3] = w;
                sizes[c * 3 + 1] = h;
                sizes[c * 3 + 2] = 1;
                times[c] = float(time);
            }
            glUniform3f(pass.resolution, float(width), float(height), 1);
            glUniform1f(pass.time, float(time));
            glUniform1f(pass.delta, delta);
            glUniform1f(pass.rate, rate);
            glUniform1f(pass.sampleRate, 44100);
            glUniform1i(pass.frame, frame);
            glUniform4f(pass.mouse, 0, 0, 0, 0);
            glUniform4f(pass.date, float(local.tm_year + 1900), float(local.tm_mon), float(local.tm_mday),
                        float(local.tm_hour * 3600 + local.tm_min * 60 + local.tm_sec));
            glUniform1fv(pass.channelTime, 4, times);
            glUniform3fv(pass.channelResolution, 4, sizes);
            const int side = i == kImage ? 0 : 1 - latest[i];
            glBindFramebuffer(GL_FRAMEBUFFER, i == kImage ? target : framebuffers[i][side]);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            if (i != kImage)
                latest[i] = side;
        }
        ++frame;
    }
};

// ---- EGL ----------------------------------------------------------------

struct Egl {
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLConfig config = nullptr;
    EGLContext context = EGL_NO_CONTEXT;
};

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

int fail(const QString &message) {
    fprintf(stderr, "%s\n", qPrintable(message));
    return 1;
}

// ---- Check --------------------------------------------------------------

// The time the GPU has spent drawing for this process, in milliseconds, from
// the driver's own count, or -1 where the driver keeps none. Unlike the clock
// on the wall, it doesn't grow when other programs keep the GPU busy.
double gpuTime() {
    double most = -1;
    for (const QString &fd : QDir("/proc/self/fdinfo").entryList(QDir::Files)) {
        QFile file("/proc/self/fdinfo/" + fd);
        if (!file.open(QIODevice::ReadOnly))
            continue;
        for (const QByteArray &line : file.readAll().split('\n'))
            if (line.startsWith("drm-engine-render:") || line.startsWith("drm-engine-gfx:"))
                most = std::max(most, line.mid(line.indexOf(':') + 1).trimmed().split(' ').first().toDouble() / 1e6);
    }
    return most;
}

int check(const QJsonObject &json, int width, int height) {
    Egl egl;
    if (!startEgl(&egl, EGL_PLATFORM_SURFACELESS_MESA, nullptr))
        return fail("Could not start OpenGL ES 3");
    Shader shader;
    QString error;
    if (!buildShader(json, &shader, &error))
        return fail(error);
    Canvas canvas;
    canvas.resize(shader, width, height);
    const GLuint image = texture(width, height, GL_RGBA8, GL_UNSIGNED_BYTE, nullptr, GL_LINEAR, GL_CLAMP_TO_EDGE);
    GLuint target;
    glGenFramebuffers(1, &target);
    glBindFramebuffer(GL_FRAMEBUFFER, target);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, image, 0);

    // The first frames pay for the driver's own compile, so time later ones.
    std::vector<double> spent;
    const double begin = now();
    double busy = -1;
    for (int i = 0; i < 60 && (i < 4 || now() - begin < 1.0); ++i) {
        if (i == 2)
            busy = gpuTime();
        const double start = now();
        canvas.draw(shader, i / 30.0, 30, target);
        glFinish();
        if (i >= 2)
            spent.push_back((now() - start) * 1000);
    }
    busy = busy < 0 ? 0 : (gpuTime() - busy) / double(spent.size());
    std::sort(spent.begin(), spent.end());
    glBindFramebuffer(GL_FRAMEBUFFER, target);
    unsigned char pixel[4];
    glReadPixels(width / 2, height / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    if (glGetError() == GL_CONTEXT_LOST)
        return fail("The shader is too heavy: it made the graphics driver reset");
    const QJsonObject result{{"ms", busy > 0 ? busy : spent[spent.size() / 2]},
                             {"gpu", reinterpret_cast<const char *>(glGetString(GL_RENDERER))},
                             {"center", QJsonArray{pixel[0], pixel[1], pixel[2], pixel[3]}}};
    puts(QJsonDocument(result).toJson(QJsonDocument::Compact).constData());
    return 0;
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
    QFile file(QString::fromLocal8Bit(argv[checking ? 2 : 1]));
    if (!file.open(QIODevice::ReadOnly))
        return fail("Could not read " + file.fileName());
    const QJsonObject json = QJsonDocument::fromJson(file.readAll()).object();
    if (checking)
        return check(json, std::max(1, atoi(argv[3])), std::max(1, atoi(argv[4])));

    struct sigaction action{};
    action.sa_handler = [](int) { quitting = 1; };
    sigaction(SIGTERM, &action, nullptr);
    sigaction(SIGINT, &action, nullptr);
    return run(json);
}

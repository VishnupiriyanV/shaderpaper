#pragma once

// The part of the renderer every platform shares: Shadertoy's inputs, passes
// and buffers on OpenGL ES 3, and --check.

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>

#include <QJsonObject>
#include <QString>

// Seconds on a clock that never jumps.
double now();

// Prints why, and returns the exit code to end with.
int fail(const QString &message);

// Reads the shader the app wrote. Empty when it can't be read.
QJsonObject readShader(const QString &path);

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

bool buildShader(const QJsonObject &json, Shader *shader, QString *error);

// A compiler's log, with places named the way the app's tabs are.
QString readable(const QString &log, const QString &pass);

// The buffers of one monitor. Each has two textures, so a buffer can read its
// own previous frame while it draws the next.
struct Canvas {
    int width = 0, height = 0, frame = 0;
    GLuint textures[4][2] = {}, framebuffers[4][2] = {};
    int latest[4] = {};
    double lastTime = 0;

    void release();
    void resize(const Shader &shader, int w, int h);
    void draw(const Shader &shader, double time, float rate, GLuint target);
};

struct Egl {
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLConfig config = nullptr;
    EGLContext context = EGL_NO_CONTEXT;
};

// Compiles the shader, draws it out of sight for up to a second, and prints
// what a frame costs. The caller has made an OpenGL ES 3 context current.
int check(const QJsonObject &json, int width, int height);

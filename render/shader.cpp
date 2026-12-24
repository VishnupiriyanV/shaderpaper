#include "shader.h"

#include <GLES2/gl2ext.h>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <random>
#include <vector>

double now() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

int fail(const QString &message) {
    fprintf(stderr, "%s\n", qPrintable(message));
    return 1;
}

QJsonObject readShader(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

namespace {

const char *const kPasses[] = {"Buffer A", "Buffer B", "Buffer C", "Buffer D", "Image"};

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

} // namespace

// Mesa writes "2:14(7): error: …" and ANGLE "ERROR: 2:14: …", where the first
// number is the source given in #line: 1 is Common, 2 the pass.
QString readable(const QString &log, const QString &pass) {
    static const QRegularExpression place(R"(^(?:ERROR: )?(\d+):(\d+)(?:\(\d+\))?: )");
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

namespace {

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

} // namespace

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

void Canvas::release() {
    for (int i = 0; i < 4; ++i) {
        glDeleteTextures(2, textures[i]);
        glDeleteFramebuffers(2, framebuffers[i]);
        textures[i][0] = textures[i][1] = framebuffers[i][0] = framebuffers[i][1] = 0;
    }
}

void Canvas::resize(const Shader &shader, int w, int h) {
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

void Canvas::draw(const Shader &shader, double time, float rate, GLuint target) {
    const float delta = frame ? float(time - lastTime) : 1.0f / rate;
    lastTime = time;
    const time_t clock = std::time(nullptr);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &clock);
#else
    localtime_r(&clock, &local);
#endif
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

namespace {

#ifdef _WIN32
// Times frames on the GPU itself, so that other programs keeping it busy
// don't count. Left at -1 where the driver can't.
class GpuTimer {
public:
    GpuTimer() {
        if (!strstr(reinterpret_cast<const char *>(glGetString(GL_EXTENSIONS)), "GL_EXT_disjoint_timer_query"))
            return;
        m_result = reinterpret_cast<PFNGLGETQUERYOBJECTUI64VEXTPROC>(eglGetProcAddress("glGetQueryObjectui64vEXT"));
        if (m_result)
            glGenQueries(1, &m_query);
    }
    void begin() {
        if (m_query)
            glBeginQuery(GL_TIME_ELAPSED_EXT, m_query);
    }
    void end() {
        if (!m_query)
            return;
        glEndQuery(GL_TIME_ELAPSED_EXT);
        GLuint64 spent = 0;
        m_result(m_query, GL_QUERY_RESULT, &spent);
        m_total = std::max(m_total, 0.0) + double(spent) / 1e6;
    }
    double total() const { return m_total; }

private:
    PFNGLGETQUERYOBJECTUI64VEXTPROC m_result = nullptr;
    GLuint m_query = 0;
    double m_total = -1;
};
#else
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

class GpuTimer {
public:
    void begin() { m_start = m_start < 0 ? gpuTime() : m_start; }
    void end() { m_total = m_start < 0 ? -1 : gpuTime() - m_start; }
    double total() const { return m_total; }

private:
    double m_start = -1, m_total = -1;
};
#endif

} // namespace

int check(const QJsonObject &json, int width, int height) {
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
    GpuTimer timer;
    for (int i = 0; i < 60 && (i < 4 || now() - begin < 1.0); ++i) {
        if (i >= 2)
            timer.begin();
        const double start = now();
        canvas.draw(shader, i / 30.0, 30, target);
        glFinish();
        if (i >= 2)
            timer.end();
        if (i >= 2)
            spent.push_back((now() - start) * 1000);
    }
    const double busy = timer.total() / double(spent.size());
    std::sort(spent.begin(), spent.end());
    glBindFramebuffer(GL_FRAMEBUFFER, target);
    unsigned char pixel[4];
    glReadPixels(width / 2, height / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    if (glGetError() == 0x0507) // GL_CONTEXT_LOST, which only the ES 3.2 headers name.
        return fail("The shader is too heavy: it made the graphics driver reset");
    const QJsonObject result{{"ms", busy > 0 ? busy : spent[spent.size() / 2]},
                             {"gpu", reinterpret_cast<const char *>(glGetString(GL_RENDERER))},
                             {"center", QJsonArray{pixel[0], pixel[1], pixel[2], pixel[3]}}};
    puts(QJsonDocument(result).toJson(QJsonDocument::Compact).constData());
    return 0;
}

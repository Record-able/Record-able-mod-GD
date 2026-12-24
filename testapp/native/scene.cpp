#include "scene.hpp"

#include <array>
#include <cmath>
#include <iterator>

#include "core/log.hpp"

namespace gdrtest {

namespace {

using gdr::Nanos;
using gdr::Size;

constexpr std::uint32_t kMinute = 60'000;  // ms. The clock in the picture has 16 bits and begins anew with every minute
constexpr std::uint32_t kLit = 100;        // ms of every second with flash and beep
constexpr int kBits = 16;

struct Colour {
    float red, green, blue;
};
constexpr Colour kGrey{0.5f, 0.5f, 0.5f}, kWhite{1, 1, 1}, kBlack{0, 0, 0}, kMagenta{1, 0, 1};
constexpr std::array<Colour, 8> kBars{{kWhite, {1, 1, 0}, {0, 1, 1}, {0, 1, 0}, kMagenta, {1, 0, 0}, {0, 0, 1}, kBlack}};

// In parts of the picture's width and height, from the top left.
struct Area {
    double left, top, right, bottom;
};
constexpr Area kBadge{0, 0, 0.2, 0.12}, kButton{0.8, 0, 0.9, 0.12};

void select(Size size, const Area& area) {
    const auto across = [&](double part) { return static_cast<int>(std::lround(part * size.width)); };
    const auto down = [&](double part) { return static_cast<int>(std::lround(part * size.height)); };
    glScissor(across(area.left), size.height - down(area.bottom), across(area.right) - across(area.left), down(area.bottom) - down(area.top));
}

void fill(Size size, const Area& area, const Colour& colour) {
    select(size, area);
    glClearColor(colour.red, colour.green, colour.blue, 1);
    glClear(GL_COLOR_BUFFER_BIT);
}

void drawNumber(Size size, std::uint32_t value, double top) {
    for (int bit = 0; bit < kBits; bit += 1) {
        const double left = 0.1 + bit * 0.05;
        fill(size, {left, top, left + 0.05, top + 0.1}, value >> (kBits - 1 - bit) & 1 ? kWhite : kBlack);
    }
}

constexpr const char* kNoiseVertex = R"(
attribute vec2 corner;
void main() { gl_Position = vec4(corner, 0.0, 1.0); }
)";
constexpr const char* kNoiseFragment = R"(
precision highp float;
uniform float seed;
float noise(vec3 at) { return fract(sin(dot(at, vec3(12.9898, 78.233, 37.719))) * 43758.5453); }
void main() {
    vec2 at = floor(gl_FragCoord.xy / 4.0);
    gl_FragColor = vec4(noise(vec3(at, seed)), noise(vec3(at, seed + 1.0)), noise(vec3(at, seed + 2.0)), 1.0);
}
)";

GLuint makeProgram(const char* vertex, const char* fragment) {
    const GLuint program = glCreateProgram();
    const auto attach = [&](GLenum kind, const char* code) {
        const GLuint shader = glCreateShader(kind);
        glShaderSource(shader, 1, &code, nullptr);
        glCompileShader(shader);
        glAttachShader(program, shader);
        glDeleteShader(shader);  // goes with the program
    };
    attach(GL_VERTEX_SHADER, vertex);
    attach(GL_FRAGMENT_SHADER, fragment);
    glBindAttribLocation(program, 0, "corner");
    glLinkProgram(program);
    GLint linked = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (linked != GL_TRUE) gdr::writeLog(gdr::LogLevel::error, "test picture: the noise does not compile");
    return program;
}

}  // namespace

void Scene::newContext() { noise_ = 0; }

void Scene::draw(Size size, std::uint32_t number, Nanos clock, bool busy) {
    const auto ms = static_cast<std::uint32_t>(clock / gdr::kMillisecond % kMinute);
    glViewport(0, 0, size.width, size.height);
    glEnable(GL_SCISSOR_TEST);
    fill(size, {0, 0, 1, 1}, kGrey);
    if (busy) drawNoise(size, static_cast<float>(number % 997));
    const std::uint32_t code = number & 0xFFFF;
    const double place = code % 60 / 80.0;  // of the number in the picture, which is all that the checker knows
    fill(size, {place, 0.65, place + 0.1, 0.8}, kWhite);
    drawNumber(size, code, 0.4);
    drawNumber(size, ms, 0.5);
    fill(size, {0.92, 0.4, 1, 0.6}, ms % 1000 < kLit ? kWhite : kBlack);
    for (std::size_t i = 0; i < kBars.size(); i += 1) {
        fill(size, {static_cast<double>(i) / kBars.size(), 0.85, static_cast<double>(i + 1) / kBars.size(), 1}, kBars[i]);
    }
    glScissor(1, 1, 3, 3);
}

void Scene::drawBadge(Size size) {
    fill(size, kBadge, kMagenta);
    fill(size, kButton, kMagenta);
}

// Above and below the rows that the checker reads.
void Scene::drawNoise(Size size, float seed) {
    if (noise_ == 0) noise_ = makeProgram(kNoiseVertex, kNoiseFragment);
    constexpr GLfloat kCorners[] = {-1, -1, 1, -1, -1, 1, 1, 1};
    glUseProgram(noise_);
    glUniform1f(glGetUniformLocation(noise_, "seed"), seed);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, kCorners);
    glEnableVertexAttribArray(0);
    for (const Area& area : {Area{0, 0.14, 1, 0.38}, Area{0, 0.62, 1, 0.83}}) {
        select(size, area);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, std::size(kCorners) / 2);
    }
}

}  // namespace gdrtest

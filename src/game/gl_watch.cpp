#include "game/gl_watch.hpp"

#include "core/log.hpp"

#include <GLES2/gl2.h>

#include <cstddef>
#include <format>
#include <string_view>
#include <utility>

namespace gdr::game {

namespace {

// From OpenGL ES 3. Its header does not go together with the game's, which rename some of its functions.
constexpr GLenum kReadBuffer = 0x0C02;
constexpr GLenum kVertexArrayBinding = 0x85B5;
constexpr GLenum kPixelPackBufferBinding = 0x88ED;
constexpr GLenum kPixelUnpackBufferBinding = 0x88EF;
constexpr GLenum kReadFramebufferBinding = 0x8CAA;
constexpr GLenum kSamplerBinding = 0x8919;

// Every phone has at least as many of both.
constexpr GLuint kTextureUnits = 8;
constexpr GLuint kVertexAttributes = 8;
constexpr GLuint kCocosAttributes = 3;  // position, colour and place in the texture

GLint number(GLenum what) {
    GLint value = 0;
    glGetIntegerv(what, &value);
    return value;
}

std::string fourNumbers(GLenum what) {
    std::array<GLint, 4> value{};
    glGetIntegerv(what, value.data());
    return std::format("{} {} {} {}", value[0], value[1], value[2], value[3]);
}

std::string vertexAttribute(GLuint index) {
    std::string all;
    for (GLenum const part : {GL_VERTEX_ATTRIB_ARRAY_ENABLED, GL_VERTEX_ATTRIB_ARRAY_SIZE, GL_VERTEX_ATTRIB_ARRAY_STRIDE,
                              GL_VERTEX_ATTRIB_ARRAY_TYPE, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING}) {
        GLint value = 0;
        glGetVertexAttribiv(index, part, &value);
        all += std::format("{} ", value);
    }
    void* pointer = nullptr;
    glGetVertexAttribPointerv(index, GL_VERTEX_ATTRIB_ARRAY_POINTER, &pointer);
    return all + std::format("{}", pointer);
}

} // namespace

std::vector<GlValue> readGlValues() {
    std::vector<GlValue> values;
    auto const keep = [&](std::string name, std::string value, bool cocosKnows = false) {
        values.push_back({std::move(name), std::move(value), cocosKnows});
    };
    auto const keepNumber = [&](std::string name, GLenum what, bool cocosKnows = false) {
        keep(std::move(name), std::to_string(number(what)), cocosKnows);
    };
    auto const keepSwitch = [&](std::string name, GLenum what, bool cocosKnows = false) {
        keep(std::move(name), glIsEnabled(what) ? "on" : "off", cocosKnows);
    };
    // Asking an older driver for the values of ES 3 would leave an error for somebody else to find.
    auto const* const version = reinterpret_cast<char const*>(glGetString(GL_VERSION));
    bool const es3 = version && std::string_view(version).starts_with("OpenGL ES 3");

    keepNumber("program", GL_CURRENT_PROGRAM, true);
    keepSwitch("blending", GL_BLEND, true);
    keep("blend factors", std::format("{} {} {} {}", number(GL_BLEND_SRC_RGB), number(GL_BLEND_DST_RGB), number(GL_BLEND_SRC_ALPHA),
                                      number(GL_BLEND_DST_ALPHA)), true);
    keep("blend equations", std::format("{} {}", number(GL_BLEND_EQUATION_RGB), number(GL_BLEND_EQUATION_ALPHA)));
    keepNumber("framebuffer", GL_FRAMEBUFFER_BINDING);
    if (es3) {
        keepNumber("framebuffer for reading", kReadFramebufferBinding);
        keepNumber("read buffer", kReadBuffer);
        keepNumber("vertex array", kVertexArrayBinding, true);
        keepNumber("pack buffer", kPixelPackBufferBinding);
        keepNumber("unpack buffer", kPixelUnpackBufferBinding);
    }
    keepSwitch("scissor test", GL_SCISSOR_TEST);
    keep("scissor box", fourNumbers(GL_SCISSOR_BOX));
    keep("viewport", fourNumbers(GL_VIEWPORT));
    keepSwitch("depth test", GL_DEPTH_TEST);
    keepNumber("depth mask", GL_DEPTH_WRITEMASK);
    keepSwitch("stencil test", GL_STENCIL_TEST);
    keepSwitch("culling", GL_CULL_FACE);
    keep("colour mask", fourNumbers(GL_COLOR_WRITEMASK));
    std::array<GLfloat, 4> clear{};
    glGetFloatv(GL_COLOR_CLEAR_VALUE, clear.data());
    keep("clear colour", std::format("{} {} {} {}", clear[0], clear[1], clear[2], clear[3]));
    keepNumber("array buffer", GL_ARRAY_BUFFER_BINDING);
    keepNumber("element buffer", GL_ELEMENT_ARRAY_BUFFER_BINDING);
    keepNumber("pack alignment", GL_PACK_ALIGNMENT);
    keepNumber("unpack alignment", GL_UNPACK_ALIGNMENT, true);

    auto const active = static_cast<GLenum>(number(GL_ACTIVE_TEXTURE));
    keep("active texture", std::to_string(active - GL_TEXTURE0));
    for (GLuint unit = 0; unit < kTextureUnits; unit += 1) {
        glActiveTexture(GL_TEXTURE0 + unit);
        keepNumber(std::format("texture on unit {}", unit), GL_TEXTURE_BINDING_2D, unit == 0);  // our nodes use no other
        if (es3) keepNumber(std::format("sampler on unit {}", unit), kSamplerBinding);
    }
    glActiveTexture(active);
    for (GLuint i = 0; i < kVertexAttributes; i += 1) {
        keep(std::format("vertex attribute {}", i), vertexAttribute(i), i < kCocosAttributes);
    }
    return values;
}

void GlWatch::before(unsigned parts) {
    m_parts = parts % m_mixes.size();
    m_before.clear();
    if (m_mixes[m_parts].drawings < kDrawings) m_before = readGlValues();
}

void GlWatch::after() {
    if (m_before.empty()) return;
    auto const now = readGlValues();
    auto& mix = m_mixes[m_parts];
    for (std::size_t i = 0; i < m_before.size() && i < now.size(); i += 1) {
        auto const& [name, value, cocosKnows] = m_before[i];
        if (now[i].value == value) continue;
        if (!cocosKnows) mix.unknownChanges += 1;
        if (!m_told.insert(name).second) continue;
        writeLog(cocosKnows ? LogLevel::info : LogLevel::warn,
                 std::format("OpenGL after drawing parts {}: {}: was {}, is {}, and cocos2d {} of it", m_parts, name, value, now[i].value,
                             cocosKnows ? "knows" : "does not know"));
    }
    m_before.clear();
    mix.drawings += 1;
    if (mix.drawings < kDrawings) return;
    writeLog(mix.unknownChanges == 0 ? LogLevel::info : LogLevel::warn,
             std::format("OpenGL after drawing parts {}, looked at {} times: {} changes that cocos2d does not know of", m_parts, mix.drawings,
                         mix.unknownChanges));
}

} // namespace gdr::game

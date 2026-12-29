#include "VulkanShaderCompiler.h"

#include <glslang/Include/glslang_c_interface.h>
#include <glslang/Public/resource_limits_c.h>

#include <mutex>

namespace VulkanShaderCompiler {

namespace {

void initializeOnce() {
    static std::once_flag once;
    std::call_once(once, [] { glslang_initialize_process(); });
}

QString log(const char* first, const char* second) {
    QString text = QString::fromUtf8(first ? first : "");
    if (second && *second) {
        text += QLatin1Char('\n') + QString::fromUtf8(second);
    }
    return text.trimmed();
}

} // namespace

QByteArray compileCompute(const std::string& source, QString* error) {
    initializeOnce();
    glslang_input_t input{};
    input.language = GLSLANG_SOURCE_GLSL;
    input.stage = GLSLANG_STAGE_COMPUTE;
    input.client = GLSLANG_CLIENT_VULKAN;
    input.client_version = GLSLANG_TARGET_VULKAN_1_0;
    input.target_language = GLSLANG_TARGET_SPV;
    input.target_language_version = GLSLANG_TARGET_SPV_1_0;
    input.code = source.c_str();
    input.default_version = 450;
    input.default_profile = GLSLANG_NO_PROFILE;
    input.messages = static_cast<glslang_messages_t>(GLSLANG_MSG_SPV_RULES_BIT |
                                                     GLSLANG_MSG_VULKAN_RULES_BIT);
    input.resource = glslang_default_resource();

    glslang_shader_t* shader = glslang_shader_create(&input);
    if (!glslang_shader_preprocess(shader, &input) || !glslang_shader_parse(shader, &input)) {
        if (error) {
            *error = QStringLiteral("GLSL compile failed: ") +
                     log(glslang_shader_get_info_log(shader),
                         glslang_shader_get_info_debug_log(shader));
        }
        glslang_shader_delete(shader);
        return {};
    }
    glslang_program_t* program = glslang_program_create();
    glslang_program_add_shader(program, shader);
    if (!glslang_program_link(program, GLSLANG_MSG_SPV_RULES_BIT | GLSLANG_MSG_VULKAN_RULES_BIT)) {
        if (error) {
            *error = QStringLiteral("GLSL link failed: ") +
                     log(glslang_program_get_info_log(program),
                         glslang_program_get_info_debug_log(program));
        }
        glslang_program_delete(program);
        glslang_shader_delete(shader);
        return {};
    }
    glslang_program_SPIRV_generate(program, GLSLANG_STAGE_COMPUTE);
    const std::size_t words = glslang_program_SPIRV_get_size(program);
    QByteArray spirv(static_cast<qsizetype>(words * sizeof(unsigned int)), Qt::Uninitialized);
    glslang_program_SPIRV_get(program, reinterpret_cast<unsigned int*>(spirv.data()));
    glslang_program_delete(program);
    glslang_shader_delete(shader);
    if (spirv.isEmpty() && error) {
        *error = QStringLiteral("GLSL compile produced no SPIR-V.");
    }
    return spirv;
}

} // namespace VulkanShaderCompiler

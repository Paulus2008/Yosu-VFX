#pragma once

#include <QByteArray>
#include <QString>

#include <string>

// Compiles GLSL compute shaders to SPIR-V at run time (glslang). Used where
// the shader is only known at run time, e.g. OpenColorIO's GPU shader for
// the current colour pipeline. Thread-safe.
namespace VulkanShaderCompiler {

// Vulkan 1.0 / SPIR-V 1.0 compute shader; empty result and *error on
// failure (with the compiler log).
QByteArray compileCompute(const std::string& source, QString* error);

} // namespace VulkanShaderCompiler

#include <glslang/Public/ShaderLang.h>
#include <glslang/Public/ResourceLimits.h>
#include <SPIRV/GlslangToSpv.h>
#include <fstream>
#include <iostream>
#include <iterator>
#include <vector>
#include <filesystem>
int wmain(int argc, wchar_t **argv) {
    if (argc != 5)
        return 2;
    glslang::InitializeProcess();
    auto stage = std::wstring(argv[1]) == L"vert" ? EShLangVertex :
                 std::wstring(argv[1]) == L"comp" ? EShLangCompute : EShLangFragment;
    std::ifstream input(std::filesystem::path(argv[2]), std::ios::binary);
    std::string source((std::istreambuf_iterator<char>(input)), {});
    if (source.empty())
        return 3;
    auto text = source.c_str();
    glslang::TShader shader(stage);
    shader.setStrings(&text, 1);
    shader.setEnvInput(glslang::EShSourceGlsl, stage, glslang::EShClientVulkan, 450);
    shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_0);
    shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
    auto flags = EShMessages(EShMsgSpvRules | EShMsgVulkanRules);
    if (!shader.parse(GetDefaultResources(), 450, false, flags)) {
        std::cerr << shader.getInfoLog();
        return 4;
    }
    glslang::TProgram program;
    program.addShader(&shader);
    if (!program.link(flags)) {
        std::cerr << program.getInfoLog();
        return 5;
    }
    std::vector<unsigned> code;
    glslang::SpvOptions options;
    options.disableOptimizer = true;
    glslang::GlslangToSpv(*program.getIntermediate(stage), code, &options);
    std::wstring wide_name = argv[4];
    std::string name(wide_name.begin(), wide_name.end());
    std::ofstream out{std::filesystem::path(argv[3])};
    out << "#pragma once\n#include <cstdint>\ninline constexpr std::uint32_t " << name << "[]={\n";
    for (auto word : code)
        out << "0x" << std::hex << word << "u,";
    out << "\n};\n";
    return out.good() ? 0 : 6;
}

#include "ppsspp_config.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#if !PPSSPP_PLATFORM(WINDOWS)
#include <unistd.h>
#include <sys/wait.h>
#include <cerrno>
#endif

#include <encodings/utf.h>
#include <streams/file_stream.h>

#include "Common/StringUtils.h"

#include "GPU/Common/ShaderId.h"
#include "GPU/Common/GPUStateUtils.h"
#include "Common/Data/Random/Rng.h"

#include "GPU/Vulkan/VulkanContext.h"

#include "GPU/Common/FragmentShaderGenerator.h"
#include "GPU/Common/VertexShaderGenerator.h"
#include "Common/GPU/PresetShaders.h"
#include "GPU/Common/Draw2DShaders.h"
#include "GPU/Common/DepalettizeShaderCommon.h"

#include "UnitTest.h"

#if PPSSPP_PLATFORM(WINDOWS)
#include <wrl/client.h>
#include "GPU/D3D11/D3D11Util.h"
#include "Common/GPU/D3D9/D3DCompilerLoader.h"
#endif

static constexpr size_t CODE_BUFFER_SIZE = 32768;

static bool GenerateFShader(FShaderID id, char *buffer, ShaderLanguage lang, uint32_t bugs) {
	uint32_t flags;
	uint64_t uniformMask;
	ShaderLanguageDesc compat;
	shader_language_init(&compat, lang);
	const char *error = GenerateFragmentShader(id, buffer, &compat, bugs, &uniformMask, &flags, false);
	if (error && g_testLog)
		printf("%s\n", error);
	return !error;
}

static bool GenerateVShader(VShaderID id, char *buffer, ShaderLanguage lang, uint32_t bugs) {
	uint32_t flags;
	uint32_t attrMask;
	uint64_t uniformMask;
	ShaderLanguageDesc compat;
	shader_language_init(&compat, lang);
	const char *error = GenerateVertexShader(id, buffer, &compat, bugs, &attrMask, &uniformMask, &flags, false);
	if (error && g_testLog)
		printf("%s\n", error);
	return !error;
}

// Shader syntax checks use a development tool, never a compiler linked into
// the core. Bank routing and specialization are tested independently.
static bool ValidateGLSL(const char *source, ShaderLanguage language, ShaderStage stage, std::string *error) {
	const char *stageName = stage == SHADER_STAGE_VERTEX ? "vert" : stage == SHADER_STAGE_FRAGMENT ? "frag" : "comp";
	bool vulkan = language == GLSL_VULKAN;
	int result = -1;
#if PPSSPP_PLATFORM(WINDOWS)
	wchar_t directory[MAX_PATH], filename[MAX_PATH];
	if (!GetTempPathW(MAX_PATH, directory) || !GetTempFileNameW(directory, L"psp", 0, filename)) {
		*error = "Cannot create temporary shader file";
		return false;
	}
	char *utf8Name = utf16_to_utf8_string_alloc(filename);
	bool written = utf8Name && filestream_write_file(utf8Name, source, strlen(source));
	free(utf8Name);
#else
	char filename[] = "/tmp/ppsspp-shader-XXXXXX";
	int fd = mkstemp(filename);
	bool written = false;
	if (fd >= 0) {
		close(fd);
		written = filestream_write_file(filename, source, strlen(source));
	}
#endif
	if (written) {
#if PPSSPP_PLATFORM(WINDOWS)
		const wchar_t *wideStage = stage == SHADER_STAGE_VERTEX ? L"vert" : stage == SHADER_STAGE_FRAGMENT ? L"frag" : L"comp";
		std::wstring output = std::wstring(filename) + L".spv";
		std::wstring command = L"glslangValidator.exe ";
		if (vulkan) command += L"-V -o \"" + output + L"\" ";
		command += std::wstring(L"-S ") + wideStage + L" \"" + filename + L"\"";
		STARTUPINFOW startup{}; startup.cb = sizeof(startup);
		PROCESS_INFORMATION process{};
		if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) {
			WaitForSingleObject(process.hProcess, INFINITE);
			DWORD exitCode;
			if (GetExitCodeProcess(process.hProcess, &exitCode)) result = (int)exitCode;
			CloseHandle(process.hThread); CloseHandle(process.hProcess);
		}
		DeleteFileW(output.c_str());
#else
		std::string output = std::string(filename) + ".spv";
		pid_t child = fork();
		if (child == 0) {
			if (vulkan) execlp("glslangValidator", "glslangValidator", "-V", "-S", stageName, "-o", output.c_str(), filename, (char *)nullptr);
			else execlp("glslangValidator", "glslangValidator", "-S", stageName, filename, (char *)nullptr);
			_exit(127);
		}
		if (child > 0) {
			int status;
			pid_t waited;
			do { waited = waitpid(child, &status, 0); } while (waited < 0 && errno == EINTR);
			if (waited == child && WIFEXITED(status)) result = WEXITSTATUS(status);
		}
		unlink(output.c_str());
#endif
	}
#if PPSSPP_PLATFORM(WINDOWS)
	DeleteFileW(filename);
#else
	unlink(filename);
#endif
	if (result != 0) *error = "GLSL validation failed (glslangValidator must be available on PATH for unit tests)";
	return result == 0;
}

bool TestCompileShader(const char *buffer, ShaderLanguage lang, ShaderStage stage, std::string *errorMessage) {
	switch (lang) {
#if PPSSPP_PLATFORM(WINDOWS)
	case ShaderLanguage::HLSL_D3D11:
	{
		const char *programType = nullptr;
		switch (stage) {
		case SHADER_STAGE_VERTEX: programType = "vs_4_0"; break;
		case SHADER_STAGE_FRAGMENT: programType = "ps_4_0"; break;
		default:
			*errorMessage = "Unknown shader stage";
			return false;
		}
		auto output = CompileShaderToBytecodeD3D11(buffer, strlen(buffer), programType, 0, errorMessage);
		if (output.empty() && errorMessage->empty()) {
			*errorMessage = "Error compiling HLSL shader: bytecode empty";
		}
		return !output.empty();
	}
#endif

	case ShaderLanguage::GLSL_VULKAN:
	case ShaderLanguage::GLSL_1xx:
	case ShaderLanguage::GLSL_3xx:
		return ValidateGLSL(buffer, lang, stage, errorMessage);
	default:
		*errorMessage = "Unknown shader language";
		return false;
	}
}

void PrintDiff(const char *a, const char *b) {
	// Stupidest diff ever: Just print both lines, and a few around it, when we find a mismatch.
	std::vector<std::string> a_lines;
	std::vector<std::string> b_lines;
	SplitString(a, '\n', a_lines);
	SplitString(b, '\n', b_lines);
	for (size_t i = 0; i < a_lines.size() && i < b_lines.size(); i++) {
		if (a_lines[i] != b_lines[i]) {
			// Print some context
			for (size_t j = std::max((int)i - 4, 0); j < i; j++) {
				printf("%s\n", a_lines[j].c_str());
			}
			printf("DIFF found at line %d:\n", (int)i);
			printf("a: %s\n", a_lines[i].c_str());
			printf("b: %s\n", b_lines[i].c_str());
			printf("...continues...\n");
			for (size_t j = i + 1; j < i + 5 && j < a_lines.size() && j < b_lines.size(); j++) {
				printf("a: %s\n", a_lines[j].c_str());
				printf("b: %s\n", b_lines[j].c_str());
			}
			printf("==================\n");
			return;
		}
	}
}

const char *ShaderLanguageToString(ShaderLanguage lang) {
	switch (lang) {
	case HLSL_D3D11: return "HLSL_D3D11";
	case GLSL_VULKAN: return "GLSL_VULKAN";
	case GLSL_1xx: return "GLSL_1xx";
	case GLSL_3xx: return "GLSL_3xx";
	default: return "N/A";
	}
}

bool TestReinterpretShaders() {
	uint32_t bugs = 0;

	ShaderLanguage languages[] = {
#if PPSSPP_PLATFORM(WINDOWS)
		ShaderLanguage::HLSL_D3D11,
#endif
		ShaderLanguage::GLSL_VULKAN,
		ShaderLanguage::GLSL_3xx,
	};
	GEBufferFormat fmts[3] = {
		GE_FORMAT_565,
		GE_FORMAT_5551,
		GE_FORMAT_4444,
	};
	char *buffer = new char[65536];

	// Generate all despite failures - it's only 6.
	bool failed = false;

	for (int k = 0; k < ARRAY_SIZE(languages); k++) {
		if (g_testLog) {
			printf("=== %s ===\n\n", ShaderLanguageToString(languages[k]));
		}

		ShaderLanguageDesc desc;
		shader_language_init(&desc, languages[k]);

		std::string errorMessage;

		for (int i = 0; i < 3; i++) {
			for (int j = 0; j < 3; j++) {
				if (i == j)
					continue;  // useless shader!
				shader_writer_t writer;
				Draw2DPipelineInfo info;
				shader_writer_init(&writer, buffer, &desc, SHADER_STAGE_FRAGMENT, nullptr, 0, 0);
				GenerateReinterpretFragmentShader(&writer, fmts[i], fmts[j], &info);
				if (strlen(buffer) >= 8192) {
					printf("Reinterpret fragment shader %d exceeded buffer:\n\n%s\n", (int)j, LineNumberString(buffer).c_str());
					failed = true;
				}
				if (!TestCompileShader(buffer, languages[k], SHADER_STAGE_FRAGMENT, &errorMessage)) {
					printf("Error compiling reinterpret fragment shader %d:\n\n%s\n\n%s\n", (int)j, LineNumberString(buffer).c_str(), errorMessage.c_str());
					failed = true;
				} else {
					if (g_testLog) {
						printf("===\n%s\n===\n", buffer);
					}
				}
			}
		}
	}

	delete[] buffer;
	return !failed;
}

bool TestStencilShaders() {
	uint32_t bugs = 0;

	ShaderLanguage languages[] = {
#if PPSSPP_PLATFORM(WINDOWS)
		ShaderLanguage::HLSL_D3D11,
#endif
		ShaderLanguage::GLSL_VULKAN,
		ShaderLanguage::GLSL_3xx,
	};

	char *buffer = new char[65536];

	bool failed = false;

	for (int k = 0; k < ARRAY_SIZE(languages); k++) {
		if (g_testLog) {
			printf("=== %s ===\n\n", ShaderLanguageToString(languages[k]));
		}

		ShaderLanguageDesc desc;
		shader_language_init(&desc, languages[k]);
		std::string errorMessage;

		// Generate all despite failures - it's only a few.
		// Only use export on Vulkan, because GLSL_3xx is ES which doesn't support stencil export.
		bool allowUseExport = languages[k] == ShaderLanguage::GLSL_VULKAN;
		for (int useExport = 0; useExport <= (allowUseExport ? 1 : 0); ++useExport) {
			GenerateStencilFs(buffer, &desc, bugs, useExport == 1);
			if (strlen(buffer) >= 8192) {
				printf("Stencil fragment shader (useExport=%d) exceeded buffer:\n\n%s\n", useExport, LineNumberString(buffer).c_str());
				failed = true;
			}
			if (!TestCompileShader(buffer, languages[k], SHADER_STAGE_FRAGMENT, &errorMessage)) {
				printf("Error compiling stencil shader (useExport=%d):\n\n%s\n\n%s\n", useExport, LineNumberString(buffer).c_str(), errorMessage.c_str());
				failed = true;
			} else {
				if (g_testLog) {
					printf("===\n%s\n===\n", buffer);
				}
			}
		}

		GenerateStencilVs(buffer, &desc);
		if (strlen(buffer) >= 8192) {
			printf("Stencil vertex shader exceeded buffer:\n\n%s\n", LineNumberString(buffer).c_str());
			failed = true;
		}
		if (!TestCompileShader(buffer, languages[k], SHADER_STAGE_VERTEX, &errorMessage)) {
			printf("Error compiling stencil shader:\n\n%s\n\n%s\n", LineNumberString(buffer).c_str(), errorMessage.c_str());
			failed = true;
		} else {
			if (g_testLog) {
				printf("===\n%s\n===\n", buffer);
			}
		}
	}

	delete[] buffer;
	return !failed;
}

bool TestDepalShaders() {
	uint32_t bugs = 0;

	ShaderLanguage languages[] = {
#if PPSSPP_PLATFORM(WINDOWS)
		ShaderLanguage::HLSL_D3D11,
#endif
		ShaderLanguage::GLSL_VULKAN,
		ShaderLanguage::GLSL_3xx,
		ShaderLanguage::GLSL_1xx,
	};

	char *buffer = new char[65536];

	for (int k = 0; k < ARRAY_SIZE(languages); k++) {
		if (g_testLog) {
			printf("=== %s ===\n\n", ShaderLanguageToString(languages[k]));
		}

		ShaderLanguageDesc desc;
		shader_language_init(&desc, languages[k]);
		std::string errorMessage;

		// TODO: Try some different configurations of the fragment shader.
		// But first just try one.
		DepalConfig config{};
		config.clutFormat = GE_CMODE_16BIT_ABGR4444;
		config.shift = 8;
		config.startPos = 64;
		config.mask = 0xFF;
		config.bufferFormat = GE_FORMAT_8888;
		config.textureFormat = GE_TFMT_CLUT32;
		config.depthUpperBits = 0;

		shader_writer_t writer;
		shader_writer_init(&writer, buffer, &desc, SHADER_STAGE_FRAGMENT, nullptr, 0, 0);
		GenerateDepalFs(&writer, &config);
		if (strlen(buffer) >= 8192) {
			printf("Depal shader exceeded buffer:\n\n%s\n", LineNumberString(buffer).c_str());
			delete[] buffer;
			return false;
		}
		if (!TestCompileShader(buffer, languages[k], SHADER_STAGE_FRAGMENT, &errorMessage)) {
			printf("Error compiling depal shader:\n\n%s\n\n%s\n", LineNumberString(buffer).c_str(), errorMessage.c_str());
			delete[] buffer;
			return false;
		} else {
			if (g_testLog) {
				printf("===\n%s\n===\n", buffer);
			}
		}
	}

	delete[] buffer;
	return true;
}

const ShaderLanguage languages[] = {
#if PPSSPP_PLATFORM(WINDOWS)
	ShaderLanguage::HLSL_D3D11,
#endif
	ShaderLanguage::GLSL_VULKAN,
	ShaderLanguage::GLSL_1xx,
	ShaderLanguage::GLSL_3xx,
};
const int numLanguages = ARRAY_SIZE(languages);

bool TestVertexShaders() {
	char *buffer[numLanguages];

	for (int i = 0; i < numLanguages; i++) {
		buffer[i] = new char[65536];
	}
	GMRng rng;
	int successes = 0;
	int count = 700;

	uint32_t bugs = 0;

	// Generate a bunch of random vertex shader IDs, try to generate shader source.
	// Then compile it and check that it's ok.
	for (int i = 0; i < count; i++) {
		VShaderID id = rng.R64();

		// The generated bits need some adjustment:

		// If mode is through, we won't do hardware transform.
		if (shader_id_bit(id, VS_BIT_IS_THROUGH)) {
			shader_id_set_bit(&id, VS_BIT_USE_HW_TRANSFORM, 0);
		}
		if (shader_id_bit(id, VS_BIT_VERTEX_RANGE_CULLING)) {
			continue;
		}

		bool generateSuccess[numLanguages]{};

		for (int j = 0; j < numLanguages; j++) {
			generateSuccess[j] = GenerateVShader(id, buffer[j], languages[j], bugs);
		}

		for (int j = 0; j < numLanguages; j++) {
			if (strlen(buffer[j]) >= CODE_BUFFER_SIZE) {
				printf("Vertex shader exceeded buffer:\n\n%s\n", LineNumberString(buffer[j]).c_str());
				for (int i = 0; i < numLanguages; i++) {
					delete[] buffer[i];
				}
				return false;
			}
		}

		// Now that we have the strings ready for easy comparison (buffer,4 in the watch window),
		// let's try to compile them.
		for (int j = 0; j < numLanguages; j++) {
			if (generateSuccess[j]) {
				std::string errorMessage;
				if (!TestCompileShader(buffer[j], languages[j], SHADER_STAGE_VERTEX, &errorMessage)) {
					printf("Error compiling vertex shader %d:\n\n%s\n\nERROR: %s\n\n(end of error)\n\n", (int)j, LineNumberString(buffer[j]).c_str(), errorMessage.c_str());
					for (int i = 0; i < numLanguages; i++) {
						delete[] buffer[i];
					}
					return false;
				}
				successes++;
			}
		}
	}

	if (g_testLog) {
		printf("%d/%d vertex shaders generated (it's normal that it's not all, there are invalid bit combos)\n", successes, count * numLanguages);
	}

	for (int i = 0; i < numLanguages; i++) {
		delete[] buffer[i];
	}
	return true;
}

bool TestFragmentShaders() {
	char *buffer[numLanguages];

	for (int i = 0; i < numLanguages; i++) {
		buffer[i] = new char[65536];
	}
	GMRng rng;
	int successes = 0;
	int count = 300;

	uint32_t bugs = 0;

	// Generate a bunch of random fragment shader IDs, try to generate shader source.
	// Then compile it and check that it's ok.
	for (int i = 0; i < count; i++) {
		FShaderID id = rng.R64();

		// bits we don't need to test because they are irrelevant on d3d11
		shader_id_set_bit(&id, FS_BIT_NO_DEPTH_CANNOT_DISCARD_STENCIL, false);

		// DX9 disabling:
		if (static_cast<ReplaceAlphaType>(shader_id_bits(id, FS_BIT_STENCIL_TO_ALPHA, 2)) == ReplaceAlphaType::REPLACE_ALPHA_DUALSOURCE)
			continue;

		bool generateSuccess[numLanguages]{};

		for (int j = 0; j < numLanguages; j++) {
			generateSuccess[j] = GenerateFShader(id, buffer[j], languages[j], bugs);
			// We ignore the contents of the error string here, not even gonna try to compile if it errors.
		}

		for (int j = 0; j < numLanguages; j++) {
			if (strlen(buffer[j]) >= CODE_BUFFER_SIZE) {
				printf("Fragment shader exceeded buffer:\n\n%s\n", LineNumberString(buffer[j]).c_str());
				for (int i = 0; i < numLanguages; i++) {
					delete[] buffer[i];
				}
				return false;
			}
		}

		// Now that we have the strings ready for easy comparison (buffer,4 in the watch window),
		// let's try to compile them.
		for (int j = 0; j < numLanguages; j++) {
			if (generateSuccess[j]) {
				std::string errorMessage;
				if (!TestCompileShader(buffer[j], languages[j], SHADER_STAGE_FRAGMENT, &errorMessage)) {
					printf("Error compiling fragment shader %d:\n\n%s\n\nERROR: %s\n\n(end of error)\n\n", (int)j, LineNumberString(buffer[j]).c_str(), errorMessage.c_str());
					for (int i = 0; i < numLanguages; i++) {
						delete[] buffer[i];
					}
					return false;
				}
				successes++;
			}
		}
	}

	if (g_testLog) {
		printf("%d/%d fragment shaders generated (it's normal that it's not all, there are invalid bit combos)\n", successes, count * numLanguages);
	}

	for (int i = 0; i < numLanguages; i++) {
		delete[] buffer[i];
	}
	return true;
}

// Nothing checks the size while a shader is written, so what is written has to fit where the core has it put.
static bool TestShaderSizes() {
	static char buffer[65536];

	for (ShaderLanguage lang : { GLSL_1xx, GLSL_3xx, GLSL_VULKAN, HLSL_D3D11 }) {
		ShaderLanguageDesc desc;
		shader_writer_t writer;
		shader_language_init(&desc, lang);
		memset(desc.driverInfo, 'x', sizeof(desc.driverInfo) - 1);

		shader_writer_init(&writer, buffer, &desc, SHADER_STAGE_FRAGMENT, nullptr, 0, 0);
		GenerateDepthDownloadFs(&writer);
		EXPECT_TRUE(strlen(buffer) < READBACK_SHADER_SIZE);
		shader_writer_init(&writer, buffer, &desc, SHADER_STAGE_VERTEX, nullptr, 0, 0);
		GenerateDepthDownloadVs(&writer);
		EXPECT_TRUE(strlen(buffer) < READBACK_SHADER_SIZE);
		GenerateStencilFs(buffer, &desc, ~0u, true);
		EXPECT_TRUE(strlen(buffer) < READBACK_SHADER_SIZE);
		GenerateStencilVs(buffer, &desc);
		EXPECT_TRUE(strlen(buffer) < READBACK_SHADER_SIZE);
		shader_writer_init(&writer, buffer, &desc, SHADER_STAGE_VERTEX, nullptr, 0, 0);
		GenerateDraw2DVS(&writer);
		EXPECT_TRUE(strlen(buffer) < READBACK_SHADER_SIZE);
		for (int i = 0; i < VS_MAX_PRESET; i++) {
			GeneratePresetVs(buffer, &desc, (VertexShaderPreset)i, true);
			EXPECT_TRUE(strlen(buffer) < PRESET_SHADER_SIZE);
		}
		for (int i = 0; i < FS_MAX_PRESET; i++) {
			GeneratePresetFs(buffer, &desc, (FragmentShaderPreset)i);
			EXPECT_TRUE(strlen(buffer) < PRESET_SHADER_SIZE);
		}
	}
	return true;
}

bool TestShaderGenerators() {
	if (!TestShaderSizes()) {
		return false;
	}

#if PPSSPP_PLATFORM(WINDOWS)
	LoadD3DCompilerDynamic();
#else
#endif

	if (!TestStencilShaders()) {
		return false;
	}

	if (!TestReinterpretShaders()) {
		return false;
	}

	if (!TestDepalShaders()) {
		return false;
	}

	if (!TestFragmentShaders()) {
		return false;
	}

	if (!TestVertexShaders()) {
		return false;
	}

	return true;
} 

#include "WorkspaceProjectSupport.h"

#include <Windows.h>
#include <Wincrypt.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <optional>
#include <sstream>
#include <system_error>
#include <vector>

#include "..\thirdparty\json.hpp"
#include "PathHelper.h"
#include "ELanguageEnvironment.h"
#include "FormControlPropertyBridge.h"

#pragma comment(lib, "Advapi32.lib")

namespace workspace_support {

namespace {

using json = nlohmann::json;

struct SourceFileInfo {
	std::string fileName;
	std::string fullPath;
	std::string sourceFileKind;
	std::string modifiedTimeUtc;
	std::uint64_t fileSize = 0;
	std::string md5;
	bool createdFromScratch = false;
	std::string projectTypeLabel;
};

std::string WideToUtf8(const std::wstring& text)
{
	if (text.empty()) {
		return std::string();
	}

	const int utf8Len = WideCharToMultiByte(
		CP_UTF8,
		0,
		text.data(),
		static_cast<int>(text.size()),
		nullptr,
		0,
		nullptr,
		nullptr);
	if (utf8Len <= 0) {
		return std::string();
	}

	std::string utf8(static_cast<size_t>(utf8Len), '\0');
	if (WideCharToMultiByte(
			CP_UTF8,
			0,
			text.data(),
			static_cast<int>(text.size()),
			utf8.data(),
			utf8Len,
			nullptr,
			nullptr) <= 0) {
		return std::string();
	}
	return utf8;
}

std::wstring Utf8ToWide(const std::string& text)
{
	if (text.empty()) {
		return std::wstring();
	}

	const int wideLen = MultiByteToWideChar(
		CP_UTF8,
		0,
		text.data(),
		static_cast<int>(text.size()),
		nullptr,
		0);
	if (wideLen <= 0) {
		return std::wstring();
	}

	std::wstring wide(static_cast<size_t>(wideLen), L'\0');
	if (MultiByteToWideChar(
			CP_UTF8,
			0,
			text.data(),
			static_cast<int>(text.size()),
			wide.data(),
			wideLen) <= 0) {
		return std::wstring();
	}
	return wide;
}

std::string PathToUtf8(const std::filesystem::path& path)
{
	return WideToUtf8(path.wstring());
}

std::string DetectSourceFileKind(const std::filesystem::path& path)
{
	std::string extension = path.extension().string();
	std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char ch) {
		return static_cast<char>(std::tolower(ch));
	});
	return extension == ".ec" ? "ec" : "e";
}

bool IsEcSourceFileKind(const std::string& sourceFileKind)
{
	std::string normalized = sourceFileKind;
	std::transform(normalized.begin(), normalized.end(), normalized.begin(), [](unsigned char ch) {
		return static_cast<char>(std::tolower(ch));
	});
	return normalized == "ec";
}

std::string NormalizeCrLf(const std::string& text)
{
	std::string normalized;
	normalized.reserve(text.size() + 16);
	for (size_t index = 0; index < text.size(); ++index) {
		const char ch = text[index];
		if (ch == '\r') {
			normalized.append("\r\n");
			if (index + 1 < text.size() && text[index + 1] == '\n') {
				++index;
			}
		}
		else if (ch == '\n') {
			normalized.append("\r\n");
		}
		else {
			normalized.push_back(ch);
		}
	}
	return normalized;
}

bool WriteUtf8TextFileBom(const std::filesystem::path& path, const std::string& utf8Text)
{
	std::error_code ec;
	if (path.has_parent_path()) {
		std::filesystem::create_directories(path.parent_path(), ec);
		if (ec) {
			return false;
		}
	}

	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	if (!out.is_open()) {
		return false;
	}

	static constexpr unsigned char kBom[] = {0xEF, 0xBB, 0xBF};
	out.write(reinterpret_cast<const char*>(kBom), sizeof(kBom));
	const std::string normalized = NormalizeCrLf(utf8Text);
	if (!normalized.empty()) {
		out.write(normalized.data(), static_cast<std::streamsize>(normalized.size()));
	}
	return out.good();
}

bool ReadUtf8TextFile(const std::filesystem::path& path, std::string& outText)
{
	outText.clear();
	std::ifstream in(path, std::ios::binary);
	if (!in.is_open()) {
		return false;
	}

	std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	if (bytes.size() >= 3 &&
		static_cast<unsigned char>(bytes[0]) == 0xEF &&
		static_cast<unsigned char>(bytes[1]) == 0xBB &&
		static_cast<unsigned char>(bytes[2]) == 0xBF) {
		bytes.erase(0, 3);
	}
	outText = std::move(bytes);
	return true;
}

std::string FormatFileTimeUtc(const FILETIME& fileTime)
{
	SYSTEMTIME systemTime = {};
	if (!FileTimeToSystemTime(&fileTime, &systemTime)) {
		return std::string();
	}

	char buffer[64] = {};
	std::snprintf(
		buffer,
		sizeof(buffer),
		"%04u-%02u-%02uT%02u:%02u:%02uZ",
		static_cast<unsigned>(systemTime.wYear),
		static_cast<unsigned>(systemTime.wMonth),
		static_cast<unsigned>(systemTime.wDay),
		static_cast<unsigned>(systemTime.wHour),
		static_cast<unsigned>(systemTime.wMinute),
		static_cast<unsigned>(systemTime.wSecond));
	return buffer;
}

bool ComputeBytesMd5(
	const std::vector<std::uint8_t>& bytes,
	std::string& outMd5,
	std::string& outError)
{
	outMd5.clear();
	outError.clear();

	HCRYPTPROV provider = 0;
	HCRYPTHASH hash = 0;
	bool ok = false;
	do {
		if (!CryptAcquireContextW(&provider, nullptr, nullptr, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT) ||
			!CryptCreateHash(provider, CALG_MD5, 0, 0, &hash)) {
			outError = "create_md5_failed";
			break;
		}
		if (!bytes.empty() &&
			!CryptHashData(hash, bytes.data(), static_cast<DWORD>(bytes.size()), 0)) {
			outError = "hash_bytes_failed";
			break;
		}
		BYTE digest[16] = {};
		DWORD digestSize = sizeof(digest);
		if (CryptGetHashParam(hash, HP_HASHVAL, digest, &digestSize, 0) == FALSE) {
			outError = "read_md5_failed";
			break;
		}
		static constexpr char kHex[] = "0123456789abcdef";
		outMd5.reserve(digestSize * 2);
		for (DWORD index = 0; index < digestSize; ++index) {
			outMd5.push_back(kHex[(digest[index] >> 4) & 0x0F]);
			outMd5.push_back(kHex[digest[index] & 0x0F]);
		}
		ok = true;
	}
	while (false);

	if (hash != 0) {
		CryptDestroyHash(hash);
	}
	if (provider != 0) {
		CryptReleaseContext(provider, 0);
	}
	return ok;
}

bool QuerySourceFileInfo(const std::filesystem::path& inputFile, SourceFileInfo& outInfo, std::string& outError)
{
	outInfo = {};
	outError.clear();

	const std::filesystem::path absolutePath = std::filesystem::absolute(inputFile);
	HANDLE file = CreateFileW(
		absolutePath.c_str(),
		GENERIC_READ,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		nullptr,
		OPEN_EXISTING,
		FILE_ATTRIBUTE_NORMAL,
		nullptr);
	if (file == INVALID_HANDLE_VALUE) {
		outError = "open_source_file_failed: " + PathToUtf8(absolutePath);
		return false;
	}

	bool ok = false;
	HCRYPTPROV provider = 0;
	HCRYPTHASH hash = 0;
	do {
		LARGE_INTEGER sizeValue = {};
		if (!GetFileSizeEx(file, &sizeValue) || sizeValue.QuadPart < 0) {
			outError = "query_source_size_failed: " + PathToUtf8(absolutePath);
			break;
		}

		FILETIME creationTime = {};
		FILETIME accessTime = {};
		FILETIME writeTime = {};
		if (!GetFileTime(file, &creationTime, &accessTime, &writeTime)) {
			outError = "query_source_time_failed: " + PathToUtf8(absolutePath);
			break;
		}

		if (!CryptAcquireContextW(&provider, nullptr, nullptr, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT) ||
			!CryptCreateHash(provider, CALG_MD5, 0, 0, &hash)) {
			outError = "create_md5_failed: " + PathToUtf8(absolutePath);
			break;
		}

		std::array<BYTE, 8192> buffer = {};
		DWORD readBytes = 0;
		while (ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &readBytes, nullptr) && readBytes > 0) {
			if (!CryptHashData(hash, buffer.data(), readBytes, 0)) {
				outError = "hash_source_file_failed: " + PathToUtf8(absolutePath);
				break;
			}
		}
		if (!outError.empty()) {
			break;
		}

		BYTE digest[16] = {};
		DWORD digestSize = sizeof(digest);
		if (CryptGetHashParam(hash, HP_HASHVAL, digest, &digestSize, 0) == FALSE) {
			outError = "read_md5_failed: " + PathToUtf8(absolutePath);
			break;
		}

		static constexpr char kHex[] = "0123456789abcdef";
		outInfo.md5.reserve(digestSize * 2);
		for (DWORD index = 0; index < digestSize; ++index) {
			outInfo.md5.push_back(kHex[(digest[index] >> 4) & 0x0F]);
			outInfo.md5.push_back(kHex[digest[index] & 0x0F]);
		}

		outInfo.fileName = PathToUtf8(absolutePath.filename());
		outInfo.fullPath = PathToUtf8(absolutePath);
		outInfo.sourceFileKind = DetectSourceFileKind(absolutePath);
		outInfo.modifiedTimeUtc = FormatFileTimeUtc(writeTime);
		outInfo.fileSize = static_cast<std::uint64_t>(sizeValue.QuadPart);
		ok = true;
	}
	while (false);

	if (hash != 0) {
		CryptDestroyHash(hash);
	}
	if (provider != 0) {
		CryptReleaseContext(provider, 0);
	}
	CloseHandle(file);
	return ok;
}

std::filesystem::path GetCurrentExecutablePath()
{
	std::wstring buffer;
	buffer.resize(static_cast<size_t>(MAX_PATH));

	for (;;) {
		const DWORD written = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
		if (written == 0) {
			return std::filesystem::path();
		}
		if (written < buffer.size() - 1) {
			buffer.resize(written);
			return std::filesystem::path(buffer);
		}
		buffer.resize(buffer.size() * 2);
	}
}

json BuildInfoJson(const SourceFileInfo& info, const WorkspaceWriteOptions& options)
{
	json infoJson;
	infoJson["version"] = 1;
	infoJson["sourceFileKind"] = info.sourceFileKind;
	infoJson["sourceFileName"] = info.fileName;
	infoJson["sourcePath"] = info.fullPath;
	infoJson["sourceModifiedTimeUtc"] = info.modifiedTimeUtc;
	infoJson["sourceSize"] = info.fileSize;
	infoJson["sourceMd5"] = info.md5;
	infoJson["toolUrl"] = "https://github.com/aiqinxuancai/e-packager";
	if (!options.defaultPackOutputFileName.empty()) {
		infoJson["defaultPackOutputFileName"] = options.defaultPackOutputFileName;
	}
	return infoJson;
}

std::wstring BuildWorkspaceStructureMarkdown(const SourceFileInfo& info, const WorkspaceWriteOptions& options)
{
	const bool isEcProject = IsEcSourceFileKind(info.sourceFileKind);
	const std::wstring headerDirectoryLine = isEcProject
		? L"| `header/` | 自动生成的公开接口头文件，仅供查阅与分发，不参与回包。 |\r\n"
		: std::wstring();
	const std::wstring dependencyDirectoryLines = isEcProject
		? L"| `elib/` | 当前工程依赖支持库的公开接口导出文本，仅供查阅与 AI 理解，不参与回包。 |\r\n"
		: L"| `ecom/` | 当前工程引用的易模块工作区副本，仅供查阅、检索与辅助编辑。 |\r\n"
		  L"| `elib/` | 当前工程依赖支持库的公开接口导出文本，仅供查阅与 AI 理解，不参与回包。 |\r\n";
	const std::wstring infoJsonSourceType = isEcProject ? L".ec" : L".e";
	std::wostringstream stream;
	stream
		<< L"## 目录结构\r\n"
		<< L"\r\n"
		<< L"| 路径 | 说明 |\r\n"
		<< L"| --- | --- |\r\n"
		<< L"| `src/` | 源码目录。普通程序集、类、窗口程序集使用 `.txt` 保存；窗口界面定义使用同名 `.xml` 保存。 |\r\n"
		<< L"| `src/.数据类型.txt` | 数据类型定义。 |\r\n"
		<< L"| `src/.DLL声明.txt` | DLL 声明。 |\r\n"
		<< L"| `src/.常量.txt` | 常量定义。 |\r\n"
		<< L"| `src/.全局变量.txt` | 全局变量定义。 |\r\n"
		<< (info.createdFromScratch
			? L"| `project/` | 封包所需元数据（新建工程不含原生二进制快照），请勿随意删除。 |\r\n"
			: L"| `project/` | 封包所需元数据与原生快照，请勿随意删除。 |\r\n")
		<< headerDirectoryLine
		<< dependencyDirectoryLines
		<< L"| `image/` | 图片资源 / 二进制资源及 `list.json`。 |\r\n"
		<< L"| `audio/` | 音频资源 / 二进制资源及 `list.json`。 |\r\n"
		<< (options.copyToolExecutable ? L"| `tool/` | 当前目录自带的 `e-packager.exe`（x64 配套可用时一并附带 `e-packager-x86.exe`）。 |\r\n" : L"")
		<< L"| `pack/` | 默认回包输出目录，首次回包时生成。 |\r\n"
		<< L"| `README.md` | 项目结构与回包入门说明。 |\r\n"
		<< L"| `AGENTS.md` | 供 AI Agent 使用的源码编辑规则与操作说明。 |\r\n"
		<< (info.createdFromScratch
			? (L"| `info.json` | 记录本新建工程的默认回包文件名、类型、创建时间、初始基线尺寸与 MD5。 |\r\n")
			: (L"| `info.json` | 记录本目录来源 `" + infoJsonSourceType + L"` 的文件名、路径、类型、修改时间、尺寸、MD5。 |\r\n"))
		<< L"\r\n";
	return stream.str();
}

std::wstring GetDocumentationPackOutputFileName(
	const SourceFileInfo& info,
	const WorkspaceWriteOptions& options)
{
	const bool isEcProject = IsEcSourceFileKind(info.sourceFileKind);
	std::wstring packOutputFileName = Utf8ToWide(options.defaultPackOutputFileName);
	if (packOutputFileName.empty()) {
		if (!info.fileName.empty()) {
			packOutputFileName = Utf8ToWide(info.fileName);
		}
		else {
			packOutputFileName = isEcProject ? L"project.ec" : L"project.e";
		}
	}
	return packOutputFileName;
}

std::string BuildAgentsMarkdown(
	const SourceFileInfo& info,
	const std::filesystem::path& outputDir,
	const WorkspaceWriteOptions& options)
{
	const std::wstring toolCommand = options.copyToolExecutable ? L"tool\\e-packager.exe" : L"e-packager";
	const std::wstring powerShellToolCommand = options.copyToolExecutable ? L".\\tool\\e-packager.exe" : L"e-packager";
	std::vector<std::filesystem::path> eLanguageBaseDirs;
	const auto installation = e_language_environment::GetInstallationDirectory();
	if (!installation.empty()) eLanguageBaseDirs.push_back(installation);
	std::wstring eLanguagePathLines;
	if (!eLanguageBaseDirs.empty()) {
		eLanguagePathLines += L"- 当前机器探测到的易语言安装目录候选：\r\n";
		for (const auto& baseDir : eLanguageBaseDirs) {
			eLanguagePathLines += L"  - `" + Utf8ToWide(PathToUtf8(baseDir)) + L"`\r\n";
		}
	}
	else {
		eLanguagePathLines += L"- 当前未找到包含 lib、static_lib、ecom 的有效易语言安装目录；可使用 `--e-dir` 指定目录，或检查 `HKEY_CLASSES_ROOT\\E.Document\\Shell\\Open\\Command` 或 `HKEY_LOCAL_MACHINE\\SOFTWARE\\Classes\\E.Document\\Shell\\Open\\Command` 的默认值。\r\n";
	}
	const std::wstring directCompileSection =
		std::wstring() +
		L"## 无 IDE 编译（实验性，仅在用户明确要求时使用）\r\n"
		L"\r\n"
		L"**使用限制：只有用户明确要求使用无 IDE 编译 / `compile` 时，才可以执行以下命令。该功能是实验性项目，不保证稳定性、兼容性或产物行为与易语言 IDE 一致。不能因用户要求编辑源码、回包、验证或修复错误，就自动调用 `compile`；也不能在 `validate`、`pack` 或 IDE 编译检查失败后自动改用它。**\r\n"
		L"\r\n"
		L"### 工作方式与环境要求\r\n"
		L"\r\n"
		L"- `compile <input.e|input-dir> <output.exe|output.dll>` 默认使用 `semantic`：源码 → 语义模型 → C++ → MSVC 编译链接，不启动易语言 IDE；支持直接读取当前拆包目录，无需先回包。\r\n"
		L"- 必须安装完整的 VC/MSVC 工具链，建议通过 Visual Studio Installer 安装 Visual Studio 的“使用 C++ 的桌面开发”工作负载，包含 MSVC x86/x64 生成工具和 Windows 10/11 SDK。需要 `cl.exe`、`link.exe`、头文件、运行库以及 SDK 的 `rc.exe`；仅有易语言目录中的旧链接器不够。\r\n"
		L"- 自动检测 VS2022 / VS2026（含 Build Tools 和自定义安装目录）的编译器、链接器、VC 静态运行库及 Windows SDK。缺失时询问是否自动安装 VS2026 Build Tools，仅选择 VC x86/x64 工具和 Windows SDK，不安装完整 IDE；与现代黑月依赖提示一样，仅输入 y 或 Y 确认，默认 N；空行、n 或无输入取消。\r\n"
		L"- 自动安装需要联网并可能弹出 Windows 管理员权限确认；安装前校验微软签名和 VS2026 版本，不会自动重启。安装成功后重新检测并重试编译；失败、取消或需要重启时停止并报告原因。同次编译最多尝试安装一次。该流程对 `.e` 和目录输入都适用，且仅在用户已要求无 IDE 编译时触发。\r\n"
		L"- 显式指定 `--vc-tools-dir`、`--windows-sdk-dir`、`--compiler` 或 `--linker` 时，不自动安装覆盖配置；请按错误修正路径。无人值守环境应预装工具链并关闭标准输入，避免等待确认。也可在 VS Developer PowerShell 中用 `cl` 检查编译器。\r\n"
		L"- 需要与目标架构匹配的 BlackMoonModernCore adapter（核心库实现），来源：https://github.com/aiqinxuancai/BlackMoonModernCore/releases 。`--blackmoon-core-dir` 指定核心库根目录，或用 `--blackmoon-x86-dir` / `--blackmoon-x64-dir` 指定对应架构的 adapter 目录。\r\n"
		L"- 直接输入 `.e` 且缺少可下载依赖时，工具会询问是否下载并重试，缓存位于 `%LOCALAPPDATA%\\e-packager\\dependencies`。目录输入不会触发该下载询问；应提前准备依赖并显式传入目录。CI 中也应提前配置依赖，避免交互等待。\r\n"
		L"- `--e-dir` 可指定易语言安装目录，供查找项目需要的支持库；支持库、静态库及外部 DLL 必须与目标架构和接口匹配，不能假定所有第三方库或控件均已支持。\r\n"
		L"\r\n"
		L"### 在当前拆包目录编译\r\n"
		L"\r\n"
		L"以下 PowerShell 命令在项目根目录执行，且均以用户已明确要求使用该实验功能为前提。`D:\\deps\\BlackMoonModernCore` 是占位路径，请替换为实际依赖根目录。\r\n"
		L"\r\n"
		L"```powershell\r\n"
		L"# 预检只检查当前覆盖的语义规则，不代表编译或运行成功\r\n"
		+ powerShellToolCommand + L" validate . --diagnostics json\r\n"
		L"\r\n"
		L"# x86 EXE\r\n"
		+ powerShellToolCommand + L" compile . .\\build\\app-x86.exe --arch x86 --blackmoon-core-dir \"D:\\deps\\BlackMoonModernCore\"\r\n"
		L"\r\n"
		L"# x64 EXE，需要对应的 x64 依赖\r\n"
		+ powerShellToolCommand + L" compile . .\\build\\app-x64.exe --arch x64 --blackmoon-core-dir \"D:\\deps\\BlackMoonModernCore\"\r\n"
		L"\r\n"
		L"# DLL（根据输出扩展名识别，也可使用 --dll）\r\n"
		+ powerShellToolCommand + L" compile . .\\build\\app.dll --arch x86 --blackmoon-core-dir \"D:\\deps\\BlackMoonModernCore\"\r\n"
		L"\r\n"
		L"# 显式工具链与易语言依赖路径\r\n"
		+ powerShellToolCommand + L" compile . .\\build\\app.exe --arch x86 `\r\n"
		L"  --blackmoon-core-dir \"D:\\deps\\BlackMoonModernCore\" `\r\n"
		L"  --vc-tools-dir \"C:\\path\\to\\VC\\Tools\\MSVC\\<版本>\" `\r\n"
		L"  --windows-sdk-dir \"C:\\Program Files (x86)\\Windows Kits\\10\" `\r\n"
		L"  --e-dir \"D:\\易语言\"\r\n"
		L"```\r\n"
		L"\r\n"
		L"也可将输入 `.` 换成已有的 `.e` 文件路径；x64 工具读取原生 `.e` 时若报 `semantic_source_decoder_not_found`，使用 `--x86-decoder \"<Win32版e-packager.exe路径>\"` 指定用于解码的工具。\r\n"
		L"\r\n"
		L"### 常用参数与结果处理\r\n"
		L"\r\n"
		L"- `--compile-mode semantic`：显式选择无 IDE 语义编译；默认已是此模式。`legacy-blackmoon` 会启动 IDE 且仅支持 x86，不属于本节的无 IDE 编译。\r\n"
		L"- `--arch host|x86|x64`：默认 `host` 跟随当前 e-packager 程序架构；建议显式指定，避免换用 Win32/x64 工具后目标变化。\r\n"
		L"- `--subsystem auto|console|windows`：默认自动判断；窗口工程自动使用 Windows 子系统，也可指定 `windows` 避免控制台窗口。\r\n"
		L"- `--diagnostics text|json`：选择诊断格式。执行后检查 `$LASTEXITCODE`，非零表示失败；按输出中的阶段、文件、行号和错误码排查，不要将旧产物当成本次成功结果。\r\n"
		L"- 默认在输出旁生成同名 `.pdb`，`--no-pdb` 关闭本次生成，但不会删除旧 PDB。\r\n"
		L"- `--define <宏>` 可重复指定条件编译宏；`--codegen-opt speed|size` 控制代码生成偏好；`--semantic-opt baseline|reachable|typed` 控制语义优化档位。\r\n"
		L"- 编译成功不代表运行正确或与 IDE 等价；运行产物测试属于另一步操作。编译失败时应报告具体诊断及实验性支持边界，不要为迎合编译器而擅自改变项目语义。\r\n"
		L"\r\n";
	const bool hasAutoLinker = std::filesystem::exists(outputDir / "lib" / "AutoLinker.fne");
	const std::wstring autoLinkerSection =
		std::wstring(L"## IDE / AutoLinker 无头编译检查\r\n"
		L"\r\n"
		L"- 前提：如果当前目录存在 `lib/AutoLinker.fne`，并且易语言已成功加载 AutoLinker，则可优先使用 AutoLinker 的无头编译链路验证回包结果。\r\n") +
		(hasAutoLinker
			? L"- 当前目录已检测到 `lib/AutoLinker.fne`。\r\n"
			: L"- 当前目录暂未检测到 `lib/AutoLinker.fne`；如后续补入该文件，可直接使用下面的命令格式。\r\n") +
		L"- 使用方法参考 `D:\\git\\AutoLinker`。\r\n"
		L"\r\n"
		L"legacy-blackmoon 会直接启动易语言主程序：\r\n"
		L"\r\n"
		L"```powershell\r\n"
		L"\"<从注册表获取到的易语言主程序路径>\" `\r\n"
		L"  \"D:\\demo\\demo.e\" `\r\n"
		L"  --autolinker-headless-compile `\r\n"
		L"  --autolinker-output \"D:\\demo\\build\\demo.exe\" `\r\n"
		L"  --autolinker-target auto `\r\n"
		L"  --autolinker-result \"D:\\demo\\build\\compile-result.json\"\r\n"
		L"```\r\n"
		L"\r\n"
		L"上面的直接参数方式由 `legacy-blackmoon` 内部使用；它要求易语言 IDE 的 `lib/AutoLinker.fne` 已启用。\r\n"
		L"\r\n"
		L"需要独立做 IDE 权威编译检查时，直接启动易语言 IDE：\r\n"
		L"\r\n"
		L"```powershell\r\n"
		+ toolCommand + L" pack . .\\pack\\checked.e `\r\n"
		L"  --compile-check `\r\n"
		L"  --eide \"<易语言主程序路径>\" `\r\n"
		L"  --compile-static --compile-timeout 120\r\n"
		L"```\r\n"
		L"\r\n"
		L"`--eide` 省略时会尝试从 `E_PACKAGER_EIDE` 或 `E.Document` 注册表打开命令中发现主程序。编译失败不会覆盖已有封包输出。\r\n"
		L"\r\n";
	const std::wstring packOutputFileName = GetDocumentationPackOutputFileName(info, options);
	std::wostringstream stream;
	stream
		<< L"# AGENTS.md\r\n"
		<< L"\r\n"
		<< L"项目简介与快速回包方法见 [README.md](README.md)。\r\n"
		<< (options.copyToolExecutable ? L""
			: L"\r\n本次解包使用了 `--no-tool-output`，未复制封包工具。下文 `e-packager` 需通过 PATH 或外部工具的实际路径运行。\r\n")
		<< L"\r\n"
		<< L"## 项目说明\r\n"
		<< L"\r\n"
		<< (info.createdFromScratch
			? (L"当前目录是由 e-packager 从零新建的易语言目录工程"
				+ (info.projectTypeLabel.empty() ? std::wstring() : (L"（" + Utf8ToWide(info.projectTypeLabel) + L"）"))
				+ L"。\r\n")
			: (L"当前目录是由 `" + Utf8ToWide(info.fileName) + L"` 解包得到的易语言目录工程。\r\n"))
		<< L"外部编辑器应直接修改本目录内容，再通过 `" << toolCommand << L"` 回包生成 `" << packOutputFileName << L"` 文件。\r\n"
		<< L"\r\n"
		<< BuildWorkspaceStructureMarkdown(info, options)
		<< L"## 易语言路径\r\n"
		<< L"\r\n"
		<< L"- 当前易语言主程序路径通常从注册表读取：`HKEY_CLASSES_ROOT\\E.Document\\Shell\\Open\\Command`，以及兼容视图下的 `HKEY_LOCAL_MACHINE\\SOFTWARE\\Classes\\E.Document\\Shell\\Open\\Command`。\r\n"
		<< L"- 解析方式是读取默认值中的命令行，再提取其中的可执行文件路径并取目录。\r\n"
		<< eLanguagePathLines
		<< L"\r\n"
		<< L"## 易语言基础约定\r\n"
		<< L"\r\n"
		<< L"- 以 `#` 开头的标识通常表示常量；图片、音频和其它二进制资源也按常量资源使用，例如 `#启动画面`。\r\n"
		<< L"- 以 `&` 开头通常表示对子程序取址，常用于回调或传递函数地址，例如 `到整数 (&枚举窗口过程)`；当某个 API、DLL 或外部接口要求传递“整数型函数地址”时，通常可写作 `到整数 (&子程序名)`。\r\n"
		<< L"- 以 `.` 开头的是易语言系统指令或关键字，例如：`.版本`、`.程序集`、`.子程序`、`.参数`、`.局部变量`、`.程序集变量`、`.全局变量`、`.常量`、`.DLL命令`、`.数据类型`、`.成员`、`.如果`、`.如果真`、`.否则`、`.返回`。修改源码时不要删掉前导的 `.`，也不要把这些关键字改写成 C/C++ / JavaScript 风格。固定文件名是 `src/.DLL声明.txt`，但文件内的声明指令是 `.DLL命令`。\r\n"
		<< L"- 单引号 `'` 开头表示注释。注释是一整行语句，不要把注释内容当成真正代码，也不要改成 `//` 或 `/* */`。\r\n"
		<< L"- 布尔值使用 `真` / `假`。\r\n"
		<< L"- 数组下标通常从 `1` 开始，访问第一个元素常写作 `数组 [1]`，不要按多数编程语言习惯改成从 `0` 开始推导。\r\n"
		<< L"- `.变量循环首 (起始值, 终止值, 步长, 变量)` 的循环范围由参数决定，不是固定从 `1` 开始；遍历数组时常见写法是 `.变量循环首 (1, 取数组成员数 (数组), 1, i)`，但其它起止范围也可能是合法的。\r\n"
		<< L"- `.计次循环首 (次数, i)` 的计次变量 `i` 通常从 `1` 递增到 `次数`；如果配合数组成员数使用，常见有效下标范围也是 `1..取数组成员数 (数组)`。\r\n"
		<< L"- 赋值常写作 `变量 ＝ 值`，不要误写成半角 `=`。\r\n"
		<< L"- 自增 / 自减通常写作 `a ＝ a ＋ 1`、`a ＝ a － 1`，不要写成 `a++`、`--a`。\r\n"
		<< L"- 返回常见写法为 `返回 (...)`。\r\n"
		<< L"- 普通程序集、窗口程序集中的子程序名按全局解析，没有命名空间可用于隔离同名函数；新增或重命名这类子程序时，必须确保它在整个工程范围内全局唯一，避免与其它程序集 / 窗口程序集中的现有子程序重名。\r\n"
		<< L"- 类中的成员子程序通常不能直接写成 `&类内子程序名` 作为普通回调传给 API 或 DLL；需要回调时，优先使用普通程序集子程序、窗口程序集子程序，或额外做桥接子程序。\r\n"
		<< L"- 代码中常见全角中文标点、全角运算符和中文引号，编辑时不要擅自替换成其它语言习惯写法。\r\n"
		<< L"\r\n"
		<< L"## 声明固定字段格式\r\n"
		<< L"\r\n"
		<< L"声明中的逗号分隔固定槽位，不是可随意压缩的 CSV。只可省略行尾未使用槽位；填写后面的属性、数组维数或说明时，中间空槽必须用逗号保留。每种声明只把下面列出的逗号视为结构逗号；最后一个结构逗号后的剩余内容都属于说明，说明本身可以包含逗号。\r\n"
		<< L"\r\n"
		<< L"- `.程序集`：完整格式有 4 个槽位、3 个结构逗号：`名称, 基类, 公开属性, 说明`。公开属性只能为空或 `公开`；无基类、非公开但有说明时写 `.程序集 String, , , 字符串处理程序集`。\r\n"
		<< L"- `.程序集变量`：完整格式有 5 个槽位、4 个结构逗号：`名称, 类型, 固定保留空槽, 数组维数, 说明`。第 3 槽必须为空，不是静态属性；数组示例为 `.程序集变量 values, 整数型, , \"0\", 动态数组`。\r\n"
		<< L"- `.子程序`：完整格式有 4 个槽位、3 个结构逗号：`名称, 返回类型, 公开属性, 说明`。第 3 槽只能为空或 `公开`；私有、无返回值但有说明时写 `.子程序 方法1, , , 说明`。\r\n"
		<< L"- `.参数`：完整格式有 4 个槽位、3 个结构逗号：`名称, 类型, 参数属性, 说明`。普通子程序参数属性可组合 `参考`、`可空`、`数组`；DLL 命令参数的规范导出属性使用 `传址`、`数组`。无属性但有说明时写 `.参数 value, 整数型, , 输入值`。\r\n"
		<< L"- `.局部变量`：完整格式有 5 个槽位、4 个结构逗号：`名称, 类型, 静态属性, 数组维数, 说明`。第 3 槽只能为空或 `静态`；无静态、无数组但有说明时写 `.局部变量 i, 整数型, , , 循环索引`。\r\n"
		<< L"- `.全局变量`：完整格式有 5 个槽位、4 个结构逗号：`名称, 类型, 公开属性, 数组维数, 说明`。第 3 槽只能为空或 `公开`；无公开、无数组但有说明时写 `.全局变量 state, 整数型, , , 当前状态`。\r\n"
		<< L"- `.数据类型`：完整格式有 3 个槽位、2 个结构逗号：`名称, 公开属性, 说明`。第 2 槽只能为空或 `公开`；非公开但有说明时写 `.数据类型 POINT_EX, , 坐标结构`，其后连续的 `.成员` 属于该类型。\r\n"
		<< L"- `.成员`：完整格式有 5 个槽位、4 个结构逗号：`名称, 类型, 传址属性, 数组维数, 说明`。第 3 槽只能为空或 `传址`；无传址、无数组但有说明时写 `.成员 x, 整数型, , , X 坐标`。不要重排成员，成员顺序会影响结构内存布局。\r\n"
		<< L"- `.DLL命令`：完整格式有 6 个槽位、5 个结构逗号：`名称, 返回类型, DLL 文件名, DLL 入口名, 公开属性, 说明`。DLL 文件名和入口名非空时带引号，第 5 槽只能为空或 `公开`；示例为 `.DLL命令 MessageBoxW, 整数型, \"user32.dll\", \"MessageBoxW\", 公开, 显示消息框`。省略入口名但填写后续字段时仍要保留空槽。\r\n"
		<< L"- `.常量`：规范格式有 4 个槽位、3 个结构逗号：`名称, 值, 公开属性, 说明`。值按真实导出文本保留引号，第 3 槽只能为空或 `公开`；非公开但有说明时写 `.常量 RETRY_COUNT, \"3\", , 重试次数`。旧工程的兼容 5 槽格式可保留，但新增或重写时使用 4 槽格式。\r\n"
		<< L"- 数组维数 `\"0\"`、`\"10\"`、`\"2,3\"` 各自都是一个完整槽位，引号内的逗号不是结构逗号。`\"0\"` 可用于动态局部变量或全局变量，但自定义数据类型的数组成员不能包含零维。图片、声音、长文本和其它二进制资源可能由 `image/list.json`、`audio/list.json` 管理，不能只手写 `.常量` 行。\r\n"
		<< L"- 少数旧工程解包后会保留完全空白的原生表格行，例如单独的 `.全局变量` 或 `.常量 , \"\"`。封包器只把这两种精确格式当作兼容占位；不要主动新增，也不要把普通声明省略成这种形式。\r\n"
		<< L"\r\n"
		<< L"## 字节集与字节型数组\r\n"
		<< L"\r\n"
		<< L"- `{ ... }` 字面量本质上是字节型数组。它可以直接赋值给字节集变量，但这是易语言内部对赋值语句的特殊处理，不代表 `{ ... }` 在所有表达式位置都等价于字节集。\r\n"
		<< L"- 普通函数参数、数组成员等表达式位置不能把 `{ ... }` 直接当成字节集；需要字节集时应显式使用 `到字节集 ({ ... })`。\r\n"
		<< L"\r\n"
		<< L"```e\r\n"
		<< L".版本 2\r\n"
		<< L"\r\n"
		<< L".局部变量 bin2, 字节型, , \"0\"\r\n"
		<< L".局部变量 bin1, 字节集\r\n"
		<< L".局部变量 值数组, 字节集, , \"0\"\r\n"
		<< L"\r\n"
		<< L"bin2 ＝ { 0, 255, 0 }  ' ok\r\n"
		<< L"bin1 ＝ { 0, 255, 0 }  ' ok\r\n"
		<< L"bin1 ＝ {  }  ' ok\r\n"
		<< L"\r\n"
		<< L"加入成员 (值数组, bin1)  ' ok\r\n"
		<< L"加入成员 (值数组, 到字节集 ({ 0, 255, 0 }))  ' ok\r\n"
		<< L"加入成员 (值数组, { 0, 255, 0 })  ' 不行\r\n"
		<< L"```\r\n"
		<< L"\r\n"
		<< L"## 源码文件规则\r\n"
		<< L"\r\n"
		<< L"- 程序集、类、窗口程序集源码文件通常以 `.版本 2` 开头，随后出现 `.程序集 ...`、`.程序集变量 ...`、`.子程序 ...`、`.参数 ...`、`.局部变量 ...` 等定义。\r\n"
		<< L"- `src` 目录中以 `.` 开头的固定文件不是普通源码页，而是映射到易语言内部专用表的固定入口；它们应保留原文件名，不要改名成别的页面，也不要挪到子目录。\r\n"
		<< L"- `src/.数据类型.txt`：只放 `.数据类型` / `.成员` 相关定义，用于自定义数据类型表。\r\n"
		<< L"- `src/.DLL声明.txt`：只放 DLL 声明相关内容，用于外部 DLL 命令 / 声明表，不要在这里写普通 `.子程序`。\r\n"
		<< L"- `src/.常量.txt`：只放常量定义，用于常量表；`#常量名` 之类引用通常来自这里或支持库。\r\n"
		<< L"- `src/.全局变量.txt`：只放全局变量定义，用于全局变量表。\r\n"
		<< L"- 这些固定文件中的定义会在封包时分别写回易语言内部对应的数据区；如果把它们并到普通程序集 `.txt` 中，或把普通源码写进这些固定文件，回包后很容易出现编译错误、名称链接错误或结构错位。\r\n"
		<< L"- 窗口界面定义放在 `src/<窗口名>.xml`，窗口事件实现代码放在对应窗口程序集 `.txt` 中；不要把窗口 XML 内容写回源码 `.txt`。\r\n"
		<< L"- 控件属性直接修改 XML 节点上的属性或结构化子节点。`扩展属性数据` 只在原始字节无法仅由这些属性还原时保留（属性未能解码、旧版本格式或含私有状态），不要手工编辑其 Base64；删除它会改由 XML 属性完整重建。新增控件不需要该属性。\r\n"
		<< L"- 控件事件子程序依赖窗口界面定义和窗口程序集之间的名称绑定，必须保留在对应的窗口程序集源码页中，不能挪到普通程序集、其它窗口程序集或类里。像 `_图片框_定位_鼠标左键被按下`、`_按钮_Clear_被单击` 这类事件子程序，一旦脱离所属窗口程序集，回包后通常会出现事件失联或编译错误。\r\n"
		<< L"- 新增子程序时，必须写完整的 `.子程序` 头、必要的 `.参数` / `.局部变量`，以及函数体；不要只写一段裸代码。\r\n"
		<< L"- 新增 DLL 声明、数据类型、常量、全局变量时，放到各自固定文件中，不要误加到程序集源码页里。\r\n"
		<< L"\r\n"
		<< L"## 图片 / 音频 / 二进制资源\r\n"
		<< L"\r\n"
		<< L"- `image/list.json` 和 `audio/list.json` 是资源索引，实际资源文件通常位于同目录下的 `.bin` 文件中；封包时按索引读取，不要只新增文件而不更新 `list.json`。\r\n"
		<< L"- 资源的使用方法和常量一致，在易语言代码中以 `#资源名` 引用；`list.json` 中的 `logicalName` 就是 `#` 后面的资源名。\r\n"
		<< L"- `image/` 与 `audio/` 只是资源类型分组，除图片和音频外，也可以存放程序需要携带的任意二进制数据。\r\n"
		<< L"- 新增图片资源：`" << toolCommand << L" update --add-image 图片文件路径`，默认使用文件名 stem 作为资源名，例如 `logo.png` 对应 `#logo`。\r\n"
		<< L"- 新增音频资源：`" << toolCommand << L" update --add-audio 音频文件路径`，默认使用文件名 stem 作为资源名。\r\n"
		<< L"- 显式指定资源名：`" << toolCommand << L" update --add-image 资源名=文件路径` 或 `" << toolCommand << L" update --add-audio 资源名=文件路径`；资源名不要包含路径分隔符或 Windows 文件名非法字符。\r\n"
		<< L"\r\n"
		<< L"## 新增程序集 / 类 / 窗口操作\r\n"
		<< L"\r\n"
		<< L"- 新增普通程序集：在 `src/` 或其子目录中新建一个文件名不以 `.` 开头的 `.txt` 文件，例如 `src/网络/下载工具.txt`。该文件会在封包时自动识别为源码页。最小示例：\r\n"
		<< L"\r\n"
		<< L"```e\r\n"
		<< L".版本 2\r\n"
		<< L"\r\n"
		<< L".程序集 下载工具\r\n"
		<< L"\r\n"
		<< L".子程序 示例, 整数型\r\n"
		<< L"返回 (0)\r\n"
		<< L"```\r\n"
		<< L"\r\n"
		<< L"- 新增类：同样是在 `src/` 或其子目录中新建普通 `.txt` 文件。无父类时 `.程序集` 头保留空第二字段；如果继承别的类，则把第二个字段写成基类名。最小示例：\r\n"
		<< L"\r\n"
		<< L"```e\r\n"
		<< L".版本 2\r\n"
		<< L"\r\n"
		<< L".程序集 下载任务,\r\n"
		<< L".程序集变量 地址, 文本型\r\n"
		<< L"\r\n"
		<< L".子程序 开始\r\n"
		<< L"' TODO: 在此补充实现\r\n"
		<< L"```\r\n"
		<< L"\r\n"
		<< L"- 新增窗口：至少需要同时新增两个文件。\r\n"
		<< L"  1. `src/<窗口名>.xml`：窗口界面定义。\r\n"
		<< L"  2. `src/窗口程序集_<窗口名>.txt`：窗口程序集源码，建议严格按这个名字来创建，便于封包时和窗口 XML 自动匹配。\r\n"
		<< L"- 新增窗口程序集时，推荐直接写成 `.程序集 窗口程序集_<窗口名>`，并把窗口 XML 根节点的 `名称` 属性保持为同一个窗口名。最小示例：\r\n"
		<< L"\r\n"
		<< L"```e\r\n"
		<< L".版本 2\r\n"
		<< L"\r\n"
		<< L".程序集 窗口程序集_主窗口\r\n"
		<< L"\r\n"
		<< L".子程序 __启动窗口_创建完毕\r\n"
		<< L"' TODO: 在此补充窗口初始化代码\r\n"
		<< L"```\r\n"
		<< L"\r\n"
		<< L"- 封包器会优先按这些规则匹配窗口和窗口程序集：同名、`窗口程序集_<窗口名>`，以及少量兼容写法。为了减少名称链接错误，新增窗口时优先使用 `窗口程序集_<窗口名>.txt` 这种命名。\r\n"
		<< L"- 新增源码页后，不需要手动编辑窗口列表页或其它目录索引；`pack` 时会自动扫描 `src/**/*.txt`（排除 `src/.数据类型.txt`、`src/.DLL声明.txt`、`src/.常量.txt`、`src/.全局变量.txt` 这些固定文件）以及 `src/**/*.xml`。\r\n"
		<< L"- 新增完成后，立即运行 `" << toolCommand << L"` 或 `" << toolCommand << L" pack . .\\pack\\" << Utf8ToWide(info.fileName) << L"` 做一次封包验证，尽早发现语法错误、窗口绑定错误或名称链接错误。\r\n"
		<< L"\r\n"
		<< L"## 类的限制与注意事项\r\n"
		<< L"\r\n"
		<< L"- 易语言的类不支持方法覆盖（override）、重写（overwrite）或多态等面向对象高级特性。子类中不要定义与父类同名的子程序，否则会导致名称冲突或不可预期的行为。\r\n"
		<< L"- 如果类继承了父类，无法使用 `this.`、`self.`、`super.` 等方式引用父类方法；调用父类方法时直接写 `父类方法名 ()` 即可，不需要任何前缀。\r\n"
		<< L"- 类中无法定义单例模式（Singleton）。如果需要一个全局唯一的类实例作为服务使用，必须在 `src/.全局变量.txt` 中声明一个该类类型的全局变量，然后在代码中通过该全局变量访问。\r\n"
		<< L"- 注意：易语言无法在语言层面阻止同一个类被多次实例化；即使你打算将某个类当作单例使用，也无法保证它不会在其它地方被额外创建。需要开发者自行在代码逻辑上保证只通过全局变量访问该实例。\r\n"
		<< L"\r\n"
		<< L"## 回包前预检\r\n"
		<< L"\r\n"
		<< L"- 修改源码后先运行 `" << toolCommand << L" validate .`。`pack` 和无参默认回包也会自动执行同一套预检，存在确定性错误时不会写出目标文件。\r\n"
		<< L"- 预检会阻止声明槽位或属性错位、非法数组维数、自定义类型数组成员零维、声明顺序错误、重复名称、未知点指令、流程结束标记不匹配、智能引号或括号未闭合、`a ＝` 缺少值、半角 `a = value`、只读目标赋值、窗体 XML 或窗口程序集绑定错误、控件成员或事件处理器缺失，以及可静态确定的符号、成员、调用签名、返回值和表达式类型错误。\r\n"
		<< L"- 只有行尾未使用的声明槽位可以省略；为了填写后面的属性、数组维数或说明而保留的中间空槽仍必须写逗号。`validate` 不会要求声明补齐全部尾槽。\r\n"
		<< L"- 预检采用保守语义：类继承和访问权限、类实例方法调用边界、支持库或易模块重载及特殊命令、变体型及泛型类型流、窗口事件参数签名、全部隐式转换和特殊表达式尚未完整覆盖；依赖元数据缺失或语义无法确定时不会臆测报错。DLL 入口和运行期错误也不在检查范围内。因此 `errors=0` 只表示没有发现当前覆盖范围内的确定性错误，不等于 IDE 编译成功。\r\n"
		<< L"- 新增或修改的可执行语句必须能够生成原生语义表达式，否则回包会失败，不会降级写入未检查的原始代码；未修改语句仍复用原生快照。\r\n"
		<< L"- 需要 IDE 级别结论时，可在封包命令追加 `--compile-check --eide <e.exe>`；编译失败不会覆盖已有目标文件。也可以使用 `compile-check <input.e>` 直接检查已有文件。\r\n"
		<< L"\r\n"
		<< directCompileSection
		<< autoLinkerSection
		<< L"## 代码格式要求\r\n"
		<< L"\r\n"
		<< L"- 保持一条逻辑语句一行，不要把多行代码压成一行。\r\n"
		<< L"- 保持原有缩进、空行和注释风格，尽量与现有源码一致。\r\n"
		<< L"- 如果只是修改某个子程序，不要重写整个页面，更不要重复输出 `.版本 2`。\r\n"
		<< L"- 不要修改任何以 `.` 开头的系统指令拼写，也不要擅自替换成其它语言关键字。\r\n"
		<< L"- 新增普通程序集 / 窗口程序集子程序前，先检查工程内是否已有同名子程序；没有命名空间可兜底，同名很容易在封包或编译时触发名称冲突。\r\n"
		<< L"- 如果修改的是窗口事件、类方法或程序集方法，要确保该子程序仍保留在原有所属页面中。\r\n"
		<< L"- 如果修改的是控件事件子程序，除了保留在原所属页面中，还要继续留在对应窗口的窗口程序集内，不要跨窗口移动，也不要改成普通工具子程序。\r\n"
		<< L"\r\n"
		<< L"## 常见流程控制示例\r\n"
		<< L"\r\n"
		<< L"```e\r\n"
		<< L".如果真 ()\r\n"
		<< L"    a ＝ 0\r\n"
		<< L".如果真结束\r\n"
		<< L"\r\n"
		<< L".如果 (a ＝ 0)\r\n"
		<< L"    a ＝ 1\r\n"
		<< L".否则\r\n"
		<< L"    b ＝ 1\r\n"
		<< L".如果结束\r\n"
		<< L"\r\n"
		<< L".计次循环首 (count, i)\r\n"
		<< L"    a ＝ a ＋ 1\r\n"
		<< L".计次循环尾 ()\r\n"
		<< L"\r\n"
		<< L".变量循环首 (1, 100, 1, i)\r\n"
		<< L"    输出调试文本 (i)\r\n"
		<< L".变量循环尾 ()\r\n"
		<< L"\r\n"
		<< L".判断开始 (b ＝ 1)\r\n"
		<< L"    a ＝ 1\r\n"
		<< L".判断 (b ＝ 2)\r\n"
		<< L"    a ＝ 2\r\n"
		<< L".默认\r\n"
		<< L"    a ＝ 0\r\n"
		<< L".判断结束\r\n"
		<< L"```\r\n"
		<< L"注：各种流程的结束不能缺少，特别是.如果结束、.如果真结束、.判断结束。\r\n"
		<< L"\r\n"
		<< L"\r\n"
		<< L"## 回包方法\r\n"
		<< L"\r\n"
		<< L"在项目根目录执行以下任一方式：\r\n"
		<< L"\r\n"
		<< L"- 默认方式：`" << toolCommand << L"`\r\n"
		<< L"  默认输出到 `pack/` 目录，文件名优先使用 `info.json` 中记录的默认封包文件名。\r\n"
		<< L"- 只做快速预检：`" << toolCommand << L" validate .`\r\n"
		<< L"- 显式方式：`" << toolCommand << L" pack . .\\pack\\" << packOutputFileName << L"`\r\n"
		<< L"- 设置打开密码：`" << toolCommand << L" pack . .\\pack\\" << packOutputFileName << L" --password 密码文本`\r\n"
		<< L"\r\n"
		<< L"回包后的 `" << packOutputFileName << L"` 可直接在易语言 IDE 中打开；能否成功编译仍以 IDE 或 AutoLinker 的实际编译结果为准。\r\n"
		<< L"\r\n"
		<< L"## 更新依赖和资源\r\n"
		<< L"\r\n"
		<< L"当你增删模块、支持库、图片、音频或其它二进制资源，或希望刷新当前目录下的派生依赖文件时，可在项目根目录执行：\r\n"
		<< L"\r\n"
		<< L"- 目录可省略：优先使用当前工作区（或当前 `tool/` 的父目录），否则使用工具自身所在的工作区。也可直接执行 `" << toolCommand << L" --add-image logo.png` 或 `--remove-image logo`；所有新增和删除选项均支持。相对文件路径以当前工作目录为准。\r\n"
		<< L"- 刷新当前 `project/.module.json`、`ecom/` 以及可用时的 `elib/`：`" << toolCommand << L" update`\r\n"
		<< L"- 新增模块后顺带写入依赖并刷新：`" << toolCommand << L" update --add-ecom 某模块.ec`\r\n"
		<< L"- 新增支持库后顺带写入依赖并刷新：`" << toolCommand << L" update --add-elib 某支持库.fne`\r\n"
		<< L"- `--add-elib` 也可直接填写支持库名称，例如：`" << toolCommand << L" update --add-elib spec`\r\n"
		<< L"- 新增图片资源并写入 `image/list.json`：`" << toolCommand << L" update --add-image logo.png`\r\n"
		<< L"- 新增音频资源并写入 `audio/list.json`：`" << toolCommand << L" update --add-audio notify.wav`\r\n"
		<< L"- 删除依赖：`" << toolCommand << L" update --remove-ecom 模块名或文件名`、`--remove-elib 支持库名或文件名`；支持库也可按 GUID 删除。\r\n"
		<< L"- 删除资源：`" << toolCommand << L" update --remove-image 资源名`、`--remove-audio 资源名`；也支持索引 key 或 relativePath，会同步清理索引、工程树及不再引用的资源文件。\r\n"
		<< L"- 增删参数可重复或组合，先删后增；找不到或匹配不唯一会报错。删除后请同步修改源码引用，封包按语义重建。\r\n"
		<< L"- 自定义资源常量名：`" << toolCommand << L" update --add-image 启动画面=splash.bin`，代码中用 `#启动画面` 引用。\r\n"
		<< L"\r\n"
		<< L"`update` 不会直接回包；它用于在继续编辑源码前，同步项目中模块 / 支持库的依赖描述、导出的辅助资料以及资源索引。\r\n"
		<< L"\r\n"
		<< L"## 错误定位\r\n"
		<< L"\r\n"
		<< L"如果回包时检测到语法错误，`e-packager.exe` 会输出类似以下信息：\r\n"
		<< L"\r\n"
		<< L"- `source_preflight_error: file=src/某页面.txt, line=行号, code=assignment_empty_side, ...`\r\n"
		<< L"- `source_syntax_error: file=src/某页面.txt, line=行号, ...`\r\n"
		<< L"- `xml_syntax_error: file=src/某窗口.xml, line=行号, ...`\r\n"
		<< L"\r\n"
		<< L"请按报错中的文件与行号修正后再重新回包。\r\n"
		<< L"\r\n"
		<< L"## 工具来源\r\n"
		<< L"\r\n"
		<< L"本目录由 [e-packager](https://github.com/aiqinxuancai/e-packager) "
		<< (info.createdFromScratch ? L"新建生成。\r\n" : L"解包生成。\r\n");
	return WideToUtf8(stream.str());
}

std::string BuildReadmeMarkdown(const SourceFileInfo& info, const WorkspaceWriteOptions& options)
{
	const std::wstring toolCommand = options.copyToolExecutable ? L"tool\\e-packager.exe" : L"e-packager";
	const std::wstring powerShellToolCommand = options.copyToolExecutable ? L".\\tool\\e-packager.exe" : L"e-packager";
	const std::wstring packOutputFileName = GetDocumentationPackOutputFileName(info, options);
	std::wostringstream stream;
	stream
		<< L"# 易语言目录工程\r\n"
		<< L"\r\n"
		<< (info.createdFromScratch
			? (L"本目录由 [e-packager](https://github.com/aiqinxuancai/e-packager) 从零新建生成"
				+ (info.projectTypeLabel.empty() ? std::wstring() : (L"（" + Utf8ToWide(info.projectTypeLabel) + L"）"))
				+ L"，可使用 Git 管理版本、查看代码 Diff，并通过外部编辑器或 AI 辅助编辑后回包为 `"
				+ packOutputFileName + L"`。\r\n")
			: (L"本目录由 [e-packager](https://github.com/aiqinxuancai/e-packager) 从 `"
				+ Utf8ToWide(info.fileName)
				+ L"` 解包生成，可使用 Git 管理版本、查看代码 Diff，并通过外部编辑器或 AI 辅助编辑后回包。\r\n"))
		<< L"\r\n"
		<< BuildWorkspaceStructureMarkdown(info, options)
		<< L"依赖辅助目录按工程类型和解包选项生成，部分目录可能不存在。\r\n"
		<< L"\r\n"
		<< L"## 编辑项目\r\n"
		<< L"\r\n"
		<< L"直接修改 `src/` 中的 `.txt` 源码和 `.xml` 窗口定义；新增程序集或类可在 `src/` 下新增 `.txt`，回包时自动扫描。数据类型、DLL 声明、常量和全局变量应保留在各自固定文件中。\r\n"
		<< L"\r\n"
		<< L"保留 `project/` 元数据与原生快照。完整的易语言语法、声明格式及新增程序集、类、窗口规则见 [AGENTS.md](AGENTS.md)。\r\n"
		<< L"\r\n"
		<< L"## 回包方法\r\n"
		<< L"\r\n"
		<< (options.copyToolExecutable
			? L"在本目录打开 PowerShell，使用随目录附带的工具：\r\n"
			: L"本次解包使用了 `--no-tool-output`，未复制封包工具。请将外部 e-packager 加入 PATH，或将以下命令中的 `e-packager` 替换为实际工具路径，在本目录执行：\r\n")
		<< L"\r\n"
		<< L"```powershell\r\n"
		<< L"# 检查编辑后的源码\r\n"
		<< powerShellToolCommand << L" validate .\r\n"
		<< L"\r\n"
		<< L"# 默认回包到 pack/，文件名由 info.json 决定\r\n"
		<< powerShellToolCommand << L"\r\n"
		<< L"\r\n"
		<< L"# 显式指定输出文件\r\n"
		<< powerShellToolCommand << L" pack . \".\\pack\\" << packOutputFileName << L"\"\r\n"
		<< L"```\r\n"
		<< L"\r\n"
		<< L"也可以直接运行 `" << toolCommand << L"` 无参回包。`pack` 会自动执行源码预检；回包得到的是易语言工程或模块文件，不是可执行程序。预检通过不等于 IDE 编译成功，生成的 `.e` 仍需在易语言 IDE 中打开并编译。\r\n";
	if (IsEcSourceFileKind(info.sourceFileKind)) {
		stream
			<< L"\r\n"
			<< L"### 易模块（.ec）回包\r\n"
			<< L"\r\n"
			<< L"未修改的模块目录可以回包为原始 `.ec`。修改源码或资源后，必须显式输出为 `.e`，再通过易语言编译为模块：\r\n"
			<< L"\r\n"
			<< L"```powershell\r\n"
			<< powerShellToolCommand << L" pack . \".\\pack\\project.e\"\r\n"
			<< L"```\r\n";
	}
	stream
		<< L"\r\n"
		<< L"## 更新依赖与资源\r\n"
		<< L"\r\n"
		<< L"以下命令在本目录执行，路径请替换为实际文件：\r\n"
		<< L"\r\n"
		<< L"```powershell\r\n"
		<< powerShellToolCommand << L" --add-ecom \"D:\\modules\\示例.ec\"\r\n"
		<< powerShellToolCommand << L" --add-image \"启动画面=D:\\res\\logo.png\"\r\n"
		<< powerShellToolCommand << L" --add-audio \"提示音=D:\\res\\notify.wav\"\r\n"
		<< L"```\r\n"
		<< L"\r\n"
		<< L"图片、音频及其它二进制资源都是常量资源，代码中以 `#资源名` 引用。`image/list.json` 与 `audio/list.json` 记录资源名称及文件路径；不要只把文件放进目录而不更新索引。`update` 完成后仍需执行回包。\r\n";
	return WideToUtf8(stream.str());
}

bool HasProjectMarkers(const std::filesystem::path& root)
{
	std::error_code ec;
	return std::filesystem::exists(root / "info.json", ec) &&
		std::filesystem::exists(root / "src", ec) &&
		(
			std::filesystem::exists(root / "project" / ".module.json", ec) ||
			std::filesystem::exists(root / "project" / "模块.json", ec) ||
			std::filesystem::exists(root / "src" / "模块.json", ec)
		);
}

bool ReadInfoJson(const std::filesystem::path& root, json& outInfo, std::string& outError)
{
	outError.clear();
	std::string text;
	if (!ReadUtf8TextFile(root / "info.json", text)) {
		outError = "read_info_json_failed: " + PathToUtf8(root / "info.json");
		return false;
	}

	try {
		outInfo = json::parse(text);
	}
	catch (const std::exception& ex) {
		outError = std::string("parse_info_json_failed: ") + ex.what();
		return false;
	}
	return true;
}

std::string ResolveDefaultOutputFileName(const json& infoJson, const std::filesystem::path& projectRoot)
{
	if (const auto it = infoJson.find("defaultPackOutputFileName");
		it != infoJson.end() && it->is_string()) {
		std::string fileName = it->get<std::string>();
		if (!fileName.empty()) {
			std::filesystem::path filePath = std::filesystem::path(Utf8ToWide(fileName)).filename();
			const std::string resolved = PathToUtf8(filePath);
			if (!resolved.empty()) {
				return resolved;
			}
		}
	}

	std::string sourceFileKind = infoJson.value("sourceFileKind", std::string());
	if (sourceFileKind.empty()) {
		const std::string sourceFileName = infoJson.value("sourceFileName", std::string());
		if (!sourceFileName.empty()) {
			sourceFileKind = DetectSourceFileKind(std::filesystem::path(Utf8ToWide(sourceFileName)));
		}
		else {
			const std::string sourcePath = infoJson.value("sourcePath", std::string());
			if (!sourcePath.empty()) {
				sourceFileKind = DetectSourceFileKind(std::filesystem::path(Utf8ToWide(sourcePath)));
			}
		}
	}

	const bool isEcProject = IsEcSourceFileKind(sourceFileKind);
	const std::wstring defaultExtension = isEcProject ? L".ec" : L".e";
	std::string fileName = infoJson.value("sourceFileName", std::string());
	if (fileName.empty()) {
		const std::string sourcePath = infoJson.value("sourcePath", std::string());
		if (!sourcePath.empty()) {
			fileName = PathToUtf8(std::filesystem::path(Utf8ToWide(sourcePath)).filename());
		}
	}
	if (fileName.empty()) {
		fileName = PathToUtf8(projectRoot.filename()) + WideToUtf8(defaultExtension);
	}

	std::filesystem::path filePath = std::filesystem::path(Utf8ToWide(fileName)).filename();
	if (filePath.extension().empty()) {
		filePath += defaultExtension;
	}

	const std::string resolved = PathToUtf8(filePath);
	return resolved.empty() ? std::string("project") + WideToUtf8(defaultExtension) : resolved;
}

bool CopyExecutableToToolDirectory(const std::filesystem::path& outputDir, std::string& outError)
{
	const std::filesystem::path executablePath = GetCurrentExecutablePath();
	if (executablePath.empty()) {
		outError = "query_current_executable_failed";
		return false;
	}

	const std::filesystem::path toolDir = outputDir / "tool";
	std::error_code ec;
	std::filesystem::create_directories(toolDir, ec);
	if (ec) {
		outError = "create_tool_dir_failed: " + PathToUtf8(toolDir);
		return false;
	}

	const std::filesystem::path destination = toolDir / "e-packager.exe";
	// 工作区内的工具重新解包到自身目录时，无需覆盖正在运行的同一文件。
	if (!(std::filesystem::equivalent(executablePath, destination, ec) && !ec)) {
		ec.clear();
		std::filesystem::copy_file(executablePath, destination, std::filesystem::copy_options::overwrite_existing, ec);
		if (ec) {
			outError = "copy_tool_exe_failed: " + PathToUtf8(destination) + " => " + ec.message();
			return false;
		}
	}
#ifdef _WIN64
	// x64 处理经典窗口属性与 x86 支持库需要配套的 e-packager-x86.exe；可用时一并复制到 tool/。
	const std::filesystem::path workerPath = e2txt::FindFormControlPropertyWorkerExecutable();
	if (!workerPath.empty()) {
		const std::filesystem::path workerDestination = toolDir / L"e-packager-x86.exe";
		ec.clear();
		if (!(std::filesystem::equivalent(workerPath, workerDestination, ec) && !ec)) {
			ec.clear();
			std::filesystem::copy_file(workerPath, workerDestination, std::filesystem::copy_options::overwrite_existing, ec);
			if (ec) {
				outError = "copy_tool_worker_exe_failed: " + PathToUtf8(workerDestination) + " => " + ec.message();
				return false;
			}
		}
	}
#endif
	return true;
}

bool WriteWorkspaceFilesFromInfo(
	const SourceFileInfo& info,
	const std::filesystem::path& outputDir,
	std::string& outError,
	const WorkspaceWriteOptions& options)
{
	if (!WriteUtf8TextFileBom(outputDir / "info.json", BuildInfoJson(info, options).dump(2))) {
		outError = "write_info_json_failed: " + PathToUtf8(outputDir / "info.json");
		return false;
	}

	if (options.copyToolExecutable && !CopyExecutableToToolDirectory(outputDir, outError)) {
		return false;
	}

	if (options.writeAgentsMarkdown) {
		if (!WriteUtf8TextFileBom(outputDir / "README.md", BuildReadmeMarkdown(info, options))) {
			outError = "write_readme_md_failed: " + PathToUtf8(outputDir / "README.md");
			return false;
		}
		if (!WriteUtf8TextFileBom(outputDir / "AGENTS.md", BuildAgentsMarkdown(info, outputDir, options))) {
			outError = "write_agents_md_failed: " + PathToUtf8(outputDir / "AGENTS.md");
			return false;
		}
	}

	return true;
}

}  // namespace

static constexpr int kSupportedInfoVersion = 1;

bool WriteWorkspaceFiles(
	const std::filesystem::path& inputFile,
	const std::filesystem::path& outputDir,
	std::string& outError,
	const WorkspaceWriteOptions& options)
{
	outError.clear();

	SourceFileInfo info;
	if (!QuerySourceFileInfo(inputFile, info, outError)) {
		return false;
	}

	return WriteWorkspaceFilesFromInfo(info, outputDir, outError, options);
}

bool WriteNewProjectWorkspaceFiles(
	const NewWorkspaceSourceInfo& sourceInfo,
	const std::filesystem::path& outputDir,
	std::string& outError,
	const WorkspaceWriteOptions& options)
{
	outError.clear();

	SourceFileInfo info;
	info.fileName = sourceInfo.fileName.empty() ? std::string("project.e") : sourceInfo.fileName;
	info.fullPath = sourceInfo.sourcePath;
	info.sourceFileKind = "e";
	FILETIME nowUtc = {};
	GetSystemTimeAsFileTime(&nowUtc);
	info.modifiedTimeUtc = FormatFileTimeUtc(nowUtc);
	info.fileSize = static_cast<std::uint64_t>(sourceInfo.initialBytes.size());
	if (!ComputeBytesMd5(sourceInfo.initialBytes, info.md5, outError)) {
		return false;
	}
	info.createdFromScratch = true;
	info.projectTypeLabel = sourceInfo.projectTypeLabel;

	WorkspaceWriteOptions effectiveOptions = options;
	if (effectiveOptions.defaultPackOutputFileName.empty()) {
		effectiveOptions.defaultPackOutputFileName = info.fileName;
	}
	return WriteWorkspaceFilesFromInfo(info, outputDir, outError, effectiveOptions);
}

bool ResolveProjectRoot(
	const std::filesystem::path& currentDir,
	std::filesystem::path& outProjectRoot,
	std::string& outError)
{
	outProjectRoot.clear();
	outError.clear();

	std::vector<std::filesystem::path> candidates;
	candidates.push_back(currentDir);
	if (currentDir.filename() == "tool") {
		candidates.push_back(currentDir.parent_path());
	}

	const std::filesystem::path executablePath = GetCurrentExecutablePath();
	if (!executablePath.empty()) {
		const std::filesystem::path executableDir = executablePath.parent_path();
		candidates.push_back(executableDir);
		if (executableDir.filename() == "tool") {
			candidates.push_back(executableDir.parent_path());
		}
	}

	for (const auto& candidate : candidates) {
		if (candidate.empty()) {
			continue;
		}
		if (HasProjectMarkers(candidate)) {
			outProjectRoot = std::filesystem::absolute(candidate);
			break;
		}
	}

	if (outProjectRoot.empty()) {
		outError = "workspace_project_root_not_found";
		return false;
	}

	return true;
}

bool ResolveDefaultPackOutput(
	const std::filesystem::path& currentDir,
	std::filesystem::path& outProjectRoot,
	std::filesystem::path& outOutputFile,
	std::string& outError)
{
	outOutputFile.clear();
	if (!ResolveProjectRoot(currentDir, outProjectRoot, outError)) {
		outError = "default_pack_project_root_not_found";
		return false;
	}

	json infoJson;
	if (!ReadInfoJson(outProjectRoot, infoJson, outError)) {
		return false;
	}

	const std::string outputFileName = ResolveDefaultOutputFileName(infoJson, outProjectRoot);
	std::error_code ec;
	std::filesystem::create_directories(outProjectRoot / "pack", ec);
	if (ec) {
		outError = "create_pack_dir_failed: " + PathToUtf8(outProjectRoot / "pack");
		return false;
	}

	outOutputFile = outProjectRoot / "pack" / std::filesystem::path(Utf8ToWide(outputFileName));
	return true;
}

bool ResolvePackOutputPath(
	const std::filesystem::path& projectRoot,
	const std::filesystem::path& requestedOutputPath,
	std::filesystem::path& outOutputPath,
	std::string& outError)
{
	outOutputPath = requestedOutputPath;
	outError.clear();

	json infoJson;
	if (!ReadInfoJson(projectRoot, infoJson, outError)) {
		return false;
	}

	std::string sourceFileKind = infoJson.value("sourceFileKind", std::string());
	if (sourceFileKind.empty()) {
		const std::string sourceFileName = infoJson.value("sourceFileName", std::string());
		if (!sourceFileName.empty()) {
			sourceFileKind = DetectSourceFileKind(std::filesystem::path(Utf8ToWide(sourceFileName)));
		}
	}

	if (!IsEcSourceFileKind(sourceFileKind)) {
		return true;
	}

	std::string extension = outOutputPath.extension().string();
	std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char ch) {
		return static_cast<char>(std::tolower(ch));
	});
	if (extension != ".e" && extension != ".ec") {
		outOutputPath += L".e";
	}
	return true;
}

bool ValidateInfoJsonVersion(const std::filesystem::path& projectRoot, std::string& outError)
{
	outError.clear();

	json infoJson;
	if (!ReadInfoJson(projectRoot, infoJson, outError)) {
		return false;
	}

	if (!infoJson.contains("version")) {
		outError = "info_json_missing_version: " + PathToUtf8(projectRoot / "info.json");
		return false;
	}

	const int version = infoJson.value("version", -1);
	if (version != kSupportedInfoVersion) {
		outError =
			"info_json_version_unsupported: version=" + std::to_string(version) +
			", supported=" + std::to_string(kSupportedInfoVersion) +
			", file=" + PathToUtf8(projectRoot / "info.json");
		return false;
	}

	return true;
}

}  // namespace workspace_support

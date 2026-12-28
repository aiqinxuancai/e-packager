#include "NewProjectCommand.h"

#include <Windows.h>
#include <corecrt_startup.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <cwctype>
#include <fstream>
#include <iostream>
#include <limits>
#include <set>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

#include "..\thirdparty\json.hpp"
#include "EFolderCodec.h"
#include "PathHelper.h"
#include "RuntimeLogger.h"
#include "SupportLibraryPublicInfo.h"
#include "WorkspaceProjectSupport.h"

namespace new_project {
namespace {

using json = nlohmann::json;

constexpr UINT kGbkCodePage = 936;
constexpr const char* kDefaultKrnlnGuid = "d09f2340818511d396f6aaf844c7e325";
constexpr const char* kDefaultKrnlnVersion = "5.7";
constexpr const char* kDefaultKrnlnFileName = "krnln";
constexpr const char* kDefaultKrnlnName = "系统核心支持库";

enum class PathKind {
	Missing,
	RegularFile,
	Directory,
	ReparsePoint,
	Error,
};

struct PathStatus {
	PathKind kind = PathKind::Missing;
	DWORD win32Error = ERROR_SUCCESS;
};

PathStatus InspectPathStatus(const std::filesystem::path& path)
{
	const DWORD attributes = GetFileAttributesW(path.c_str());
	if (attributes == INVALID_FILE_ATTRIBUTES) {
		const DWORD error = GetLastError();
		if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
			return { PathKind::Missing, ERROR_SUCCESS };
		}
		return { PathKind::Error, error };
	}
	if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
		return { PathKind::ReparsePoint, ERROR_SUCCESS };
	}
	if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
		return { PathKind::Directory, ERROR_SUCCESS };
	}
	return { PathKind::RegularFile, ERROR_SUCCESS };
}

std::string TrimAsciiCopy(std::string text)
{
	const auto isSpace = [](const unsigned char ch) {
		return std::isspace(ch) != 0;
	};
	text.erase(
		text.begin(),
		std::find_if(text.begin(), text.end(), [&](const unsigned char ch) {
			return !isSpace(ch);
		}));
	text.erase(
		std::find_if(text.rbegin(), text.rend(), [&](const unsigned char ch) {
			return !isSpace(ch);
		}).base(),
		text.end());
	return text;
}

std::wstring TrimWideCopy(std::wstring text)
{
	const auto isSpace = [](const wchar_t ch) {
		return std::iswspace(ch) != 0;
	};
	text.erase(
		text.begin(),
		std::find_if(text.begin(), text.end(), [&](const wchar_t ch) {
			return !isSpace(ch);
		}));
	text.erase(
		std::find_if(text.rbegin(), text.rend(), [&](const wchar_t ch) {
			return !isSpace(ch);
		}).base(),
		text.end());
	return text;
}

std::string ToLowerAsciiCopy(std::string text)
{
	std::transform(text.begin(), text.end(), text.begin(), [](const unsigned char ch) {
		return static_cast<char>(std::tolower(ch));
	});
	return text;
}

std::wstring ToLowerWideCopy(std::wstring text)
{
	std::transform(text.begin(), text.end(), text.begin(), [](const wchar_t ch) {
		return static_cast<wchar_t>(std::towlower(ch));
	});
	return text;
}

std::string Cp936ToUtf8Text(const std::string& text)
{
	if (text.empty()) {
		return {};
	}
	const int wideLen = MultiByteToWideChar(
		kGbkCodePage,
		0,
		text.data(),
		static_cast<int>(text.size()),
		nullptr,
		0);
	if (wideLen <= 0) {
		return text;
	}
	std::wstring wide(static_cast<size_t>(wideLen), L'\0');
	if (MultiByteToWideChar(
			kGbkCodePage,
			0,
			text.data(),
			static_cast<int>(text.size()),
			wide.data(),
			wideLen) <= 0) {
		return text;
	}
	return WideToUtf8Text(wide);
}

bool TryWideToCp936Lossless(const std::wstring& wide, std::string& outGbk)
{
	outGbk.clear();
	if (wide.empty()) {
		return true;
	}
	BOOL usedDefaultChar = FALSE;
	const int len = WideCharToMultiByte(
		kGbkCodePage,
		WC_NO_BEST_FIT_CHARS,
		wide.data(),
		static_cast<int>(wide.size()),
		nullptr,
		0,
		nullptr,
		&usedDefaultChar);
	if (len <= 0 || usedDefaultChar != FALSE) {
		return false;
	}
	std::string gbk(static_cast<size_t>(len), '\0');
	usedDefaultChar = FALSE;
	if (WideCharToMultiByte(
			kGbkCodePage,
			WC_NO_BEST_FIT_CHARS,
			wide.data(),
			static_cast<int>(wide.size()),
			gbk.data(),
			len,
			nullptr,
			&usedDefaultChar) <= 0 ||
		usedDefaultChar != FALSE) {
		return false;
	}
	outGbk = std::move(gbk);
	return true;
}

bool TryResolveWideArg(const char* narrowArg, std::wstring& outWide)
{
	outWide.clear();
	if (narrowArg == nullptr) {
		return false;
	}
	if (__wargv == nullptr) {
		(void)_configure_wide_argv(_crt_argv_unexpanded_arguments);
	}
	if (__wargv != nullptr && __argv != nullptr) {
		for (int i = 1; i < __argc; ++i) {
			if (__argv[i] == narrowArg && __wargv[i] != nullptr) {
				outWide = __wargv[i];
				return true;
			}
		}
	}
	const std::string_view view(narrowArg);
	if (view.empty()) {
		return true;
	}
	const int wideLen = MultiByteToWideChar(
		CP_ACP,
		0,
		view.data(),
		static_cast<int>(view.size()),
		nullptr,
		0);
	if (wideLen <= 0) {
		return false;
	}
	outWide.resize(static_cast<size_t>(wideLen));
	return MultiByteToWideChar(
		CP_ACP,
		0,
		view.data(),
		static_cast<int>(view.size()),
		outWide.data(),
		wideLen) > 0;
}

std::filesystem::path StripTrailingSeparators(const std::filesystem::path& path)
{
	std::wstring text = path.wstring();
	while (text.size() > 1 && (text.back() == L'\\' || text.back() == L'/')) {
		if (text.size() == 3 && text[1] == L':') {
			break;
		}
		text.pop_back();
	}
	return std::filesystem::path(text);
}

std::filesystem::path ResolveNormalizedOutputPath(const std::filesystem::path& inputPath)
{
	std::error_code ec;
	std::filesystem::path resolved = std::filesystem::absolute(inputPath, ec);
	if (ec) {
		resolved = inputPath;
	}
	return StripTrailingSeparators(resolved.lexically_normal());
}

std::wstring GetLowerWideExtension(const std::filesystem::path& path)
{
	return ToLowerWideCopy(path.extension().wstring());
}

std::string SanitizePackFileStemUtf8(std::string utf8Name)
{
	for (char& ch : utf8Name) {
		const unsigned char byte = static_cast<unsigned char>(ch);
		if (byte < 0x20 ||
			ch == '<' || ch == '>' || ch == ':' || ch == '"' ||
			ch == '/' || ch == '\\' || ch == '|' || ch == '?' || ch == '*') {
			ch = '_';
		}
	}
	while (!utf8Name.empty() && (utf8Name.back() == ' ' || utf8Name.back() == '.')) {
		utf8Name.pop_back();
	}
	size_t first = 0;
	while (first < utf8Name.size() && (utf8Name[first] == ' ' || utf8Name[first] == '.')) {
		++first;
	}
	utf8Name.erase(0, first);
	return utf8Name.empty() ? std::string("project") : utf8Name;
}

bool TryParseNonNegativeInt32(const std::string& text, std::int32_t& outValue)
{
	if (text.empty()) {
		return false;
	}
	for (const unsigned char ch : text) {
		if (!std::isdigit(ch)) {
			return false;
		}
	}
	std::int32_t value = 0;
	const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
	if (error != std::errc() || end != text.data() + text.size() || value < 0) {
		return false;
	}
	outValue = value;
	return true;
}

bool NormalizeVersionText(const std::string& input, std::string& outNormalized)
{
	const std::string trimmed = TrimAsciiCopy(input);
	if (trimmed.empty()) {
		outNormalized = "1.0";
		return true;
	}

	const size_t dotPos = trimmed.find('.');
	if (dotPos == std::string::npos) {
		std::int32_t major = 0;
		if (!TryParseNonNegativeInt32(trimmed, major)) {
			return false;
		}
		outNormalized = std::to_string(major) + ".0";
		return true;
	}

	if (trimmed.find('.', dotPos + 1) != std::string::npos) {
		return false;
	}

	std::int32_t major = 0;
	std::int32_t minor = 0;
	if (!TryParseNonNegativeInt32(trimmed.substr(0, dotPos), major) ||
		!TryParseNonNegativeInt32(trimmed.substr(dotPos + 1), minor)) {
		return false;
	}
	outNormalized = std::to_string(major) + "." + std::to_string(minor);
	return true;
}

e2txt::Dependency BuildKrnlnDependency(
	const std::filesystem::path& lookupAnchor,
	bool& outVerified,
	std::string& outResolvedPathUtf8)
{
	outVerified = false;
	outResolvedPathUtf8.clear();

	support_library_public_info::BuildDependencyResult resolved;
	std::string resolveError;
	if (support_library_public_info::TryBuildDependencyFromInput(
			lookupAnchor, kDefaultKrnlnFileName, resolved, resolveError)) {
		if (ToLowerAsciiCopy(TrimAsciiCopy(resolved.dependency.guid)) == kDefaultKrnlnGuid) {
			outVerified = true;
			outResolvedPathUtf8 = resolved.resolvedPath;
			return resolved.dependency;
		}
		runtime_logger::Write(
			runtime_logger::Level::Warning,
			"newproj_krnln_guid_mismatch: resolved=" + resolved.resolvedPath +
			", guid=" + NormalizeDiagnosticUtf8(resolved.dependency.guid));
	}
	else {
		runtime_logger::Write(
			runtime_logger::Level::Warning,
			"newproj_krnln_metadata_fallback: reason=" + NormalizeDiagnosticUtf8(resolveError));
	}

	e2txt::Dependency fallback;
	fallback.kind = e2txt::DependencyKind::ELib;
	fallback.name = kDefaultKrnlnName;
	fallback.fileName = kDefaultKrnlnFileName;
	fallback.guid = kDefaultKrnlnGuid;
	fallback.versionText = kDefaultKrnlnVersion;
	fallback.reExport = false;
	return fallback;
}

e2txt::ProjectType ToProjectType(const ProjectTemplate value)
{
	switch (value) {
	case ProjectTemplate::Window: return e2txt::ProjectType::WindowsExecutable;
	case ProjectTemplate::Console: return e2txt::ProjectType::ConsoleExecutable;
	case ProjectTemplate::Dll: return e2txt::ProjectType::DynamicLibrary;
	case ProjectTemplate::Module: return e2txt::ProjectType::Module;
	}
	return e2txt::ProjectType::WindowsExecutable;
}

std::string BuildTemplateSourceContent(const ProjectTemplate value)
{
	switch (value) {
	case ProjectTemplate::Window:
		return
			".版本 2\r\n"
			"\r\n"
			".程序集 窗口程序集_启动窗口\r\n";

	case ProjectTemplate::Console:
		return
			".版本 2\r\n"
			"\r\n"
			".程序集 程序集1\r\n"
			"\r\n"
			".子程序 _启动子程序, 整数型, , 本子程序在程序启动后最先执行\r\n"
			"\r\n"
			"返回 (0)  ' 可以根据您的需要返回任意数值\r\n";

	case ProjectTemplate::Dll:
		return
			".版本 2\r\n"
			"\r\n"
			".程序集 程序集1\r\n"
			"\r\n"
			".子程序 _启动子程序, 整数型, , 请在本子程序中放置动态链接库初始化代码\r\n"
			"\r\n"
			"_临时子程序 ()  ' 在初始化代码执行完毕后调用测试代码\r\n"
			"返回 (0)  ' 返回值被忽略。\r\n"
			"\r\n"
			".子程序 _临时子程序\r\n"
			"\r\n"
			"' 本名称子程序用作测试程序用，仅在开发及调试环境中有效，编译发布程序前将被系统自动清空，请将所有用作测试的临时代码放在本子程序中。 ***注意不要修改本子程序的名称、参数及返回值类型。\r\n";

	case ProjectTemplate::Module:
		return
			".版本 2\r\n"
			"\r\n"
			".程序集 程序集1\r\n"
			"\r\n"
			".子程序 _启动子程序, 整数型, , 请在本子程序中放置易模块初始化代码\r\n"
			"\r\n"
			"_临时子程序 ()  ' 在初始化代码执行完毕后调用测试代码\r\n"
			"返回 (0)  ' 可以根据您的需要返回任意数值\r\n"
			"\r\n"
			".子程序 _临时子程序\r\n"
			"\r\n"
			"' 本名称子程序用作测试程序用，仅在开发及调试环境中有效，编译发布程序前将被系统自动清空，请将所有用作测试的临时代码放在本子程序中。 ***注意不要修改本子程序的名称、参数及返回值类型。\r\n";
	}
	return {};
}

std::string BuildDefaultStartupFormXml()
{
	return
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\r\n"
		"<窗口 名称=\"_启动窗口\" 备注=\"在程序启动后自动调入本窗口\" "
		"左边=\"50\" 顶边=\"50\" 宽度=\"380\" 高度=\"250\" "
		"鼠标指针=\"AAAAAA==\" 可停留焦点=\"假\" />\r\n";
}

void PrintNewProjectUsage()
{
	std::cout << Utf8Literal(u8"e-packager newproj 用法:") << std::endl;
	std::cout << Utf8Literal(u8"  e-packager newproj <window|console|dll|module> <output-dir|output.e> [选项]") << std::endl;
	std::cout << Utf8Literal(u8"  e-packager newproj <output-dir|output.e> --type <window|console|dll|module> [选项]") << std::endl;
	std::cout << Utf8Literal(u8"  工程类型别名:") << std::endl;
	std::cout << Utf8Literal(u8"    window  : window | win | gui | win_exe | 窗口") << std::endl;
	std::cout << Utf8Literal(u8"    console : console | cui | cli | win_console_exe | 控制台") << std::endl;
	std::cout << Utf8Literal(u8"    dll     : dll | win_dll | 动态链接库") << std::endl;
	std::cout << Utf8Literal(u8"    module  : module | ecom | ec | 模块 | 易模块") << std::endl;
	std::cout << Utf8Literal(u8"  可选参数:") << std::endl;
	std::cout << Utf8Literal(u8"    --name <名称>         指定工程名称与默认回包名（默认取输出路径名称）") << std::endl;
	std::cout << Utf8Literal(u8"    --version <主.次>     指定工程版本号（默认 1.0）") << std::endl;
	std::cout << Utf8Literal(u8"    --main-only           仅输出工作区，不导出 elib/ 支持库接口文档") << std::endl;
	std::cout << Utf8Literal(u8"    --no-tool-output      仅输出工作区，不复制 tool/e-packager.exe") << std::endl;
	std::cout << Utf8Literal(u8"    --password <文本>     仅输出 .e 文件时可用，为生成文件设置打开密码") << std::endl;
	std::cout << Utf8Literal(u8"    --force               允许覆盖已有 .e 文件或写入非空目录") << std::endl;
}

bool ReadOptionValue(
	const int argc,
	char* argv[],
	int& index,
	const std::string& optionName,
	std::wstring& outWideValue,
	std::string& outError)
{
	outWideValue.clear();
	const std::string arg = argv[index];
	const std::string prefix = optionName + "=";
	if (arg.rfind(prefix, 0) == 0) {
		std::wstring wideArg;
		if (!TryResolveWideArg(argv[index], wideArg)) {
			outError = "invalid_option_encoding: " + optionName;
			return false;
		}
		const size_t eqPos = wideArg.find(L'=');
		outWideValue = eqPos == std::wstring::npos ? std::wstring() : wideArg.substr(eqPos + 1);
		return true;
	}

	if (index + 1 >= argc) {
		outError = "missing_option_value: " + optionName;
		return false;
	}
	const std::string nextArg = argv[index + 1];
	// 独立参数形式禁止误吞后续开关（如 --password --force）；需传入 - 开头字面量时请使用 --opt=...。
	if (nextArg.empty() || nextArg.front() == '-') {
		outError = "missing_option_value: " + optionName;
		return false;
	}
	if (!TryResolveWideArg(argv[++index], outWideValue)) {
		outError = "invalid_option_encoding: " + optionName;
		return false;
	}
	return true;
}

bool ParseCommandArguments(int argc, char* argv[], Options& outOptions, bool& outShowHelp, std::string& outError)
{
	outOptions = {};
	outShowHelp = false;
	outError.clear();

	bool hasExplicitType = false;
	bool hasExplicitName = false;
	bool hasExplicitVersion = false;
	std::string explicitTypeText;
	std::vector<std::pair<std::string, std::wstring>> positionals;

	for (int index = 2; index < argc; ++index) {
		const std::string arg = argv[index];
		if (arg == "-h" || arg == "--help" || arg == "/?") {
			outShowHelp = true;
			return true;
		}
		if (arg == "--type" || arg.rfind("--type=", 0) == 0) {
			if (hasExplicitType) {
				outError = "duplicate_project_type_option";
				return false;
			}
			std::wstring wideValue;
			if (!ReadOptionValue(argc, argv, index, "--type", wideValue, outError)) {
				return false;
			}
			explicitTypeText = WideToUtf8Text(wideValue);
			hasExplicitType = true;
			continue;
		}
		if (arg == "--name" || arg.rfind("--name=", 0) == 0) {
			if (hasExplicitName) {
				outError = "duplicate_option: --name";
				return false;
			}
			std::wstring wideValue;
			if (!ReadOptionValue(argc, argv, index, "--name", wideValue, outError)) {
				return false;
			}
			wideValue = TrimWideCopy(std::move(wideValue));
			if (wideValue.empty()) {
				outError = "empty_project_name";
				return false;
			}
			if (!TryWideToCp936Lossless(wideValue, outOptions.projectName)) {
				outError = "project_name_not_gbk_encodable: " + WideToUtf8Text(wideValue);
				return false;
			}
			hasExplicitName = true;
			continue;
		}
		if (arg == "--version" || arg.rfind("--version=", 0) == 0) {
			if (hasExplicitVersion) {
				outError = "duplicate_option: --version";
				return false;
			}
			std::wstring wideValue;
			if (!ReadOptionValue(argc, argv, index, "--version", wideValue, outError)) {
				return false;
			}
			const std::string rawVersion = WideToUtf8Text(wideValue);
			if (TrimAsciiCopy(rawVersion).empty() || !NormalizeVersionText(rawVersion, outOptions.versionText)) {
				outError = "invalid_project_version: " + rawVersion;
				return false;
			}
			hasExplicitVersion = true;
			continue;
		}
		if (arg == "--password" || arg.rfind("--password=", 0) == 0) {
			if (outOptions.hasPassword) {
				outError = "duplicate_option: --password";
				return false;
			}
			std::wstring wideValue;
			if (!ReadOptionValue(argc, argv, index, "--password", wideValue, outError)) {
				return false;
			}
			if (wideValue.empty()) {
				outError = "empty_password";
				return false;
			}
			if (!TryWideToCp936Lossless(wideValue, outOptions.password)) {
				outError = "password_not_gbk_encodable";
				return false;
			}
			outOptions.hasPassword = true;
			continue;
		}
		if (arg == "--main-only") {
			outOptions.exportDependencyArtifacts = false;
			continue;
		}
		if (arg == "--no-tool-output") {
			outOptions.copyToolExecutable = false;
			continue;
		}
		if (arg == "--force") {
			outOptions.force = true;
			continue;
		}
		if (!arg.empty() && arg.front() == '-') {
			outError = "unknown_option: " + arg;
			return false;
		}
		std::wstring wideArg;
		if (!TryResolveWideArg(argv[index], wideArg)) {
			outError = "invalid_argument_encoding";
			return false;
		}
		positionals.emplace_back(WideToUtf8Text(wideArg), std::move(wideArg));
	}

	std::string typeText;
	std::wstring outputWide;
	if (hasExplicitType) {
		if (positionals.size() != 1) {
			outError = "expected_single_output_path";
			return false;
		}
		typeText = explicitTypeText;
		outputWide = positionals[0].second;
	}
	else {
		if (positionals.size() != 2) {
			outError = "expected_type_and_output_path";
			return false;
		}
		typeText = positionals[0].first;
		outputWide = positionals[1].second;
	}

	if (!ParseProjectTemplate(typeText, outOptions.projectTemplate)) {
		outError = "unsupported_project_type: " + typeText + " (expected window|console|dll|module)";
		return false;
	}
	if (TrimWideCopy(outputWide).empty()) {
		outError = "empty_output_path";
		return false;
	}
	outOptions.outputPath = std::filesystem::path(outputWide);
	return true;
}

class ScopedPathCleanup final {
public:
	explicit ScopedPathCleanup(std::filesystem::path path = {}, const bool isDirectory = false)
		: m_path(std::move(path)), m_isDirectory(isDirectory)
	{
	}

	~ScopedPathCleanup()
	{
		if (m_path.empty()) {
			return;
		}
		std::error_code ec;
		if (m_isDirectory) {
			std::filesystem::remove_all(m_path, ec);
		}
		else {
			std::filesystem::remove(m_path, ec);
		}
	}

	void Dismiss() { m_path.clear(); }

	ScopedPathCleanup(const ScopedPathCleanup&) = delete;
	ScopedPathCleanup& operator=(const ScopedPathCleanup&) = delete;

private:
	std::filesystem::path m_path;
	bool m_isDirectory = false;
};

bool WriteBinaryFileAtomically(
	const std::filesystem::path& outputPath,
	const std::vector<std::uint8_t>& bytes,
	const bool allowOverwrite,
	std::string& outError)
{
	const PathStatus targetStatus = InspectPathStatus(outputPath);
	if (targetStatus.kind == PathKind::Error) {
		outError = "inspect_output_path_failed: " + PathToUtf8(outputPath) +
			", " + runtime_logger::DescribeWin32Error(targetStatus.win32Error);
		return false;
	}
	if (targetStatus.kind == PathKind::Directory) {
		outError = "output_path_is_directory: " + PathToUtf8(outputPath);
		return false;
	}
	if (targetStatus.kind == PathKind::ReparsePoint) {
		outError = allowOverwrite
			? ("output_path_is_reparse_point: " + PathToUtf8(outputPath))
			: ("output_file_already_exists: " + PathToUtf8(outputPath) + " (use --force to overwrite)");
		return false;
	}
	if (targetStatus.kind == PathKind::RegularFile && !allowOverwrite) {
		outError = "output_file_already_exists: " + PathToUtf8(outputPath) + " (use --force to overwrite)";
		return false;
	}

	const std::filesystem::path parent = outputPath.parent_path();
	if (!parent.empty()) {
		std::error_code ec;
		std::filesystem::create_directories(parent, ec);
		if (ec) {
			outError = "create_output_parent_dir_failed: " + PathToUtf8(parent);
			return false;
		}
	}

	std::filesystem::path tempPath;
	HANDLE file = INVALID_HANDLE_VALUE;
	const std::uint64_t seed = static_cast<std::uint64_t>(GetTickCount64());
	for (unsigned int attempt = 0; attempt < 200; ++attempt) {
		const std::wstring name = L".e-packager-newproj-" +
			std::to_wstring(GetCurrentProcessId()) + L"-" +
			std::to_wstring(seed) + L"-" + std::to_wstring(attempt) + L".tmp";
		const std::filesystem::path candidate = parent.empty() ? std::filesystem::path(name) : (parent / name);
		file = CreateFileW(
			candidate.c_str(),
			GENERIC_WRITE,
			0,
			nullptr,
			CREATE_NEW,
			FILE_ATTRIBUTE_TEMPORARY,
			nullptr);
		if (file != INVALID_HANDLE_VALUE) {
			tempPath = candidate;
			break;
		}
		const DWORD createError = GetLastError();
		if (createError != ERROR_FILE_EXISTS && createError != ERROR_ALREADY_EXISTS) {
			outError = "create_temp_output_failed: " + PathToUtf8(candidate) +
				", " + runtime_logger::DescribeWin32Error(createError);
			return false;
		}
	}
	if (file == INVALID_HANDLE_VALUE) {
		outError = "create_temp_output_collision: " + PathToUtf8(outputPath);
		return false;
	}

	ScopedPathCleanup tempGuard(tempPath, false);
	size_t offset = 0;
	while (offset < bytes.size()) {
		const DWORD chunk = static_cast<DWORD>((std::min)(
			bytes.size() - offset,
			static_cast<size_t>(16u * 1024u * 1024u)));
		DWORD written = 0;
		if (WriteFile(file, bytes.data() + offset, chunk, &written, nullptr) == FALSE || written != chunk) {
			const DWORD writeError = GetLastError();
			CloseHandle(file);
			outError = "write_output_failed: " + PathToUtf8(outputPath) +
				", " + runtime_logger::DescribeWin32Error(writeError);
			return false;
		}
		offset += written;
	}
	if (FlushFileBuffers(file) == FALSE) {
		const DWORD flushError = GetLastError();
		CloseHandle(file);
		outError = "flush_output_failed: " + PathToUtf8(outputPath) +
			", " + runtime_logger::DescribeWin32Error(flushError);
		return false;
	}
	if (CloseHandle(file) == FALSE) {
		outError = "close_output_failed: " + PathToUtf8(outputPath) +
			", " + runtime_logger::DescribeWin32Error(GetLastError());
		return false;
	}

	const DWORD moveFlags = allowOverwrite
		? (MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)
		: MOVEFILE_WRITE_THROUGH;
	if (MoveFileExW(tempPath.c_str(), outputPath.c_str(), moveFlags) == FALSE) {
		const DWORD moveError = GetLastError();
		if (!allowOverwrite && (moveError == ERROR_ALREADY_EXISTS || moveError == ERROR_FILE_EXISTS)) {
			outError = "output_file_already_exists: " + PathToUtf8(outputPath) + " (use --force to overwrite)";
		}
		else {
			outError = "publish_output_failed: " + PathToUtf8(outputPath) +
				", " + runtime_logger::DescribeWin32Error(moveError);
		}
		return false;
	}

	tempGuard.Dismiss();
	return true;
}

bool CheckPathWithinNoReparse(
	const std::filesystem::path& root,
	const std::filesystem::path& relative,
	PathKind& outFinalKind,
	std::string& outError)
{
	outFinalKind = PathKind::Missing;
	std::filesystem::path current = root;
	const PathStatus rootStatus = InspectPathStatus(current);
	if (rootStatus.kind == PathKind::ReparsePoint) {
		outError = "output_path_is_reparse_point: " + PathToUtf8(current);
		return false;
	}
	if (rootStatus.kind == PathKind::Error) {
		outError = "inspect_output_path_failed: " + PathToUtf8(current) +
			", " + runtime_logger::DescribeWin32Error(rootStatus.win32Error);
		return false;
	}
	if (relative.empty()) {
		outFinalKind = rootStatus.kind;
		return true;
	}

	std::vector<std::filesystem::path> parts;
	for (const auto& part : relative) {
		if (part.empty() || part == L".") {
			continue;
		}
		if (part == L".." || part.native().find(L':') != std::wstring::npos) {
			outError = "unsafe_relative_path: " + PathToUtf8(relative);
			return false;
		}
		parts.push_back(part);
	}
	for (size_t i = 0; i < parts.size(); ++i) {
		current /= parts[i];
		const PathStatus status = InspectPathStatus(current);
		if (status.kind == PathKind::Error) {
			outError = "inspect_output_path_failed: " + PathToUtf8(current) +
				", " + runtime_logger::DescribeWin32Error(status.win32Error);
			return false;
		}
		if (status.kind == PathKind::ReparsePoint) {
			outError = "output_path_is_reparse_point: " + PathToUtf8(current);
			return false;
		}
		if (status.kind == PathKind::Missing) {
			outFinalKind = PathKind::Missing;
			return true;
		}
		if (i + 1 < parts.size() && status.kind != PathKind::Directory) {
			outError = "managed_directory_blocked_by_file: " + PathToUtf8(current);
			return false;
		}
		outFinalKind = status.kind;
	}
	return true;
}

bool ReadPreviousTrackedSourcePaths(
	const std::filesystem::path& root,
	std::vector<std::filesystem::path>& outPaths,
	std::unordered_set<std::wstring>& outNormalizedKeys,
	std::string& outError)
{
	outPaths.clear();
	outNormalizedKeys.clear();
	const std::filesystem::path metaRel = std::filesystem::path(L"project") / L"_meta.json";
	PathKind metaKind = PathKind::Missing;
	if (!CheckPathWithinNoReparse(root, metaRel, metaKind, outError)) {
		return false;
	}
	if (metaKind == PathKind::Missing) {
		return true;
	}
	if (metaKind != PathKind::RegularFile) {
		outError = "managed_file_blocked_by_directory: " + PathToUtf8(root / metaRel);
		return false;
	}

	std::ifstream in(root / metaRel, std::ios::binary);
	if (!in.is_open()) {
		outError = "read_previous_meta_json_failed: " + PathToUtf8(root / metaRel);
		return false;
	}
	std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	if (bytes.size() >= 3 &&
		static_cast<unsigned char>(bytes[0]) == 0xEF &&
		static_cast<unsigned char>(bytes[1]) == 0xBB &&
		static_cast<unsigned char>(bytes[2]) == 0xBF) {
		bytes.erase(0, 3);
	}
	json meta;
	try {
		meta = json::parse(bytes);
	}
	catch (...) {
		outError = "read_previous_meta_json_failed: " + PathToUtf8(root / metaRel);
		return false;
	}
	if (!meta.is_object()) {
		outError = "read_previous_meta_json_failed: " + PathToUtf8(root / metaRel);
		return false;
	}

	for (const auto* field : { "sourceFiles", "formFiles" }) {
		const auto it = meta.find(field);
		if (it == meta.end()) {
			continue;
		}
		if (!it->is_array()) {
			outError = "invalid_previous_source_files";
			return false;
		}
		for (const auto& item : *it) {
			const auto relIt = item.find("relativePath");
			if (!item.is_object() || relIt == item.end() || !relIt->is_string()) {
				outError = "invalid_previous_source_path";
				return false;
			}
			const std::filesystem::path rel = Utf8PathToPath(relIt->get<std::string>()).lexically_normal();
			if (rel.empty() || rel.has_root_path()) {
				outError = "invalid_previous_source_path";
				return false;
			}
			for (const auto& part : rel) {
				if (part == L".." || part.native().find(L':') != std::wstring::npos) {
					outError = "invalid_previous_source_path";
					return false;
				}
			}
			const std::wstring key = ToLowerWideCopy(rel.generic_wstring());
			const std::wstring ext = GetLowerWideExtension(rel);
			if (!key.starts_with(L"src/") || (ext != L".txt" && ext != L".xml")) {
				outError = "invalid_previous_source_path";
				return false;
			}
			if (outNormalizedKeys.insert(key).second) {
				outPaths.push_back(rel);
			}
		}
	}
	return true;
}

bool ValidateExistingSourceTreeForForcedOverwrite(
	const std::filesystem::path& root,
	const std::unordered_set<std::wstring>& trackedKeys,
	const std::unordered_set<std::wstring>& newManagedKeys,
	std::string& outError)
{
	PathKind srcKind = PathKind::Missing;
	if (!CheckPathWithinNoReparse(root, L"src", srcKind, outError)) {
		return false;
	}
	if (srcKind == PathKind::Missing) {
		return true;
	}
	if (srcKind != PathKind::Directory) {
		outError = "managed_directory_blocked_by_file: " + PathToUtf8(root / L"src");
		return false;
	}

	static const std::unordered_set<std::wstring> kReservedFixedSourceKeys = {
		L"src/.数据类型.txt",
		L"src/.dll声明.txt",
		L"src/.常量.txt",
		L"src/.全局变量.txt",
	};

	std::vector<std::filesystem::path> stack = { root / L"src" };
	while (!stack.empty()) {
		const std::filesystem::path dir = stack.back();
		stack.pop_back();
		std::error_code ec;
		for (std::filesystem::directory_iterator it(dir, ec), end; it != end; it.increment(ec)) {
			if (ec) {
				outError = "enumerate_existing_src_failed: " + PathToUtf8(dir);
				return false;
			}
			const std::filesystem::path entryPath = it->path();
			const PathStatus status = InspectPathStatus(entryPath);
			if (status.kind == PathKind::Error) {
				outError = "inspect_output_path_failed: " + PathToUtf8(entryPath) +
					", " + runtime_logger::DescribeWin32Error(status.win32Error);
				return false;
			}
			if (status.kind == PathKind::ReparsePoint) {
				outError = "output_path_is_reparse_point: " + PathToUtf8(entryPath);
				return false;
			}
			if (status.kind == PathKind::Directory) {
				stack.push_back(entryPath);
				continue;
			}
			const std::filesystem::path rel = entryPath.lexically_relative(root).lexically_normal();
			const std::wstring ext = GetLowerWideExtension(rel);
			const std::wstring fileName = rel.filename().wstring();
			const std::wstring key = ToLowerWideCopy(rel.generic_wstring());
			const bool autoDiscoverable =
				(ext == L".txt" || ext == L".xml") &&
				!fileName.empty() && fileName.front() != L'.' &&
				!kReservedFixedSourceKeys.contains(key);
			if (autoDiscoverable && !trackedKeys.contains(key) && !newManagedKeys.contains(key)) {
				outError = "unowned_source_files_present: " + PathToUtf8(rel) +
					" (remove or back up unowned files in src/ before using --force)";
				return false;
			}
		}
		if (ec) {
			outError = "enumerate_existing_src_failed: " + PathToUtf8(dir);
			return false;
		}
	}
	return true;
}

bool ValidateTargetOutputPath(
	const std::filesystem::path& effectiveOutputPath,
	const bool outputIsFile,
	const Options& options,
	bool& outTargetExists,
	std::string& outError)
{
	outTargetExists = false;
	const std::wstring extension = GetLowerWideExtension(effectiveOutputPath);
	if (extension == L".ec") {
		outError = "newproj_ec_output_unsupported: use a .e file or workspace directory and compile the module with the IDE";
		return false;
	}

	if (outputIsFile) {
		if (!options.copyToolExecutable) {
			outError = "option_not_applicable_to_file_output: --no-tool-output";
			return false;
		}
		if (!options.exportDependencyArtifacts) {
			outError = "option_not_applicable_to_file_output: --main-only";
			return false;
		}
		if (options.hasPassword && options.password.empty()) {
			outError = "empty_password";
			return false;
		}
		const PathStatus status = InspectPathStatus(effectiveOutputPath);
		if (status.kind == PathKind::Error) {
			outError = "inspect_output_path_failed: " + PathToUtf8(effectiveOutputPath) +
				", " + runtime_logger::DescribeWin32Error(status.win32Error);
			return false;
		}
		if (status.kind == PathKind::Directory) {
			outError = "output_path_is_directory: " + PathToUtf8(effectiveOutputPath);
			return false;
		}
		if (status.kind == PathKind::ReparsePoint) {
			outError = options.force
				? ("output_path_is_reparse_point: " + PathToUtf8(effectiveOutputPath))
				: ("output_file_already_exists: " + PathToUtf8(effectiveOutputPath) + " (use --force to overwrite)");
			return false;
		}
		if (status.kind == PathKind::RegularFile) {
			outTargetExists = true;
			if (!options.force) {
				outError = "output_file_already_exists: " + PathToUtf8(effectiveOutputPath) + " (use --force to overwrite)";
				return false;
			}
		}
		return true;
	}

	if (options.hasPassword || !options.password.empty()) {
		outError = "option_not_applicable_to_workspace_output: --password";
		return false;
	}

	const PathStatus status = InspectPathStatus(effectiveOutputPath);
	if (status.kind == PathKind::Error) {
		outError = "inspect_output_path_failed: " + PathToUtf8(effectiveOutputPath) +
			", " + runtime_logger::DescribeWin32Error(status.win32Error);
		return false;
	}
	if (status.kind == PathKind::ReparsePoint) {
		outError = "output_path_is_reparse_point: " + PathToUtf8(effectiveOutputPath);
		return false;
	}
	if (status.kind == PathKind::RegularFile) {
		outError = "output_path_is_not_directory: " + PathToUtf8(effectiveOutputPath);
		return false;
	}
	if (status.kind == PathKind::Directory) {
		outTargetExists = true;
		std::error_code ec;
		const bool isEmpty = std::filesystem::is_empty(effectiveOutputPath, ec);
		if (ec) {
			outError = "inspect_output_directory_failed: " + PathToUtf8(effectiveOutputPath);
			return false;
		}
		if (!isEmpty && !options.force) {
			outError = "output_directory_not_empty: " + PathToUtf8(effectiveOutputPath) + " (use --force to overwrite)";
			return false;
		}
	}
	return true;
}

bool CreateUniqueSiblingDirectory(
	const std::filesystem::path& anchorPath,
	const wchar_t* prefix,
	std::filesystem::path& outDirectory,
	std::string& outError)
{
	outDirectory.clear();
	const std::filesystem::path parent = anchorPath.parent_path();
	if (parent.empty() || parent == anchorPath) {
		outError = "output_path_parent_unavailable: " + PathToUtf8(anchorPath);
		return false;
	}
	std::error_code ec;
	std::filesystem::create_directories(parent, ec);
	if (ec) {
		outError = "create_output_parent_dir_failed: " + PathToUtf8(parent);
		return false;
	}

	const std::uint64_t seed = static_cast<std::uint64_t>(GetTickCount64());
	for (unsigned int attempt = 0; attempt < 200; ++attempt) {
		const std::wstring name = std::wstring(prefix) +
			std::to_wstring(GetCurrentProcessId()) + L"-" +
			std::to_wstring(seed) + L"-" + std::to_wstring(attempt);
		const std::filesystem::path candidate = parent / name;
		if (CreateDirectoryW(candidate.c_str(), nullptr) != FALSE) {
			outDirectory = candidate;
			return true;
		}
		const DWORD err = GetLastError();
		if (err != ERROR_ALREADY_EXISTS) {
			outError = "create_staging_dir_failed: " + PathToUtf8(candidate) +
				", " + runtime_logger::DescribeWin32Error(err);
			return false;
		}
	}
	outError = "create_staging_dir_collision: " + PathToUtf8(parent);
	return false;
}

bool CollectRelativeFiles(
	const std::filesystem::path& root,
	std::vector<std::filesystem::path>& outFiles,
	std::string& outError)
{
	outFiles.clear();
	std::error_code ec;
	for (std::filesystem::recursive_directory_iterator it(root, ec), end; it != end; it.increment(ec)) {
		if (ec) {
			outError = "enumerate_staged_files_failed: " + PathToUtf8(root);
			return false;
		}
		if (!it->is_regular_file(ec) || ec) {
			continue;
		}
		outFiles.push_back(it->path().lexically_relative(root).lexically_normal());
	}
	if (ec) {
		outError = "enumerate_staged_files_failed: " + PathToUtf8(root);
		return false;
	}
	std::sort(outFiles.begin(), outFiles.end());
	return true;
}

bool EnsureDirectorySegmentsNoReparse(
	const std::filesystem::path& root,
	const std::filesystem::path& relativeDir,
	std::vector<std::filesystem::path>& createdDirs,
	std::string& outError)
{
	std::filesystem::path current = root;
	for (const auto& part : relativeDir) {
		if (part.empty() || part == L".") {
			continue;
		}
		current /= part;
		const PathStatus status = InspectPathStatus(current);
		if (status.kind == PathKind::Error) {
			outError = "inspect_output_path_failed: " + PathToUtf8(current) +
				", " + runtime_logger::DescribeWin32Error(status.win32Error);
			return false;
		}
		if (status.kind == PathKind::ReparsePoint) {
			outError = "output_path_is_reparse_point: " + PathToUtf8(current);
			return false;
		}
		if (status.kind == PathKind::RegularFile) {
			outError = "managed_directory_blocked_by_file: " + PathToUtf8(current);
			return false;
		}
		if (status.kind == PathKind::Missing) {
			if (CreateDirectoryW(current.c_str(), nullptr) == FALSE) {
				const DWORD err = GetLastError();
				if (err != ERROR_ALREADY_EXISTS) {
					outError = "create_output_dir_failed: " + PathToUtf8(current) +
						", " + runtime_logger::DescribeWin32Error(err);
					return false;
				}
			}
			else {
				createdDirs.push_back(current);
			}
		}
	}
	return true;
}

bool CommitStagedWorkspaceIntoExistingDir(
	const std::filesystem::path& stageDir,
	const std::filesystem::path& targetDir,
	const std::vector<std::filesystem::path>& previousTrackedSourcePaths,
	std::string& outError)
{
	std::vector<std::filesystem::path> stagedFiles;
	if (!CollectRelativeFiles(stageDir, stagedFiles, outError)) {
		return false;
	}

	std::unordered_set<std::wstring> stagedKeys;
	for (const auto& rel : stagedFiles) {
		stagedKeys.insert(ToLowerWideCopy(rel.generic_wstring()));
		PathKind destKind = PathKind::Missing;
		if (!CheckPathWithinNoReparse(targetDir, rel, destKind, outError)) {
			return false;
		}
		if (destKind == PathKind::Directory) {
			outError = "managed_file_blocked_by_directory: " + PathToUtf8(targetDir / rel);
			return false;
		}
	}

	std::filesystem::path backupDir;
	if (!CreateUniqueSiblingDirectory(targetDir, L".e-packager-newproj-bak-", backupDir, outError)) {
		return false;
	}
	ScopedPathCleanup backupGuard(backupDir, true);

	std::vector<std::filesystem::path> movedToDest;
	std::vector<std::pair<std::filesystem::path, std::filesystem::path>> backedUpFiles;
	std::vector<std::filesystem::path> createdDirs;

	const auto rollback = [&]() {
		for (auto it = movedToDest.rbegin(); it != movedToDest.rend(); ++it) {
			DeleteFileW(it->c_str());
		}
		for (auto it = backedUpFiles.rbegin(); it != backedUpFiles.rend(); ++it) {
			MoveFileExW(it->second.c_str(), it->first.c_str(), MOVEFILE_REPLACE_EXISTING);
		}
		for (auto it = createdDirs.rbegin(); it != createdDirs.rend(); ++it) {
			RemoveDirectoryW(it->c_str());
		}
	};

	for (const auto& rel : stagedFiles) {
		const std::filesystem::path srcFile = stageDir / rel;
		const std::filesystem::path dstFile = targetDir / rel;
		if (!EnsureDirectorySegmentsNoReparse(targetDir, rel.parent_path(), createdDirs, outError)) {
			rollback();
			return false;
		}

		const PathStatus dstStatus = InspectPathStatus(dstFile);
		if (dstStatus.kind == PathKind::ReparsePoint || dstStatus.kind == PathKind::Directory || dstStatus.kind == PathKind::Error) {
			outError = "commit_destination_conflict: " + PathToUtf8(dstFile);
			rollback();
			return false;
		}
		if (dstStatus.kind == PathKind::RegularFile) {
			const std::filesystem::path backupFile = backupDir / rel;
			std::error_code ec;
			std::filesystem::create_directories(backupFile.parent_path(), ec);
			if (ec || MoveFileExW(dstFile.c_str(), backupFile.c_str(), MOVEFILE_REPLACE_EXISTING) == FALSE) {
				outError = "backup_existing_file_failed: " + PathToUtf8(dstFile) +
					", " + runtime_logger::DescribeWin32Error(GetLastError());
				rollback();
				return false;
			}
			backedUpFiles.emplace_back(dstFile, backupFile);
		}

		if (MoveFileExW(srcFile.c_str(), dstFile.c_str(), MOVEFILE_WRITE_THROUGH) == FALSE) {
			outError = "commit_staged_file_failed: " + PathToUtf8(dstFile) +
				", " + runtime_logger::DescribeWin32Error(GetLastError());
			rollback();
			return false;
		}
		movedToDest.push_back(dstFile);
	}

	// 新工程所有托管文件均提交成功后，再清理旧 _meta.json 登记但新模板不再使用的源码/窗口文件，以及旧工作区残留原生快照。
	for (const auto& oldRel : previousTrackedSourcePaths) {
		if (stagedKeys.contains(ToLowerWideCopy(oldRel.generic_wstring()))) {
			continue;
		}
		PathKind oldKind = PathKind::Missing;
		std::string checkError;
		if (!CheckPathWithinNoReparse(targetDir, oldRel, oldKind, checkError) || oldKind != PathKind::RegularFile) {
			continue;
		}
		std::error_code removeEc;
		std::filesystem::remove(targetDir / oldRel, removeEc);
	}
	for (const auto& staleRel : {
			std::filesystem::path(L"project") / L".native_source.bin",
			std::filesystem::path(L"project") / L".native_source_map.json",
			std::filesystem::path(L"project") / L".native_symbol_map.json",
			std::filesystem::path(L"header") / L"header.txt",
		}) {
		PathKind staleKind = PathKind::Missing;
		std::string checkError;
		if (CheckPathWithinNoReparse(targetDir, staleRel, staleKind, checkError) && staleKind == PathKind::RegularFile) {
			std::error_code removeEc;
			std::filesystem::remove(targetDir / staleRel, removeEc);
		}
	}

	return true;
}

}  // namespace

bool ParseProjectTemplate(const std::string& text, ProjectTemplate& outTemplate)
{
	const std::string trimmed = TrimAsciiCopy(text);
	const std::string lower = ToLowerAsciiCopy(trimmed);
	if (lower == "window" || lower == "win" || lower == "gui" ||
		lower == "win_exe" || lower == "winexe" ||
		trimmed == "窗口" || trimmed == "窗口程序" ||
		trimmed == Utf8Literal(u8"窗口") || trimmed == Utf8Literal(u8"窗口程序")) {
		outTemplate = ProjectTemplate::Window;
		return true;
	}
	if (lower == "console" || lower == "cui" || lower == "cli" ||
		lower == "win_console_exe" ||
		trimmed == "控制台" || trimmed == "控制台程序" ||
		trimmed == Utf8Literal(u8"控制台") || trimmed == Utf8Literal(u8"控制台程序")) {
		outTemplate = ProjectTemplate::Console;
		return true;
	}
	if (lower == "dll" || lower == "win_dll" ||
		trimmed == "动态链接库" || trimmed == Utf8Literal(u8"动态链接库")) {
		outTemplate = ProjectTemplate::Dll;
		return true;
	}
	if (lower == "module" || lower == "ecom" || lower == "ec" ||
		trimmed == "模块" || trimmed == "易模块" ||
		trimmed == Utf8Literal(u8"模块") || trimmed == Utf8Literal(u8"易模块")) {
		outTemplate = ProjectTemplate::Module;
		return true;
	}
	return false;
}

const char* ProjectTemplateToName(const ProjectTemplate value)
{
	switch (value) {
	case ProjectTemplate::Window: return "window";
	case ProjectTemplate::Console: return "console";
	case ProjectTemplate::Dll: return "dll";
	case ProjectTemplate::Module: return "module";
	}
	return "window";
}

std::string ProjectTemplateToDisplayLabelUtf8(const ProjectTemplate value)
{
	switch (value) {
	case ProjectTemplate::Window: return Utf8Literal(u8"Windows 窗口程序");
	case ProjectTemplate::Console: return Utf8Literal(u8"Windows 控制台程序");
	case ProjectTemplate::Dll: return Utf8Literal(u8"Windows 动态链接库");
	case ProjectTemplate::Module: return Utf8Literal(u8"Windows 易语言模块");
	}
	return Utf8Literal(u8"Windows 窗口程序");
}

bool BuildProjectBundle(
	const Options& options,
	const std::filesystem::path& effectiveOutputPath,
	const bool outputIsFile,
	e2txt::ProjectBundle& outBundle,
	std::string& outDefaultPackFileNameUtf8,
	bool& outKrnlnMetadataVerified,
	std::string& outKrnlnResolvedPathUtf8,
	std::string& outError)
{
	outBundle = {};
	outDefaultPackFileNameUtf8.clear();
	outKrnlnMetadataVerified = false;
	outKrnlnResolvedPathUtf8.clear();
	outError.clear();

	std::string normalizedVersion;
	if (!NormalizeVersionText(options.versionText, normalizedVersion)) {
		outError = "invalid_project_version: " + options.versionText;
		return false;
	}

	std::string projectNameLocal = TrimAsciiCopy(options.projectName);
	if (projectNameLocal.empty()) {
		const std::wstring derivedWide = TrimWideCopy(outputIsFile
			? effectiveOutputPath.stem().wstring()
			: effectiveOutputPath.filename().wstring());
		if (derivedWide.empty()) {
			projectNameLocal = "project";
		}
		else if (!TryWideToCp936Lossless(derivedWide, projectNameLocal)) {
			outError = "project_name_not_gbk_encodable: derived name '" +
				WideToUtf8Text(derivedWide) + "' cannot be encoded as GBK; pass --name <gbk-name>";
			return false;
		}
	}

	const std::string packStemUtf8 = SanitizePackFileStemUtf8(Cp936ToUtf8Text(projectNameLocal));
	outDefaultPackFileNameUtf8 = packStemUtf8 + ".e";

	e2txt::ProjectBundle bundle;
	bundle.sourcePath.clear();
	bundle.sourceFileKind = e2txt::SourceFileKind::E;
	bundle.projectName = projectNameLocal;
	bundle.projectNameStored = true;
	bundle.versionText = normalizedVersion;

	e2txt::ProjectSystemInfo systemInfo;
	systemInfo.projectType = ToProjectType(options.projectTemplate);
	bundle.systemInfo = systemInfo;
	bundle.projectSubsystem = e2txt::GetProjectSubsystem(systemInfo);

	bundle.dependencies.push_back(
		BuildKrnlnDependency(effectiveOutputPath, outKrnlnMetadataVerified, outKrnlnResolvedPathUtf8));

	bundle.dataTypeText = ".版本 2\r\n";
	bundle.dllDeclareText = ".版本 2\r\n";
	bundle.constantText = ".版本 2\r\n";
	bundle.globalText = ".版本 2\r\n";

	const std::string pageName = options.projectTemplate == ProjectTemplate::Window
		? "窗口程序集_启动窗口"
		: "程序集1";
	e2txt::BundleSourceFile sourceFile;
	sourceFile.key = "class:" + pageName;
	sourceFile.logicalName = pageName;
	sourceFile.relativePath = "src/" + pageName + ".txt";
	sourceFile.content = BuildTemplateSourceContent(options.projectTemplate);
	bundle.rootChildKeys.push_back(sourceFile.key);
	bundle.sourceFiles.push_back(std::move(sourceFile));

	if (options.projectTemplate == ProjectTemplate::Window) {
		e2txt::BundleFormFile formFile;
		formFile.key = "form:_启动窗口";
		formFile.logicalName = "_启动窗口";
		formFile.relativePath = "src/_启动窗口.xml";
		formFile.xmlText = BuildDefaultStartupFormXml();
		bundle.rootChildKeys.push_back(formFile.key);
		bundle.formFiles.push_back(std::move(formFile));
		bundle.windowBindings.push_back(e2txt::WindowBinding {
			.formName = "_启动窗口",
			.className = "窗口程序集_启动窗口",
		});
	}

	outBundle = std::move(bundle);
	return true;
}

bool CreateProject(
	const Options& options,
	std::string& outSummary,
	std::string& outError)
{
	outSummary.clear();
	outError.clear();

	// 共享解码/封包编解码器均基于 GBK(CP936) 窄字符约定，非 936 代码页下提前报错，避免写出乱码或半成品。
	const UINT activeCodePage = GetACP();
	if (activeCodePage != kGbkCodePage) {
		outError = "unsupported_system_codepage: active ANSI code page must be 936 (GBK), current=" +
			std::to_string(activeCodePage);
		return false;
	}

	const std::filesystem::path effectiveOutputPath = ResolveNormalizedOutputPath(options.outputPath);
	const std::wstring extension = GetLowerWideExtension(effectiveOutputPath);
	const bool outputIsFile = extension == L".e";

	bool targetExists = false;
	if (!ValidateTargetOutputPath(effectiveOutputPath, outputIsFile, options, targetExists, outError)) {
		return false;
	}

	e2txt::ProjectBundle bundle;
	std::string defaultPackFileNameUtf8;
	bool krnlnMetadataVerified = false;
	std::string krnlnResolvedPathUtf8;
	if (!BuildProjectBundle(
			options,
			effectiveOutputPath,
			outputIsFile,
			bundle,
			defaultPackFileNameUtf8,
			krnlnMetadataVerified,
			krnlnResolvedPathUtf8,
			outError)) {
		return false;
	}

	// 在语义序列化与导出阶段沿用同一个已校验通过的核心支持库路径；回退模式不重复触发无效库路径。
	if (krnlnMetadataVerified && !krnlnResolvedPathUtf8.empty() && !bundle.dependencies.empty()) {
		bundle.dependencies[0].resolvedPath = krnlnResolvedPathUtf8;
	}

	e2txt::Restorer restorer;
	std::vector<std::uint8_t> plainBytes;
	if (!restorer.RestoreBundleToBytes(bundle, plainBytes, &outError)) {
		outError = "newproj_build_binary_failed: " + outError;
		return false;
	}

	if (outputIsFile) {
		e2txt::WriteOptions writeOptions;
		writeOptions.password = options.password;
		std::vector<std::uint8_t> outputBytes;
		if (!e2txt::EncodeSourceBytesForWrite(plainBytes, writeOptions, outputBytes, &outError)) {
			return false;
		}
		if (!WriteBinaryFileAtomically(effectiveOutputPath, outputBytes, options.force, outError)) {
			return false;
		}
		outSummary =
			std::string("type=") + ProjectTemplateToName(options.projectTemplate) +
			", mode=file, bytes=" + std::to_string(outputBytes.size());
		if (!options.password.empty()) {
			outSummary += ", encrypted=true";
		}
		outSummary += ", output=" + PathToUtf8(effectiveOutputPath);
		return true;
	}

	// 写入工作区前检查目标目录中托管路径的符号链接/类型冲突与未受管源码文件。
	std::vector<std::filesystem::path> previousTrackedSourcePaths;
	if (targetExists) {
		for (const auto* managedDir : { L"src", L"project", L"image", L"audio", L"text", L"elib", L"tool" }) {
			PathKind kind = PathKind::Missing;
			if (!CheckPathWithinNoReparse(effectiveOutputPath, managedDir, kind, outError)) {
				return false;
			}
			const bool requiredDir =
				std::wstring_view(managedDir) != L"tool" ? (std::wstring_view(managedDir) != L"elib" || options.exportDependencyArtifacts)
				                                         : options.copyToolExecutable;
			if (requiredDir && kind != PathKind::Missing && kind != PathKind::Directory) {
				outError = "managed_directory_blocked_by_file: " + PathToUtf8(effectiveOutputPath / managedDir);
				return false;
			}
		}
		for (const auto* managedFile : { L"info.json", L"README.md", L"AGENTS.md" }) {
			PathKind kind = PathKind::Missing;
			if (!CheckPathWithinNoReparse(effectiveOutputPath, managedFile, kind, outError)) {
				return false;
			}
			if (kind == PathKind::Directory) {
				outError = "managed_file_blocked_by_directory: " + PathToUtf8(effectiveOutputPath / managedFile);
				return false;
			}
		}

		std::unordered_set<std::wstring> trackedKeys;
		if (!ReadPreviousTrackedSourcePaths(effectiveOutputPath, previousTrackedSourcePaths, trackedKeys, outError)) {
			return false;
		}
		std::unordered_set<std::wstring> newManagedKeys;
		for (const auto& file : bundle.sourceFiles) {
			newManagedKeys.insert(ToLowerWideCopy(Utf8PathToPath(Cp936ToUtf8Text(file.relativePath)).generic_wstring()));
		}
		for (const auto& form : bundle.formFiles) {
			newManagedKeys.insert(ToLowerWideCopy(Utf8PathToPath(Cp936ToUtf8Text(form.relativePath)).generic_wstring()));
		}
		if (!ValidateExistingSourceTreeForForcedOverwrite(effectiveOutputPath, trackedKeys, newManagedKeys, outError)) {
			return false;
		}
	}

	// 仅在核心支持库已通过 GUID 与元数据校验时，从刚生成的 .e 解码完整可读属性与事件定义目录。
	if (krnlnMetadataVerified && !bundle.formFiles.empty()) {
		e2txt::Generator generator;
		e2txt::ProjectBundle decodedBundle;
		std::string ignoredError;
		if (generator.GenerateBundleFromBytes(plainBytes, PathToUtf8(effectiveOutputPath), decodedBundle, &ignoredError) &&
			decodedBundle.formFiles.size() == bundle.formFiles.size()) {
			for (size_t index = 0; index < bundle.formFiles.size(); ++index) {
				if (!decodedBundle.formFiles[index].xmlText.empty()) {
					bundle.formFiles[index].xmlText = decodedBundle.formFiles[index].xmlText;
				}
			}
		}
	}

	// 全部工作区内容先在同级临时目录完整生成，成功后再原子发布或受控提交，避免失败留下半成品或破坏已有文件。
	std::filesystem::path stageDir;
	if (!CreateUniqueSiblingDirectory(effectiveOutputPath, L".e-packager-newproj-stage-", stageDir, outError)) {
		return false;
	}
	ScopedPathCleanup stageGuard(stageDir, true);

	size_t exportedELibFiles = 0;
	if (options.exportDependencyArtifacts && krnlnMetadataVerified) {
		const auto elibResult = support_library_public_info::ExportDependencies(
			effectiveOutputPath,
			stageDir,
			bundle.dependencies,
			e2txt::kDefaultDependencyExportThreadCount);
		exportedELibFiles = elibResult.exportedCount;
		for (const auto& annotation : elibResult.annotations) {
			if (annotation.dependencyIndex >= bundle.dependencies.size()) {
				continue;
			}
			if (!annotation.resolvedPath.empty()) {
				bundle.dependencies[annotation.dependencyIndex].resolvedPath = annotation.resolvedPath;
			}
			if (!annotation.localWorkspace.empty()) {
				bundle.dependencies[annotation.dependencyIndex].localWorkspace = annotation.localWorkspace;
			}
		}
	}
	else if (!bundle.dependencies.empty()) {
		// --main-only 或离线兜底时不把临时 resolvedPath 持久化进 .module.json。
		bundle.dependencies[0].resolvedPath.clear();
	}

	e2txt::BundleDirectoryCodec codec;
	if (!codec.WriteBundle(bundle, PathToUtf8(stageDir), &outError)) {
		return false;
	}

	workspace_support::NewWorkspaceSourceInfo sourceInfo;
	sourceInfo.fileName = defaultPackFileNameUtf8;
	sourceInfo.sourcePath.clear();
	sourceInfo.projectTypeLabel = ProjectTemplateToDisplayLabelUtf8(options.projectTemplate);
	sourceInfo.initialBytes = plainBytes;

	workspace_support::WorkspaceWriteOptions workspaceOptions;
	workspaceOptions.defaultPackOutputFileName = defaultPackFileNameUtf8;
	workspaceOptions.writeAgentsMarkdown = true;
	workspaceOptions.copyToolExecutable = options.copyToolExecutable;
	if (!workspace_support::WriteNewProjectWorkspaceFiles(sourceInfo, stageDir, outError, workspaceOptions)) {
		return false;
	}

	if (!targetExists) {
		if (MoveFileW(stageDir.c_str(), effectiveOutputPath.c_str()) != FALSE) {
			stageGuard.Dismiss();
		}
		else {
			const DWORD moveError = GetLastError();
			if (!options.force && (moveError == ERROR_ALREADY_EXISTS || moveError == ERROR_ACCESS_DENIED)) {
				const PathStatus latest = InspectPathStatus(effectiveOutputPath);
				if (latest.kind != PathKind::Missing) {
					outError = "output_directory_already_exists: " + PathToUtf8(effectiveOutputPath) +
						" (use --force to overwrite)";
					return false;
				}
			}
			outError = "publish_workspace_failed: " + PathToUtf8(effectiveOutputPath) +
				", " + runtime_logger::DescribeWin32Error(moveError);
			return false;
		}
	}
	else {
		if (!CommitStagedWorkspaceIntoExistingDir(stageDir, effectiveOutputPath, previousTrackedSourcePaths, outError)) {
			return false;
		}
	}

	outSummary =
		std::string("type=") + ProjectTemplateToName(options.projectTemplate) +
		", mode=workspace, source_files=" + std::to_string(bundle.sourceFiles.size()) +
		", form_files=" + std::to_string(bundle.formFiles.size()) +
		", elib_files=" + std::to_string(exportedELibFiles) +
		", output=" + PathToUtf8(effectiveOutputPath);
	return true;
}

int RunCommand(int argc, char* argv[])
{
	Options options;
	bool showHelp = false;
	std::string error;
	if (!ParseCommandArguments(argc, argv, options, showHelp, error)) {
		std::cerr << "newproj failed: " << NormalizeDiagnosticUtf8(error) << std::endl;
		PrintNewProjectUsage();
		return EXIT_FAILURE;
	}
	if (showHelp) {
		PrintNewProjectUsage();
		return EXIT_SUCCESS;
	}

	std::string summary;
	if (!CreateProject(options, summary, error)) {
		std::cerr << "newproj failed: " << NormalizeDiagnosticUtf8(error) << std::endl;
		return EXIT_FAILURE;
	}
	std::cout << "newproj: " << NormalizeDiagnosticUtf8(summary) << std::endl;
	return EXIT_SUCCESS;
}

}  // namespace new_project

#include "NewProjectCommand.h"

#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <limits>
#include <string_view>
#include <system_error>
#include <vector>

#include "EFolderCodec.h"
#include "PathHelper.h"
#include "RuntimeLogger.h"
#include "SupportLibraryPublicInfo.h"
#include "WorkspaceProjectSupport.h"

namespace new_project {
namespace {

constexpr const char* kDefaultKrnlnGuid = "d09f2340818511d396f6aaf844c7e325";
constexpr const char* kDefaultKrnlnVersion = "5.7";
constexpr const char* kDefaultKrnlnFileName = "krnln";
constexpr const char* kDefaultKrnlnName = "系统核心支持库";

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

std::string ToLowerAsciiCopy(std::string text)
{
	std::transform(text.begin(), text.end(), text.begin(), [](const unsigned char ch) {
		return static_cast<char>(std::tolower(ch));
	});
	return text;
}

std::string LocalToUtf8Text(const std::string& text)
{
	if (text.empty()) {
		return {};
	}
	const int wideLen = MultiByteToWideChar(
		CP_ACP,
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
			CP_ACP,
			0,
			text.data(),
			static_cast<int>(text.size()),
			wide.data(),
			wideLen) <= 0) {
		return text;
	}
	return WideToUtf8Text(wide);
}

std::string WideToLocalText(const std::wstring& wide)
{
	if (wide.empty()) {
		return {};
	}
	const int localLen = WideCharToMultiByte(
		CP_ACP,
		0,
		wide.data(),
		static_cast<int>(wide.size()),
		nullptr,
		0,
		nullptr,
		nullptr);
	if (localLen <= 0) {
		return {};
	}
	std::string local(static_cast<size_t>(localLen), '\0');
	if (WideCharToMultiByte(
			CP_ACP,
			0,
			wide.data(),
			static_cast<int>(wide.size()),
			local.data(),
			localLen,
			nullptr,
			nullptr) <= 0) {
		return {};
	}
	return local;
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

std::string GetLowerExtension(const std::filesystem::path& path)
{
	return ToLowerAsciiCopy(WideToLocalText(path.extension().wstring()));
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

e2txt::Dependency BuildKrnlnDependency()
{
	support_library_public_info::BuildDependencyResult resolved;
	std::string resolveError;
	if (support_library_public_info::TryBuildDependencyFromInput({}, kDefaultKrnlnFileName, resolved, resolveError)) {
		return resolved.dependency;
	}

	runtime_logger::Write(
		runtime_logger::Level::Warning,
		"newproj_krnln_metadata_fallback: reason=" + NormalizeDiagnosticUtf8(resolveError));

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

bool ParseCommandArguments(int argc, char* argv[], Options& outOptions, bool& outShowHelp, std::string& outError)
{
	outOptions = {};
	outShowHelp = false;
	outError.clear();

	bool hasExplicitType = false;
	std::string explicitTypeText;
	std::vector<std::string> positionals;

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
			if (arg == "--type") {
				if (index + 1 >= argc) {
					outError = "missing_option_value: --type";
					return false;
				}
				explicitTypeText = argv[++index];
			}
			else {
				explicitTypeText = arg.substr(std::string("--type=").size());
			}
			hasExplicitType = true;
			continue;
		}
		if (arg == "--name" || arg.rfind("--name=", 0) == 0) {
			if (arg == "--name") {
				if (index + 1 >= argc) {
					outError = "missing_option_value: --name";
					return false;
				}
				outOptions.projectName = argv[++index];
			}
			else {
				outOptions.projectName = arg.substr(std::string("--name=").size());
			}
			if (TrimAsciiCopy(outOptions.projectName).empty()) {
				outError = "empty_project_name";
				return false;
			}
			continue;
		}
		if (arg == "--version" || arg.rfind("--version=", 0) == 0) {
			std::string rawVersion;
			if (arg == "--version") {
				if (index + 1 >= argc) {
					outError = "missing_option_value: --version";
					return false;
				}
				rawVersion = argv[++index];
			}
			else {
				rawVersion = arg.substr(std::string("--version=").size());
			}
			if (TrimAsciiCopy(rawVersion).empty() || !NormalizeVersionText(rawVersion, outOptions.versionText)) {
				outError = "invalid_project_version: " + rawVersion;
				return false;
			}
			continue;
		}
		if (arg == "--password" || arg.rfind("--password=", 0) == 0) {
			if (arg == "--password") {
				if (index + 1 >= argc) {
					outError = "missing_option_value: --password";
					return false;
				}
				outOptions.password = argv[++index];
			}
			else {
				outOptions.password = arg.substr(std::string("--password=").size());
			}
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
		positionals.push_back(arg);
	}

	std::string typeText;
	std::string outputText;
	if (hasExplicitType) {
		if (positionals.size() != 1) {
			outError = "expected_single_output_path";
			return false;
		}
		typeText = explicitTypeText;
		outputText = positionals[0];
	}
	else {
		if (positionals.size() != 2) {
			outError = "expected_type_and_output_path";
			return false;
		}
		typeText = positionals[0];
		outputText = positionals[1];
	}

	if (!ParseProjectTemplate(typeText, outOptions.projectTemplate)) {
		outError = "unsupported_project_type: " + typeText + " (expected window|console|dll|module)";
		return false;
	}
	if (TrimAsciiCopy(outputText).empty()) {
		outError = "empty_output_path";
		return false;
	}
	outOptions.outputPath = std::filesystem::path(outputText);
	return true;
}

bool WriteBinaryFile(
	const std::filesystem::path& outputPath,
	const std::vector<std::uint8_t>& bytes,
	std::string& outError)
{
	std::error_code ec;
	if (outputPath.has_parent_path()) {
		std::filesystem::create_directories(outputPath.parent_path(), ec);
		if (ec) {
			outError = "create_output_parent_dir_failed: " + PathToUtf8(outputPath.parent_path());
			return false;
		}
	}

	std::ofstream out(outputPath, std::ios::binary | std::ios::trunc);
	if (!out.is_open()) {
		outError = "open_output_failed: " + PathToUtf8(outputPath);
		return false;
	}
	if (!bytes.empty()) {
		out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
	}
	if (!out.good()) {
		outError = "write_output_failed: " + PathToUtf8(outputPath);
		return false;
	}
	return true;
}

bool ValidateTargetOutputPath(
	const std::filesystem::path& effectiveOutputPath,
	const bool outputIsFile,
	const Options& options,
	std::string& outError)
{
	const std::string extension = GetLowerExtension(effectiveOutputPath);
	if (extension == ".ec") {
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
		std::error_code ec;
		if (std::filesystem::exists(effectiveOutputPath, ec)) {
			if (ec) {
				outError = "inspect_output_path_failed: " + PathToUtf8(effectiveOutputPath);
				return false;
			}
			if (std::filesystem::is_directory(effectiveOutputPath, ec)) {
				outError = "output_path_is_directory: " + PathToUtf8(effectiveOutputPath);
				return false;
			}
			if (!options.force) {
				outError = "output_file_already_exists: " + PathToUtf8(effectiveOutputPath) + " (use --force to overwrite)";
				return false;
			}
		}
		return true;
	}

	if (!options.password.empty()) {
		outError = "option_not_applicable_to_workspace_output: --password";
		return false;
	}

	std::error_code ec;
	if (std::filesystem::exists(effectiveOutputPath, ec)) {
		if (ec) {
			outError = "inspect_output_path_failed: " + PathToUtf8(effectiveOutputPath);
			return false;
		}
		if (!std::filesystem::is_directory(effectiveOutputPath, ec)) {
			outError = "output_path_is_not_directory: " + PathToUtf8(effectiveOutputPath);
			return false;
		}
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
	std::string& outError)
{
	outBundle = {};
	outDefaultPackFileNameUtf8.clear();
	outError.clear();

	std::string normalizedVersion;
	if (!NormalizeVersionText(options.versionText, normalizedVersion)) {
		outError = "invalid_project_version: " + options.versionText;
		return false;
	}

	std::string projectNameLocal = TrimAsciiCopy(options.projectName);
	if (projectNameLocal.empty()) {
		const std::wstring derivedWide = outputIsFile
			? effectiveOutputPath.stem().wstring()
			: effectiveOutputPath.filename().wstring();
		projectNameLocal = TrimAsciiCopy(WideToLocalText(derivedWide));
		if (projectNameLocal.empty()) {
			projectNameLocal = "project";
		}
	}

	const std::string packStemUtf8 = SanitizePackFileStemUtf8(LocalToUtf8Text(projectNameLocal));
	outDefaultPackFileNameUtf8 = packStemUtf8 + ".e";

	e2txt::ProjectBundle bundle;
	bundle.sourcePath.clear();
	bundle.sourceFileKind = e2txt::SourceFileKind::E;
	bundle.projectName = projectNameLocal;
	bundle.projectNameStored = true;
	bundle.versionText = normalizedVersion;

	e2txt::ProjectSystemInfo systemInfo;
	systemInfo.compileMajor = 5;
	systemInfo.compileMinor = 6;
	systemInfo.unknown1 = 1;
	systemInfo.unknown2 = 1;
	systemInfo.unknownType = 0x00070001;
	systemInfo.fileType = e2txt::kEditableSourceFileType;
	systemInfo.unknown3 = 0;
	systemInfo.projectType = ToProjectType(options.projectTemplate);
	bundle.systemInfo = systemInfo;
	bundle.projectSubsystem = e2txt::GetProjectSubsystem(systemInfo);

	bundle.dependencies.push_back(BuildKrnlnDependency());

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

	const std::filesystem::path effectiveOutputPath = ResolveNormalizedOutputPath(options.outputPath);
	const std::string extension = GetLowerExtension(effectiveOutputPath);
	const bool outputIsFile = extension == ".e";

	if (!ValidateTargetOutputPath(effectiveOutputPath, outputIsFile, options, outError)) {
		return false;
	}

	e2txt::ProjectBundle bundle;
	std::string defaultPackFileNameUtf8;
	if (!BuildProjectBundle(options, effectiveOutputPath, outputIsFile, bundle, defaultPackFileNameUtf8, outError)) {
		return false;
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
		if (!WriteBinaryFile(effectiveOutputPath, outputBytes, outError)) {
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

	// 窗口工程在具备核心支持库元数据环境时，从刚生成的 .e 解码出完整可读属性与事件定义目录。
	if (!bundle.formFiles.empty()) {
		e2txt::Generator generator;
		e2txt::ProjectBundle decodedBundle;
		std::string ignoredError;
		if (generator.GenerateBundleFromBytes(plainBytes, "", decodedBundle, &ignoredError) &&
			decodedBundle.formFiles.size() == bundle.formFiles.size()) {
			for (size_t index = 0; index < bundle.formFiles.size(); ++index) {
				if (!decodedBundle.formFiles[index].xmlText.empty()) {
					bundle.formFiles[index].xmlText = decodedBundle.formFiles[index].xmlText;
				}
			}
		}
	}

	std::error_code ec;
	std::filesystem::create_directories(effectiveOutputPath, ec);
	if (ec) {
		outError = "create_output_dir_failed: " + PathToUtf8(effectiveOutputPath);
		return false;
	}

	size_t exportedELibFiles = 0;
	if (options.exportDependencyArtifacts) {
		std::filesystem::remove_all(effectiveOutputPath / L"elib", ec);
		ec.clear();
		const auto elibResult = support_library_public_info::ExportDependencies(
			effectiveOutputPath,
			effectiveOutputPath,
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

	e2txt::BundleDirectoryCodec codec;
	if (!codec.WriteBundle(bundle, PathToUtf8(effectiveOutputPath), &outError)) {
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
	if (!workspace_support::WriteNewProjectWorkspaceFiles(sourceInfo, effectiveOutputPath, outError, workspaceOptions)) {
		return false;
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

#pragma once

#include <filesystem>
#include <string>

#include "ProjectSystemInfo.h"
#include "e2txt.h"

// 从零创建易语言工程（窗口、控制台、DLL、易模块），支持输出目录工作区或直接输出 .e 文件。
namespace new_project {

// 支持的新建工程模板类型。
enum class ProjectTemplate {
	Window,
	Console,
	Dll,
	Module,
};

// 新建工程命令参数。
struct Options {
	ProjectTemplate projectTemplate = ProjectTemplate::Window;
	std::filesystem::path outputPath;
	// 工程名称（CP936/GBK 文本）；为空时根据输出路径自动推导。
	std::string projectName;
	// 工程版本号，格式为 major 或 major.minor，默认 1.0。
	std::string versionText = "1.0";
	// 是否显式传入了 --password（用于区分空密码与未指定密码）。
	bool hasPassword = false;
	// 直接输出 .e 文件时的可选打开密码（CP936/GBK 文本）。
	std::string password;
	// 输出工作区目录时跳过 tool/e-packager.exe 复制。
	bool copyToolExecutable = true;
	// 输出工作区目录时导出 elib/ 支持库公开接口参考文档（仅 Win32 且核心支持库可用时）。
	bool exportDependencyArtifacts = true;
	// 允许覆盖已有 .e 文件或写入非空目录。
	bool force = false;
};

// 解析工程类型名称与别名（支持 window/console/dll/module 及常用中英文别名）。
bool ParseProjectTemplate(const std::string& text, ProjectTemplate& outTemplate);

// 返回工程类型的规范英文标识。
const char* ProjectTemplateToName(ProjectTemplate value);

// 返回工程类型的中文说明（UTF-8）。
std::string ProjectTemplateToDisplayLabelUtf8(ProjectTemplate value);

// 按工程类型构造纯净的语义 ProjectBundle（不依赖原生二进制快照）。
bool BuildProjectBundle(
	const Options& options,
	const std::filesystem::path& effectiveOutputPath,
	bool outputIsFile,
	e2txt::ProjectBundle& outBundle,
	std::string& outDefaultPackFileNameUtf8,
	bool& outKrnlnMetadataVerified,
	std::string& outKrnlnResolvedPathUtf8,
	std::string& outError);

// 执行新建工程：输出 .e 文件或完整目录工作区。
bool CreateProject(
	const Options& options,
	std::string& outSummary,
	std::string& outError);

// 解析并执行 `e-packager newproj ...` 命令行入口。
int RunCommand(int argc, char* argv[]);

}  // namespace new_project

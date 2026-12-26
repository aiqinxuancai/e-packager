#pragma once
#include <unordered_map>
#include <unordered_set>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "ProjectSystemInfo.h"

namespace e2txt {

// 依赖派生内容导出默认使用的线程数。
inline constexpr size_t kDefaultDependencyExportThreadCount = 4;

// 将任务数与用户配置归一化为实际工作线程数。
inline size_t NormalizeWorkerCount(const size_t requestedWorkerCount, const size_t taskCount)
{
	if (taskCount == 0) {
		return 0;
	}
	const size_t workerCount = requestedWorkerCount == 0 ? 1 : requestedWorkerCount;
	return (std::min)(workerCount, taskCount);
}

// 使用固定数量线程执行一批互相独立的任务。
template <typename TaskFunction>
void RunFixedThreadTasks(
	const size_t taskCount,
	const size_t requestedWorkerCount,
	TaskFunction&& taskFunction)
{
	const size_t workerCount = NormalizeWorkerCount(requestedWorkerCount, taskCount);
	if (workerCount <= 1) {
		for (size_t index = 0; index < taskCount; ++index) {
			taskFunction(index);
		}
		return;
	}

	std::atomic_size_t nextIndex { 0 };
	std::exception_ptr firstException;
	std::mutex exceptionMutex;
	std::vector<std::thread> workers;
	workers.reserve(workerCount);

	const auto runWorker = [&]() {
		for (;;) {
			const size_t index = nextIndex.fetch_add(1, std::memory_order_relaxed);
			if (index >= taskCount) {
				break;
			}
			try {
				taskFunction(index);
			}
			catch (...) {
				std::lock_guard<std::mutex> lock(exceptionMutex);
				if (firstException == nullptr) {
					firstException = std::current_exception();
				}
			}
		}
	};

	for (size_t workerIndex = 0; workerIndex < workerCount; ++workerIndex) {
		workers.emplace_back(runWorker);
	}
	for (auto& worker : workers) {
		worker.join();
	}
	if (firstException != nullptr) {
		std::rethrow_exception(firstException);
	}
}

// 源工程文件类型。
enum class SourceFileKind {
	E,
	EC,
};

// 依赖项类型。
enum class DependencyKind {
	ELib,
	ECom,
};

// 易模块依赖导入符号 ID 范围。
struct DependencyDefinedIdRange {
	std::int32_t start = 0;
	std::int32_t count = 0;
};

// 原生模块导入的变量声明身份；类成员、结构成员和方法参数共用。
struct NativeDependencyVariableSymbol {
	std::int32_t id = 0;
	std::int32_t dataType = 0;
	std::int16_t attr = 0;
	std::vector<std::int32_t> arrayBounds;
	std::string name;
	std::string comment;
};
// 保持现有参数符号接口兼容。
using NativeDependencyMethodParamSymbol = NativeDependencyVariableSymbol;

// 原生工程里易模块导入的公开类符号。
struct NativeDependencyClassSymbol {
	std::int32_t id = 0;
	std::int32_t memoryAddress = 0;
	std::int32_t baseClass = 0;
	std::string name;
	std::vector<NativeDependencyVariableSymbol> variables;
};

// 原生工程里易模块导入的公开方法符号。
struct NativeDependencyMethodSymbol {
	std::int32_t id = 0;
	std::int32_t ownerClassId = 0;
	std::int32_t memoryAddress = 0;
	std::int32_t attr = 0;
	std::int32_t returnType = 0;
	std::string ownerClassName;
	std::string name;
	std::vector<std::int32_t> paramIds;
	std::vector<NativeDependencyMethodParamSymbol> params;
	std::vector<std::uint8_t> lineOffset;
	std::vector<std::uint8_t> blockOffset;
	std::vector<std::uint8_t> methodReference;
	std::vector<std::uint8_t> variableReference;
	std::vector<std::uint8_t> constantReference;
	std::vector<std::uint8_t> expressionData;
};

// 原生工程里易模块导入的公开常量符号。
struct NativeDependencyConstantSymbol {
	std::int32_t id = 0;
	std::string name;
};

// 原生工程里易模块导入的公开数据类型符号。
struct NativeDependencyStructSymbol {
	std::int32_t attr = 0x2;
	std::string comment;
	std::vector<NativeDependencyVariableSymbol> members;
	std::int32_t id = 0;
	std::int32_t memoryAddress = 0;
	std::string name;
	std::vector<std::int32_t> memberIds;
};

// 原生工程已导入的 DLL 声明，不包含可执行方法体。
struct NativeDependencyDllSymbol {
	std::int32_t id = 0;
	std::int32_t memoryAddress = 0;
	std::int32_t attr = 0;
	std::int32_t returnType = 0;
	std::string name, comment, fileName, commandName;
	std::vector<NativeDependencyVariableSymbol> params;
};

// 原生工程里单个易模块依赖的导入符号表。
struct NativeDependencySymbolRecord {
	std::string name;
	std::string path;
	// IDE 用原模块大小及最后写入时间判断是否刷新导入声明。
	std::int32_t fileSize = 0;
	std::int64_t fileTime = 0;
	bool reExport = false;
	std::vector<DependencyDefinedIdRange> definedIds;
	std::vector<NativeDependencyClassSymbol> classes;
	std::vector<NativeDependencyStructSymbol> structs;
	std::vector<NativeDependencyMethodSymbol> methods;
	std::vector<NativeDependencyConstantSymbol> constants;
	std::vector<NativeDependencyDllSymbol> dlls;
};

// 目录化资源类型。
enum class BundleResourceKind {
	Image,
	Sound,
};

// 依赖项信息。
struct Dependency {
	DependencyKind kind = DependencyKind::ELib;
	std::string name;
	std::string fileName;
	std::string guid;
	std::string versionText;
	std::string path;
	// 解包时解析到的本机完整路径，仅供回包和刷新派生内容辅助使用。
	std::string resolvedPath;
	// 解包时导出的本地工作区目录，仅供回包缺少原始模块时读取公开符号。
	std::string localWorkspace;
	bool reExport = false;
	std::vector<DependencyDefinedIdRange> definedIds;
};

// 按 IDE 显示视图获取失效编号的实际名称，供源码检查使用。
std::unordered_map<std::int32_t, std::string> ReadNativeDisplayNames(
	const std::vector<std::uint8_t>& bytes, const std::string& sourcePath);

// 直接读取易模块公开接口，供未导出依赖目录时进行源码检查。
bool ReadDependencyPublicHeader(const std::string& sourcePath, const Dependency& dependency,
	std::string& outText, std::unordered_map<std::string, std::string>& structAliases, bool resourcesOnly = false);

// 导出页面信息。
struct Page {
	std::string typeName;
	std::string name;
	std::string sourcePath;
	std::vector<std::string> lines;
	// 旧目录的停用循环尾也使用普通引号；解包文本使用显式标记。
	bool legacyFlow = false;
	// 仅在生成工程快照时传递原生方法体的解析错误，不写入目录。
	std::unordered_map<std::int32_t, std::string> nativeParseErrors;
};

// 导出的窗口 XML 信息。
struct FormXml {
	std::string name;
	std::string sourcePath;
	std::vector<std::string> lines;
};

// 目录化源码文件。
struct BundleSourceFile {
	std::string key;
	std::string logicalName;
	std::string relativePath;
	std::string content;
	// 读取原生字符串目录时保留实际文本与行号映射，仅供诊断，不参与快照摘要。
	std::string displayedContent;
	// 同一原生语法树的 IDE 显示视图，用于生成缺失身份与停用流程的对应元数据。
	std::string identityDisplay;
	std::vector<std::size_t> sourceLines;
};

// 目录化窗口 XML 文件。
struct BundleFormFile {
	std::string key;
	std::string logicalName;
	std::string relativePath;
	std::string xmlText;
};

// 目录化二进制资源文件。
struct BundleBinaryResource {
	BundleResourceKind kind = BundleResourceKind::Image;
	std::string key;
	std::string logicalName;
	std::string relativePath;
	std::string comment;
	bool isPublic = false;
	std::vector<std::uint8_t> data;
};

// 目录化过滤器节点。
struct BundleFolder {
	int key = 0;
	int parentKey = 0;
	bool expand = true;
	std::string name;
	std::vector<std::string> childKeys;
};

// 窗口与窗口程序集的显式映射。
struct WindowBinding {
	std::string formName;
	std::string className;
};

// 原生引用仍存在、但声明已缺失的变量身份；名称仅供内部语义编码使用。
struct BundleUnresolvedVariable {
	std::int32_t id = 0;
	std::string name;
};

// 已删除或改变类型的声明仍有原生引用；按方法保存符号种类与所有者，不猜测名称。
struct BundleNativeReference {
	std::int32_t id = 0;
	std::string name;
	std::string kind;
	std::int32_t ownerType = 0;
	std::int32_t type = 0;
	std::int16_t library = -2;
};

// 原生方法快照。
struct BundleNativeMethodSnapshot {
	// 从原件重新解析得到，供编辑回包识别未替换的错误注释。
	std::string nativeParseError;
	// 声明身份独立于方法体字节码，支持语义重建时保留未知类型。
	std::int32_t returnType = 0;
	std::string name;
	std::string textDigest;
	std::int32_t id = 0;
	std::int32_t memoryAddress = 0;
	std::int32_t attr = 0;
	std::vector<std::int32_t> paramIds;
	std::vector<std::int32_t> paramTypes;
	std::vector<std::int32_t> localIds;
	std::vector<std::int32_t> localTypes;
	std::vector<BundleUnresolvedVariable> unresolvedVariables;
	std::vector<BundleNativeReference> identityReferences;
	// 仅从原生表达式生成的内存索引，不写入解包目录。
	struct BoundReference {
		std::int32_t id;
		std::int16_t library;
		std::string name;
		std::string kind;
		size_t line;
	};
	std::vector<BoundReference> bindings;
	std::vector<std::uint8_t> lineOffset;
	std::vector<std::uint8_t> blockOffset;
	std::vector<std::uint8_t> methodReference;
	std::vector<std::uint8_t> variableReference;
	std::vector<std::uint8_t> constantReference;
	std::vector<std::uint8_t> expressionData;
};

// 原生源码文件快照。
struct BundleNativeSourceFileSnapshot {
	std::string contentDigest;
	std::string classShapeDigest;
	std::int32_t classId = 0;
	std::int32_t classMemoryAddress = 0;
	std::int32_t formId = 0;
	std::int32_t baseClass = 0;
	std::vector<std::int32_t> classVarIds;
	std::vector<std::int32_t> classVarTypes;
	std::vector<BundleNativeMethodSnapshot> methods;
};

// 原生全局变量快照。
struct BundleNativeGlobalSnapshot {
	std::string name;
	std::string textDigest;
	std::int32_t id = 0;
	std::int32_t dataType = 0;
};

// 原生 DLL 命令快照。
struct BundleNativeDllSnapshot {
	std::string name;
	std::string textDigest;
	std::int32_t id = 0;
	std::int32_t memoryAddress = 0;
	std::int32_t returnType = 0;
	std::vector<std::int32_t> paramIds;
	std::vector<std::int32_t> paramTypes;
};

// 原生自定义数据类型快照。
struct BundleNativeStructSnapshot {
	std::string name;
	// 未经显示消歧的原生名称，用于跨模块匹配；不能从别名字符串反推。
	std::string symbolName;
	std::string textDigest;
	std::int32_t id = 0;
	std::int32_t memoryAddress = 0;
	std::vector<std::int32_t> memberIds;
	std::vector<std::int32_t> memberTypes;
};

// 原生常量快照。
struct BundleNativeConstantSnapshot {
	std::string name;
	std::string key;
	std::string textDigest;
	std::int32_t id = 0;
	std::int32_t pageType = 0;
};

// 原生段快照。
struct NativeSectionSnapshot {
	std::uint32_t key = 0;
	std::string name;
	std::int32_t flags = 0;
	std::vector<std::uint8_t> data;
};

// 原生程序段头快照。
struct BundleNativeProgramHeaderSnapshot {
	std::int32_t versionFlag1 = 0;
	std::int32_t unk1 = 0;
	std::vector<std::uint8_t> unk2_1;
	std::vector<std::uint8_t> unk2_2;
	std::vector<std::uint8_t> unk2_3;
	std::vector<std::string> supportLibraryInfo;
	std::int32_t flag1 = 0;
	std::int32_t flag2 = 0;
	std::vector<std::uint8_t> unk3Op;
	std::vector<std::uint8_t> icon;
	std::string debugCommandLine;
};

// 目录化工程包。
struct ProjectBundle {
	std::string sourcePath;
	SourceFileKind sourceFileKind = SourceFileKind::E;
	std::string projectName;
	bool projectNameStored = false;
	std::string versionText;
	ProjectSubsystem projectSubsystem = ProjectSubsystem::Unknown;
	// 工程类型与编译环境元数据，源码重建时仍须保留。
	std::optional<ProjectSystemInfo> systemInfo;
	std::int32_t bundleFormatVersion = 0;
	std::vector<Dependency> dependencies;
	std::vector<BundleSourceFile> sourceFiles;
	std::vector<BundleFormFile> formFiles;
	std::string dataTypeText;
	std::string dllDeclareText;
	std::string constantText;
	std::string globalText;
	std::vector<BundleBinaryResource> resources;
	std::int32_t folderAllocatedKey = 0;
	std::vector<BundleFolder> folders;
	std::vector<std::string> rootChildKeys;
	std::vector<WindowBinding> windowBindings;
	// 当前原生声明名用于识别工程新增的同名声明，不参与序列化和摘要。
	std::unordered_map<std::int32_t, std::string> nativeNames;
	// 原名为空、仅为编辑生成的编号占位名，只在内存中用于回包。
	std::unordered_map<std::int32_t, std::string> nativePlaceholderNames;
	// 窗口重建时控件编号会变化，利用所属窗口对齐旧引用。
	std::unordered_map<std::int32_t, std::int32_t> nativeControlOwners;
	std::vector<BundleNativeSourceFileSnapshot> nativeSourceSnapshots;
	// 原生程序集顺序参与模块导入绑定；语义回包保留已有声明的相对位置。
	std::vector<std::int32_t> nativeClassOrder;
	// 原生程序段的方法顺序，用于按位置关联易包链接条目。
	std::vector<std::int32_t> nativeMethodOrder;
	// 声明顺序决定同名结构的消歧名称，并影响导入声明定位。
	std::vector<std::int32_t> nativeStructOrder;
	std::vector<std::int32_t> nativeDllOrder;
	std::optional<BundleNativeProgramHeaderSnapshot> nativeProgramHeader;
	std::vector<BundleNativeGlobalSnapshot> nativeGlobalSnapshots;
	std::vector<BundleNativeStructSnapshot> nativeStructSnapshots;
	std::vector<BundleNativeDllSnapshot> nativeDllSnapshots;
	// 仅从原件重读的隐藏声明，不含方法体；避免接口重建遗漏历史身份。
	std::vector<NativeDependencyStructSymbol> nativeHiddenStructs;
	std::vector<NativeDependencyDllSymbol> nativeHiddenDlls;
	std::vector<BundleNativeConstantSnapshot> nativeConstantSnapshots;
	std::string nativeBundleDigest;
	std::vector<std::uint8_t> nativeSourceBytes;
	// `.ec` 导出目录使用的公开接口头文本。
	std::string publicHeaderText;
};

// 计算目录工程包可见内容的稳定摘要。
std::string ComputeBundleDigest(const ProjectBundle& bundle);
// 仅用于验证旧目录的摘要，再迁移到包含系统信息的新摘要。
std::string ComputeLegacyBundleDigest(const ProjectBundle& bundle);
// 计算除程序集源码外其它目录工程内容的稳定摘要。
std::string ComputeBundleDigestWithoutSourceFiles(const ProjectBundle& bundle);
// 计算文本内容的稳定摘要。
std::string ComputeTextDigest(const std::string& text);
// 运行期警告收集。
void ClearRuntimeWarnings();
void AddRuntimeWarning(const std::string& warning);
std::vector<std::string> ConsumeRuntimeWarnings();
// 从原生 .e 二进制提取段快照。
bool CaptureNativeSectionSnapshots(
	const std::vector<std::uint8_t>& inputBytes,
	std::vector<NativeSectionSnapshot>& outSnapshots,
	std::string* outError);
// 从原生 `.e` 文件数据提取易模块依赖的导入符号表。
bool ExtractNativeDependencySymbols(
	const std::vector<std::uint8_t>& inputBytes,
	std::vector<NativeDependencySymbolRecord>& outRecords,
	std::string* outError);
// 校验单个原生方法体字节码是否可被读侧解析器完整解析。
bool ValidateNativeMethodBodyBytes(
	const std::vector<std::uint8_t>& expressionData,
	std::string* outError);
// 计算原生方法体中一条语句调用自身的自然结束偏移，不包含其后的块标记。
bool TryMeasureNativeStatementEndOffset(
	const std::vector<std::uint8_t>& expressionData,
	size_t beginOffset,
	size_t& outEndOffset,
	std::string* outError);

// e2txt 文档对象。
struct Document {
	std::string sourcePath;
	std::string outputPath;
	std::string projectName;
	std::string versionText;
	std::vector<Dependency> dependencies;
	std::vector<Page> pages;
	std::vector<FormXml> formXmls;
};

// 导出选项。
struct GenerateOptions {
	bool includeImportedPages = false;
	// 编译器读取易模块时保留已嵌入模块二进制的导入函数体。
	// 普通拆包继续隐藏它们，避免把上游模块实现重复写入工作区。
	bool includeImportedFunctions = false;
	// 必须导出的程序集页和子程序编号，不受隐藏和导入判断的影响。
	std::unordered_set<std::int32_t> requiredIds;
	// 可选的支持库搜索目录。源码直接编译时由目标架构选择对应的 FNE 目录。
	std::vector<std::filesystem::path> supportLibrarySearchDirectories;
	// 置位后只在上面的目录中查找支持库，不回退到注册表/默认安装目录。
	bool restrictSupportLibrarySearch = false;
};

inline const char* ProjectSubsystemToText(const ProjectSubsystem value)
{
	switch (value) {
	case ProjectSubsystem::Console: return "console";
	case ProjectSubsystem::WindowsGui: return "windows";
	default: return "unknown";
	}
}

inline ProjectSubsystem ProjectSubsystemFromText(const std::string& text)
{
	std::string normalized = text;
	std::transform(normalized.begin(), normalized.end(), normalized.begin(), [](const unsigned char value) {
		return static_cast<char>(std::tolower(value));
	});
	if (normalized == "console") return ProjectSubsystem::Console;
	if (normalized == "windows" || normalized == "windowsgui" || normalized == "gui") return ProjectSubsystem::WindowsGui;
	return ProjectSubsystem::Unknown;
}

// 读取源工程文件时的附加选项。
struct ReadOptions {
	// 加密 `.e` / `.ec` 文件的密码；留空表示按未加密文件读取。
	std::string password;
	// 可选的支持库搜索目录，传递给原生符号解码器。
	std::vector<std::filesystem::path> supportLibrarySearchDirectories;
	// 置位后禁止回退到当前进程或注册表发现的其它位数支持库。
	bool restrictSupportLibrarySearch = false;
};

// 写出源工程文件时的附加选项。
struct WriteOptions {
	// 输出加密 `.e` / `.ec` 文件的密码；留空表示按未加密文件写出。
	std::string password;
	// 使用 `.ec` 加密包裹格式；否则使用标准 `.e` 加密包裹格式。
	bool encryptAsEc = false;
	// `.ec` 加密包裹里保存的密码提示文本；留空表示不写提示。
	std::string passwordHint;
};

// 按写出选项将普通源工程字节封装为最终文件字节。
bool EncodeSourceBytesForWrite(
	const std::vector<std::uint8_t>& inputBytes,
	const WriteOptions& writeOptions,
	std::vector<std::uint8_t>& outBytes,
	std::string* outError);

// 原生 e2txt 生成器。
class Generator {
public:
	bool GenerateDocument(
		const std::string& inputPath,
		Document& outDocument,
		std::string* outError,
		const ReadOptions& readOptions = {}) const;
	// 直接生成目录化工程包。
	bool GenerateBundle(
		const std::string& inputPath,
		ProjectBundle& outBundle,
		std::string* outError,
		const ReadOptions& readOptions = {}) const;
	// 为独立编译器生成模块包，保留模块内已嵌入的导入函数体。
	bool GenerateCompilerBundle(
		const std::string& inputPath,
		ProjectBundle& outBundle,
		std::string* outError,
		const ReadOptions& readOptions = {}) const;
	// 按内存中的 .e 二进制直接生成文档。
	bool GenerateDocumentFromBytes(
		const std::vector<std::uint8_t>& inputBytes,
		const std::string& sourcePath,
		Document& outDocument,
		std::string* outError) const;
	// 按内存中的 .e 二进制直接生成目录化工程包。
	// workspace 是由该二进制解包出的目录，其中已有的页和子程序一定会导出，
	// 旧版解包的目录不会因导出规则变化而失去对应的原生声明。
	bool GenerateBundleFromBytes(
		const std::vector<std::uint8_t>& inputBytes,
		const std::string& sourcePath,
		ProjectBundle& outBundle,
		std::string* outError,
		const ProjectBundle* workspace = nullptr) const;
	bool GenerateText(const Document& document, std::string& outText, std::string* outError) const;
	bool GenerateToFile(
		const std::string& inputPath,
		const std::string& outputPath,
		std::string* outSummary,
		std::string* outError,
		const GenerateOptions& options = {}) const;

private:
	bool GenerateBundleInternal(
		const std::string& inputPath,
		const GenerateOptions& options,
		const ReadOptions& readOptions,
		ProjectBundle& outBundle,
		std::string* outError) const;
	bool GenerateDocumentInternal(
		const std::string& inputPath,
		const GenerateOptions& options,
		const ReadOptions& readOptions,
		Document& outDocument,
		std::string* outError) const;
};

// 原生 txt2e 恢复器。
class Restorer {
public:
	bool ParseText(const std::string& inputPath, Document& outDocument, std::string* outError) const;
	bool RestoreToBytes(const Document& document, std::vector<std::uint8_t>& outBytes, std::string* outError) const;
	// 从目录化工程包恢复为 .e 二进制。
	bool RestoreBundleToBytes(const ProjectBundle& bundle, std::vector<std::uint8_t>& outBytes, std::string* outError) const;
	// `.ec` 解包桥接为临时 `.e` 时使用：优先复用原生方法快照，避免生成源码再次语义重建。
	bool RestoreBundleToBytesForEcBridge(const ProjectBundle& bundle, std::vector<std::uint8_t>& outBytes, std::string* outError) const;
	// `.ec` 解包桥接专用：保留原始模块语法，不执行编辑态源码预检。
	bool RestoreBundleToBytesForEcUnpackBridge(const ProjectBundle& bundle, std::vector<std::uint8_t>& outBytes, std::string* outError) const;
	bool RestoreToFile(
		const std::string& inputPath,
		const std::string& outputPath,
		std::string* outSummary,
		std::string* outError) const;
	// 从目录化工程包恢复为 .e 文件。
	bool RestoreBundleToFile(
		const ProjectBundle& bundle,
		const std::string& outputPath,
		std::string* outSummary,
		std::string* outError) const;
};

}  // namespace e2txt

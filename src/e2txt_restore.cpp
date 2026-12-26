#include "SupportLibraryRuntime.h"
#include "e2txt.h"
#include "RuntimeLogger.h"

#include <Windows.h>
#include "SourceExpressionParser.h"
#include "CallableBinding.h"
#include "NativeBinding.h"
#include "SourceTextCodec.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <optional>
#include <sstream>
#include <span>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <lib2.h>

#include "..\thirdparty\json.hpp"

#include "EFolderCodec.h"
#include "ConstantResourceOrder.h"
#include "FormControlPropertyCodec.h"
#include "FormControlPropertyXml.h"
#include "PathHelper.h"
#include "ELanguageEnvironment.h"
#include "SimpleXmlDocument.h"
#include "SourcePreflightValidator.h"
#include "SupportLibraryPublicInfo.h"

namespace e2txt {

namespace {

using json = nlohmann::json;

constexpr std::uint32_t kMagicFileHeader1 = 1415007811u;
constexpr std::uint32_t kMagicFileHeader2 = 1196576837u;
constexpr std::uint32_t kMagicSection = 353465113u;
constexpr std::uint32_t kSectionEndOfFile = 0x07007319u;

constexpr std::uint32_t kSectionSystemInfo = 0x02007319u;
constexpr std::uint32_t kSectionProjectConfig = 0x01007319u;
constexpr std::uint32_t kSectionResource = 0x04007319u;
constexpr std::uint32_t kSectionCode = 0x03007319u;
constexpr std::uint32_t kSectionLosable = 0x05007319u;
constexpr std::uint32_t kSectionInitEc = 0x08007319u;
constexpr std::uint32_t kSectionEditorInfo = 0x09007319u;
constexpr std::uint32_t kSectionEventIndices = 0x0A007319u;
constexpr std::uint32_t kSectionEPackageInfo = 0x0D007319u;
constexpr std::uint32_t kSectionClassPublicity = 0x0B007319u;
constexpr std::uint32_t kSectionEcDependencies = 0x0C007319u;
constexpr std::uint32_t kSectionFolder = 0x0E007319u;
constexpr std::uint32_t kSectionProjectConfigEx = 0x10007319u;
constexpr std::uint32_t kSectionConditionalCompilation = 0x11007319u;

constexpr std::array<std::uint8_t, 4> kSectionNameNoKey = { 25, 115, 0, 7 };

constexpr std::int32_t kProgramHeaderVersionFlag1 = 66279;
constexpr std::int32_t kProgramHeaderUnk1 = 51113791;

constexpr std::uint8_t kConstTypeEmpty = 22;
constexpr std::uint8_t kConstTypeNumber = 23;
constexpr std::uint8_t kConstTypeBool = 24;
constexpr std::uint8_t kConstTypeDate = 25;
constexpr std::uint8_t kConstTypeText = 26;

constexpr std::int16_t kVarAttrStatic = 0x0001;
constexpr std::int16_t kVarAttrByRef = 0x0002;
constexpr std::int16_t kVarAttrNullable = 0x0004;
constexpr std::int16_t kVarAttrArray = 0x0008;
constexpr std::int16_t kConstAttrPublic = 0x0002;
constexpr std::int16_t kConstAttrHidden = 0x0004;
constexpr std::int16_t kConstAttrLongText = 0x0010;
constexpr std::int16_t kGlobalAttrPublic = 0x0100;
constexpr std::int16_t kGlobalAttrHidden = 0x0200;

constexpr std::int32_t kConstPageValue = 1;
constexpr std::int32_t kConstPageImage = 2;
constexpr std::int32_t kConstPageSound = 3;

struct RestoreDependencyInfo {
	struct DefinedIdRange {
		std::int32_t start = 0;
		std::int32_t count = 0;
	};

	std::string name;
	std::string fileName;
	std::string guid;
	std::string versionText;
	std::string path;
	std::string resolvedPath;
	std::string localWorkspace;
	struct FileStamp {
		std::int32_t size = 0;
		std::int64_t time = 0;
	};
	std::optional<FileStamp> originalFileStamp;
	bool keepOriginalModulePath = false;
	bool reExport = false;
	bool isSupportLibrary = false;
	std::vector<DefinedIdRange> definedIds;
	std::vector<NativeDependencyClassSymbol> nativeClasses;
	std::vector<NativeDependencyStructSymbol> nativeStructs;
	std::vector<NativeDependencyDllSymbol> nativeDlls;
	std::vector<NativeDependencyMethodSymbol> nativeMethods;
	std::vector<NativeDependencyConstantSymbol> nativeConstants;
	std::int32_t childIdStart = 0;
	std::int32_t childIdEnd = 0;
};

struct RestoreVariable {
	std::int32_t id = 0;
	std::int32_t dataType = 0;
	std::int16_t attr = 0;
	std::vector<std::int32_t> arrayBounds;
	std::string name;
	std::string comment;
};

struct RestoreMethod {
	std::int32_t id = 0;
	std::int32_t memoryAddress = 0;
	std::int32_t ownerClass = 0;
	std::int32_t attr = 0;
	std::int32_t returnType = 0;
	std::string name;
	std::string comment;
	std::vector<RestoreVariable> params;
	std::vector<RestoreVariable> locals;
	std::vector<std::uint8_t> lineOffset;
	std::vector<std::uint8_t> blockOffset;
	std::vector<std::uint8_t> methodReference;
	std::vector<std::uint8_t> variableReference;
	std::vector<std::uint8_t> constantReference;
	std::vector<std::uint8_t> expressionData;
};

struct RestoreClass {
	std::int32_t id = 0;
	std::int32_t memoryAddress = 0;
	std::int32_t formId = 0;
	std::int32_t baseClass = -1;
	std::string name;
	std::string comment;
	std::vector<std::int32_t> functionIds;
	std::vector<RestoreVariable> vars;
	bool isFormClass = false;
	bool isPublic = false;
	bool isHidden = false;
};

struct RestoreStruct {
	std::int32_t id = 0;
	std::int32_t memoryAddress = 0;
	std::int32_t attr = 0;
	std::string name;
	std::string comment;
	std::vector<RestoreVariable> members;
	bool isPlaceholder = false;
};

struct RestoreDll {
	std::int32_t id = 0;
	std::int32_t memoryAddress = 0;
	std::int32_t attr = 0;
	std::int32_t returnType = 0;
	std::string name;
	std::string comment;
	std::string fileName;
	std::string commandName;
	std::vector<RestoreVariable> params;
};

struct RestoreConstant {
	std::int32_t id = 0;
	std::int16_t attr = 0;
	std::int32_t pageType = kConstPageValue;
	std::string name;
	std::string comment;
	std::string valueText;
	std::vector<std::uint8_t> rawData;
};

struct RestoreFormElement {
	std::int32_t id = 0;
	std::int32_t dataType = 0;
	bool isMenu = false;
	std::string name;
	bool visible = true;
	bool disable = false;

	std::string comment;
	std::int32_t cWndAddress = 0;
	std::int32_t left = 0;
	std::int32_t top = 0;
	std::int32_t width = 0;
	std::int32_t height = 0;
	std::int32_t unknownBeforeParent = 0;
	std::int32_t parent = 0;
	std::vector<std::int32_t> children;
	std::vector<std::uint8_t> cursor;
	std::string tag;
	std::int32_t unknownBeforeVisible = 0;
	bool tabStop = true;
	bool locked = false;
	std::int32_t tabIndex = 0;
	std::vector<std::pair<std::int32_t, std::int32_t>> events;
	std::vector<std::uint8_t> extensionData;

	std::int32_t hotKey = 0;
	std::int32_t level = 0;
	bool selected = false;
	std::string text;
	std::int32_t clickEvent = 0;
};

struct RestoreForm {
	std::int32_t id = 0;
	std::int32_t memoryAddress = 0;
	std::int32_t unknown1 = 0;
	std::int32_t classId = 0;
	std::string name;
	std::string comment;
	std::vector<RestoreFormElement> elements;
};

struct RestoreFolder {
	std::int32_t key = 0;
	std::int32_t parentKey = 0;
	bool expand = true;
	std::string name;
	std::vector<std::int32_t> children;
};

struct RestoreDocumentModel {
	std::string sourcePath;
	std::string projectName;
	std::string versionText;
	ProjectSubsystem projectSubsystem = ProjectSubsystem::Unknown;
	ProjectSystemInfo systemInfo;
	std::vector<RestoreDependencyInfo> dependencies;
	std::vector<RestoreClass> classes;
	std::vector<RestoreMethod> methods;
	std::vector<RestoreVariable> globals;
	std::vector<RestoreStruct> structs;
	std::vector<RestoreDll> dlls;
	std::vector<RestoreConstant> constants;
	std::vector<RestoreForm> forms;
	std::int32_t folderAllocatedKey = 0;
	std::vector<RestoreFolder> folders;
};

namespace epl_system_id {

constexpr std::int32_t kTypeMethod = 0x04000000;
constexpr std::int32_t kTypeGlobal = 0x05000000;
constexpr std::int32_t kIdNaV = 0x0500FFFE;
constexpr std::int32_t kTypeFormSelf = 0x06000000;
constexpr std::int32_t kTypeStaticClass = 0x09000000;
constexpr std::int32_t kTypeDll = 0x0A000000;
constexpr std::int32_t kTypeClassMember = 0x15000000;
constexpr std::int32_t kTypeFormControl = 0x16000000;
constexpr std::int32_t kTypeConstant = 0x18000000;
constexpr std::int32_t kTypeFormClass = 0x19000000;
constexpr std::int32_t kTypeLocal = 0x25000000;
constexpr std::int32_t kTypeImageResource = 0x28000000;
constexpr std::int32_t kTypeFormMenu = 0x26000000;
constexpr std::int32_t kTypeStructMember = 0x35000000;
constexpr std::int32_t kTypeSoundResource = 0x38000000;
constexpr std::int32_t kTypeStruct = 0x41000000;
constexpr std::int32_t kTypeDllParameter = 0x45000000;
constexpr std::int32_t kTypeClass = 0x49000000;
constexpr std::int32_t kTypeForm = 0x52000000;

constexpr std::int32_t kMaskType = static_cast<std::int32_t>(0xFF000000u);
constexpr std::int32_t kMaskNum = 0x00FFFFFF;

inline std::int32_t GetType(const std::int32_t id)
{
	return id & kMaskType;
}

inline bool IsLibDataType(const std::int32_t id)
{
	return (id & kMaskType) == 0 && id != 0;
}

}  // namespace epl_system_id

std::string Utf8ToLocalText(const std::string& text);

class ByteWriter {
public:
	void WriteU8(const std::uint8_t value)
	{
		m_bytes.push_back(value);
	}

	void WriteI16(const std::int16_t value)
	{
		WritePod(value);
	}

	void WriteU16(const std::uint16_t value)
	{
		WritePod(value);
	}

	void WriteI32(const std::int32_t value)
	{
		WritePod(value);
	}

	void WriteU32(const std::uint32_t value)
	{
		WritePod(value);
	}

	void WriteI64(const std::int64_t value)
	{
		WritePod(value);
	}

	void WriteDouble(const double value)
	{
		WritePod(value);
	}

	void WriteBool32(const bool value)
	{
		WriteI32(value ? 1 : 0);
	}

	void WriteRaw(const void* data, const size_t size)
	{
		if (size == 0) {
			return;
		}
		const auto* begin = static_cast<const std::uint8_t*>(data);
		m_bytes.insert(m_bytes.end(), begin, begin + static_cast<std::ptrdiff_t>(size));
	}

	void WriteBytes(const std::vector<std::uint8_t>& data)
	{
		if (!data.empty()) {
			m_bytes.insert(m_bytes.end(), data.begin(), data.end());
		}
	}

	void WriteDynamicBytes(const std::vector<std::uint8_t>& data)
	{
		WriteI32(static_cast<std::int32_t>(data.size()));
		WriteBytes(data);
	}

	void WriteDynamicText(const std::string& text)
	{
		WriteI32(static_cast<std::int32_t>(text.size()));
		WriteRaw(text.data(), text.size());
	}

	void WriteStandardText(const std::string& text)
	{
		WriteRaw(text.data(), text.size());
		WriteU8(0);
	}

	void WriteBStr(const std::optional<std::string>& text)
	{
		if (!text.has_value()) {
			WriteI32(0);
			return;
		}
		WriteI32(static_cast<std::int32_t>(text->size() + 1));
		WriteRaw(text->data(), text->size());
		WriteU8(0);
	}

	void WriteCommentBStr(const std::optional<std::string>& comment)
	{
		// IDE 以 BSTR 内容长度区分无注释与空注释。只有终止符（长度 1）
		// 不显示注释；显式空注释须含一个 NUL 内容字节，再追加终止符。
		WriteBStr(comment.has_value() && comment->empty()
			? std::make_optional(std::string(1, '\0')) : comment);
	}

	void WriteTextArray(const std::vector<std::string>& values)
	{
		WriteI16(static_cast<std::int16_t>(values.size()));
		for (const auto& value : values) {
			WriteDynamicText(value);
		}
	}

	size_t position() const
	{
		return m_bytes.size();
	}

	void PatchI32(const size_t offset, const std::int32_t value)
	{
		if (offset + sizeof(value) > m_bytes.size()) {
			return;
		}
		std::memcpy(m_bytes.data() + offset, &value, sizeof(value));
	}

	std::vector<std::uint8_t> TakeBytes()
	{
		return std::move(m_bytes);
	}

	const std::vector<std::uint8_t>& bytes() const
	{
		return m_bytes;
	}

private:
	template <typename T>
	void WritePod(const T value)
	{
		const auto* begin = reinterpret_cast<const std::uint8_t*>(&value);
		m_bytes.insert(m_bytes.end(), begin, begin + sizeof(T));
	}

	std::vector<std::uint8_t> m_bytes;
};

std::string TrimAsciiCopy(std::string text)
{
	size_t begin = 0;
	while (begin < text.size() && static_cast<unsigned char>(text[begin]) <= 0x20) {
		++begin;
	}

	size_t end = text.size();
	while (end > begin && static_cast<unsigned char>(text[end - 1]) <= 0x20) {
		--end;
	}
	return text.substr(begin, end - begin);
}

bool StartsWith(const std::string_view text, const std::string_view prefix)
{
	return text.size() >= prefix.size() && text.substr(0, prefix.size()) == prefix;
}

bool EndsWith(const std::string_view text, const std::string_view suffix)
{
	return text.size() >= suffix.size() &&
		text.substr(text.size() - suffix.size(), suffix.size()) == suffix;
}

bool ReadFileBytes(const std::string& path, std::vector<std::uint8_t>& outBytes)
{
	outBytes.clear();
	std::ifstream in(Utf8PathToPath(path), std::ios::binary);
	if (!in.is_open()) {
		return false;
	}

	in.seekg(0, std::ios::end);
	const std::streamoff size = in.tellg();
	if (size < 0) {
		return false;
	}
	in.seekg(0, std::ios::beg);

	outBytes.resize(static_cast<size_t>(size));
	in.read(reinterpret_cast<char*>(outBytes.data()), size);
	return in.good() || static_cast<size_t>(in.gcount()) == outBytes.size();
}

std::vector<std::string> SplitLines(const std::string& text)
{
	std::vector<std::string> lines;
	size_t start = 0;
	size_t index = 0;
	while (index < text.size()) {
		if (text[index] == '\r' || text[index] == '\n') {
			lines.push_back(text.substr(start, index - start));
			if (text[index] == '\r' && index + 1 < text.size() && text[index + 1] == '\n') {
				++index;
			}
			start = index + 1;
		}
		++index;
	}
	lines.push_back(text.substr(start));
	return lines;
}

std::string RemoveUtf8Bom(const std::string& text)
{
	if (text.size() >= 3 &&
		static_cast<unsigned char>(text[0]) == 0xEF &&
		static_cast<unsigned char>(text[1]) == 0xBB &&
		static_cast<unsigned char>(text[2]) == 0xBF) {
		return text.substr(3);
	}
	return text;
}

std::string ConvertCodePage(
	const std::string& text,
	const UINT fromCodePage,
	const UINT toCodePage,
	const DWORD fromFlags)
{
	if (text.empty() || fromCodePage == toCodePage) {
		return text;
	}

	const int wideLen = MultiByteToWideChar(
		fromCodePage,
		fromFlags,
		text.data(),
		static_cast<int>(text.size()),
		nullptr,
		0);
	if (wideLen <= 0) {
		return text;
	}

	std::wstring wide(static_cast<size_t>(wideLen), L'\0');
	if (MultiByteToWideChar(
		fromCodePage,
		fromFlags,
		text.data(),
		static_cast<int>(text.size()),
		wide.data(),
		wideLen) <= 0) {
		return text;
	}

	const int outLen = WideCharToMultiByte(
		toCodePage,
		0,
		wide.data(),
		wideLen,
		nullptr,
		0,
		nullptr,
		nullptr);
	if (outLen <= 0) {
		return text;
	}

	std::string out(static_cast<size_t>(outLen), '\0');
	if (WideCharToMultiByte(
		toCodePage,
		0,
		wide.data(),
		wideLen,
		out.data(),
		outLen,
		nullptr,
		nullptr) <= 0) {
		return text;
	}

	return out;
}

std::string Utf8ToLocalText(const std::string& text)
{
	return ConvertCodePage(text, CP_UTF8, CP_ACP, MB_ERR_INVALID_CHARS);
}

std::string LocalTextToUtf8(const std::string& text)
{
	return ConvertCodePage(text, CP_ACP, CP_UTF8, 0);
}

std::string NormalizeUtf8OrLocalTextToLocal(const std::string& text)
{
	return Utf8ToLocalText(text);
}

struct DependencyModulePathSelection {
	std::string pathText;
	bool pathIsUtf8 = false;
};

bool TryReadDependencyWorkspaceSourcePath(
	const std::string& localWorkspace,
	std::string& outSourcePath)
{
	outSourcePath.clear();
	if (localWorkspace.empty()) {
		return false;
	}

	const std::filesystem::path workspacePath = Utf8PathToPath(localWorkspace);
	const std::array<std::filesystem::path, 2> candidates = {
		workspacePath / "project" / ".module.json",
		workspacePath / ".module.json",
	};
	for (const auto& candidate : candidates) {
		std::error_code ec;
		if (!std::filesystem::exists(candidate, ec) || ec) {
			continue;
		}

		std::vector<std::uint8_t> bytes;
		if (!ReadFileBytes(PathToUtf8(candidate), bytes)) {
			continue;
		}

		try {
			std::string utf8Text(bytes.begin(), bytes.end());
			utf8Text = RemoveUtf8Bom(std::move(utf8Text));
			const json moduleJson = json::parse(utf8Text);
			std::string sourcePath = moduleJson.value("sourcePath", std::string());
			if (sourcePath.empty()) {
				continue;
			}

			std::filesystem::path resolvedPath = Utf8PathToPath(sourcePath);
			if (resolvedPath.is_relative()) {
				resolvedPath = (workspacePath / resolvedPath).lexically_normal();
				sourcePath = PathToUtf8(resolvedPath);
			}
			outSourcePath = sourcePath;
			return true;
		}
		catch (...) {
		}
	}

	return false;
}

DependencyModulePathSelection SelectPersistedDependencyModulePath(const RestoreDependencyInfo& dependency)
{
	if (dependency.keepOriginalModulePath) {
		return DependencyModulePathSelection{ dependency.path, false };
	}
	if (!dependency.resolvedPath.empty()) {
		return DependencyModulePathSelection{ dependency.resolvedPath, true };
	}

	std::string workspaceSourcePath;
	if (TryReadDependencyWorkspaceSourcePath(dependency.localWorkspace, workspaceSourcePath)) {
		return DependencyModulePathSelection{ std::move(workspaceSourcePath), true };
	}

	return DependencyModulePathSelection{ dependency.path, false };
}

std::string ExtractSupportLibraryTextName(
	const std::string& line,
	const std::string_view prefix)
{
	if (!StartsWith(line, prefix)) {
		return std::string();
	}
	std::string name = TrimAsciiCopy(line.substr(prefix.size()));
	const size_t commaPos = name.find(',');
	if (commaPos != std::string::npos) {
		name = TrimAsciiCopy(name.substr(0, commaPos));
	}
	return name;
}

std::vector<std::string> SplitTopLevelCommaFields(const std::string& text)
{
	std::vector<std::string> fields;
	std::string current;
	bool inQuote = false;
	for (size_t i = 0; i < text.size(); ++i) {
		const char ch = text[i];
		if (ch == '"') {
			inQuote = !inQuote;
			current.push_back(ch);
			continue;
		}
		if (ch == ',' && !inQuote) {
			fields.push_back(TrimAsciiCopy(current));
			current.clear();
			continue;
		}
		current.push_back(ch);
	}
	fields.push_back(TrimAsciiCopy(current));
	return fields;
}

std::string Unquote(const std::string& text)
{
	if (text.size() >= 2 && text.front() == '"' && text.back() == '"') {
		return text.substr(1, text.size() - 2);
	}
	return text;
}

constexpr const char* kTextLiteralLeftQuote = "“";
constexpr const char* kTextLiteralRightQuote = "”";
constexpr const char* kEscapedTextLiteralPrefix = "#e2txt_text#";
constexpr const char* kEscapedLongTextLiteralPrefix = "#e2txt_long_text#";
constexpr const char* kEscapedBodyLinePrefix = "#e2txt_body_line#";

std::string StripExpectedIndent(const std::string& line, const int expectedIndent);

std::string UnescapeTextLiteralPayload(const std::string& text)
{
	return source_text::DecodePayload(text);
}

bool TryParseInt32(const std::string& text, std::int32_t& outValue)
{
	const std::string trimmed = TrimAsciiCopy(text);
	if (trimmed.empty()) {
		return false;
	}
	const char* begin = trimmed.data();
	const char* end = trimmed.data() + trimmed.size();
	const auto [ptr, ec] = std::from_chars(begin, end, outValue);
	return ec == std::errc() && ptr == end;
}

bool TryParseDouble(const std::string& text, double& outValue)
{
	const std::string trimmed = TrimAsciiCopy(text);
	if (trimmed.empty()) {
		return false;
	}

	char* end = nullptr;
	outValue = std::strtod(trimmed.c_str(), &end);
	return end != nullptr && *end == '\0';
}

std::optional<bool> ParseBoolLiteral(const std::string& text)
{
	const std::string trimmed = TrimAsciiCopy(text);
	if (trimmed == "真" || trimmed == "true" || trimmed == "TRUE") {
		return true;
	}
	if (trimmed == "假" || trimmed == "false" || trimmed == "FALSE") {
		return false;
	}
	return std::nullopt;
}

std::string StripWrappedText(const std::string& text, const std::string& left, const std::string& right)
{
	if (text.size() < left.size() + right.size()) {
		return text;
	}
	if (!StartsWith(text, left) || !EndsWith(text, right)) {
		return text;
	}
	return text.substr(left.size(), text.size() - left.size() - right.size());
}

bool TryDecodeDumpTextLiteral(const std::string& valueText, std::string& outRawText, bool& outIsLongText)
{
	outRawText.clear();
	outIsLongText = false;
	if (!StartsWith(valueText, kTextLiteralLeftQuote) || !EndsWith(valueText, kTextLiteralRightQuote)) {
		return false;
	}

	const std::string payload = StripWrappedText(valueText, kTextLiteralLeftQuote, kTextLiteralRightQuote);
	if (StartsWith(payload, kEscapedLongTextLiteralPrefix)) {
		outIsLongText = true;
		outRawText = UnescapeTextLiteralPayload(payload.substr(std::strlen(kEscapedLongTextLiteralPrefix)));
		return true;
	}
	if (StartsWith(payload, kEscapedTextLiteralPrefix)) {
		outRawText = UnescapeTextLiteralPayload(payload.substr(std::strlen(kEscapedTextLiteralPrefix)));
		return true;
	}

	outRawText = payload;
	return true;
}

bool TryDecodeExpressionTextLiteral(const std::string& valueText, std::string& outRawText, bool& outIsLongText)
{
	if (TryDecodeDumpTextLiteral(valueText, outRawText, outIsLongText)) {
		return true;
	}
	outRawText.clear();
	outIsLongText = false;
	if (valueText.size() < 2 || valueText.front() != '"' || valueText.back() != '"') {
		return false;
	}

	const std::string payload = valueText.substr(1, valueText.size() - 2);
	outRawText.reserve(payload.size());
	for (size_t index = 0; index < payload.size(); ++index) {
		if (payload[index] == '"' && index + 1 < payload.size() && payload[index + 1] == '"') {
			outRawText.push_back('"');
			++index;
			continue;
		}
		if (payload[index] == '"') {
			outRawText.clear();
			return false;
		}
		outRawText.push_back(payload[index]);
	}
	return true;
}

// 未解析语句保存的是 IDE 原始文本；目录化文本的转义标记不能成为用户字符串。
std::string DecodeUnexaminedTextLiterals(const std::string& code)
{
	std::string result;
	size_t offset = 0;
	while (offset < code.size()) {
		const size_t begin = code.find(kTextLiteralLeftQuote, offset);
		if (begin == std::string::npos) { result += code.substr(offset); break; }
		const size_t end = code.find(kTextLiteralRightQuote, begin + std::strlen(kTextLiteralLeftQuote));
		if (end == std::string::npos) { result += code.substr(offset); break; }
		const size_t next = end + std::strlen(kTextLiteralRightQuote);
		std::string raw;
		bool isLongText = false;
		result += code.substr(offset, begin - offset);
		if (TryDecodeDumpTextLiteral(code.substr(begin, next - begin), raw, isLongText)) {
			result += std::string(kTextLiteralLeftQuote) + raw + kTextLiteralRightQuote;
		}
		else result += code.substr(begin, next - begin);
		offset = next;
	}
	return result;
}

bool TryDecodeLegacyUnterminatedDumpTextLiteral(const std::string& valueText, std::string& outRawText, bool& outIsLongText)
{
	outRawText.clear();
	outIsLongText = false;
	if (!StartsWith(valueText, kTextLiteralLeftQuote) || EndsWith(valueText, kTextLiteralRightQuote)) {
		return false;
	}

	// 兼容历史导出里少了结尾右引号的占位文本。
	const std::string payload = valueText.substr(std::strlen(kTextLiteralLeftQuote));
	if (StartsWith(payload, kEscapedLongTextLiteralPrefix)) {
		outIsLongText = true;
		outRawText = UnescapeTextLiteralPayload(payload.substr(std::strlen(kEscapedLongTextLiteralPrefix)));
		return true;
	}
	if (StartsWith(payload, kEscapedTextLiteralPrefix)) {
		outRawText = UnescapeTextLiteralPayload(payload.substr(std::strlen(kEscapedTextLiteralPrefix)));
		return true;
	}
	return false;
}

bool TryDecodeEscapedBodyLine(const std::string& text, std::string& outBody)
{
	outBody.clear();

	std::string encodedText;
	bool masked = false;
	if (StartsWith(text, std::string("' ") + kEscapedBodyLinePrefix)) {
		masked = true;
		encodedText = text.substr(2 + std::strlen(kEscapedBodyLinePrefix));
	}
	else if (StartsWith(text, kEscapedBodyLinePrefix)) {
		encodedText = text.substr(std::strlen(kEscapedBodyLinePrefix));
	}
	else {
		return false;
	}

	bool isLongText = false;
	if (!TryDecodeDumpTextLiteral(encodedText, outBody, isLongText)) {
		if (!TryDecodeLegacyUnterminatedDumpTextLiteral(encodedText, outBody, isLongText)) {
			outBody.clear();
			return false;
		}
	}
	if (masked) {
		outBody = "' " + outBody;
	}
	return true;
}

std::string DecodeEscapedBodyLineForIndent(const std::string& line, const int expectedIndent)
{
	const std::string stripped = StripExpectedIndent(line, expectedIndent);
	std::string decodedBody;
	if (!TryDecodeEscapedBodyLine(stripped, decodedBody)) {
		return line;
	}
	return std::string(static_cast<size_t>((std::max)(expectedIndent, 0) * 4), ' ') + decodedBody;
}

std::vector<std::uint8_t> DecodeBase64(const std::string& text)
{
	static constexpr std::array<std::uint8_t, 256> kMap = [] {
		std::array<std::uint8_t, 256> map = {};
		map.fill(0xFFu);
		for (std::uint8_t i = 0; i < 26; ++i) {
			map[static_cast<unsigned char>('A' + i)] = i;
			map[static_cast<unsigned char>('a' + i)] = static_cast<std::uint8_t>(26 + i);
		}
		for (std::uint8_t i = 0; i < 10; ++i) {
			map[static_cast<unsigned char>('0' + i)] = static_cast<std::uint8_t>(52 + i);
		}
		map[static_cast<unsigned char>('+')] = 62;
		map[static_cast<unsigned char>('/')] = 63;
		return map;
	}();

	std::vector<std::uint8_t> out;
	std::array<std::uint8_t, 4> chunk = {};
	int chunkSize = 0;
	int padding = 0;
	for (const unsigned char ch : text) {
		if (std::isspace(ch) != 0) {
			continue;
		}
		if (ch == '=') {
			chunk[chunkSize++] = 0;
			++padding;
		}
		else {
			const std::uint8_t value = kMap[ch];
			if (value == 0xFFu) {
				return {};
			}
			chunk[chunkSize++] = value;
		}

		if (chunkSize == 4) {
			const std::uint32_t bits =
				(static_cast<std::uint32_t>(chunk[0]) << 18) |
				(static_cast<std::uint32_t>(chunk[1]) << 12) |
				(static_cast<std::uint32_t>(chunk[2]) << 6) |
				static_cast<std::uint32_t>(chunk[3]);
			out.push_back(static_cast<std::uint8_t>((bits >> 16) & 0xFFu));
			if (padding < 2) {
				out.push_back(static_cast<std::uint8_t>((bits >> 8) & 0xFFu));
			}
			if (padding == 0) {
				out.push_back(static_cast<std::uint8_t>(bits & 0xFFu));
			}
			chunkSize = 0;
			padding = 0;
		}
	}
	return out;
}

struct DumpBlock {
	enum class Kind {
		Dependencies,
		Page,
		FormXml,
	};

	Kind kind = Kind::Page;
	std::string pageType;
	std::string name;
	std::vector<std::string> lines;
};

bool ParseHeaderValueLine(
	const std::string& line,
	const std::string& key,
	std::string& outValue)
{
	const std::string prefix = key + "=";
	if (!StartsWith(line, prefix)) {
		return false;
	}
	outValue = line.substr(prefix.size());
	return true;
}

std::string ExtractNamedSegment(
	const std::string& text,
	const std::string& key,
	const std::optional<std::string>& nextKey)
{
	const std::string marker = key + "=";
	const size_t begin = text.find(marker);
	if (begin == std::string::npos) {
		return std::string();
	}

	const size_t valueBegin = begin + marker.size();
	size_t valueEnd = text.size();
	if (nextKey.has_value()) {
		const size_t nextPos = text.find(" " + *nextKey + "=", valueBegin);
		if (nextPos != std::string::npos) {
			valueEnd = nextPos;
		}
	}
	return text.substr(valueBegin, valueEnd - valueBegin);
}

bool ParseDumpBlocks(const std::vector<std::string>& lines, std::vector<DumpBlock>& outBlocks, std::string* outError)
{
	outBlocks.clear();
	size_t index = 0;
	while (index < lines.size()) {
		if (lines[index] != "================================================================================") {
			++index;
			continue;
		}
		++index;
		if (index >= lines.size()) {
			break;
		}

		DumpBlock block;
		const std::string& titleLine = lines[index++];
		if (titleLine == "[Dependencies]") {
			block.kind = DumpBlock::Kind::Dependencies;
		}
		else if (StartsWith(titleLine, "[Form XML] ")) {
			block.kind = DumpBlock::Kind::FormXml;
			block.name = titleLine.substr(std::string("[Form XML] ").size());
		}
		else if (!titleLine.empty() && titleLine.front() == '[') {
			const size_t typePos = titleLine.find("] type=");
			const size_t namePos = titleLine.find(" name=");
			if (typePos == std::string::npos || namePos == std::string::npos || namePos <= typePos + 7) {
				if (outError != nullptr) {
					*outError = "dump_page_header_invalid";
				}
				return false;
			}
			block.kind = DumpBlock::Kind::Page;
			block.pageType = titleLine.substr(typePos + 7, namePos - (typePos + 7));
			block.name = titleLine.substr(namePos + 6);
		}
		else {
			if (outError != nullptr) {
				*outError = "dump_block_header_invalid";
			}
			return false;
		}

		if (index < lines.size() && lines[index] == "--------------------------------------------------------------------------------") {
			++index;
		}
		while (index < lines.size() && lines[index] != "================================================================================") {
			block.lines.push_back(lines[index++]);
		}
		outBlocks.push_back(std::move(block));
	}
	return true;
}

bool IsCoreSupportLibraryFileName(const std::string& fileName)
{
	std::filesystem::path path(fileName);
	std::string normalized = TrimAsciiCopy(path.filename().string());
	if (normalized.empty()) {
		normalized = TrimAsciiCopy(fileName);
	}
	std::transform(
		normalized.begin(),
		normalized.end(),
		normalized.begin(),
		[](const unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
	if (normalized == "krnln" || normalized == "krnln.fne") {
		return true;
	}
	const std::filesystem::path normalizedPath(normalized);
	return normalizedPath.stem().string() == "krnln";
}

enum class CoreSupportLibraryIssue {
	NotFound,
	LoadFailed,
	SymbolReadFailed,
};

std::string BuildCoreSupportLibraryWarning(
	const CoreSupportLibraryIssue issue,
	const std::string& fileName,
	const std::string& candidatePath,
	const DWORD errorCode)
{
	const std::string displayName = fileName.empty() ? "krnln.fne" : fileName;
	std::ostringstream stream;
	switch (issue) {
	case CoreSupportLibraryIssue::NotFound:
		stream << Utf8Literal(u8"未找到核心支持库 ") << displayName
			<< Utf8Literal(u8"。它是所有易语言源码都必须引用的核心支持库。当前仍会继续处理，但支持库命令名可能退化为 _Lib0CmdXXX，AI 解读和部分回包场景会受影响。")
			<< Utf8Literal(u8"请检查易语言安装目录及其上级 lib，或注册表 E.Document\\Shell\\Open\\Command。");
		break;
	case CoreSupportLibraryIssue::LoadFailed:
		stream << Utf8Literal(u8"已找到核心支持库 ") << displayName;
		if (!candidatePath.empty()) {
			stream << Utf8Literal(u8"（") << candidatePath << Utf8Literal(u8"）");
		}
		stream << Utf8Literal(u8"，但加载失败");
		if (errorCode != ERROR_SUCCESS) {
			stream << Utf8Literal(u8"，Win32 错误=") << errorCode;
		}
		stream << Utf8Literal(u8"。");
		if (errorCode == ERROR_BAD_EXE_FORMAT) {
			stream << Utf8Literal(u8"这通常表示当前 e-packager 与支持库位数不匹配，例如 x64 的 e-packager 尝试加载 x86 的 krnln.fne。");
		}
		else {
			stream << Utf8Literal(u8"这通常表示文件损坏、依赖缺失，或当前进程无法直接加载该支持库。");
		}
		stream << Utf8Literal(u8"当前仍会继续处理，但支持库命令名可能退化为 _Lib0CmdXXX。");
		break;
	case CoreSupportLibraryIssue::SymbolReadFailed:
		stream << Utf8Literal(u8"已加载核心支持库 ") << displayName;
		if (!candidatePath.empty()) {
			stream << Utf8Literal(u8"（") << candidatePath << Utf8Literal(u8"）");
		}
		stream << Utf8Literal(u8"，但无法读取 GetLibInfo 导出的命令/类型符号。当前仍会继续处理，但支持库命令名可能退化为 _Lib0CmdXXX。");
		break;
	}
	return stream.str();
}

const std::vector<std::pair<std::string, std::int32_t>>& GetBuiltinTypes()
{
	static const std::vector<std::pair<std::string, std::int32_t>> kTypes = {
		{ "通用型", static_cast<std::int32_t>(0x80000000u) },
		{ "字节型", static_cast<std::int32_t>(0x80000101u) },
		{ "短整数型", static_cast<std::int32_t>(0x80000201u) },
		{ "整数型", static_cast<std::int32_t>(0x80000301u) },
		{ "长整数型", static_cast<std::int32_t>(0x80000401u) },
		{ "小数型", static_cast<std::int32_t>(0x80000501u) },
		{ "双精度小数型", static_cast<std::int32_t>(0x80000601u) },
		{ "逻辑型", static_cast<std::int32_t>(0x80000002u) },
		{ "日期时间型", static_cast<std::int32_t>(0x80000003u) },
		{ "文本型", static_cast<std::int32_t>(0x80000004u) },
		{ "字节集", static_cast<std::int32_t>(0x80000005u) },
		{ "子程序指针", static_cast<std::int32_t>(0x80000006u) },
		{ "条件语句型", static_cast<std::int32_t>(0x80000008u) },
		{ "窗口", 65537 },
		{ "菜单", 65539 },
		{ "字体", 65540 },
		{ "编辑框", 65541 },
		{ "图片框", 65542 },
		{ "外形框", 65543 },
		{ "画板", 65544 },
		{ "分组框", 65545 },
		{ "标签", 65546 },
		{ "按钮", 65547 },
		{ "选择框", 65548 },
		{ "单选框", 65549 },
		{ "组合框", 65550 },
		{ "列表框", 65551 },
		{ "选择列表框", 65552 },
		{ "横向滚动条", 65553 },
		{ "纵向滚动条", 65554 },
		{ "进度条", 65555 },
		{ "滑块条", 65556 },
		{ "选择夹", 65557 },
		{ "影像框", 65558 },
		{ "日期框", 65559 },
		{ "月历", 65560 },
		{ "驱动器框", 65561 },
		{ "目录框", 65562 },
		{ "文件框", 65563 },
		{ "颜色选择器", 65564 },
		{ "超级链接框", 65565 },
		{ "调节器", 65566 },
		{ "通用对话框", 65567 },
		{ "时钟", 65568 },
		{ "打印机", 65569 },
		{ "字段信息", 65570 },
		{ "数据报", 65572 },
		{ "客户", 65573 },
		{ "服务器", 65574 },
		{ "端口", 65575 },
		{ "打印设置信息", 65576 },
		{ "表格", 65577 },
		{ "数据源", 65578 },
		{ "通用提供者", 65579 },
		{ "数据库提供者", 65580 },
		{ "图形按钮", 65581 },
		{ "外部数据库", 65582 },
		{ "外部数据提供者", 65583 },
		{ "对象", 65584 },
		{ "变体型", 65585 },
		{ "变体类型", 65586 },
	};
	return kTypes;
}

class IdAllocator {
public:
	std::int32_t Alloc(const std::int32_t typeMask)
	{
		const auto id = typeMask | (++m_next);
		m_observed.insert(id);
		return id;
	}

	void Observe(const std::int32_t id)
	{
		m_next = (std::max)(m_next, id & epl_system_id::kMaskNum);
		m_observed.insert(id);
	}

	bool IsObserved(const std::int32_t id) const { return m_observed.contains(id); }

private:
	std::unordered_set<std::int32_t> m_observed;
	std::int32_t m_next = 0xFFFF;
};

class SectionByteReader {
public:
	explicit SectionByteReader(const std::vector<std::uint8_t>& bytes)
		: m_bytes(bytes)
	{
	}

	bool ReadI32(std::int32_t& value)
	{
		if (m_pos + sizeof(value) > m_bytes.size()) {
			return false;
		}
		std::memcpy(&value, m_bytes.data() + m_pos, sizeof(value));
		m_pos += sizeof(value);
		return true;
	}

	bool ReadI64(std::int64_t& value)
	{
		if (m_pos + sizeof(value) > m_bytes.size()) {
			return false;
		}
		std::memcpy(&value, m_bytes.data() + m_pos, sizeof(value));
		m_pos += sizeof(value);
		return true;
	}

	bool ReadDynamicText(std::string& out)
	{
		std::int32_t size = 0;
		if (!ReadI32(size) || size < 0 || m_pos + static_cast<size_t>(size) > m_bytes.size()) {
			return false;
		}
		out.assign(reinterpret_cast<const char*>(m_bytes.data() + m_pos), static_cast<size_t>(size));
		m_pos += static_cast<size_t>(size);
		return true;
	}

	bool ReadInt32Array(std::vector<std::int32_t>& outValues)
	{
		outValues.clear();
		std::int32_t byteSize = 0;
		if (!ReadI32(byteSize) || byteSize < 0 || (byteSize % 4) != 0) {
			return false;
		}
		outValues.resize(static_cast<size_t>(byteSize / 4));
		for (auto& value : outValues) {
			if (!ReadI32(value)) {
				return false;
			}
		}
		return true;
	}

private:
	const std::vector<std::uint8_t>& m_bytes;
	size_t m_pos = 0;
};

struct OriginalEComDependencyRecord {
	std::string name;
	std::string path;
	RestoreDependencyInfo::FileStamp fileStamp;
	bool reExport = false;
	std::vector<RestoreDependencyInfo::DefinedIdRange> definedIds;
};

bool ParseEComDependencySectionBytes(
	const std::vector<std::uint8_t>& bytes,
	std::vector<OriginalEComDependencyRecord>& outRecords)
{
	outRecords.clear();
	if (bytes.empty()) {
		return true;
	}

	SectionByteReader reader(bytes);
	std::int32_t dependencyCount = 0;
	if (!reader.ReadI32(dependencyCount) || dependencyCount < 0) {
		return false;
	}

	outRecords.reserve(static_cast<size_t>(dependencyCount));
	for (std::int32_t dependencyIndex = 0; dependencyIndex < dependencyCount; ++dependencyIndex) {
		std::int32_t infoVersion = 0;
		OriginalEComDependencyRecord record;
		if (!reader.ReadI32(infoVersion) ||
			infoVersion < 0 ||
			infoVersion > 2 ||
			!reader.ReadI32(record.fileStamp.size) ||
			!reader.ReadI64(record.fileStamp.time)) {
			return false;
		}
		if (infoVersion >= 2) {
			std::int32_t reExportValue = 0;
			if (!reader.ReadI32(reExportValue)) {
				return false;
			}
			record.reExport = reExportValue != 0;
		}
		if (!reader.ReadDynamicText(record.name) || !reader.ReadDynamicText(record.path)) {
			return false;
		}

		std::vector<std::int32_t> starts;
		std::vector<std::int32_t> counts;
		if (!reader.ReadInt32Array(starts) || !reader.ReadInt32Array(counts) || starts.size() != counts.size()) {
			return false;
		}
		record.definedIds.reserve(starts.size());
		for (size_t rangeIndex = 0; rangeIndex < starts.size(); ++rangeIndex) {
			if (counts[rangeIndex] <= 0) {
				continue;
			}
			record.definedIds.push_back(RestoreDependencyInfo::DefinedIdRange{
				starts[rangeIndex],
				counts[rangeIndex],
			});
		}
		outRecords.push_back(std::move(record));
	}
	return true;
}

std::string NormalizeDependencyMatchText(std::string text)
{
	text = TrimAsciiCopy(std::move(text));
	std::replace(text.begin(), text.end(), '/', '\\');
	std::transform(text.begin(), text.end(), text.begin(), [](const unsigned char ch) {
		return static_cast<char>(std::tolower(ch));
	});
	return text;
}

void ApplyNativeDependencyDefinedIds(
	const ProjectBundle& bundle,
	std::vector<RestoreDependencyInfo>& dependencies)
{
	if (bundle.nativeSourceBytes.empty()) {
		return;
	}

	std::vector<NativeDependencySymbolRecord> nativeRecords;
	std::string nativeError;
	if (ExtractNativeDependencySymbols(bundle.nativeSourceBytes, nativeRecords, &nativeError)) {
		std::vector<bool> used(nativeRecords.size(), false);
		for (auto& dependency : dependencies) {
			if (dependency.isSupportLibrary) {
				continue;
			}

			const std::string dependencyName = NormalizeDependencyMatchText(dependency.name);
			const std::string dependencyPath = NormalizeDependencyMatchText(dependency.path);
			size_t matchedIndex = nativeRecords.size();
			for (size_t index = 0; index < nativeRecords.size(); ++index) {
				if (used[index]) {
					continue;
				}
				const std::string recordName = NormalizeDependencyMatchText(nativeRecords[index].name);
				const std::string recordPath = NormalizeDependencyMatchText(nativeRecords[index].path);
				if ((!dependencyPath.empty() && dependencyPath == recordPath) ||
					(!dependencyName.empty() && dependencyName == recordName)) {
					matchedIndex = index;
					break;
				}
			}
			if (matchedIndex == nativeRecords.size()) {
				continue;
			}

			used[matchedIndex] = true;
			if (dependency.definedIds.empty()) {
				dependency.definedIds.reserve(nativeRecords[matchedIndex].definedIds.size());
				for (const auto& range : nativeRecords[matchedIndex].definedIds) {
					if (range.count > 0) {
						dependency.definedIds.push_back(RestoreDependencyInfo::DefinedIdRange{
							range.start,
							range.count,
						});
					}
				}
			}
			dependency.nativeClasses = nativeRecords[matchedIndex].classes;
			dependency.nativeStructs = nativeRecords[matchedIndex].structs;
			dependency.nativeDlls = nativeRecords[matchedIndex].dlls;
			dependency.nativeMethods = nativeRecords[matchedIndex].methods;
			dependency.nativeConstants = nativeRecords[matchedIndex].constants;
			const auto& record = nativeRecords[matchedIndex];
			if (dependency.path == record.path)
				dependency.originalFileStamp = RestoreDependencyInfo::FileStamp{record.fileSize, record.fileTime};
		}
		return;
	}

	std::vector<NativeSectionSnapshot> snapshots;
	std::string ignoredError;
	if (!CaptureNativeSectionSnapshots(bundle.nativeSourceBytes, snapshots, &ignoredError)) {
		return;
	}

	const auto sectionIt = std::find_if(
		snapshots.begin(),
		snapshots.end(),
		[](const NativeSectionSnapshot& snapshot) { return snapshot.key == kSectionEcDependencies; });
	if (sectionIt == snapshots.end()) {
		return;
	}

	std::vector<OriginalEComDependencyRecord> records;
	if (!ParseEComDependencySectionBytes(sectionIt->data, records)) {
		return;
	}

	std::vector<bool> used(records.size(), false);
	for (auto& dependency : dependencies) {
		if (dependency.isSupportLibrary || !dependency.definedIds.empty()) {
			continue;
		}

		const std::string dependencyName = NormalizeDependencyMatchText(dependency.name);
		const std::string dependencyPath = NormalizeDependencyMatchText(dependency.path);
		size_t matchedIndex = records.size();
		for (size_t index = 0; index < records.size(); ++index) {
			if (used[index]) {
				continue;
			}
			const std::string recordName = NormalizeDependencyMatchText(records[index].name);
			const std::string recordPath = NormalizeDependencyMatchText(records[index].path);
			if ((!dependencyPath.empty() && dependencyPath == recordPath) ||
				(!dependencyName.empty() && dependencyName == recordName)) {
				matchedIndex = index;
				break;
			}
		}
		if (matchedIndex == records.size()) {
			continue;
		}

		used[matchedIndex] = true;
		dependency.definedIds = records[matchedIndex].definedIds;
		if (dependency.path == records[matchedIndex].path)
			dependency.originalFileStamp = records[matchedIndex].fileStamp;
	}
}

void AssignDependencyChildIdSpans(std::vector<RestoreDependencyInfo>& dependencies)
{
	struct Span {
		size_t dependencyIndex = 0;
		std::int32_t minTopIdNum = 0;
		std::int32_t maxTopIdNum = 0;
	};

	std::vector<Span> spans;
	for (size_t dependencyIndex = 0; dependencyIndex < dependencies.size(); ++dependencyIndex) {
		auto& dependency = dependencies[dependencyIndex];
		if (dependency.isSupportLibrary || dependency.definedIds.empty()) {
			continue;
		}

		std::int32_t minTopIdNum = (std::numeric_limits<std::int32_t>::max)();
		std::int32_t maxTopIdNum = 0;
		for (const auto& range : dependency.definedIds) {
			if (range.count <= 0) {
				continue;
			}
			const std::int32_t startNum = range.start & epl_system_id::kMaskNum;
			const std::int32_t endNum = startNum + range.count - 1;
			minTopIdNum = (std::min)(minTopIdNum, startNum);
			maxTopIdNum = (std::max)(maxTopIdNum, endNum);
		}
		if (minTopIdNum == (std::numeric_limits<std::int32_t>::max)()) {
			continue;
		}

		spans.push_back(Span{
			dependencyIndex,
			minTopIdNum,
			maxTopIdNum,
		});
	}

	std::sort(
		spans.begin(),
		spans.end(),
		[](const Span& left, const Span& right) {
			return left.minTopIdNum < right.minTopIdNum;
		});

	for (size_t index = 0; index < spans.size(); ++index) {
		auto& dependency = dependencies[spans[index].dependencyIndex];
		dependency.childIdStart = spans[index].maxTopIdNum + 1;
		dependency.childIdEnd = (std::numeric_limits<std::int32_t>::max)();
		if (index + 1 < spans.size() && spans[index + 1].minTopIdNum > dependency.childIdStart) {
			dependency.childIdEnd = spans[index + 1].minTopIdNum - 1;
		}
	}
}

class DependencyImportIdCursor {
public:
	explicit DependencyImportIdCursor(const RestoreDependencyInfo& dependency)
		: m_childNext(dependency.childIdStart)
		, m_childEnd(dependency.childIdEnd)
	{
		for (const auto& range : dependency.definedIds) {
			if (range.count <= 0) {
				continue;
			}
			m_hasOriginalRanges = true;
			auto& cursor = m_cursors[NormalizeTopLevelRangeType(epl_system_id::GetType(range.start))];
			cursor.ranges.push_back(range);
		}

		// 外部模块的匿名/新增声明不能先占用随后要恢复的原生符号编号。
		const auto reserveTop = [&](const std::int32_t id) {
			m_reservedTopLevelSlots.insert(BuildUsedTopLevelKey(epl_system_id::GetType(id), id));
		};
		for (const auto& item : dependency.nativeClasses) reserveTop(item.id);
		for (const auto& item : dependency.nativeStructs) {
			reserveTop(item.id);
			for (const auto id : item.memberIds) m_reservedChildIds.insert(id);
		}
		for (const auto& item : dependency.nativeMethods) {
			reserveTop(item.id);
			for (const auto id : item.paramIds) m_reservedChildIds.insert(id);
		}

		for (auto& [type, cursor] : m_cursors) {
			std::sort(
				cursor.ranges.begin(),
				cursor.ranges.end(),
				[](const RestoreDependencyInfo::DefinedIdRange& left, const RestoreDependencyInfo::DefinedIdRange& right) {
					return (left.start & epl_system_id::kMaskNum) < (right.start & epl_system_id::kMaskNum);
				});
		}
	}

	bool HasOriginalRanges() const
	{
		return m_hasOriginalRanges;
	}

	bool HasAvailable(const std::int32_t typeMask) const
	{
		const auto it = m_cursors.find(typeMask);
		if (it == m_cursors.end()) {
			return false;
		}
		const auto& cursor = it->second;
		if (cursor.rangeIndex >= cursor.ranges.size()) {
			return false;
		}
		return cursor.offset < cursor.ranges[cursor.rangeIndex].count;
	}

	void ObserveAll(IdAllocator& allocator) const
	{
		for (const auto& [type, cursor] : m_cursors) {
			for (const auto& range : cursor.ranges) {
				const std::int32_t endNum = (range.start & epl_system_id::kMaskNum) + range.count - 1;
				allocator.Observe(type | endNum);
			}
		}
	}

	std::int32_t AllocTopLevel(IdAllocator& allocator, const std::int32_t typeMask)
	{
		auto it = m_cursors.find(NormalizeTopLevelRangeType(typeMask));
		if (it != m_cursors.end()) {
			auto& cursor = it->second;
			while (cursor.rangeIndex < cursor.ranges.size()) {
				const auto& range = cursor.ranges[cursor.rangeIndex];
				if (cursor.offset < range.count) {
					const std::int32_t idNum = (range.start & epl_system_id::kMaskNum) + cursor.offset;
					++cursor.offset;
					const std::int32_t id = typeMask | idNum;
					if (!m_reservedTopLevelSlots.contains(BuildUsedTopLevelKey(typeMask, id)) && MarkTopLevelUsed(typeMask, id)) {
						return id;
					}
					continue;
				}
				++cursor.rangeIndex;
				cursor.offset = 0;
			}
		}
		return allocator.Alloc(typeMask);
	}

	std::int32_t AllocTopLevel(IdAllocator& allocator, const std::int32_t typeMask, const std::int32_t preferredId)
	{
		// 模块源文件的编号只在其自己的工程内有效。只有宿主已经导入的范围
		// 才能复用；两个独立生成的新模块通常从同一个编号起算。
		if (m_hasOriginalRanges && (preferredId & epl_system_id::kMaskType) == typeMask &&
			IsInTopLevelRange(typeMask, preferredId) &&
			MarkTopLevelUsed(typeMask, preferredId)) {
			allocator.Observe(preferredId);
			return preferredId;
		}
		return AllocTopLevel(allocator, typeMask);
	}

	std::int32_t AllocChild(IdAllocator& allocator, const std::int32_t typeMask)
	{
		while (m_hasOriginalRanges && m_childNext > 0 && m_childNext <= m_childEnd) {
			const std::int32_t id = typeMask | m_childNext;
			++m_childNext;
			if (m_reservedChildIds.contains(id) || allocator.IsObserved(id)) continue;
			allocator.Observe(id);
			return id;
		}
		return allocator.Alloc(typeMask);
	}

	std::int32_t AllocChild(IdAllocator& allocator, const std::int32_t typeMask, const std::int32_t preferredId)
	{
		if (m_hasOriginalRanges && (preferredId & epl_system_id::kMaskType) == typeMask) {
			allocator.Observe(preferredId);
			return preferredId;
		}
		return AllocChild(allocator, typeMask);
	}

private:
	struct Cursor {
		std::vector<RestoreDependencyInfo::DefinedIdRange> ranges;
		size_t rangeIndex = 0;
		std::int32_t offset = 0;
	};

	bool IsInTopLevelRange(const std::int32_t typeMask, const std::int32_t id) const
	{
		const auto it = m_cursors.find(NormalizeTopLevelRangeType(typeMask));
		if (it == m_cursors.end()) {
			return false;
		}

		const auto& cursor = it->second;
		const std::int32_t idNum = id & epl_system_id::kMaskNum;
		for (const auto& range : cursor.ranges) {
			const std::int32_t startNum = range.start & epl_system_id::kMaskNum;
			const std::int32_t endNum = startNum + range.count - 1;
			if (range.count > 0 && idNum >= startNum && idNum <= endNum) {
				return true;
			}
		}
		return false;
	}

	static std::int32_t NormalizeTopLevelRangeType(const std::int32_t typeMask)
	{
		if (typeMask == epl_system_id::kTypeClass ||
			typeMask == epl_system_id::kTypeStaticClass ||
			typeMask == epl_system_id::kTypeFormClass) {
			return epl_system_id::kTypeClass;
		}
		return typeMask;
	}

	static std::int64_t BuildUsedTopLevelKey(const std::int32_t typeMask, const std::int32_t id)
	{
		const std::uint32_t normalizedType =
			static_cast<std::uint32_t>(NormalizeTopLevelRangeType(typeMask));
		const std::uint32_t idNum = static_cast<std::uint32_t>(id & epl_system_id::kMaskNum);
		return (static_cast<std::int64_t>(normalizedType) << 32) | idNum;
	}

	bool MarkTopLevelUsed(const std::int32_t typeMask, const std::int32_t id)
	{
		return m_usedTopLevelSlots.insert(BuildUsedTopLevelKey(typeMask, id)).second;
	}

	bool m_hasOriginalRanges = false;
	std::int32_t m_childNext = 0;
	std::int32_t m_childEnd = 0;
	std::unordered_map<std::int32_t, Cursor> m_cursors;
	std::unordered_set<std::int64_t> m_usedTopLevelSlots;
	std::unordered_set<std::int64_t> m_reservedTopLevelSlots;
	std::unordered_set<std::int32_t> m_reservedChildIds;
};

struct SupportLibraryCommandInfo {
	std::int16_t libraryId = 0;
	std::int32_t commandId = 0;
	std::int32_t returnType = 0;
	std::string returnTypeName;
};

struct SupportLibraryConstantInfo {
	std::int16_t libraryId = 0;
	std::int32_t constantId = 0;
};

struct SupportLibraryTypeInfo {
	std::int32_t typeId = 0;
	bool isEnumeration = false;
	bool isTabControl = false;
	bool sharesWindowMethods = false;
	std::unordered_map<std::string, SupportLibraryCommandInfo> methodsByName;
	struct Member {
		std::int32_t id = 0;
		std::int32_t typeId = 0;
		std::string typeName;
	};
	std::unordered_map<std::string, Member> membersByName;
};

struct SupportLibraryTextTypeInfo {
	std::string name;
	bool isTabControl = false;
	bool isEnumeration = false;
	std::vector<std::string> methodNames;
	std::unordered_map<std::string, std::int32_t> methodIndexes;
	std::unordered_map<std::string, std::string> methodSignatures;
	std::vector<std::pair<std::string, std::string>> members;
	bool sharesWindowMethods = false;
};

class TypeResolver {
public:
	TypeResolver(const std::string& sourcePath, const std::vector<RestoreDependencyInfo>& dependencies)
		: m_sourcePath(sourcePath)
	{
		for (const auto& [name, value] : GetBuiltinTypes()) {
			m_builtinTypes.emplace(name, value);
		}

		int supportIndex = 1;
		for (const auto& dependency : dependencies) {
			if (!dependency.isSupportLibrary) {
				continue;
			}
			m_supportLibraryOrder.push_back(&dependency);
			LoadSupportLibrary(dependency, supportIndex++);
		}
		RegisterBuiltinSupportCommands();
	}

	BindingCandidates supportCommands, supportConstants, types;
	std::unordered_map<std::int32_t, BindingCandidates> supportMembers;

	void RegisterUserType(const std::string& name, const std::int32_t typeId)
	{
		const std::string key = NormalizeTypeName(name);
		if (!key.empty()) {
			m_userTypes[key] = typeId;
			types.Add(key, {-2, typeId});
		}
	}

	void RegisterPlaceholderType(const std::string& name, const std::int32_t typeId)
	{
		RegisterUserType(name, typeId);
		m_placeholderTypeNames.insert(NormalizeTypeName(name));
	}

	void ClearPlaceholderType(const std::string& name)
	{
		const std::string key = NormalizeTypeName(name);
		if (!key.empty()) {
			m_placeholderTypeNames.erase(key);
		}
	}

	bool IsPlaceholderType(const std::string& name) const
	{
		return m_placeholderTypeNames.contains(NormalizeTypeName(name));
	}

	std::int32_t ResolveTypeId(const std::string& rawTypeName) const
	{
		const std::string typeName = NormalizeTypeName(rawTypeName);
		if (typeName.empty()) {
			return 0;
		}
		if (const auto it = m_userTypes.find(typeName); it != m_userTypes.end()) {
			return it->second;
		}
		if (const auto it = m_builtinTypes.find(typeName); it != m_builtinTypes.end()) {
			return it->second;
		}
		if (const auto it = m_supportTypes.find(typeName); it != m_supportTypes.end()) {
			return it->second.typeId;
		}
		return 0;
	}

	bool IsTabControlType(const std::int32_t typeId) const
	{
		if (typeId == 65557) {
			return true;
		}
		for (const auto& [_, info] : m_supportTypes) {
			if (info.typeId == typeId) {
				return info.isTabControl;
			}
		}
		return false;
	}

	bool TryResolveSupportCommand(const std::string& rawCommandName, SupportLibraryCommandInfo& outInfo) const
	{
		const std::string commandName = NormalizeTypeName(rawCommandName);
		const auto it = m_supportCommands.find(commandName);
		if (it != m_supportCommands.end()) outInfo = it->second;
		else {
			// 拆包的显式库限定命令可以没有对象接收者；只接受唯一的原生命令身份。
			const auto member = m_qualifiedSupportMemberCommands.find(commandName);
			if (member == m_qualifiedSupportMemberCommands.end()) { outInfo = {}; return false; }
			outInfo = member->second;
		}
		if (outInfo.returnType == 0) outInfo.returnType = ResolveTypeId(outInfo.returnTypeName);
		return true;
	}

	bool TryResolveSupportConstant(const std::string& rawConstantName, SupportLibraryConstantInfo& outInfo) const
	{
		const std::string constantName = NormalizeTypeName(rawConstantName);
		const auto it = m_supportConstants.find(constantName);
		if (it == m_supportConstants.end()) {
			outInfo = {};
			return false;
		}
		outInfo = it->second;
		return true;
	}

	bool TryResolveSupportTypeMethod(
		const std::int32_t typeId,
		const std::string& rawMethodName,
		SupportLibraryCommandInfo& outInfo) const
	{
		const std::string methodName = NormalizeTypeName(rawMethodName);
		if (methodName.empty()) {
			outInfo = {};
			return false;
		}
		if (typeId == 65537 && methodName == NormalizeTypeName("取窗口句柄")) {
			outInfo = SupportLibraryCommandInfo{ 0, 215 };
			return true;
		}
		for (const auto& [_, info] : m_supportTypes) {
			if (info.typeId != typeId) {
				continue;
			}
			const auto methodIt = info.methodsByName.find(methodName);
			if (methodIt == info.methodsByName.end()) {
				if (info.sharesWindowMethods && typeId != 65537) {
					return TryResolveSupportTypeMethod(65537, rawMethodName, outInfo);
				}
				break;
			}
			outInfo = methodIt->second;
			if (outInfo.returnType == 0) outInfo.returnType = ResolveTypeId(outInfo.returnTypeName);
			return true;
		}
		outInfo = {};
		return false;
	}

	bool TryResolveSupportTypeMember(const std::int32_t typeId, const std::string& name,
		SupportLibraryTypeInfo::Member& outMember) const
	{
		for (const auto& [_, info] : m_supportTypes) {
			if (info.typeId != typeId) {
				continue;
			}
			const auto it = info.membersByName.find(NormalizeTypeName(name));
			if (it == info.membersByName.end()) {
				return false;
			}
			outMember = it->second;
			if (outMember.typeId == 0) {
				outMember.typeId = ResolveTypeId(outMember.typeName);
			}
			return true;
		}
		return false;
	}

	bool IsEnumeration(const std::int32_t typeId) const
	{
		for (const auto& [_, info] : m_supportTypes) {
			if (info.typeId == typeId) return info.isEnumeration;
		}
		return false;
	}

	static std::string NormalizeTypeName(std::string value)
	{
		value = TrimAsciiCopy(std::move(value));
		if (value.size() >= 2 && value.front() == '<' && value.back() == '>') {
			value = TrimAsciiCopy(value.substr(1, value.size() - 2));
		}
		return value;
	}

private:
	void RegisterQualifiedSupportMemberCommand(const std::string& library, const std::string& name,
		const SupportLibraryCommandInfo& command)
	{
		const std::string key = library + "::" + name;
		if (name.empty() || m_ambiguousSupportMemberCommands.contains(key)) return;
		const auto [it, inserted] = m_qualifiedSupportMemberCommands.emplace(key, command);
		if (!inserted && (it->second.libraryId != command.libraryId || it->second.commandId != command.commandId)) {
			m_qualifiedSupportMemberCommands.erase(it);
			m_ambiguousSupportMemberCommands.insert(key);
		}
	}

	std::filesystem::path ResolveSupportLibraryWorkspacePath(const std::string& localWorkspace) const
	{
		if (localWorkspace.empty()) {
			return {};
		}
		std::filesystem::path workspacePath = Utf8PathToPath(localWorkspace);
		std::vector<std::filesystem::path> candidates;
		if (workspacePath.is_absolute()) {
			candidates.push_back(workspacePath);
		}
		else {
			if (!m_sourcePath.empty()) {
				candidates.push_back((Utf8PathToPath(m_sourcePath).parent_path() / workspacePath).lexically_normal());
			}
			std::error_code ec;
			candidates.push_back((std::filesystem::current_path(ec) / workspacePath).lexically_normal());
		}

		for (const auto& candidate : candidates) {
			std::error_code ec;
			if (std::filesystem::exists(candidate, ec)) {
				return candidate;
			}
		}
		return {};
	}

	bool LoadSupportLibraryTextWorkspace(const RestoreDependencyInfo& dependency, const int supportIndex)
	{
		const std::filesystem::path workspacePath = ResolveSupportLibraryWorkspacePath(dependency.localWorkspace);
		if (workspacePath.empty()) {
			return false;
		}

		std::vector<std::uint8_t> bytes;
		if (!ReadFileBytes(PathToUtf8(workspacePath), bytes)) {
			return false;
		}

		const std::string localText = Utf8ToLocalText(
			RemoveUtf8Bom(std::string(bytes.begin(), bytes.end())));
		if (localText.empty()) {
			return false;
		}

		enum class Section {
			None,
			Commands,
			Types,
			Constants,
		};

		Section section = Section::None;
		struct TextCommandInfo {
			std::string name;
			bool memberOnly = false;
			bool hidden = false;
			std::string returnTypeName;
		};
		std::vector<TextCommandInfo> commands;
		std::unordered_map<std::string, std::vector<std::int32_t>> commandIndexesBySignature;
		std::vector<std::string> constantNames;
		std::vector<SupportLibraryTextTypeInfo> typeInfos;
		SupportLibraryTextTypeInfo* currentType = nullptr;

		for (const std::string& rawLine : SplitLines(localText)) {
			const std::string line = TrimAsciiCopy(rawLine);
			if (line.empty()) {
				continue;
			}
			if (line == "[命令]") {
				section = Section::Commands;
				currentType = nullptr;
				continue;
			}
			if (line == "[数据类型]") {
				section = Section::Types;
				currentType = nullptr;
				continue;
			}
			if (line == "[常量]") {
				section = Section::Constants;
				currentType = nullptr;
				continue;
			}
			if (StartsWith(line, "[")) {
				section = Section::None;
				currentType = nullptr;
				continue;
			}

			if (section == Section::Commands) {
				std::string name = ExtractSupportLibraryTextName(line, ".命令 ");
				if (!name.empty()) {
					TextCommandInfo command{
						.name = std::move(name),
						.memberOnly = line.find("分类=成员命令") != std::string::npos,
						.hidden = line.find("隐藏") != std::string::npos,
					};
					for (const auto& field : SplitTopLevelCommaFields(line)) {
						const std::string value = TrimAsciiCopy(field);
						if (StartsWith(value, "返回值=")) command.returnTypeName = value.substr(std::strlen("返回值="));
						// 导出时跳过了损坏条目，后续命令仍使用库中登记的编号。
						std::int32_t index = -1;
						if (StartsWith(value, "命令索引=") &&
							TryParseInt32(value.substr(std::strlen("命令索引=")), index) &&
							index >= 0 && index < 16384 && static_cast<size_t>(index) > commands.size()) {
							commands.resize(static_cast<size_t>(index));
						}
					}
					commandIndexesBySignature[line.substr(std::strlen(".命令 "))].push_back(
						static_cast<std::int32_t>(commands.size()));
					commands.push_back(std::move(command));
				}
				continue;
			}

			if (section == Section::Types) {
				if (std::string typeName = ExtractSupportLibraryTextName(line, ".数据类型 "); !typeName.empty()) {
					typeInfos.push_back(SupportLibraryTextTypeInfo{ .name = std::move(typeName) });
					currentType = &typeInfos.back();
					currentType->isTabControl = line.find("Tab组件") != std::string::npos;
					currentType->isEnumeration = line.find("类型=枚举") != std::string::npos;
					currentType->sharesWindowMethods = line.find("类型=窗口组件") != std::string::npos;
					continue;
				}
				if (currentType != nullptr) {
					if (StartsWith(line, ".成员 ")) {
						const auto fields = SplitTopLevelCommaFields(line.substr(std::strlen(".成员 ")));
						if (fields.size() >= 2) {
							std::string typeName = TrimAsciiCopy(fields[1]);
							if (typeName.ends_with("[]")) {
								typeName.resize(typeName.size() - 2);
							}
							currentType->members.emplace_back(TrimAsciiCopy(fields[0]), std::move(typeName));
						}
					}
					std::string methodName = ExtractSupportLibraryTextName(line, ".成员命令 ");
					if (methodName.empty()) {
						methodName = ExtractSupportLibraryTextName(line, ".方法 ");
					}
					if (!methodName.empty()) {
						currentType->methodSignatures.insert_or_assign(NormalizeTypeName(methodName),
							line.substr(line.find(' ') + 1));
						for (const auto& field : SplitTopLevelCommaFields(line)) {
							const std::string value = TrimAsciiCopy(field);
							std::int32_t commandIndex = -1;
							if (StartsWith(value, "命令索引=") &&
								TryParseInt32(value.substr(std::strlen("命令索引=")), commandIndex) && commandIndex >= 0) {
								currentType->methodIndexes.insert_or_assign(NormalizeTypeName(methodName), commandIndex);
							}
						}
						currentType->methodNames.push_back(std::move(methodName));
					}
				}
				continue;
			}

			if (section == Section::Constants) {
				std::string name = ExtractSupportLibraryTextName(line, ".常量 ");
				if (!name.empty()) {
					constantNames.push_back(std::move(name));
				}
			}
		}

		if (commands.empty() && constantNames.empty() && typeInfos.empty()) {
			return false;
		}

		const auto libraryId = static_cast<std::int16_t>(supportIndex - 1);
		for (size_t index = 0; index < commands.size(); ++index) {
			const std::string normalizedName = NormalizeTypeName(commands[index].name);
			if (normalizedName.empty()) {
				continue;
			}
			const auto commandIndex = static_cast<std::int32_t>(index);
			if (commands[index].memberOnly) {
				RegisterQualifiedSupportMemberCommand(dependency.fileName, normalizedName,
					SupportLibraryCommandInfo{ libraryId, commandIndex, 0, commands[index].returnTypeName });
			}
			if (!commands[index].memberOnly) {
				// 同名成员命令不能覆盖先加载支持库中的全局命令。
				const SupportLibraryCommandInfo command{ libraryId, commandIndex, 0, commands[index].returnTypeName };
				supportCommands.Add(normalizedName, {libraryId, commandIndex, command.returnType});
				m_supportCommands.insert_or_assign(dependency.fileName + "::" + normalizedName, command);
				if (!commands[index].hidden && m_hiddenSupportCommands.erase(normalizedName))
					m_supportCommands.insert_or_assign(normalizedName, command);
				else if (m_supportCommands.emplace(normalizedName, command).second && commands[index].hidden)
					m_hiddenSupportCommands.insert(normalizedName);
			}
		}

		for (size_t index = 0; index < constantNames.size(); ++index) {
			const std::string normalizedName = NormalizeTypeName(constantNames[index]);
			if (normalizedName.empty()) {
				continue;
			}
			supportConstants.Add(normalizedName, {libraryId, static_cast<std::int32_t>(index)});
			m_supportConstants.insert_or_assign(
				normalizedName,
				SupportLibraryConstantInfo{ libraryId, static_cast<std::int32_t>(index) });
		}

		for (size_t index = 0; index < typeInfos.size(); ++index) {
			const std::string normalizedTypeName = NormalizeTypeName(typeInfos[index].name);
			if (normalizedTypeName.empty()) {
				continue;
			}
			SupportLibraryTypeInfo info;
			info.typeId = (supportIndex << 16) | static_cast<std::int32_t>(index + 1);
			info.sharesWindowMethods = typeInfos[index].sharesWindowMethods;
			info.isEnumeration = typeInfos[index].isEnumeration;
			info.isTabControl = typeInfos[index].isTabControl;
			for (size_t memberIndex = 0; memberIndex < typeInfos[index].members.size(); ++memberIndex) {
				const auto& [name, typeName] = typeInfos[index].members[memberIndex];
				supportMembers[info.typeId].Add(NormalizeTypeName(name),
					{libraryId, static_cast<std::int32_t>(memberIndex + 1)});
				info.membersByName.insert_or_assign(NormalizeTypeName(name),
					SupportLibraryTypeInfo::Member{ static_cast<std::int32_t>(memberIndex + 1), 0, typeName });
			}
			for (const std::string& rawMethodName : typeInfos[index].methodNames) {
				const std::string normalizedMethodName = NormalizeTypeName(rawMethodName);
				if (normalizedMethodName.empty()) {
					continue;
				}
				const auto explicitIndex = typeInfos[index].methodIndexes.find(normalizedMethodName);
				const auto signature = typeInfos[index].methodSignatures.find(normalizedMethodName);
				const auto matching = signature != typeInfos[index].methodSignatures.end()
					? commandIndexesBySignature.find(signature->second) : commandIndexesBySignature.end();
				// 旧导出文本仅在完整签名唯一时可定位，不能按同名命令的最后一项猜测。
				const auto commandIndex = explicitIndex != typeInfos[index].methodIndexes.end()
					? explicitIndex->second : (matching != commandIndexesBySignature.end() && matching->second.size() == 1
						? matching->second.front() : -1);
				if (commandIndex >= 0 && static_cast<size_t>(commandIndex) < commands.size()) {
					info.methodsByName.insert_or_assign(
						normalizedMethodName,
						SupportLibraryCommandInfo{ libraryId, commandIndex, 0, commands[commandIndex].returnTypeName });
					info.methodsByName.insert_or_assign(dependency.fileName + "::" + normalizedMethodName,
						info.methodsByName.at(normalizedMethodName));
				}
			}
			types.Add(normalizedTypeName, {-2, info.typeId});
			m_supportTypes.insert_or_assign(dependency.fileName + "::" + normalizedTypeName, info);
			m_supportTypes.insert_or_assign(normalizedTypeName, std::move(info));
		}

		return true;
	}

	void RegisterBuiltinSupportCommands()
	{
		const auto addCoreCommand = [this](const char* name, const std::int32_t commandId) {
			m_supportCommands.emplace(NormalizeTypeName(name), SupportLibraryCommandInfo{ 0, commandId });
		};
		const auto addCoreConstant = [this](const char* name, const std::int32_t constantId) {
			m_supportConstants.emplace(NormalizeTypeName(name), SupportLibraryConstantInfo{ 0, constantId });
		};

		// 核心支持库的基础命令在 x64 进程无法加载 x86 krnln.fne 时仍需要可回包。
		addCoreCommand("到循环尾", 11);
		addCoreCommand("跳出循环", 12);
		addCoreCommand("返回", 13);
		addCoreCommand("结束", 14);
		addCoreCommand("取运行目录", 65);
		addCoreConstant("引号", 0);
		addCoreConstant("左引号", 1);
		addCoreConstant("右引号", 2);
		addCoreConstant("换行符", 3);
	}


	void LoadSupportLibrary(const RestoreDependencyInfo& dependency, const int supportIndex)
	{
		const auto candidates = e_language_environment::BuildSupportLibraryCandidates(
			Utf8PathToPath(m_sourcePath), std::filesystem::path(dependency.fileName), {}, false,
			Utf8PathToPath(dependency.resolvedPath));
		runtime_logger::LogLibrarySearch("restore", LocalTextToUtf8(dependency.fileName), Utf8PathToPath(m_sourcePath), candidates);
		support_library_public_info::LibraryMetadata metadata;
		bool loaded = false, candidateExists = false;
		std::string lastCandidatePath, error;
		for (const auto& path : candidates) {
			std::error_code ec;
			if (!std::filesystem::is_regular_file(path, ec)) continue;
			candidateExists = true;
			lastCandidatePath = PathToUtf8(path);
			if (support_library_public_info::LoadSupportLibraryMetadata(path, metadata, error)) { loaded = true; break; }
		}
		if (!loaded) {
			if (!candidateExists) {
				runtime_logger::Write(runtime_logger::Level::Warning,
					"support_library_not_found: context=restore, name=" + LocalTextToUtf8(dependency.fileName));
			}
			if (LoadSupportLibraryTextWorkspace(dependency, supportIndex)) {
				runtime_logger::Write(runtime_logger::Level::Info,
					"support_library_text_metadata_loaded: name=" + LocalTextToUtf8(dependency.fileName) +
					", workspace=" + LocalTextToUtf8(dependency.localWorkspace));
				return;
			}
			if (IsCoreSupportLibraryFileName(dependency.fileName)) AddRuntimeWarning(BuildCoreSupportLibraryWarning(
				candidateExists ? CoreSupportLibraryIssue::LoadFailed : CoreSupportLibraryIssue::NotFound,
				dependency.fileName, lastCandidatePath, GetLastError()));
			return;
		}
		// 解码与语义回包共用接口元数据，避免两套原生解析逻辑产生差异。
		const auto resolveType = [supportIndex](const std::uint32_t rawType) {
			const auto type = rawType & ~DT_IS_ARY;
			return static_cast<std::int32_t>((type > 0 && (type & 0xFFFF0000u) == 0) ? (supportIndex << 16) | type : type);
		};
		const auto libraryId = static_cast<std::int16_t>(supportIndex - 1);
		for (const auto& type : metadata.dataTypes) {
			SupportLibraryTypeInfo info;
			info.typeId = (supportIndex << 16) | static_cast<int>(type.index + 1);
			info.isEnumeration = (type.state & LDT_ENUM) != 0;
			info.isTabControl = (type.state & LDT_IS_TAB_UNIT) != 0;
			info.sharesWindowMethods = (type.state & LDT_WIN_UNIT) != 0;
			if (!type.propertyNames.empty()) {
				for (size_t i = 0; i < type.propertyNames.size(); ++i) {
					SupportLibraryTypeInfo::Member member;
					member.id = static_cast<std::int32_t>(i + 1);
					if (i < type.propertyTypes.size()) member.typeName = support_library_public_info::GetPropertyDataTypeName(type.propertyTypes[i]);
					supportMembers[info.typeId].Add(NormalizeTypeName(type.propertyNames[i]), {libraryId, member.id, member.typeId});
					info.membersByName.insert_or_assign(NormalizeTypeName(type.propertyNames[i]), member);
				}
			} else {
				for (size_t i = 0; i < type.elements.size(); ++i) {
					SupportLibraryTypeInfo::Member member;
					member.id = static_cast<std::int32_t>(i + 1);
					member.typeId = resolveType(type.elements[i].dataType);
					supportMembers[info.typeId].Add(NormalizeTypeName(type.elements[i].name), {libraryId, member.id, member.typeId});
					info.membersByName.insert_or_assign(NormalizeTypeName(type.elements[i].name), member);
				}
			}
			for (const auto index : type.commandIndexes) {
				if (index >= metadata.commands.size()) continue;
				const auto& command = metadata.commands[index];
				const auto name = NormalizeTypeName(command.name);
				if (name.empty()) continue;
				const SupportLibraryCommandInfo symbol{ libraryId, static_cast<std::int32_t>(command.index), resolveType(command.returnType) };
				info.methodsByName.insert_or_assign(name, symbol);
				info.methodsByName.insert_or_assign(dependency.fileName + "::" + name, symbol);
			}
			const auto name = NormalizeTypeName(type.name);
			if (!name.empty()) {
				types.Add(name, {-2, info.typeId});
				m_supportTypes.insert_or_assign(dependency.fileName + "::" + name, info);
				m_supportTypes.insert_or_assign(name, info);
			}
		}
		for (const auto& command : metadata.commands) {
			const auto name = NormalizeTypeName(command.name);
			if (name.empty()) continue;
			const SupportLibraryCommandInfo symbol{ libraryId, static_cast<std::int32_t>(command.index), resolveType(command.returnType) };
			if (command.category == -1) { RegisterQualifiedSupportMemberCommand(dependency.fileName, name, symbol); continue; }
			supportCommands.Add(name, {libraryId, symbol.commandId, symbol.returnType});
			m_supportCommands.insert_or_assign(dependency.fileName + "::" + name, symbol);
			const bool hidden = (command.state & CT_IS_HIDED) != 0;
			if (!hidden && m_hiddenSupportCommands.erase(name)) m_supportCommands.insert_or_assign(name, symbol);
			else if (m_supportCommands.emplace(name, symbol).second && hidden) m_hiddenSupportCommands.insert(name);
		}
		for (const auto& constant : metadata.constants) {
			const auto name = NormalizeTypeName(constant.name);
			supportConstants.Add(name, {libraryId, static_cast<std::int32_t>(constant.index)});
			if (!name.empty()) m_supportConstants.insert_or_assign(name, SupportLibraryConstantInfo{ libraryId, static_cast<std::int32_t>(constant.index) });
		}
	}

	std::string m_sourcePath;
	std::unordered_map<std::string, std::int32_t> m_builtinTypes;
	std::unordered_map<std::string, std::int32_t> m_userTypes;
	std::unordered_map<std::string, SupportLibraryTypeInfo> m_supportTypes;
	std::unordered_set<std::string> m_hiddenSupportCommands;
	std::unordered_map<std::string, SupportLibraryCommandInfo> m_supportCommands;
	std::unordered_map<std::string, SupportLibraryCommandInfo> m_qualifiedSupportMemberCommands;
	std::unordered_set<std::string> m_ambiguousSupportMemberCommands;
	std::unordered_map<std::string, SupportLibraryConstantInfo> m_supportConstants;
	std::unordered_set<std::string> m_placeholderTypeNames;
	std::vector<const RestoreDependencyInfo*> m_supportLibraryOrder;
};

std::optional<std::pair<std::string, std::optional<std::string>>> SplitFixedCodeComment(const std::string& text)
{
	bool asciiQuote = false;
	bool chineseQuote = false;
	for (size_t pos = 0; pos < text.size();) {
		const char* current = text.c_str() + pos;
		const size_t length = (std::min)(text.size() - pos,
			static_cast<size_t>(CharNextExA(CP_ACP, current, 0) - current));
		const std::string_view token(current, length);
		if (!asciiQuote && !chineseQuote && token == "'") {
			size_t commentBegin = pos + 1;
			if (commentBegin < text.size() && text[commentBegin] == ' ') ++commentBegin;
			return std::make_pair(TrimAsciiCopy(text.substr(0, pos)), text.substr(commentBegin));
		}
		if (!chineseQuote && token == "\"") asciiQuote = !asciiQuote;
		else if (!asciiQuote && token == "“") chineseQuote = true;
		else if (!asciiQuote && token == "”") chineseQuote = false;
		pos += length;
	}
	return std::make_pair(text, std::optional<std::string>{});
}

struct BodyStatement;

struct BodySwitchCase {
	bool mask = false;
	std::string code;
	std::vector<BodyStatement> block;
	size_t line = 0;
};

enum class BodyStatementKind {
	Raw,
	IfTrue,
	IfElse,
	WhileLoop,
	DoWhileLoop,
	CounterLoop,
	ForLoop,
	SwitchBlock,
};

struct BodyStatement {
	BodyStatementKind kind = BodyStatementKind::Raw;
	bool mask = false;
	bool maskOnEnd = false;
	std::string code;
	// 无注释与显式空注释对应不同的原生 BSTR，不能合并为空字符串。
	std::optional<std::string> fixedComment;
	std::optional<std::string> fixedEndComment;
	std::string endCode;
	std::vector<BodyStatement> block;
	std::vector<BodyStatement> elseBlock;
	std::vector<BodySwitchCase> cases;
	std::vector<BodyStatement> defaultBlock;
	bool explicitMaskedExpression = false;
	size_t line = 0;
	size_t endLine = 0;
};

int CountIndentLevel(const std::string& line)
{
	size_t count = 0;
	while (count < line.size() && line[count] == ' ') {
		++count;
	}
	return static_cast<int>(count / 4);
}

std::string StripIndent(const std::string& line)
{
	size_t index = 0;
	while (index < line.size() && line[index] == ' ') {
		++index;
	}
	return line.substr(index);
}

std::string StripExpectedIndent(const std::string& line, const int expectedIndent)
{
	size_t index = 0;
	size_t remain = static_cast<size_t>((std::max)(expectedIndent, 0) * 4);
	while (index < line.size() && remain > 0 && line[index] == ' ') {
		++index;
		--remain;
	}
	return line.substr(index);
}

std::string TrimRightAsciiCopy(std::string text)
{
	while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) {
		text.pop_back();
	}
	return text;
}

bool ExtractMaskPrefix(const std::string& line, bool& outMask, std::string& outCode)
{
	outMask = false;
	outCode = StripIndent(line);
	if (StartsWith(outCode, ".' ")) {
		outMask = true;
		outCode = (source_text::IsMaskedFlowBody(outCode.substr(3)) ? "." : "") + outCode.substr(3);
	}
	else if (StartsWith(outCode, ".判断开始断 (")) {
		outMask = true;
		outCode = ".判断开始 (" + outCode.substr(std::string(".判断开始断 (").size());
	}
	else if (StartsWith(outCode, "' ")) {
		outMask = true;
		outCode.erase(0, 2);
	}
	return true;
}

bool ExtractMaskPrefixPreserveIndent(const std::string& line, bool& outMask, std::string& outCode)
{
	outMask = false;
	outCode = line;
	size_t indent = 0;
	while (indent < outCode.size() && outCode[indent] == ' ') {
		++indent;
	}
	if (outCode.compare(indent, 2, "' ") == 0) {
		outMask = true;
		outCode.erase(indent, 2);
	}
	return true;
}

bool IsBlankLine(const std::string& line)
{
	return TrimAsciiCopy(line).empty();
}

bool StartsWithControl(const std::string& line, const std::string& token)
{
	return StartsWith(TrimAsciiCopy(line), token);
}

bool MatchesBodyTokenBoundary(const std::string& code, const std::string_view token)
{
	if (!StartsWith(code, token)) {
		return false;
	}
	if (code.size() == token.size()) {
		return true;
	}
	const char next = code[token.size()];
	return next == ' ' || next == '(';
}

bool StartsWithBodyCall(const std::string& code, const std::string_view token)
{
	if (!StartsWith(code, token)) {
		return false;
	}
	const std::string rest = TrimAsciiCopy(code.substr(token.size()));
	return !rest.empty() && rest.front() == '(';
}

bool IsSwitchStartCode(const std::string& code)
{
	return code == ".判断开始" || StartsWithBodyCall(code, ".判断开始");
}

// 旧格式的循环尾和判断分支也可带引号；在进入统一语法分析前明确其开头。
void NormalizeLegacyFlow(std::vector<std::string>& lines)
{
	for (size_t i = 0; i < lines.size(); ++i) {
		const auto opener = StripIndent(lines[i]);
		if (!opener.starts_with("' .")) continue;
		size_t next = i + 1;
		while (next < lines.size() && IsBlankLine(lines[next])) ++next;
		if (next == lines.size() || CountIndentLevel(lines[next]) != CountIndentLevel(lines[i])) continue;
		const auto boundary = StripIndent(lines[next]);
		const auto start = TrimAsciiCopy(opener.substr(2));
		if (!boundary.starts_with("' .") || !source_text::IsMaskedFlowBoundary(start, TrimAsciiCopy(boundary.substr(2))))
			continue;
		// 带引号的分支本身也可能只是注释。只有配套的同层结束行才能消除歧义。
		const auto head = start.substr(0, start.find_first_of(" \t("));
		bool needsBranch = head == ".如果" || head == ".判断开始";
		for (size_t j = next; j < lines.size(); ++j) {
			if (IsBlankLine(lines[j]) || CountIndentLevel(lines[j]) > CountIndentLevel(lines[i])) continue;
			if (CountIndentLevel(lines[j]) < CountIndentLevel(lines[i])) break;
			auto code = StripIndent(lines[j]);
			if (code.starts_with("' .")) code.erase(0, 2);
			if (!source_text::IsMaskedFlowBoundary(start, code)) break;
			const auto token = code.substr(0, code.find_first_of(" \t("));
			if (token == ".判断") continue;
			if (token == ".默认" || token == ".否则") {
				needsBranch = false;
				continue;
			}
			if (needsBranch) break;
			lines[i].replace(lines[i].size() - opener.size(), 3, ".' ");
			break;
		}
	}
}

bool MatchesBodyEndToken(const std::string& code, const std::unordered_set<std::string>& endTokens)
{
	for (const auto& token : endTokens) {
		if (!token.empty() && token.back() == '*') {
			if (MatchesBodyTokenBoundary(code, std::string_view(token).substr(0, token.size() - 1))) {
				return true;
			}
			continue;
		}
		if (MatchesBodyTokenBoundary(code, token)) {
			return true;
		}
	}
	return false;
}

class MethodCodeWriter {
public:
	void BeginBlock(const std::uint8_t type)
	{
		m_blockOffset.WriteU8(type);
		m_blockOffset.WriteI32(static_cast<std::int32_t>(m_expressionData.position()));
		m_blockStack.push_back(m_blockOffset.position());
		m_blockOffset.WriteI32(0);
	}

	void EndBlock()
	{
		if (m_blockStack.empty()) {
			return;
		}
		const size_t patchPos = m_blockStack.back();
		m_blockStack.pop_back();
		m_blockOffset.PatchI32(patchPos, static_cast<std::int32_t>(m_expressionData.position()));
	}

	void WriteRawStatement(const bool mask, const std::string& code)
	{
		if (!mask && code.empty()) {
			WriteBlankLine();
			return;
		}
		const auto offset = static_cast<std::int32_t>(m_expressionData.position());
		m_lineOffset.WriteI32(offset);
		if (LooksLikeObjectMethodCallReference(code)) {
			m_methodReference.WriteI32(offset);
			m_variableReference.WriteI32(offset);
		}
		WriteUnexaminedCall(0x6A, -1, 0, mask, code);
	}

	void WriteNativeExpressionStatement(
		const std::vector<std::uint8_t>& data,
		const std::vector<std::int32_t>& methodReferences = {},
		const std::vector<std::int32_t>& variableReferences = {},
		const std::vector<std::int32_t>& constantReferences = {})
	{
		const auto offset = static_cast<std::int32_t>(m_expressionData.position());
		m_lineOffset.WriteI32(offset);
		for (const auto reference : methodReferences) {
			m_methodReference.WriteI32(offset + reference);
		}
		for (const auto reference : variableReferences) {
			m_variableReference.WriteI32(offset + reference);
		}
		for (const auto reference : constantReferences) {
			m_constantReference.WriteI32(offset + reference);
		}
		m_expressionData.WriteBytes(data);
	}

	void WriteIfTrue(const BodyStatement& statement)
	{
		BeginBlock(2);
		m_lineOffset.WriteI32(static_cast<std::int32_t>(m_expressionData.position()));
		WriteUnexaminedCall(0x6C, 0, 1, statement.mask, statement.code);
		WriteBlock(statement.block);
		m_expressionData.WriteU8(0x52);
		EndBlock();
		m_expressionData.WriteU8(0x73);
	}

	void WriteIfElse(const BodyStatement& statement)
	{
		BeginBlock(1);
		m_lineOffset.WriteI32(static_cast<std::int32_t>(m_expressionData.position()));
		WriteUnexaminedCall(0x6B, 0, 0, statement.mask, statement.code);
		WriteBlock(statement.block);
		m_expressionData.WriteU8(0x50);
		WriteBlock(statement.elseBlock);
		m_expressionData.WriteU8(0x51);
		EndBlock();
		m_expressionData.WriteU8(0x72);
	}

	void WriteWhile(const BodyStatement& statement)
	{
		BeginBlock(3);
		m_lineOffset.WriteI32(static_cast<std::int32_t>(m_expressionData.position()));
		WriteUnexaminedCall(0x70, 0, 3, statement.mask, statement.code);
		WriteBlock(statement.block);
		m_expressionData.WriteU8(0x55);
		EndBlock();
		WriteFixedCall(0x71, 0, 4, statement.maskOnEnd, statement.fixedEndComment);
	}

	void WriteDoWhile(const BodyStatement& statement)
	{
		BeginBlock(3);
		WriteFixedCall(0x70, 0, 5, statement.mask, statement.fixedComment);
		WriteBlock(statement.block);
		m_expressionData.WriteU8(0x55);
		EndBlock();
		m_lineOffset.WriteI32(static_cast<std::int32_t>(m_expressionData.position()));
		WriteUnexaminedCall(0x71, 0, 6, statement.maskOnEnd, statement.endCode);
	}

	void WriteCounter(const BodyStatement& statement)
	{
		BeginBlock(3);
		m_lineOffset.WriteI32(static_cast<std::int32_t>(m_expressionData.position()));
		WriteUnexaminedCall(0x70, 0, 7, statement.mask, statement.code);
		WriteBlock(statement.block);
		m_expressionData.WriteU8(0x55);
		EndBlock();
		WriteFixedCall(0x71, 0, 8, statement.maskOnEnd, statement.fixedEndComment);
	}

	void WriteFor(const BodyStatement& statement)
	{
		BeginBlock(3);
		m_lineOffset.WriteI32(static_cast<std::int32_t>(m_expressionData.position()));
		WriteUnexaminedCall(0x70, 0, 9, statement.mask, statement.code);
		WriteBlock(statement.block);
		m_expressionData.WriteU8(0x55);
		EndBlock();
		WriteFixedCall(0x71, 0, 10, statement.maskOnEnd, statement.fixedEndComment);
	}

	void WriteSwitch(const BodyStatement& statement)
	{
		BeginBlock(4);
		m_expressionData.WriteU8(0x6D);
		for (const auto& caseItem : statement.cases) {
			m_lineOffset.WriteI32(static_cast<std::int32_t>(m_expressionData.position()));
			WriteUnexaminedCall(0x6E, 0, 2, caseItem.mask, caseItem.code);
			WriteBlock(caseItem.block);
			m_expressionData.WriteU8(0x53);
		}
		m_expressionData.WriteU8(0x6F);
		WriteBlock(statement.defaultBlock);
		m_expressionData.WriteU8(0x54);
		EndBlock();
		m_expressionData.WriteU8(0x74);
	}

	void WriteBlock(const std::vector<BodyStatement>& statements)
	{
		for (const auto& statement : statements) {
			switch (statement.kind) {
			case BodyStatementKind::Raw:
				WriteRawStatement(statement.mask, statement.code);
				break;
			case BodyStatementKind::IfTrue:
				WriteIfTrue(statement);
				break;
			case BodyStatementKind::IfElse:
				WriteIfElse(statement);
				break;
			case BodyStatementKind::WhileLoop:
				WriteWhile(statement);
				break;
			case BodyStatementKind::DoWhileLoop:
				WriteDoWhile(statement);
				break;
			case BodyStatementKind::CounterLoop:
				WriteCounter(statement);
				break;
			case BodyStatementKind::ForLoop:
				WriteFor(statement);
				break;
			case BodyStatementKind::SwitchBlock:
				WriteSwitch(statement);
				break;
			}
		}
	}

	template <typename RawWriter>
	void WriteBlockWithRawHandler(const std::vector<BodyStatement>& statements, RawWriter&& writeRaw)
	{
		for (const auto& statement : statements) {
			switch (statement.kind) {
			case BodyStatementKind::Raw:
				writeRaw(statement);
				break;
			case BodyStatementKind::IfTrue:
				WriteIfTrueWithRawHandler(statement, writeRaw);
				break;
			case BodyStatementKind::IfElse:
				WriteIfElseWithRawHandler(statement, writeRaw);
				break;
			case BodyStatementKind::WhileLoop:
				WriteWhileWithRawHandler(statement, writeRaw);
				break;
			case BodyStatementKind::DoWhileLoop:
				WriteDoWhileWithRawHandler(statement, writeRaw);
				break;
			case BodyStatementKind::CounterLoop:
				WriteCounterWithRawHandler(statement, writeRaw);
				break;
			case BodyStatementKind::ForLoop:
				WriteForWithRawHandler(statement, writeRaw);
				break;
			case BodyStatementKind::SwitchBlock:
				WriteSwitchWithRawHandler(statement, writeRaw);
				break;
			}
		}
	}

	std::vector<std::uint8_t> TakeLineOffset() { return m_lineOffset.TakeBytes(); }
	std::vector<std::uint8_t> TakeBlockOffset() { return m_blockOffset.TakeBytes(); }
	std::vector<std::uint8_t> TakeMethodReference() { return m_methodReference.TakeBytes(); }
	std::vector<std::uint8_t> TakeVariableReference() { return m_variableReference.TakeBytes(); }
	std::vector<std::uint8_t> TakeConstantReference() { return m_constantReference.TakeBytes(); }
	std::vector<std::uint8_t> TakeExpressionData() { return m_expressionData.TakeBytes(); }
	void WriteCurrentLineOffset() { m_lineOffset.WriteI32(static_cast<std::int32_t>(m_expressionData.position())); }
	void WriteMarker(const std::uint8_t marker) { m_expressionData.WriteU8(marker); }
	void WriteFixedCallPublic(
		const std::uint8_t type,
		const std::int16_t libraryId,
		const std::int32_t methodId,
		const bool mask,
		const std::optional<std::string>& comment)
	{
		WriteFixedCall(type, libraryId, methodId, mask, comment);
	}
	void WriteUnexaminedCallPublic(
		const std::uint8_t type,
		const std::int16_t libraryId,
		const std::int32_t methodId,
		const bool mask,
		const std::string& code)
	{
		WriteUnexaminedCall(type, libraryId, methodId, mask, code);
	}

private:
	void WriteBlankLine()
	{
		m_lineOffset.WriteI32(static_cast<std::int32_t>(m_expressionData.position()));
		m_expressionData.WriteU8(0x6A);
		m_expressionData.WriteI32(0);
		m_expressionData.WriteI16(-1);
		m_expressionData.WriteI16(0);
		m_expressionData.WriteBStr(std::nullopt);
		m_expressionData.WriteBStr(std::nullopt);
		m_expressionData.WriteU8(0x36);
		m_expressionData.WriteU8(0x01);
	}

	template <typename RawWriter>
	void WriteIfTrueWithRawHandler(const BodyStatement& statement, RawWriter& writeRaw)
	{
		BeginBlock(2);
		m_lineOffset.WriteI32(static_cast<std::int32_t>(m_expressionData.position()));
		WriteUnexaminedCall(0x6C, 0, 1, statement.mask, statement.code);
		WriteBlockWithRawHandler(statement.block, writeRaw);
		m_expressionData.WriteU8(0x52);
		EndBlock();
		m_expressionData.WriteU8(0x73);
	}

	template <typename RawWriter>
	void WriteIfElseWithRawHandler(const BodyStatement& statement, RawWriter& writeRaw)
	{
		BeginBlock(1);
		m_lineOffset.WriteI32(static_cast<std::int32_t>(m_expressionData.position()));
		WriteUnexaminedCall(0x6B, 0, 0, statement.mask, statement.code);
		WriteBlockWithRawHandler(statement.block, writeRaw);
		m_expressionData.WriteU8(0x50);
		WriteBlockWithRawHandler(statement.elseBlock, writeRaw);
		m_expressionData.WriteU8(0x51);
		EndBlock();
		m_expressionData.WriteU8(0x72);
	}

	template <typename RawWriter>
	void WriteWhileWithRawHandler(const BodyStatement& statement, RawWriter& writeRaw)
	{
		BeginBlock(3);
		m_lineOffset.WriteI32(static_cast<std::int32_t>(m_expressionData.position()));
		WriteUnexaminedCall(0x70, 0, 3, statement.mask, statement.code);
		WriteBlockWithRawHandler(statement.block, writeRaw);
		m_expressionData.WriteU8(0x55);
		EndBlock();
		WriteFixedCall(0x71, 0, 4, statement.maskOnEnd, statement.fixedEndComment);
	}

	template <typename RawWriter>
	void WriteDoWhileWithRawHandler(const BodyStatement& statement, RawWriter& writeRaw)
	{
		BeginBlock(3);
		WriteFixedCall(0x70, 0, 5, statement.mask, statement.fixedComment);
		WriteBlockWithRawHandler(statement.block, writeRaw);
		m_expressionData.WriteU8(0x55);
		EndBlock();
		m_lineOffset.WriteI32(static_cast<std::int32_t>(m_expressionData.position()));
		WriteUnexaminedCall(0x71, 0, 6, statement.maskOnEnd, statement.endCode);
	}

	template <typename RawWriter>
	void WriteCounterWithRawHandler(const BodyStatement& statement, RawWriter& writeRaw)
	{
		BeginBlock(3);
		m_lineOffset.WriteI32(static_cast<std::int32_t>(m_expressionData.position()));
		WriteUnexaminedCall(0x70, 0, 7, statement.mask, statement.code);
		WriteBlockWithRawHandler(statement.block, writeRaw);
		m_expressionData.WriteU8(0x55);
		EndBlock();
		WriteFixedCall(0x71, 0, 8, statement.maskOnEnd, statement.fixedEndComment);
	}

	template <typename RawWriter>
	void WriteForWithRawHandler(const BodyStatement& statement, RawWriter& writeRaw)
	{
		BeginBlock(3);
		m_lineOffset.WriteI32(static_cast<std::int32_t>(m_expressionData.position()));
		WriteUnexaminedCall(0x70, 0, 9, statement.mask, statement.code);
		WriteBlockWithRawHandler(statement.block, writeRaw);
		m_expressionData.WriteU8(0x55);
		EndBlock();
		WriteFixedCall(0x71, 0, 10, statement.maskOnEnd, statement.fixedEndComment);
	}

	template <typename RawWriter>
	void WriteSwitchWithRawHandler(const BodyStatement& statement, RawWriter& writeRaw)
	{
		BeginBlock(4);
		m_expressionData.WriteU8(0x6D);
		for (const auto& caseItem : statement.cases) {
			m_lineOffset.WriteI32(static_cast<std::int32_t>(m_expressionData.position()));
			WriteUnexaminedCall(0x6E, 0, 2, caseItem.mask, caseItem.code);
			WriteBlockWithRawHandler(caseItem.block, writeRaw);
			m_expressionData.WriteU8(0x53);
		}
		m_expressionData.WriteU8(0x6F);
		WriteBlockWithRawHandler(statement.defaultBlock, writeRaw);
		m_expressionData.WriteU8(0x54);
		EndBlock();
		m_expressionData.WriteU8(0x74);
	}

	void WriteFixedCall(
		const std::uint8_t type,
		const std::int16_t libraryId,
		const std::int32_t methodId,
		const bool mask,
		const std::optional<std::string>& comment)
	{
		m_lineOffset.WriteI32(static_cast<std::int32_t>(m_expressionData.position()));
		m_expressionData.WriteU8(type);
		m_expressionData.WriteI32(methodId);
		m_expressionData.WriteI16(libraryId);
		m_expressionData.WriteI16(static_cast<std::int16_t>(mask ? 0x20 : 0));
		m_expressionData.WriteBStr(std::nullopt);
		m_expressionData.WriteCommentBStr(comment);
		m_expressionData.WriteU8(0x36);
		m_expressionData.WriteU8(0x01);
	}

	void WriteUnexaminedCall(
		const std::uint8_t type,
		const std::int16_t libraryId,
		const std::int32_t methodId,
		const bool mask,
		const std::string& code)
	{
		m_expressionData.WriteU8(type);
		m_expressionData.WriteI32(methodId);
		m_expressionData.WriteI16(libraryId);
		m_expressionData.WriteI16(static_cast<std::int16_t>(mask ? 0x20 : 0x40));
		m_expressionData.WriteBStr(std::make_optional(mask ? code : DecodeUnexaminedTextLiterals(code)));
		m_expressionData.WriteBStr(std::nullopt);
		m_expressionData.WriteU8(0x36);
		m_expressionData.WriteU8(0x01);
	}

	ByteWriter m_lineOffset;
	ByteWriter m_blockOffset;
	ByteWriter m_methodReference;
	ByteWriter m_variableReference;
	ByteWriter m_constantReference;
	ByteWriter m_expressionData;
	std::vector<size_t> m_blockStack;

	static bool LooksLikeObjectMethodCallReference(const std::string& code)
	{
		const std::string trimmed = TrimAsciiCopy(code);
		if (trimmed.empty() || trimmed.front() == '\'') {
			return false;
		}
		const size_t callPos = trimmed.find('(');
		if (callPos == std::string::npos) {
			return false;
		}
		const size_t dotPos = trimmed.rfind('.', callPos);
		return dotPos != std::string::npos && dotPos + 1 < callPos;
	}
};

size_t NormalizeErrorLineIndex(const size_t preferredIndex, const size_t lineCount);

bool ParseBodyBlock(
	const std::vector<std::string>& lines,
	size_t& index,
	const int expectedIndent,
	const std::unordered_set<std::string>& endTokens,
	std::vector<BodyStatement>& outStatements,
	std::string* outError,
	size_t* outErrorLineIndex);

bool ParseSwitchBlock(
	const std::vector<std::string>& lines,
	size_t& index,
	const int indent,
	const bool firstMask,
	const std::string& firstCaseCode,
	std::vector<BodyStatement>& outStatements,
	std::string* outError,
	size_t* outErrorLineIndex)
{
	BodyStatement statement;
	statement.kind = BodyStatementKind::SwitchBlock;
	statement.cases.push_back(BodySwitchCase{ firstMask, firstCaseCode, {}, index - 1 });

	if (!ParseBodyBlock(
			lines,
			index,
			indent + 1,
			{ ".判断*", ".默认", ".判断结束" },
			statement.cases.back().block,
			outError,
			outErrorLineIndex)) {
		return false;
	}

	while (index < lines.size()) {
		if (IsBlankLine(lines[index])) {
			++index;
			continue;
		}

		bool mask = false;
		std::string code;
		const std::string effectiveLine = DecodeEscapedBodyLineForIndent(lines[index], indent);
		ExtractMaskPrefix(effectiveLine, mask, code);
		code = TrimAsciiCopy(code);
		if (!StartsWith(code, ".")) {
			if (outError != nullptr) {
				*outError = "switch_marker_invalid";
			}
			if (outErrorLineIndex != nullptr) {
				*outErrorLineIndex = NormalizeErrorLineIndex(index, lines.size());
			}
			return false;
		}
		if (code == ".默认") {
			++index;
			break;
		}
		if (!StartsWith(code, ".判断")) {
			if (outError != nullptr) {
				*outError = "switch_case_missing";
			}
			if (outErrorLineIndex != nullptr) {
				*outErrorLineIndex = NormalizeErrorLineIndex(index, lines.size());
			}
			return false;
		}

		BodySwitchCase nextCase;
		nextCase.mask = mask;
		nextCase.line = index;
		nextCase.code = code.substr(1);
		++index;
		if (!ParseBodyBlock(
				lines,
				index,
				indent + 1,
				{ ".判断*", ".默认", ".判断结束" },
				nextCase.block,
				outError,
				outErrorLineIndex)) {
			return false;
		}
		statement.cases.push_back(std::move(nextCase));
	}

	if (!ParseBodyBlock(
			lines,
			index,
			indent + 1,
			{ ".判断结束" },
			statement.defaultBlock,
			outError,
			outErrorLineIndex)) {
		return false;
	}
	if (index >= lines.size()) {
		if (outError != nullptr) {
			*outError = "switch_end_missing";
		}
		if (outErrorLineIndex != nullptr) {
			*outErrorLineIndex = lines.empty() ? 0 : (lines.size() - 1);
		}
		return false;
	}

	bool endMask = false;
	std::string endCode;
	const std::string effectiveEndLine = DecodeEscapedBodyLineForIndent(lines[index], indent);
	ExtractMaskPrefix(effectiveEndLine, endMask, endCode);
	endCode = TrimAsciiCopy(endCode);
	if (endCode != ".判断结束") {
		if (outError != nullptr) {
			*outError = "switch_end_invalid";
		}
		if (outErrorLineIndex != nullptr) {
			*outErrorLineIndex = NormalizeErrorLineIndex(index, lines.size());
		}
		return false;
	}
	++index;
	outStatements.push_back(std::move(statement));
	return true;
}

bool ParseBodyBlock(
	const std::vector<std::string>& lines,
	size_t& index,
	const int expectedIndent,
	const std::unordered_set<std::string>& endTokens,
	std::vector<BodyStatement>& outStatements,
	std::string* outError,
	size_t* outErrorLineIndex)
{
	outStatements.clear();
	while (index < lines.size()) {
		const std::string& rawLine = lines[index];
		if (IsBlankLine(rawLine)) {
			// 空行也是原生语句，块首和空分支中的空行同样参与 IDE 行号及流程线定位。
			outStatements.push_back(BodyStatement{ BodyStatementKind::Raw, false, false, std::string() });
			++index;
			continue;
		}
		const int currentIndent = CountIndentLevel(rawLine);
		if (currentIndent < expectedIndent) {
			break;
		}

		const std::string effectiveLine = DecodeEscapedBodyLineForIndent(rawLine, expectedIndent);
		bool mask = false;
		std::string code;
		ExtractMaskPrefix(effectiveLine, mask, code);
		if (!mask) code = NormalizeSourceParentheses(code);
		const std::string trimmedCode = TrimAsciiCopy(code);
		// 旧式手写屏蔽流程只认缩进子体或同层的真实边界。普通引号注释
		// 既不能结束外层流程，也不能与另一条普通注释组成空流程。
		bool quotedComment = mask && StartsWith(StripIndent(effectiveLine), "' ");
		if (quotedComment && trimmedCode.starts_with(".")) {
			size_t next = index + 1;
			while (next < lines.size() && IsBlankLine(lines[next])) ++next;
			if (next < lines.size()) {
				const auto indent = CountIndentLevel(lines[next]);
				bool masked = false;
				std::string boundary;
				ExtractMaskPrefix(lines[next], masked, boundary);
				if (indent > currentIndent || (indent == currentIndent &&
					!StripIndent(lines[next]).starts_with("' ") &&
					source_text::IsMaskedFlowBoundary(trimmedCode, TrimAsciiCopy(boundary))))
					quotedComment = false;
			}
		}
		if (quotedComment || !StartsWith(trimmedCode, ".")) {
			if (StartsWith(StripIndent(effectiveLine), ".' ")) {
				BodyStatement statement{BodyStatementKind::Raw, true, false, code};
				statement.line = index;
				statement.explicitMaskedExpression = true;
				outStatements.push_back(std::move(statement));
				++index;
				continue;
			}
			bool rawMask = false;
			std::string rawCode;
			ExtractMaskPrefixPreserveIndent(StripExpectedIndent(effectiveLine, expectedIndent), rawMask, rawCode);
			rawCode = TrimRightAsciiCopy(rawCode);
			if (!rawMask) rawCode = NormalizeSourceParentheses(rawCode);
			outStatements.push_back(BodyStatement{ BodyStatementKind::Raw, rawMask, false, std::move(rawCode) });
			outStatements.back().line = index;
			++index;
			continue;
		}
		code = trimmedCode;
		if (currentIndent == expectedIndent && MatchesBodyEndToken(code, endTokens)) {
			break;
		}

		if (StartsWithBodyCall(code, ".如果真")) {
			BodyStatement statement;
			statement.line = index;
			statement.kind = BodyStatementKind::IfTrue;
			statement.mask = mask;
			statement.code = code.substr(1);
			++index;
			if (!ParseBodyBlock(lines, index, expectedIndent + 1, { ".如果真结束" }, statement.block, outError, outErrorLineIndex)) {
				return false;
			}
			if (index >= lines.size()) {
				if (outError != nullptr) {
					*outError = "if_true_end_missing";
				}
				if (outErrorLineIndex != nullptr) {
					*outErrorLineIndex = lines.empty() ? 0 : (lines.size() - 1);
				}
				return false;
			}
			bool endMask = false;
			std::string endCode;
			ExtractMaskPrefix(lines[index], endMask, endCode);
			if (TrimAsciiCopy(endCode) != ".如果真结束") {
				if (outError != nullptr) {
					*outError = "if_true_end_invalid";
				}
				if (outErrorLineIndex != nullptr) {
					*outErrorLineIndex = NormalizeErrorLineIndex(index, lines.size());
				}
				return false;
			}
			++index;
			outStatements.push_back(std::move(statement));
			continue;
		}

		if (StartsWithBodyCall(code, ".如果")) {
			BodyStatement statement;
			statement.line = index;
			statement.kind = BodyStatementKind::IfElse;
			statement.mask = mask;
			statement.code = code.substr(1);
			++index;
			if (!ParseBodyBlock(lines, index, expectedIndent + 1, { ".否则" }, statement.block, outError, outErrorLineIndex)) {
				return false;
			}
			if (index >= lines.size()) {
				if (outError != nullptr) {
					*outError = "if_else_marker_missing";
				}
				if (outErrorLineIndex != nullptr) {
					*outErrorLineIndex = lines.empty() ? 0 : (lines.size() - 1);
				}
				return false;
			}
			bool elseMask = false;
			std::string elseCode;
			ExtractMaskPrefix(lines[index], elseMask, elseCode);
			if (TrimAsciiCopy(elseCode) != ".否则") {
				if (outError != nullptr) {
					*outError = "if_else_invalid";
				}
				if (outErrorLineIndex != nullptr) {
					*outErrorLineIndex = NormalizeErrorLineIndex(index, lines.size());
				}
				return false;
			}
			++index;
			if (!ParseBodyBlock(lines, index, expectedIndent + 1, { ".如果结束" }, statement.elseBlock, outError, outErrorLineIndex)) {
				return false;
			}
			if (index >= lines.size()) {
				if (outError != nullptr) {
					*outError = "if_end_missing";
				}
				if (outErrorLineIndex != nullptr) {
					*outErrorLineIndex = lines.empty() ? 0 : (lines.size() - 1);
				}
				return false;
			}
			bool endMask = false;
			std::string endCode;
			ExtractMaskPrefix(lines[index], endMask, endCode);
			if (TrimAsciiCopy(endCode) != ".如果结束") {
				if (outError != nullptr) {
					*outError = "if_end_invalid";
				}
				if (outErrorLineIndex != nullptr) {
					*outErrorLineIndex = NormalizeErrorLineIndex(index, lines.size());
				}
				return false;
			}
			++index;
			outStatements.push_back(std::move(statement));
			continue;
		}

		if (StartsWithBodyCall(code, ".判断循环首")) {
			BodyStatement statement;
			statement.line = index;
			statement.kind = BodyStatementKind::WhileLoop;
			statement.mask = mask;
			statement.code = code.substr(1);
			++index;
			if (!ParseBodyBlock(lines, index, expectedIndent + 1, { ".判断循环尾 ()" }, statement.block, outError, outErrorLineIndex)) {
				return false;
			}
			if (index >= lines.size()) {
				if (outError != nullptr) {
					*outError = "while_end_missing";
				}
				if (outErrorLineIndex != nullptr) {
					*outErrorLineIndex = lines.empty() ? 0 : (lines.size() - 1);
				}
				return false;
			}
			bool endMask = false;
			std::string endCode;
			ExtractMaskPrefix(lines[index], endMask, endCode);
			const auto split = SplitFixedCodeComment(TrimAsciiCopy(endCode));
			if (!split.has_value() || split->first != ".判断循环尾 ()") {
				if (outError != nullptr) {
					*outError = "while_end_invalid";
				}
				if (outErrorLineIndex != nullptr) {
					*outErrorLineIndex = NormalizeErrorLineIndex(index, lines.size());
				}
				return false;
			}
			statement.endLine = index;
			statement.maskOnEnd = endMask;
			statement.fixedEndComment = split->second;
			++index;
			outStatements.push_back(std::move(statement));
			continue;
		}

		if (StartsWithBodyCall(code, ".循环判断首")) {
			BodyStatement statement;
			statement.line = index;
			statement.kind = BodyStatementKind::DoWhileLoop;
			statement.mask = mask;
			const auto split = SplitFixedCodeComment(code);
			statement.fixedComment = split.has_value() ? split->second : std::nullopt;
			++index;
			if (!ParseBodyBlock(lines, index, expectedIndent + 1, { ".循环判断尾*" }, statement.block, outError, outErrorLineIndex)) {
				return false;
			}
			if (index >= lines.size()) {
				if (outError != nullptr) {
					*outError = "do_while_end_missing";
				}
				if (outErrorLineIndex != nullptr) {
					*outErrorLineIndex = lines.empty() ? 0 : (lines.size() - 1);
				}
				return false;
			}
			bool endMask = false;
			std::string endCode;
			ExtractMaskPrefix(lines[index], endMask, endCode);
			statement.endLine = index;
			statement.maskOnEnd = endMask;
			const auto endSplit = SplitFixedCodeComment(TrimAsciiCopy(endCode));
			if (!endSplit.has_value() || !StartsWith(endSplit->first, ".循环判断尾")) {
				if (outError != nullptr) {
					*outError = "do_while_end_invalid";
				}
				if (outErrorLineIndex != nullptr) {
					*outErrorLineIndex = NormalizeErrorLineIndex(index, lines.size());
				}
				return false;
			}
			statement.endCode = TrimAsciiCopy(endCode).substr(1);
			++index;
			outStatements.push_back(std::move(statement));
			continue;
		}

		if (StartsWithBodyCall(code, ".计次循环首")) {
			BodyStatement statement;
			statement.line = index;
			statement.kind = BodyStatementKind::CounterLoop;
			statement.mask = mask;
			statement.code = code.substr(1);
			++index;
			if (!ParseBodyBlock(lines, index, expectedIndent + 1, { ".计次循环尾 ()" }, statement.block, outError, outErrorLineIndex)) {
				return false;
			}
			if (index >= lines.size()) {
				if (outError != nullptr) {
					*outError = "counter_end_missing";
				}
				if (outErrorLineIndex != nullptr) {
					*outErrorLineIndex = lines.empty() ? 0 : (lines.size() - 1);
				}
				return false;
			}
			bool endMask = false;
			std::string endCode;
			ExtractMaskPrefix(lines[index], endMask, endCode);
			const auto split = SplitFixedCodeComment(TrimAsciiCopy(endCode));
			if (!split.has_value() || split->first != ".计次循环尾 ()") {
				if (outError != nullptr) {
					*outError = "counter_end_invalid";
				}
				if (outErrorLineIndex != nullptr) {
					*outErrorLineIndex = NormalizeErrorLineIndex(index, lines.size());
				}
				return false;
			}
			statement.endLine = index;
			statement.maskOnEnd = endMask;
			statement.fixedEndComment = split->second;
			++index;
			outStatements.push_back(std::move(statement));
			continue;
		}

		if (StartsWithBodyCall(code, ".变量循环首")) {
			BodyStatement statement;
			statement.line = index;
			statement.kind = BodyStatementKind::ForLoop;
			statement.mask = mask;
			statement.code = code.substr(1);
			++index;
			if (!ParseBodyBlock(lines, index, expectedIndent + 1, { ".变量循环尾 ()" }, statement.block, outError, outErrorLineIndex)) {
				return false;
			}
			if (index >= lines.size()) {
				if (outError != nullptr) {
					*outError = "for_end_missing";
				}
				if (outErrorLineIndex != nullptr) {
					*outErrorLineIndex = lines.empty() ? 0 : (lines.size() - 1);
				}
				return false;
			}
			bool endMask = false;
			std::string endCode;
			ExtractMaskPrefix(lines[index], endMask, endCode);
			const auto split = SplitFixedCodeComment(TrimAsciiCopy(endCode));
			if (!split.has_value() || split->first != ".变量循环尾 ()") {
				if (outError != nullptr) {
					*outError = "for_end_invalid";
				}
				if (outErrorLineIndex != nullptr) {
					*outErrorLineIndex = NormalizeErrorLineIndex(index, lines.size());
				}
				return false;
			}
			statement.endLine = index;
			statement.maskOnEnd = endMask;
			statement.fixedEndComment = split->second;
			++index;
			outStatements.push_back(std::move(statement));
			continue;
		}

		if (IsSwitchStartCode(code)) {
			++index;
			std::string firstCaseCode = "判断" + code.substr(std::string(".判断开始").size());
			if (!ParseSwitchBlock(lines, index, expectedIndent, mask, firstCaseCode, outStatements, outError, outErrorLineIndex)) {
				return false;
			}
			continue;
		}

		outStatements.push_back(BodyStatement{ BodyStatementKind::Raw, mask, false, code });
		outStatements.back().line = index;
		++index;
	}
	// 与空子程序一致，IDE 的空分支/循环体也需要一个原生空白行用于光标和流程线。
	// 直接让流程首尾相邻会生成可解析但编辑器无法安全显示的零行块。
	if (expectedIndent > 0 && outStatements.empty()) outStatements.emplace_back();
	return true;
}

struct EffectiveMethodBodyLines {
	std::vector<std::string> lines;
	size_t leadingTrimmed = 0;
};

EffectiveMethodBodyLines BuildEffectiveMethodBodyLinesForEncoding(const std::vector<std::string>& lines)
{
	EffectiveMethodBodyLines result;
	result.lines = lines;
	size_t begin = 0;
	size_t end = result.lines.size();

	if (begin < end && IsBlankLine(result.lines[begin])) {
		++begin;
		result.leadingTrimmed = 1;
	}

	// BuildProgramPages 仅在正文前后各输出一个格式分隔行，其余空行必须编码。
	// JoinPageLines 不额外追加换行，最后一个子程序也遵循相同规则。
	if (end > begin && IsBlankLine(result.lines[end - 1])) {
		--end;
	}

	if (begin != 0 || end != result.lines.size()) {
		result.lines = std::vector<std::string>(
			result.lines.begin() + static_cast<std::ptrdiff_t>(begin),
			result.lines.begin() + static_cast<std::ptrdiff_t>(end));
	}

	// 手写的空子程序可能没有正文空行，仍需一个原生空白语句供 IDE 定位光标。
	if (result.lines.empty()) {
		result.lines.emplace_back();
	}
	return result;
}

bool BuildMethodCodeData(
	const std::vector<std::string>& lines,
	RestoreMethod& outMethod,
	std::string* outError,
	size_t* outErrorLineIndex)
{
	const EffectiveMethodBodyLines effectiveLines = BuildEffectiveMethodBodyLinesForEncoding(lines);
	std::vector<BodyStatement> statements;
	size_t index = 0;
	if (!ParseBodyBlock(effectiveLines.lines, index, 0, {}, statements, outError, outErrorLineIndex)) {
		if (outErrorLineIndex != nullptr) {
			*outErrorLineIndex += effectiveLines.leadingTrimmed;
		}
		return false;
	}
	if (index < effectiveLines.lines.size()) {
		if (outError != nullptr) {
			*outError = "method_body_not_fully_consumed";
		}
		if (outErrorLineIndex != nullptr) {
			*outErrorLineIndex =
				NormalizeErrorLineIndex(index, effectiveLines.lines.size()) + effectiveLines.leadingTrimmed;
		}
		return false;
	}

	MethodCodeWriter writer;
	writer.WriteBlock(statements);
	outMethod.lineOffset = writer.TakeLineOffset();
	outMethod.blockOffset = writer.TakeBlockOffset();
	outMethod.methodReference = writer.TakeMethodReference();
	outMethod.variableReference = writer.TakeVariableReference();
	outMethod.constantReference = writer.TakeConstantReference();
	outMethod.expressionData = writer.TakeExpressionData();
	return true;
}

bool DecodeNativeLineOffsets(const std::vector<std::uint8_t>& bytes, std::vector<std::int32_t>& outOffsets)
{
	outOffsets.clear();
	if ((bytes.size() % sizeof(std::int32_t)) != 0) {
		return false;
	}

	outOffsets.resize(bytes.size() / sizeof(std::int32_t));
	for (size_t index = 0; index < outOffsets.size(); ++index) {
		std::memcpy(
			&outOffsets[index],
			bytes.data() + index * sizeof(std::int32_t),
			sizeof(std::int32_t));
		if (outOffsets[index] < 0 ||
			static_cast<size_t>(outOffsets[index]) > bytes.size() + outOffsets[index]) {
			return false;
		}
	}
	return true;
}

bool IsFlatRawStatementList(const std::vector<BodyStatement>& statements)
{
	return std::all_of(
		statements.begin(),
		statements.end(),
		[](const BodyStatement& statement) {
			return statement.kind == BodyStatementKind::Raw;
		});
}

bool AreRawStatementsEquivalent(const BodyStatement& left, const BodyStatement& right)
{
	return left.kind == BodyStatementKind::Raw &&
		right.kind == BodyStatementKind::Raw &&
		left.mask == right.mask &&
		left.code == right.code;
}

struct FlatNativeReuseStatement {
	BodyStatementKind kind = BodyStatementKind::Raw;
	bool mask = false;
	std::string code;
	const BodyStatement* source = nullptr;
};

struct RawStatementNativeSegment {
	bool mask = false;
	bool reusable = false;
	std::string code;
	std::vector<std::uint8_t> data;
	std::vector<std::int32_t> methodReferences;
	std::vector<std::int32_t> variableReferences;
	std::vector<std::int32_t> constantReferences;
};

enum class ReusableNativeLineKind {
	Raw,
	IfTrueHeader,
	IfElseHeader,
	WhileHeader,
	WhileTail,
	DoWhileEnd,
	CounterHeader,
	CounterTail,
	ForHeader,
	ForTail,
	SwitchCaseHeader,
};

struct FlatReusableNativeLine {
	ReusableNativeLineKind kind = ReusableNativeLineKind::Raw;
	bool mask = false;
	std::string code;
	const BodyStatement* statement = nullptr;
	const BodySwitchCase* switchCase = nullptr;
};

struct ReusableNativeLineSegment {
	ReusableNativeLineKind kind = ReusableNativeLineKind::Raw;
	bool mask = false;
	std::string code;
	std::vector<std::uint8_t> data;
	std::vector<std::int32_t> methodReferences;
	std::vector<std::int32_t> variableReferences;
	std::vector<std::int32_t> constantReferences;
};

bool FlattenStatementsForNativeReuse(
	const std::vector<BodyStatement>& statements,
	std::vector<FlatNativeReuseStatement>& out)
{
	for (const auto& statement : statements) {
		if (statement.kind == BodyStatementKind::Raw) {
			out.push_back(FlatNativeReuseStatement{ statement.kind, statement.mask, statement.code, &statement });
			continue;
		}
		if (statement.kind == BodyStatementKind::IfTrue) {
			out.push_back(FlatNativeReuseStatement{ statement.kind, statement.mask, statement.code, &statement });
			if (!FlattenStatementsForNativeReuse(statement.block, out)) {
				return false;
			}
			continue;
		}
		return false;
	}
	return true;
}

bool AreFlatStatementsEquivalent(const FlatNativeReuseStatement& left, const FlatNativeReuseStatement& right)
{
	return left.kind == right.kind &&
		left.mask == right.mask &&
		left.code == right.code;
}

bool AreRawStatementSegmentsEquivalent(const FlatNativeReuseStatement& left, const RawStatementNativeSegment& right)
{
	return left.kind == BodyStatementKind::Raw &&
		right.reusable &&
		left.mask == right.mask &&
		left.code == right.code;
}

void CollectReusableNativeLines(
	const std::vector<BodyStatement>& statements,
	std::vector<FlatReusableNativeLine>& out);

bool CollectOriginalReusableNativeLineSegments(
	const std::vector<BodyStatement>& statements,
	const BundleNativeMethodSnapshot& nativeMethod,
	std::vector<ReusableNativeLineSegment>& outSegments);

std::vector<size_t> BuildReusableNativeLineMatches(
	const std::vector<FlatReusableNativeLine>& currentLines,
	const std::vector<ReusableNativeLineSegment>& originalSegments);

bool DecodeNativeBlockMaxEnd(
	const std::vector<std::uint8_t>& blockOffset,
	std::int32_t& outMaxEnd)
{
	outMaxEnd = 0;
	if (blockOffset.empty()) {
		return true;
	}
	if ((blockOffset.size() % 9) != 0) {
		return false;
	}
	for (size_t offset = 0; offset < blockOffset.size(); offset += 9) {
		std::int32_t begin = 0;
		std::int32_t end = 0;
		std::memcpy(&begin, blockOffset.data() + offset + 1, sizeof(begin));
		std::memcpy(&end, blockOffset.data() + offset + 5, sizeof(end));
		if (begin < 0 || end < begin) {
			return false;
		}
		outMaxEnd = (std::max)(outMaxEnd, end);
	}
	return true;
}

std::vector<std::int32_t> CollectRelativeReferencesForSegment(
	const std::vector<std::int32_t>& references,
	const size_t begin,
	const size_t end)
{
	std::vector<std::int32_t> out;
	for (const auto reference : references) {
		if (reference < 0) {
			continue;
		}
		const size_t value = static_cast<size_t>(reference);
		if (value >= begin && value < end) {
			out.push_back(static_cast<std::int32_t>(value - begin));
		}
	}
	return out;
}

bool TryGetNativeLineSegment(
	const BundleNativeMethodSnapshot& nativeMethod,
	const std::vector<std::int32_t>& lineOffsets,
	const std::vector<std::int32_t>& methodReferences,
	const std::vector<std::int32_t>& variableReferences,
	const std::vector<std::int32_t>& constantReferences,
	const size_t lineIndex,
	std::vector<std::uint8_t>& outData,
	std::vector<std::int32_t>& outMethodReferences,
	std::vector<std::int32_t>& outVariableReferences,
	std::vector<std::int32_t>& outConstantReferences)
{
	if (lineIndex >= lineOffsets.size() || lineOffsets[lineIndex] < 0) {
		return false;
	}

	const size_t begin = static_cast<size_t>(lineOffsets[lineIndex]);
	size_t end = begin;
	if (!e2txt::TryMeasureNativeStatementEndOffset(nativeMethod.expressionData, begin, end, nullptr)) {
		end =
			lineIndex + 1 < lineOffsets.size()
				? static_cast<size_t>(lineOffsets[lineIndex + 1])
				: nativeMethod.expressionData.size();
	}
	if (begin > end || end > nativeMethod.expressionData.size()) {
		return false;
	}

	outData.assign(
		nativeMethod.expressionData.begin() + static_cast<std::ptrdiff_t>(begin),
		nativeMethod.expressionData.begin() + static_cast<std::ptrdiff_t>(end));
	outMethodReferences = CollectRelativeReferencesForSegment(methodReferences, begin, end);
	outVariableReferences = CollectRelativeReferencesForSegment(variableReferences, begin, end);
	outConstantReferences = CollectRelativeReferencesForSegment(constantReferences, begin, end);
	return true;
}

bool CollectRawStatementsForSemanticReuse(
	const std::vector<BodyStatement>& statements,
	std::vector<FlatNativeReuseStatement>& out)
{
	for (const auto& statement : statements) {
		switch (statement.kind) {
		case BodyStatementKind::Raw:
			out.push_back(FlatNativeReuseStatement{ statement.kind, statement.mask, statement.code, &statement });
			break;
		case BodyStatementKind::IfTrue:
			if (!CollectRawStatementsForSemanticReuse(statement.block, out)) {
				return false;
			}
			break;
		case BodyStatementKind::IfElse:
			if (!CollectRawStatementsForSemanticReuse(statement.block, out) ||
				!CollectRawStatementsForSemanticReuse(statement.elseBlock, out)) {
				return false;
			}
			break;
		case BodyStatementKind::WhileLoop:
		case BodyStatementKind::DoWhileLoop:
		case BodyStatementKind::CounterLoop:
		case BodyStatementKind::ForLoop:
			if (!CollectRawStatementsForSemanticReuse(statement.block, out)) {
				return false;
			}
			break;
		case BodyStatementKind::SwitchBlock:
			for (const auto& caseItem : statement.cases) {
				if (!CollectRawStatementsForSemanticReuse(caseItem.block, out)) {
					return false;
				}
			}
			if (!CollectRawStatementsForSemanticReuse(statement.defaultBlock, out)) {
				return false;
			}
			break;
		}
	}
	return true;
}

bool CollectOriginalRawStatementNativeSegmentsRecursive(
	const std::vector<BodyStatement>& statements,
	const BundleNativeMethodSnapshot& nativeMethod,
	const std::vector<std::int32_t>& lineOffsets,
	const std::vector<std::int32_t>& methodReferences,
	const std::vector<std::int32_t>& variableReferences,
	const std::vector<std::int32_t>& constantReferences,
	const size_t depth,
	size_t& ioLineIndex,
	std::vector<RawStatementNativeSegment>& outSegments)
{
	for (const auto& statement : statements) {
		switch (statement.kind) {
		case BodyStatementKind::Raw: {
			RawStatementNativeSegment segment;
			segment.mask = statement.mask;
			segment.code = statement.code;
			if (!TryGetNativeLineSegment(
					nativeMethod,
					lineOffsets,
					methodReferences,
					variableReferences,
					constantReferences,
					ioLineIndex,
					segment.data,
					segment.methodReferences,
					segment.variableReferences,
					segment.constantReferences)) {
				return false;
			}
			segment.reusable = depth == 0 && !segment.data.empty();
			outSegments.push_back(std::move(segment));
			++ioLineIndex;
			break;
		}
		case BodyStatementKind::IfTrue:
			++ioLineIndex;
			if (!CollectOriginalRawStatementNativeSegmentsRecursive(
					statement.block,
					nativeMethod,
					lineOffsets,
					methodReferences,
					variableReferences,
					constantReferences,
					depth + 1,
					ioLineIndex,
					outSegments)) {
				return false;
			}
			break;
		case BodyStatementKind::IfElse:
			++ioLineIndex;
			if (!CollectOriginalRawStatementNativeSegmentsRecursive(
					statement.block,
					nativeMethod,
					lineOffsets,
					methodReferences,
					variableReferences,
					constantReferences,
					depth + 1,
					ioLineIndex,
					outSegments)) {
				return false;
			}
			if (!CollectOriginalRawStatementNativeSegmentsRecursive(
					statement.elseBlock,
					nativeMethod,
					lineOffsets,
					methodReferences,
					variableReferences,
					constantReferences,
					depth + 1,
					ioLineIndex,
					outSegments)) {
				return false;
			}
			break;
		case BodyStatementKind::WhileLoop:
		case BodyStatementKind::DoWhileLoop:
		case BodyStatementKind::CounterLoop:
		case BodyStatementKind::ForLoop:
			++ioLineIndex;
			if (!CollectOriginalRawStatementNativeSegmentsRecursive(
					statement.block,
					nativeMethod,
					lineOffsets,
					methodReferences,
					variableReferences,
					constantReferences,
					depth + 1,
					ioLineIndex,
					outSegments)) {
				return false;
			}
			++ioLineIndex;
			break;
		case BodyStatementKind::SwitchBlock:
			for (const auto& caseItem : statement.cases) {
				++ioLineIndex;
				if (!CollectOriginalRawStatementNativeSegmentsRecursive(
						caseItem.block,
						nativeMethod,
						lineOffsets,
						methodReferences,
						variableReferences,
						constantReferences,
						depth + 1,
						ioLineIndex,
						outSegments)) {
					return false;
				}
			}
			if (!CollectOriginalRawStatementNativeSegmentsRecursive(
					statement.defaultBlock,
					nativeMethod,
					lineOffsets,
					methodReferences,
					variableReferences,
					constantReferences,
					depth + 1,
					ioLineIndex,
					outSegments)) {
				return false;
			}
			break;
		}
	}
	return true;
}

bool CollectOriginalRawStatementNativeSegments(
	const std::vector<BodyStatement>& statements,
	const BundleNativeMethodSnapshot& nativeMethod,
	std::vector<RawStatementNativeSegment>& outSegments)
{
	outSegments.clear();

	std::vector<std::int32_t> lineOffsets;
	std::vector<std::int32_t> methodReferences;
	std::vector<std::int32_t> variableReferences;
	std::vector<std::int32_t> constantReferences;
	if (!DecodeNativeLineOffsets(nativeMethod.lineOffset, lineOffsets) ||
		!DecodeNativeLineOffsets(nativeMethod.methodReference, methodReferences) ||
		!DecodeNativeLineOffsets(nativeMethod.variableReference, variableReferences) ||
		!DecodeNativeLineOffsets(nativeMethod.constantReference, constantReferences)) {
		return false;
	}

	size_t lineIndex = 0;
	return CollectOriginalRawStatementNativeSegmentsRecursive(
		statements,
		nativeMethod,
		lineOffsets,
		methodReferences,
		variableReferences,
		constantReferences,
		0,
		lineIndex,
		outSegments);
}

std::vector<size_t> BuildRawStatementReuseMatches(
	const std::vector<FlatNativeReuseStatement>& currentRawStatements,
	const std::vector<RawStatementNativeSegment>& originalRawSegments)
{
	const size_t currentCount = currentRawStatements.size();
	const size_t originalCount = originalRawSegments.size();
	std::vector<int> lcs((currentCount + 1) * (originalCount + 1), 0);
	const auto cell = [&](const size_t currentIndex, const size_t originalIndex) -> int& {
		return lcs[currentIndex * (originalCount + 1) + originalIndex];
	};

	for (size_t currentIndex = currentCount; currentIndex > 0; --currentIndex) {
		for (size_t originalIndex = originalCount; originalIndex > 0; --originalIndex) {
			const size_t i = currentIndex - 1;
			const size_t j = originalIndex - 1;
			if (AreRawStatementSegmentsEquivalent(currentRawStatements[i], originalRawSegments[j])) {
				cell(i, j) = cell(i + 1, j + 1) + 1;
			}
			else {
				cell(i, j) = (std::max)(cell(i + 1, j), cell(i, j + 1));
			}
		}
	}

	std::vector<size_t> matches(currentCount, (std::numeric_limits<size_t>::max)());
	size_t currentIndex = 0;
	size_t originalIndex = 0;
	while (currentIndex < currentCount && originalIndex < originalCount) {
		if (AreRawStatementSegmentsEquivalent(currentRawStatements[currentIndex], originalRawSegments[originalIndex])) {
			matches[currentIndex] = originalIndex;
			++currentIndex;
			++originalIndex;
			continue;
		}
		if (cell(currentIndex + 1, originalIndex) >= cell(currentIndex, originalIndex + 1)) {
			++currentIndex;
		}
		else {
			++originalIndex;
		}
	}
	return matches;
}

std::string NormalizeNativeSourceLineForReuse(const std::string& line)
{
	return TrimAsciiCopy(line);
}

bool CollectNativeReusableSourceLines(
	const std::vector<std::string>& lines,
	std::vector<std::string>& outLines)
{
	outLines.clear();
	for (const auto& line : lines) {
		if (IsBlankLine(line)) {
			continue;
		}
		outLines.push_back(NormalizeNativeSourceLineForReuse(line));
	}
	return true;
}

bool LooksLikeReusableObjectMethodLine(const std::string& code);

bool TryBuildMethodCodeDataWithNativeSourceLineReuse(
	const std::vector<std::string>& currentLines,
	const std::vector<std::string>& originalLines,
	const BundleNativeMethodSnapshot& nativeMethod,
	RestoreMethod& outMethod)
{
	if (nativeMethod.expressionData.empty()) {
		return false;
	}

	std::vector<std::string> currentReusableLines;
	std::vector<std::string> originalReusableLines;
	CollectNativeReusableSourceLines(currentLines, currentReusableLines);
	CollectNativeReusableSourceLines(originalLines, originalReusableLines);
	if (currentReusableLines.size() != originalReusableLines.size()) {
		return false;
	}

	std::vector<std::int32_t> offsets;
	std::vector<std::int32_t> methodReferences;
	std::vector<std::int32_t> variableReferences;
	std::vector<std::int32_t> constantReferences;
	if (!DecodeNativeLineOffsets(nativeMethod.lineOffset, offsets) ||
		!DecodeNativeLineOffsets(nativeMethod.methodReference, methodReferences) ||
		!DecodeNativeLineOffsets(nativeMethod.variableReference, variableReferences) ||
		!DecodeNativeLineOffsets(nativeMethod.constantReference, constantReferences) ||
		offsets.size() != originalReusableLines.size()) {
		return false;
	}

	std::int32_t maxBlockEnd = 0;
	if (!DecodeNativeBlockMaxEnd(nativeMethod.blockOffset, maxBlockEnd)) {
		return false;
	}

	MethodCodeWriter writer;
	bool changedInsideNativeBlock = false;
	for (size_t lineIndex = 0; lineIndex < currentReusableLines.size(); ++lineIndex) {
		const size_t begin = static_cast<size_t>(offsets[lineIndex]);
		const size_t end =
			lineIndex + 1 < offsets.size()
				? static_cast<size_t>(offsets[lineIndex + 1])
				: nativeMethod.expressionData.size();
		if (begin > end || end > nativeMethod.expressionData.size()) {
			return false;
		}

		if (currentReusableLines[lineIndex] == originalReusableLines[lineIndex]) {
			writer.WriteNativeExpressionStatement(
				std::vector<std::uint8_t>(
					nativeMethod.expressionData.begin() + static_cast<std::ptrdiff_t>(begin),
					nativeMethod.expressionData.begin() + static_cast<std::ptrdiff_t>(end)),
				CollectRelativeReferencesForSegment(methodReferences, begin, end),
				CollectRelativeReferencesForSegment(variableReferences, begin, end),
				CollectRelativeReferencesForSegment(constantReferences, begin, end));
			continue;
		}

		if (LooksLikeReusableObjectMethodLine(currentReusableLines[lineIndex])) {
			return false;
		}
		if (offsets[lineIndex] < maxBlockEnd) {
			changedInsideNativeBlock = true;
		}
		bool mask = false;
		std::string code;
		ExtractMaskPrefix(currentReusableLines[lineIndex], mask, code);
		code = TrimAsciiCopy(code);
		if (StartsWith(code, ".")) {
			return false;
		}
		writer.WriteRawStatement(mask, code);
	}

	outMethod.lineOffset = writer.TakeLineOffset();
	outMethod.blockOffset = changedInsideNativeBlock ? writer.TakeBlockOffset() : nativeMethod.blockOffset;
	outMethod.methodReference = writer.TakeMethodReference();
	outMethod.variableReference = writer.TakeVariableReference();
	outMethod.constantReference = writer.TakeConstantReference();
	outMethod.expressionData = writer.TakeExpressionData();
	return true;
}

struct NativeExpressionSegment {
	size_t begin = 0;
	size_t end = 0;
};

struct EncodedNativeExpression {
	std::vector<std::uint8_t> data;
	std::vector<std::int32_t> methodReferences;
	std::vector<std::int32_t> variableReferences;
	std::vector<std::int32_t> constantReferences;
};

struct NativeObjectVariableSymbol {
	std::int32_t id = 0;
	std::int32_t typeId = 0;
};

struct NativeObjectMemberSymbol {
	std::int32_t id = 0;
	std::int32_t ownerTypeId = 0;
	std::int32_t typeId = 0;
};

using NativeFunctionSymbol = CallableSymbol;

struct NativeConstantSymbol {
	std::int16_t libraryId = -2;
	std::int32_t id = 0;
};

struct NativeObjectMethodEncodeContext : CallableBindingTables {
	BindingCandidates functions, variables, constants, locals;
	std::unordered_map<std::int32_t, BindingCandidates> members;
	MethodReferenceBinding binding;
	std::unordered_map<std::string, NativeObjectVariableSymbol> variablesByName;
	std::unordered_map<std::int32_t, std::unordered_map<std::string, NativeObjectMemberSymbol>> membersByOwnerType;
	std::unordered_map<std::string, NativeConstantSymbol> constantsByName;
	std::unordered_map<std::string, NativeFunctionSymbol> referenceFunctions;
	std::unordered_map<std::string, NativeConstantSymbol> referenceConstants;
	std::unordered_map<std::string, NativeObjectMemberSymbol> referenceMembers;
	const TypeResolver* typeResolver = nullptr;
	std::int32_t currentOwnerTypeId = 0;
	NativeObjectVariableSymbol currentWindowSelf;
};

bool StartsWithAt(const std::string& text, const size_t offset, const std::string_view token)
{
	return offset <= text.size() &&
		token.size() <= text.size() - offset &&
		std::string_view(text.data() + offset, token.size()) == token;
}

bool TryGetNativeTextQuoteLength(const std::string& text, const size_t offset, size_t& outLength)
{
	if (StartsWithAt(text, offset, kTextLiteralLeftQuote)) {
		outLength = std::strlen(kTextLiteralLeftQuote);
		return true;
	}
	if (StartsWithAt(text, offset, kTextLiteralRightQuote)) {
		outLength = std::strlen(kTextLiteralRightQuote);
		return true;
	}
	outLength = 0;
	return false;
}

bool IsNativeLogicalOperatorBoundary(const std::string& text, const size_t offset)
{
	if (offset >= text.size()) {
		return true;
	}
	const unsigned char ch = static_cast<unsigned char>(text[offset]);
	return std::isspace(ch) != 0 ||
		ch == '(' || ch == ')' || ch == '[' || ch == ']' || ch == ',' ||
		ch == '+' || ch == '-' || ch == '*' || ch == '/' || ch == '\\' || ch == '%' ||
		ch == '<' || ch == '>' || ch == '=' || ch == '!' || ch == '&' || ch == '|' || ch == '?';
}

std::string NormalizeNativeOperatorSyntaxForParsing(const std::string& text)
{
	struct OperatorAlias {
		std::string_view source;
		std::string_view target;
		bool needsWordBoundary = false;
	};
	constexpr std::array<OperatorAlias, 20> kAliases = {
		OperatorAlias{ "≠", "!=" },
		{ "≤", "<=" },
		{ "≥", ">=" },
		{ "<>", "!=" },
		{ "％", "%" },
		{ "!=", "!=" },
		{ "<=", "<=" },
		{ ">=", ">=" },
		{ "==", "==" },
		{ "?=", "?=" },
		{ "=", "==" },
		{ "＝", "==" },
		{ "＜", "<" },
		{ "＞", ">" },
		{ "＋", "+" },
		{ "－", "-" },
		{ "×", "*" },
		{ "÷", "/" },
		{ "且", "&&", true },
		{ "或", "||", true },
	};

	std::string normalized;
	normalized.reserve(text.size());
	bool inChineseQuote = false;
	bool inAsciiQuote = false;
	for (size_t index = 0; index < text.size();) {
		size_t quoteLength = 0;
		if (!inAsciiQuote && TryGetNativeTextQuoteLength(text, index, quoteLength)) {
			inChineseQuote = !inChineseQuote;
			normalized.append(text, index, quoteLength);
			index += quoteLength;
			continue;
		}
		if (!inChineseQuote && text[index] == '"') {
			inAsciiQuote = !inAsciiQuote;
			normalized.push_back(text[index++]);
			continue;
		}

		bool replaced = false;
		if (!inChineseQuote && !inAsciiQuote) {
			for (const auto& alias : kAliases) {
				if (!StartsWithAt(text, index, alias.source)) {
					continue;
				}
				if (alias.needsWordBoundary &&
					(!IsNativeLogicalOperatorBoundary(text, index == 0 ? text.size() : index - 1) ||
						!IsNativeLogicalOperatorBoundary(text, index + alias.source.size()))) {
					continue;
				}
				normalized.append(alias.target);
				index += alias.source.size();
				replaced = true;
				break;
			}
		}
		if (!replaced) {
			const char* current = text.c_str() + index;
			const size_t length = (std::min)(text.size() - index,
				static_cast<size_t>(CharNextExA(CP_ACP, current, 0) - current));
			normalized.append(text, index, length);
			index += length;
		}
	}
	return normalized;
}

bool SplitTopLevelExpressionByChar(
	const std::string& text,
	const char separator,
	std::vector<std::string>& outParts)
{
	outParts.clear();
	std::string current;
	int parenDepth = 0;
	bool inChineseQuote = false;
	bool inAsciiQuote = false;
	for (size_t index = 0; index < text.size(); ++index) {
		size_t quoteLength = 0;
		if (!inAsciiQuote && TryGetNativeTextQuoteLength(text, index, quoteLength)) {
			inChineseQuote = !inChineseQuote;
			current.append(text, index, quoteLength);
			index += quoteLength - 1;
			continue;
		}
		if (!inChineseQuote && text[index] == '"') {
			inAsciiQuote = !inAsciiQuote;
			current.push_back(text[index]);
			continue;
		}
		if (!inChineseQuote && !inAsciiQuote) {
			if (text[index] == '(') {
				++parenDepth;
			}
			else if (text[index] == ')' && parenDepth > 0) {
				--parenDepth;
			}
			else if (text[index] == separator && parenDepth == 0) {
				outParts.push_back(TrimAsciiCopy(current));
				current.clear();
				continue;
			}
		}
		current.push_back(text[index]);
	}
	outParts.push_back(TrimAsciiCopy(current));
	return !inChineseQuote && !inAsciiQuote && parenDepth == 0;
}

bool CollectTopLevelOperatorPositions(
	const std::string& text,
	const std::string_view token,
	std::vector<size_t>& outPositions)
{
	outPositions.clear();
	if (token.empty()) {
		return false;
	}

	int parenDepth = 0;
	int bracketDepth = 0;
	int braceDepth = 0;
	bool inChineseQuote = false;
	bool inAsciiQuote = false;
	for (size_t index = 0; index < text.size(); ++index) {
		size_t quoteLength = 0;
		if (!inAsciiQuote && TryGetNativeTextQuoteLength(text, index, quoteLength)) {
			inChineseQuote = !inChineseQuote;
			index += quoteLength - 1;
			continue;
		}
		if (IsDBCSLeadByteEx(CP_ACP, static_cast<BYTE>(text[index])) && index + 1 < text.size()) {
			++index;
			continue;
		}
		if (!inChineseQuote && text[index] == '"') {
			inAsciiQuote = !inAsciiQuote;
			continue;
		}
		if (inChineseQuote || inAsciiQuote) {
			continue;
		}
		if (text[index] == '(') {
			++parenDepth;
			continue;
		}
		if (text[index] == ')' && parenDepth > 0) {
			--parenDepth;
			continue;
		}
		if (text[index] == '[') { ++bracketDepth; continue; }
		if (text[index] == ']') { --bracketDepth; continue; }
		if (text[index] == '{') { ++braceDepth; continue; }
		if (text[index] == '}') { --braceDepth; continue; }
		if (parenDepth == 0 && bracketDepth == 0 && braceDepth == 0 && StartsWithAt(text, index, token)) {
			outPositions.push_back(index);
			index += token.size() - 1;
		}
	}
	return !inChineseQuote && !inAsciiQuote && parenDepth == 0 && bracketDepth == 0 && braceDepth == 0;
}

bool TrySplitTopLevelExpressionByToken(
	const std::string& text,
	const std::string_view token,
	std::vector<std::string>& outParts)
{
	outParts.clear();
	std::vector<size_t> positions;
	if (!CollectTopLevelOperatorPositions(text, token, positions) || positions.empty()) {
		return false;
	}

	size_t begin = 0;
	for (const size_t pos : positions) {
		outParts.push_back(TrimAsciiCopy(text.substr(begin, pos - begin)));
		begin = pos + token.size();
	}
	outParts.push_back(TrimAsciiCopy(text.substr(begin)));
	return true;
}

bool IsUnaryMinusContext(const std::string& text, const size_t pos)
{
	if (pos >= text.size() || text[pos] != '-') {
		return false;
	}

	// 从头取前一个字符。汉字的第二个字节可能与“\”“|”相同，不能直接向前看一个字节。
	char previous = 0;
	for (size_t index = 0; index < pos; ++index) {
		const auto byte = static_cast<BYTE>(text[index]);
		if (std::isspace(byte) == 0) previous = text[index];
		if (IsDBCSLeadByteEx(CP_ACP, byte) && index + 1 < pos) ++index;
	}
	return previous == 0 ||
		previous == '(' ||
		previous == ',' ||
		previous == '+' ||
		previous == '-' ||
		previous == '*' ||
		previous == '/' ||
		previous == '\\' ||
		previous == '%' ||
		previous == '<' ||
		previous == '>' ||
		previous == '=' ||
		previous == '!' ||
		previous == '&' ||
		previous == '|' ||
		previous == '?';
}

// 左结合运算只合并末尾连续的同种运算符，前面的混合运算交给首个参数递归解析。
bool SplitNativeArithmeticChain(
	const std::string& text,
	std::string_view operators,
	std::vector<std::string>& parts,
	char& selected)
{
	std::vector<size_t> positions;
	for (const char op : operators) {
		std::vector<size_t> found;
		if (!CollectTopLevelOperatorPositions(text, std::string_view(&op, 1), found)) return false;
		for (const size_t pos : found) {
			if (op != '-' || !IsUnaryMinusContext(text, pos)) positions.push_back(pos);
		}
	}
	if (positions.empty()) return false;
	std::sort(positions.begin(), positions.end());
	selected = text[positions.back()];
	auto first = positions.end() - 1;
	while (first != positions.begin() && text[*(first - 1)] == selected) --first;
	parts.clear();
	size_t begin = 0;
	for (; first != positions.end(); ++first) {
		parts.push_back(TrimAsciiCopy(text.substr(begin, *first - begin)));
		begin = *first + 1;
	}
	parts.push_back(TrimAsciiCopy(text.substr(begin)));
	return true;
}

std::string ExtractReusableObjectMethodKey(const std::string& code)
{
	const std::string trimmed = TrimAsciiCopy(code);
	if (trimmed.empty() || trimmed.front() == '\'') {
		return {};
	}
	const size_t callPos = trimmed.find('(');
	if (callPos == std::string::npos) {
		return {};
	}
	const size_t dotPos = trimmed.rfind('.', callPos);
	if (dotPos == std::string::npos || dotPos + 1 >= callPos) {
		return {};
	}
	std::string memberName = TrimAsciiCopy(trimmed.substr(dotPos + 1, callPos - dotPos - 1));
	if (memberName.empty() || memberName.find('=') != std::string::npos) {
		return {};
	}
	return TypeResolver::NormalizeTypeName(memberName);
}

struct ParsedNativeObjectCallLine {
	std::string objectName;
	std::string methodName;
	std::vector<std::string> args;
};

bool SplitNativeObjectCallArguments(const std::string& text, std::vector<std::string>& outArgs)
{
	outArgs.clear();
	if (TrimAsciiCopy(text).empty()) {
		return true;
	}
	std::string current;
	int parenDepth = 0;
	int braceDepth = 0;
	bool inChineseQuote = false;
	bool inAsciiQuote = false;
	for (size_t index = 0; index < text.size(); ++index) {
		size_t quoteLength = 0;
		if (!inAsciiQuote && TryGetNativeTextQuoteLength(text, index, quoteLength)) {
			inChineseQuote = !inChineseQuote;
			current.append(text, index, quoteLength);
			index += quoteLength - 1;
			continue;
		}
		if (IsDBCSLeadByteEx(CP_ACP, static_cast<BYTE>(text[index])) && index + 1 < text.size()) {
			current.append(text, index, 2);
			++index;
			continue;
		}
		if (!inChineseQuote && text[index] == '"') {
			inAsciiQuote = !inAsciiQuote;
			current.push_back(text[index]);
			continue;
		}
		if (!inChineseQuote && !inAsciiQuote) {
			if (text[index] == '(') {
				++parenDepth;
			}
			else if (text[index] == ')' && parenDepth > 0) {
				--parenDepth;
			}
			else if (text[index] == '{') {
				++braceDepth;
			}
			else if (text[index] == '}' && braceDepth > 0) {
				--braceDepth;
			}
			else if (text[index] == ',' && parenDepth == 0 && braceDepth == 0) {
				outArgs.push_back(TrimAsciiCopy(current));
				current.clear();
				continue;
			}
		}
		current.push_back(text[index]);
	}
	outArgs.push_back(TrimAsciiCopy(current));
	return !inChineseQuote && !inAsciiQuote && parenDepth == 0 && braceDepth == 0;
}

bool ParseNativeObjectCallLine(const std::string& code, ParsedNativeObjectCallLine& outCall);

struct ParsedNativeFunctionCallExpression {
	std::string name;
	std::vector<std::string> args;
};

bool ParseNativeFunctionCallExpression(
	const std::string& rawExpression,
	ParsedNativeFunctionCallExpression& outCall)
{
	outCall = {};
	const std::string expression = TrimAsciiCopy(rawExpression);
	if (expression.empty() || expression.back() != ')') {
		return false;
	}
	const auto parsed = ParseSourceExpression(expression);
	if (!parsed.IsValid() || parsed.root->kind != SourceExpressionKind::Call) return false;

	int parenDepth = 0;
	bool inChineseQuote = false;
	bool inAsciiQuote = false;
	size_t callPos = std::string::npos;
	for (size_t index = 0; index < expression.size(); ++index) {
		size_t quoteLength = 0;
		if (!inAsciiQuote && TryGetNativeTextQuoteLength(expression, index, quoteLength)) {
			inChineseQuote = !inChineseQuote;
			index += quoteLength - 1;
			continue;
		}
		if (IsDBCSLeadByteEx(CP_ACP, static_cast<BYTE>(expression[index])) && index + 1 < expression.size()) {
			++index;
			continue;
		}
		if (!inChineseQuote && expression[index] == '"') {
			inAsciiQuote = !inAsciiQuote;
			continue;
		}
		if (inChineseQuote || inAsciiQuote) {
			continue;
		}
		if (expression[index] == '(') {
			if (parenDepth == 0) {
				callPos = index;
			}
			++parenDepth;
		}
		else if (expression[index] == ')') {
			--parenDepth;
			if (parenDepth < 0) {
				return false;
			}
		}
	}
	if (callPos == std::string::npos || parenDepth != 0 || inChineseQuote || inAsciiQuote) {
		return false;
	}

	outCall.name = TrimAsciiCopy(expression.substr(0, callPos));
	if (outCall.name.empty()) {
		return false;
	}
	const std::string argText = expression.substr(callPos + 1, expression.size() - callPos - 2);
	return SplitNativeObjectCallArguments(argText, outCall.args);
}

bool ParseNativeObjectCallLine(const std::string& code, ParsedNativeObjectCallLine& outCall)
{
	outCall = {};
	ParsedNativeFunctionCallExpression call;
	if (!ParseNativeFunctionCallExpression(code, call)) return false;
	const auto parsed = ParseSourceExpression(code);
	if (parsed.root->children.empty() || parsed.root->children[0]->kind != SourceExpressionKind::Member) return false;
	const size_t dot = call.name.rfind('.');
	if (dot == std::string::npos) return false;
	outCall.objectName = TrimAsciiCopy(call.name.substr(0, dot));
	outCall.methodName = TrimAsciiCopy(call.name.substr(dot + 1));
	outCall.args = std::move(call.args);
	return !outCall.objectName.empty() && !outCall.methodName.empty();
}

struct ParsedNativeVariableAccessStep {
	enum class Kind {
		ArrayIndex,
		Member,
	};

	Kind kind = Kind::ArrayIndex;
	std::string indexExpression;
	NativeObjectMemberSymbol member;
};

struct ParsedNativeVariableAccessExpression {
	NativeObjectVariableSymbol base;
	std::string baseName;
	std::int32_t typeId = 0;
	std::vector<ParsedNativeVariableAccessStep> steps;
};

std::string StripOuterParentheses(std::string expression);

bool FindNativeAccessClosingBracket(const std::string& text, const size_t openPos, size_t& outClosePos)
{
	if (openPos >= text.size() || text[openPos] != '[') {
		return false;
	}
	int bracketDepth = 1;
	int parenDepth = 0;
	bool inChineseQuote = false;
	bool inAsciiQuote = false;
	for (size_t index = openPos + 1; index < text.size(); ++index) {
		size_t quoteLength = 0;
		if (!inAsciiQuote && TryGetNativeTextQuoteLength(text, index, quoteLength)) {
			inChineseQuote = !inChineseQuote;
			index += quoteLength - 1;
			continue;
		}
		if (IsDBCSLeadByteEx(CP_ACP, static_cast<BYTE>(text[index])) && index + 1 < text.size()) {
			++index;
			continue;
		}
		if (!inChineseQuote && text[index] == '"') {
			inAsciiQuote = !inAsciiQuote;
			continue;
		}
		if (inChineseQuote || inAsciiQuote) {
			continue;
		}
		if (text[index] == '(') {
			++parenDepth;
			continue;
		}
		if (text[index] == ')' && parenDepth > 0) {
			--parenDepth;
			continue;
		}
		if (text[index] == '[') {
			++bracketDepth;
			continue;
		}
		if (text[index] == ']') {
			--bracketDepth;
			if (bracketDepth == 0) {
				outClosePos = index;
				return parenDepth == 0;
			}
		}
	}
	return false;
}

bool TryResolveNativeMember(
	const std::int32_t ownerTypeId,
	const std::string& rawMemberName,
	const NativeObjectMethodEncodeContext& context,
	NativeObjectMemberSymbol& outMember)
{
	const auto name = TypeResolver::NormalizeTypeName(rawMemberName);
	if (const auto it = context.referenceMembers.find(name); it != context.referenceMembers.end()) {
		outMember = it->second;
		return true;
	}
	std::unordered_set<std::int32_t> visited;
	for (auto owner = ownerTypeId; owner > 0 && visited.insert(owner).second;) {
		if (const auto members = context.membersByOwnerType.find(owner);
			members != context.membersByOwnerType.end()) {
			if (const auto member = members->second.find(name); member != members->second.end()) {
				outMember = member->second;
				if (const auto table = context.members.find(owner); table != context.members.end()) {
					const auto target = context.binding.Choose(name, "member", {-2, outMember.id, outMember.typeId},
						table->second.Find(name));
					outMember = {target.id, owner, target.type};
				}
				return outMember.id != 0;
			}
		}
		SupportLibraryTypeInfo::Member member;
		if (context.typeResolver != nullptr &&
			context.typeResolver->TryResolveSupportTypeMember(owner, rawMemberName, member)) {
			outMember = NativeObjectMemberSymbol{ member.id, owner, member.typeId };
			const auto table = context.typeResolver->supportMembers.find(owner);
			if (table != context.typeResolver->supportMembers.end()) {
				const auto target = context.binding.Choose(name, "member",
					{static_cast<std::int16_t>((owner >> 16) - 1), member.id, member.typeId}, table->second.Find(name));
				if (target.id != member.id) outMember = {target.id, owner, target.type};
			}
			return true;
		}
		const auto base = context.baseTypes.find(owner);
		if (base == context.baseTypes.end()) break;
		owner = base->second;
	}
	outMember = {};
	return false;
}

bool ParseNativeVariableAccessExpression(
	const std::string& rawExpression,
	const NativeObjectMethodEncodeContext& context,
	ParsedNativeVariableAccessExpression& outAccess,
	std::string* outError = nullptr)
{
	outAccess = {};
	const std::string expression = StripOuterParentheses(rawExpression);
	if (expression.empty()) {
		if (outError != nullptr) {
			*outError = "access_expression_empty";
		}
		return false;
	}

	size_t pos = 0;
	while (pos < expression.size() && std::isspace(static_cast<unsigned char>(expression[pos]))) {
		++pos;
	}
	const size_t baseBegin = pos;
	while (pos < expression.size() && expression[pos] != '[' && expression[pos] != '.') {
		++pos;
	}
	const std::string baseName = TrimAsciiCopy(expression.substr(baseBegin, pos - baseBegin));
	const auto variableIt = context.variablesByName.find(TypeResolver::NormalizeTypeName(baseName));
	outAccess.baseName = baseName;
	if (variableIt != context.variablesByName.end() && variableIt->second.id != 0) {
		const auto target = context.binding.Choose(baseName, "variable",
			{-2, variableIt->second.id, variableIt->second.typeId},
			context.variables.Find(baseName), context.locals.Find(baseName));
		outAccess.base = {target.id, target.type};
		outAccess.typeId = target.type;
	}
	else {
		// 无声明变量遮蔽时，允许省略当前窗口的属性限定名称。
		NativeObjectMemberSymbol member;
		if (context.currentWindowSelf.id == 0 ||
			!TryResolveNativeMember(context.currentWindowSelf.typeId, baseName, context, member)) {
			if (outError != nullptr) *outError = "access_base_variable_not_found: " + baseName;
			return false;
		}
		outAccess.base = context.currentWindowSelf;
		outAccess.typeId = member.typeId;
		ParsedNativeVariableAccessStep step;
		step.kind = ParsedNativeVariableAccessStep::Kind::Member;
		step.member = member;
		outAccess.steps.push_back(std::move(step));
	}
	while (pos < expression.size()) {
		while (pos < expression.size() && std::isspace(static_cast<unsigned char>(expression[pos]))) {
			++pos;
		}
		if (pos >= expression.size()) {
			break;
		}
		if (expression[pos] == '[') {
			size_t closePos = std::string::npos;
			if (!FindNativeAccessClosingBracket(expression, pos, closePos)) {
				if (outError != nullptr) {
					*outError = "access_array_index_unclosed: " + expression;
				}
				return false;
			}
			ParsedNativeVariableAccessStep step;
			step.kind = ParsedNativeVariableAccessStep::Kind::ArrayIndex;
			step.indexExpression = TrimAsciiCopy(expression.substr(pos + 1, closePos - pos - 1));
			if (step.indexExpression.empty()) {
				if (outError != nullptr) {
					*outError = "access_array_index_empty: " + expression;
				}
				return false;
			}
			outAccess.steps.push_back(std::move(step));
			pos = closePos + 1;
			continue;
		}
		if (expression[pos] == '.') {
			++pos;
			const size_t memberBegin = pos;
			while (pos < expression.size() && expression[pos] != '[' && expression[pos] != '.') {
				++pos;
			}
			const std::string memberName = TrimAsciiCopy(expression.substr(memberBegin, pos - memberBegin));
			if (memberName.empty()) {
				if (outError != nullptr) {
					*outError = "access_member_empty: " + expression;
				}
				return false;
			}
			NativeObjectMemberSymbol member;
			if (!TryResolveNativeMember(outAccess.typeId, memberName, context, member)) {
				if (outError != nullptr) {
					*outError = "access_member_not_found: " + memberName + " ownerType=" + std::to_string(outAccess.typeId);
				}
				return false;
			}
			ParsedNativeVariableAccessStep step;
			step.kind = ParsedNativeVariableAccessStep::Kind::Member;
			step.member = member;
			outAccess.typeId = member.typeId;
			outAccess.steps.push_back(std::move(step));
			continue;
		}
		if (outError != nullptr) {
			*outError = "access_expression_invalid: " + expression;
		}
		return false;
	}
	return true;
}

void WriteNativeCallHeader(
	ByteWriter& writer,
	const std::int32_t methodId,
	const std::int16_t libraryId,
	const std::int16_t flags,
	const std::optional<std::string>& comment = std::nullopt)
{
	writer.WriteI32(methodId);
	writer.WriteI16(libraryId);
	writer.WriteI16(flags);
	writer.WriteBStr(std::nullopt);
	writer.WriteCommentBStr(comment);
}

std::string StripOuterParentheses(std::string expression)
{
	expression = TrimAsciiCopy(std::move(expression));
	while (expression.size() >= 2 && expression.front() == '(' && expression.back() == ')') {
		int parenDepth = 0;
		bool inChineseQuote = false;
		bool inAsciiQuote = false;
		bool wrapsWholeExpression = true;
		for (size_t index = 0; index < expression.size(); ++index) {
			size_t quoteLength = 0;
			if (!inAsciiQuote && TryGetNativeTextQuoteLength(expression, index, quoteLength)) {
				inChineseQuote = !inChineseQuote;
				index += quoteLength - 1;
				continue;
			}
			if (IsDBCSLeadByteEx(CP_ACP, static_cast<BYTE>(expression[index])) && index + 1 < expression.size()) {
				++index;
				continue;
			}
			if (!inChineseQuote && expression[index] == '"') {
				inAsciiQuote = !inAsciiQuote;
				continue;
			}
			if (inChineseQuote || inAsciiQuote) {
				continue;
			}
			if (expression[index] == '(') {
				++parenDepth;
			}
			else if (expression[index] == ')') {
				--parenDepth;
				if (parenDepth == 0 && index + 1 != expression.size()) {
					wrapsWholeExpression = false;
					break;
				}
			}
		}
		if (!wrapsWholeExpression || parenDepth != 0 || inChineseQuote || inAsciiQuote) {
			break;
		}
		expression = TrimAsciiCopy(expression.substr(1, expression.size() - 2));
	}
	return expression;
}

bool TryResolveNativeFunction(
	const std::string& rawName,
	const NativeObjectMethodEncodeContext& context,
	NativeFunctionSymbol& outSymbol,
	const std::optional<size_t> argumentCount = std::nullopt)
{
	if (const auto it = context.referenceFunctions.find(TypeResolver::NormalizeTypeName(rawName)); it != context.referenceFunctions.end()) {
		outSymbol = it->second;
		return true;
	}
	const auto resolved = BindCallable(context, TypeResolver::NormalizeTypeName(rawName),
		context.currentOwnerTypeId, argumentCount, [&]() -> std::optional<CallableSymbol> {
			if (context.typeResolver == nullptr) return std::nullopt;
			SupportLibraryCommandInfo command;
			if (context.typeResolver->TryResolveSupportCommand(rawName, command) ||
				(context.currentWindowSelf.id != 0 && context.typeResolver->TryResolveSupportTypeMethod(
					context.currentWindowSelf.typeId, rawName, command)))
				return CallableSymbol{ command.libraryId, command.commandId, command.returnType };
			return std::nullopt;
		});
	outSymbol = resolved.value_or(CallableSymbol{});
	if (resolved && !resolved->qualified) {
		const auto key = TypeResolver::NormalizeTypeName(rawName);
		const auto target = context.binding.Choose(key, "function",
			{resolved->libraryId, resolved->methodId, resolved->returnType},
			context.functions.Find(key), context.typeResolver ? context.typeResolver->supportCommands.Find(key) : nullptr);
		if (target.id != resolved->methodId || target.library != resolved->libraryId)
			outSymbol = {target.library, target.id, target.type};
	}
	return resolved.has_value();
}

bool IsSemanticOnlyCoreSupportCommandName(const std::string& rawName)
{
	const std::string normalizedName = TypeResolver::NormalizeTypeName(rawName);
	if (normalizedName.empty()) {
		return false;
	}

	static const std::unordered_set<std::string> kSemanticOnlyCoreSupportCommands = {
		TypeResolver::NormalizeTypeName("到循环尾"),
		TypeResolver::NormalizeTypeName("跳出循环"),
		TypeResolver::NormalizeTypeName("返回"),
		TypeResolver::NormalizeTypeName("结束"),
		TypeResolver::NormalizeTypeName("取运行目录"),
	};
	return kSemanticOnlyCoreSupportCommands.contains(normalizedName);
}

bool IsSemanticOnlyCoreSupportCommandLine(
	const BodyStatement& statement,
	const NativeObjectMethodEncodeContext& context,
	std::string* outCommandName = nullptr)
{
	if (outCommandName != nullptr) {
		outCommandName->clear();
	}
	if (statement.kind != BodyStatementKind::Raw) {
		return false;
	}

	auto matchCommandName = [&](const std::string& rawName) -> bool {
		if (!IsSemanticOnlyCoreSupportCommandName(rawName)) {
			return false;
		}

		if (context.typeResolver != nullptr) {
			SupportLibraryCommandInfo commandInfo;
			if (context.typeResolver->TryResolveSupportCommand(rawName, commandInfo) &&
				commandInfo.libraryId == 0) {
				if (outCommandName != nullptr) {
					*outCommandName = TypeResolver::NormalizeTypeName(rawName);
				}
				return true;
			}
		}

		if (outCommandName != nullptr) {
			*outCommandName = TypeResolver::NormalizeTypeName(rawName);
		}
		return true;
	};

	ParsedNativeFunctionCallExpression call;
	if (ParseNativeFunctionCallExpression(statement.code, call) &&
		call.name.find('.') == std::string::npos &&
		matchCommandName(call.name)) {
		return true;
	}

	const std::string trimmedCode = TrimAsciiCopy(statement.code);
	static const std::array<const char*, 4> kSemanticOnlyCoreCommands = {
		"到循环尾",
		"跳出循环",
		"返回",
		"结束",
	};
	for (const char* commandName : kSemanticOnlyCoreCommands) {
		if (MatchesBodyTokenBoundary(trimmedCode, commandName) &&
			matchCommandName(commandName)) {
			return true;
		}
	}
	return false;
}

bool TryResolveNativeOwnerMethod(
	const std::int32_t ownerType,
	const std::string& rawName,
	const NativeObjectMethodEncodeContext& context,
	NativeFunctionSymbol& outSymbol)
{
	const std::string methodKey = TypeResolver::NormalizeTypeName(rawName);
	if (const auto it = context.referenceFunctions.find(methodKey); it != context.referenceFunctions.end()) {
		outSymbol = it->second;
		return true;
	}
	std::unordered_set<std::int32_t> visited;
	std::int32_t currentType = ownerType;
	while (currentType > 0 && visited.insert(currentType).second) {
		const auto ownerIt = context.methodsByOwnerType.find(currentType);
		if (ownerIt != context.methodsByOwnerType.end()) {
			const auto methodIt = ownerIt->second.find(methodKey);
			if (methodIt != ownerIt->second.end()) {
				outSymbol = methodIt->second;
				return true;
			}
		}
		if (context.typeResolver != nullptr) {
			SupportLibraryCommandInfo supportMethod;
			if (context.typeResolver->TryResolveSupportTypeMethod(currentType, rawName, supportMethod)) {
				outSymbol = NativeFunctionSymbol{ supportMethod.libraryId, supportMethod.commandId, supportMethod.returnType };
				return true;
			}
		}
		const auto base = context.baseTypes.find(currentType);
		if (base == context.baseTypes.end()) break;
		currentType = base->second;
	}
	outSymbol = {};
	return false;
}

bool TryResolveNativeExpressionType(
	const std::string& rawExpression,
	const NativeObjectMethodEncodeContext& context,
	std::int32_t& outTypeId)
{
	ParsedNativeVariableAccessExpression access;
	if (ParseNativeVariableAccessExpression(rawExpression, context, access)) {
		outTypeId = access.typeId;
		return outTypeId != 0;
	}
	const auto parsed = ParseSourceExpression(rawExpression);
	if (parsed.IsValid() && parsed.root->kind == SourceExpressionKind::Member) {
		std::vector<size_t> dots;
		CollectTopLevelOperatorPositions(rawExpression, ".", dots);
		std::int32_t ownerType = 0;
		NativeObjectMemberSymbol member;
		if (!dots.empty() && (TryResolveNativeExpressionType(rawExpression.substr(0, dots.back()), context, ownerType) ||
				context.referenceMembers.contains(TypeResolver::NormalizeTypeName(parsed.root->text))) &&
			TryResolveNativeMember(ownerType, parsed.root->text, context, member)) {
			outTypeId = member.typeId;
			return outTypeId != 0;
		}
	}
	ParsedNativeFunctionCallExpression call;
	if (ParseNativeFunctionCallExpression(rawExpression, call)) {
		NativeFunctionSymbol function;
		ParsedNativeObjectCallLine memberCall;
		if (ParseNativeObjectCallLine(rawExpression, memberCall)) {
			std::int32_t ownerType = 0;
			if (TryResolveNativeExpressionType(memberCall.objectName, context, ownerType) &&
				TryResolveNativeOwnerMethod(ownerType, memberCall.methodName, context, function)) {
				outTypeId = function.returnType;
				return outTypeId != 0;
			}
		}
		if (TryResolveNativeFunction(call.name, context, function, call.args.size())) {
			outTypeId = function.returnType;
			return outTypeId != 0;
		}
	}
	outTypeId = 0;
	return false;
}

bool TryEncodeNativeExpression(
	const std::string& rawExpression,
	const NativeObjectMethodEncodeContext& context,
	ByteWriter& writer,
	std::vector<std::int32_t>& methodReferences,
	std::vector<std::int32_t>& variableReferences,
	std::vector<std::int32_t>& constantReferences,
	std::string* outError);

bool TryEncodeNativeOperatorCall(
	const std::int32_t methodId,
	const std::vector<std::string>& args,
	const NativeObjectMethodEncodeContext& context,
	ByteWriter& writer,
	std::vector<std::int32_t>& methodReferences,
	std::vector<std::int32_t>& variableReferences,
	std::vector<std::int32_t>& constantReferences,
	std::string* outError, const BodyStatement* statement)
{
	writer.WriteU8(statement ? 0x6A : 0x21);
	WriteNativeCallHeader(writer, methodId, 0, statement && statement->mask ? 0x20 : 0,
		statement ? statement->fixedComment : std::nullopt);
	writer.WriteU8(0x36);
	for (const auto& arg : args) {
		if (!TryEncodeNativeExpression(arg, context, writer, methodReferences, variableReferences, constantReferences, outError)) {
			return false;
		}
	}
	writer.WriteU8(0x01);
	return true;
}

bool TryEncodeNativeOperatorExpression(
	const std::string& expression,
	const NativeObjectMethodEncodeContext& context,
	ByteWriter& writer,
	std::vector<std::int32_t>& methodReferences,
	std::vector<std::int32_t>& variableReferences,
	std::vector<std::int32_t>& constantReferences,
	std::string* outError, const BodyStatement* statement = nullptr)
{
	std::vector<std::string> parts;
	if (TrySplitTopLevelExpressionByToken(expression, "||", parts) && parts.size() > 1) {
		return TryEncodeNativeOperatorCall(46, parts, context, writer, methodReferences, variableReferences, constantReferences, outError, statement);
	}
	if (TrySplitTopLevelExpressionByToken(expression, "&&", parts) && parts.size() > 1) {
		return TryEncodeNativeOperatorCall(45, parts, context, writer, methodReferences, variableReferences, constantReferences, outError, statement);
	}

	constexpr std::array<std::pair<std::string_view, std::int32_t>, 7> kBinaryOperators = {
		std::pair<std::string_view, std::int32_t>{ "?=", 44 },
		{ "==", 38 },
		{ "!=", 39 },
		{ "<=", 42 },
		{ ">=", 43 },
		{ "<", 40 },
		{ ">", 41 },
	};
	size_t comparisonPosition = std::string::npos;
	size_t comparisonLength = 0;
	std::int32_t comparisonMethod = 0;
	for (const auto& [token, methodId] : kBinaryOperators) {
		std::vector<size_t> positions;
		if (!CollectTopLevelOperatorPositions(expression, token, positions)) continue;
		for (const size_t pos : positions) {
			if (token.size() == 1 && pos + 1 < expression.size() && expression[pos + 1] == '=') continue;
			if (comparisonPosition == std::string::npos || pos > comparisonPosition) {
				comparisonPosition = pos;
				comparisonLength = token.size();
				comparisonMethod = methodId;
			}
		}
	}
	if (comparisonPosition != std::string::npos) {
		parts = { TrimAsciiCopy(expression.substr(0, comparisonPosition)),
			TrimAsciiCopy(expression.substr(comparisonPosition + comparisonLength)) };
		return TryEncodeNativeOperatorCall(comparisonMethod, parts, context, writer,
			methodReferences, variableReferences, constantReferences, outError, statement);
	}

	// 与解包的 TryGetOperatorInfo 一致，求余、整除各自成级，乘除同级。
	constexpr std::array<std::string_view, 4> levels = { "+-", "%", "\\", "*/" };
	constexpr std::string_view arithmetic = "*/\\%+-";
	for (const auto level : levels) {
		char op = 0;
		if (!SplitNativeArithmeticChain(expression, level, parts, op)) continue;
		const auto method = 15 + static_cast<std::int32_t>(arithmetic.find(op));
		return TryEncodeNativeOperatorCall(method, parts, context, writer,
			methodReferences, variableReferences, constantReferences, outError, statement);
	}

	if (!expression.empty() && expression.front() == '-' && IsUnaryMinusContext(expression, 0)) {
		std::vector<std::string> unaryArgs;
		unaryArgs.push_back(TrimAsciiCopy(expression.substr(1)));
		return !unaryArgs.front().empty() &&
			TryEncodeNativeOperatorCall(21, unaryArgs, context, writer, methodReferences, variableReferences, constantReferences, outError, statement);
	}

	return false;
}

bool TryEncodeNativeIn38Expression(
	const std::string& rawExpression,
	const NativeObjectMethodEncodeContext& context,
	ByteWriter& writer,
	std::vector<std::int32_t>& methodReferences,
	std::vector<std::int32_t>& variableReferences,
	std::vector<std::int32_t>& constantReferences,
	const bool includeExpressionWrapper,
	std::string* outError = nullptr)
{
	ParsedNativeVariableAccessExpression access;
	std::string parseError;
	if (!ParseNativeVariableAccessExpression(rawExpression, context, access, &parseError)) {
		const auto parsed = ParseSourceExpression(rawExpression);
		if (parsed.IsValid() && parsed.root->kind == SourceExpressionKind::Member) {
			std::vector<size_t> dots;
			CollectTopLevelOperatorPositions(rawExpression, ".", dots);
			std::int32_t ownerType = 0;
			NativeObjectMemberSymbol member;
			if (!dots.empty() && (TryResolveNativeExpressionType(rawExpression.substr(0, dots.back()), context, ownerType) ||
				context.referenceMembers.contains(TypeResolver::NormalizeTypeName(parsed.root->text))) &&
				TryResolveNativeMember(ownerType, parsed.root->text, context, member)) {
				if (includeExpressionWrapper) {
					variableReferences.push_back(static_cast<std::int32_t>(writer.position()));
					writer.WriteU8(0x1D);
					writer.WriteU8(0x38);
				}
				if (!TryEncodeNativeIn38Expression(rawExpression.substr(0, dots.back()), context, writer,
					methodReferences, variableReferences, constantReferences, false, outError)) return false;
				writer.WriteU8(0x39);
				writer.WriteI32(member.id);
				writer.WriteI32(member.ownerTypeId);
				if (includeExpressionWrapper) writer.WriteU8(0x37);
				return true;
			}
		}
		if (!includeExpressionWrapper && parsed.IsValid() && parsed.root->kind != SourceExpressionKind::Member) {
			writer.WriteI32(epl_system_id::kIdNaV);
			writer.WriteU8(0x3A);
			return TryEncodeNativeExpression(rawExpression, context, writer,
				methodReferences, variableReferences, constantReferences, outError);
		}
		if (outError != nullptr) {
			*outError = parseError.empty() ? "in38_expression_not_found: " + StripOuterParentheses(rawExpression) : parseError;
		}
		return false;
	}

	if (includeExpressionWrapper) {
		variableReferences.push_back(static_cast<std::int32_t>(writer.position()));
		writer.WriteU8(0x1D);
		writer.WriteU8(0x38);
	}
	writer.WriteI32(access.base.id);
	for (const auto& step : access.steps) {
		if (step.kind == ParsedNativeVariableAccessStep::Kind::ArrayIndex) {
			writer.WriteU8(0x3A);
			ParsedNativeVariableAccessExpression indexAccess;
			if (ParseNativeVariableAccessExpression(step.indexExpression, context, indexAccess)) {
				// 下标内的 0x38 由外层变量链递归处理，不能作为独立引用表入口。
				writer.WriteU8(0x38);
				if (!TryEncodeNativeIn38Expression(step.indexExpression, context, writer,
					methodReferences, variableReferences, constantReferences, false, outError)) {
					return false;
				}
				writer.WriteU8(0x37);
			}
			else if (std::int32_t literalIndex = 0; TryParseInt32(TrimAsciiCopy(step.indexExpression), literalIndex)) {
				// 数组下标常量在 IDE 原生表达式中使用 0x3B + int32，不能按普通 double 字面量写入。
				writer.WriteU8(0x3B);
				writer.WriteI32(literalIndex);
			}
			else if (!TryEncodeNativeExpression(
						step.indexExpression,
						context,
						writer,
						methodReferences,
						variableReferences,
						constantReferences,
						outError)) {
				return false;
			}
			continue;
		}
		writer.WriteU8(0x39);
		writer.WriteI32(step.member.id);
		writer.WriteI32(step.member.ownerTypeId);
	}
	if (includeExpressionWrapper) {
		writer.WriteU8(0x37);
	}
	return true;
}

bool TryEncodeNativeCallExpression(
	const NativeFunctionSymbol& functionSymbol,
	const std::optional<std::string>& targetExpression,
	const std::vector<std::string>& args,
	const NativeObjectMethodEncodeContext& context,
	ByteWriter& writer,
	std::vector<std::int32_t>& methodReferences,
	std::vector<std::int32_t>& variableReferences,
	std::vector<std::int32_t>& constantReferences,
	std::string* outError = nullptr);

bool TryEncodeNativeExpression(
	const std::string& rawExpression,
	const NativeObjectMethodEncodeContext& context,
	ByteWriter& writer,
	std::vector<std::int32_t>& methodReferences,
	std::vector<std::int32_t>& variableReferences,
	std::vector<std::int32_t>& constantReferences,
	std::string* outError = nullptr)
{
	const std::string expression = NormalizeNativeOperatorSyntaxForParsing(StripOuterParentheses(rawExpression));
	if (expression.empty()) {
		writer.WriteU8(0x16);
		return true;
	}

	if (expression.front() == '&') {
		NativeFunctionSymbol functionSymbol;
		const std::string methodName = TrimAsciiCopy(expression.substr(1));
		if (!TryResolveNativeFunction(methodName, context, functionSymbol) ||
			(functionSymbol.libraryId != -2 && functionSymbol.libraryId != -3)) {
			if (outError != nullptr) {
				*outError = "method_pointer_not_found: " + methodName;
			}
			return false;
		}
		methodReferences.push_back(static_cast<std::int32_t>(writer.position()));
		writer.WriteU8(0x1E);
		writer.WriteI32(functionSymbol.methodId);
		return true;
	}

	const auto parsedExpression = ParseSourceExpression(expression);
	if (expression.front() == '#' && parsedExpression.IsValid() &&
		parsedExpression.root->kind == SourceExpressionKind::Member && context.typeResolver != nullptr) {
		const size_t dot = expression.find('.');
		const std::int32_t typeId = context.typeResolver->ResolveTypeId(expression.substr(1, dot - 1));
		SupportLibraryTypeInfo::Member member;
		if (!context.typeResolver->IsEnumeration(typeId) ||
			!context.typeResolver->TryResolveSupportTypeMember(typeId, expression.substr(dot + 1), member)) {
			if (outError != nullptr) *outError = "enum_member_not_found: " + expression;
			return false;
		}
		writer.WriteU8(0x23);
		writer.WriteI16(static_cast<std::int16_t>(typeId & 0xFFFF));
		writer.WriteI16(static_cast<std::int16_t>((typeId >> 16) & 0xFFFF));
		writer.WriteI32(member.id);
		return true;
	}
	if (parsedExpression.IsValid() && parsedExpression.root->kind == SourceExpressionKind::DateTimeLiteral) {
		double value = 0;
		if (!ParseSourceDateLiteral(expression, value)) {
			if (outError != nullptr) *outError = "invalid_date_literal: " + expression;
			return false;
		}
		writer.WriteU8(0x19);
		writer.WriteDouble(value);
		return true;
	}
	if (expression.front() == '#' && parsedExpression.IsValid() &&
		parsedExpression.root->kind == SourceExpressionKind::Name) {
		const std::string constantName = TrimAsciiCopy(expression.substr(1));
		if (const auto retired = context.referenceConstants.find(TypeResolver::NormalizeTypeName(constantName));
			retired != context.referenceConstants.end()) {
			constantReferences.push_back(static_cast<std::int32_t>(writer.position()));
			writer.WriteU8(0x1B);
			writer.WriteI32(retired->second.id);
			return true;
		}
		const auto key = TypeResolver::NormalizeTypeName(constantName);
		const auto constantIt = context.constantsByName.find(key);
		SupportLibraryConstantInfo support;
		if (constantIt != context.constantsByName.end() ||
			(context.typeResolver && context.typeResolver->TryResolveSupportConstant(key, support))) {
			const auto target = context.binding.Choose(key, "constant",
				constantIt != context.constantsByName.end()
					? BindingTarget{-2, constantIt->second.id} : BindingTarget{support.libraryId, support.constantId},
				context.constants.Find(key), context.typeResolver ? context.typeResolver->supportConstants.Find(key) : nullptr);
			if (target.library == -2) {
				constantReferences.push_back(static_cast<std::int32_t>(writer.position()));
				writer.WriteU8(0x1B);
				writer.WriteI32(target.id);
			}
			else {
				writer.WriteU8(0x1C);
				writer.WriteI16(static_cast<std::int16_t>(target.library + 1));
				writer.WriteI16(static_cast<std::int16_t>(target.id + 1));
			}
			return true;
		}
		if (outError != nullptr) {
			*outError = "constant_not_found: " + constantName;
		}
		return false;
	}

	if (expression.size() >= 2 && expression.front() == '{' && expression.back() == '}' &&
		parsedExpression.IsValid() && parsedExpression.root->kind == SourceExpressionKind::ByteSetLiteral) {
		std::vector<std::string> items;
		const std::string itemText = expression.substr(1, expression.size() - 2);
		if (!SplitNativeObjectCallArguments(itemText, items)) {
			if (outError != nullptr) {
				*outError = "array_literal_parse_failed: " + expression;
			}
			return false;
		}
		writer.WriteU8(0x1F);
		for (const auto& item : items) {
			if (!TryEncodeNativeExpression(
					item,
					context,
					writer,
					methodReferences,
					variableReferences,
					constantReferences,
					outError)) {
				return false;
			}
		}
		writer.WriteU8(0x20);
		return true;
	}

	ParsedNativeVariableAccessExpression accessExpression;
	std::string accessError;
	if (ParseNativeVariableAccessExpression(expression, context, accessExpression, &accessError) ||
		(parsedExpression.IsValid() && parsedExpression.root->kind == SourceExpressionKind::Member)) {
		return TryEncodeNativeIn38Expression(
			expression,
			context,
			writer,
			methodReferences,
			variableReferences,
			constantReferences,
			true,
			outError);
	}

	std::string textValue;
	bool isLongText = false;
	if (parsedExpression.IsValid() && parsedExpression.root->kind == SourceExpressionKind::TextLiteral &&
		TryDecodeExpressionTextLiteral(expression, textValue, isLongText) && !isLongText) {
		writer.WriteU8(0x1A);
		writer.WriteBStr(std::make_optional(textValue));
		return true;
	}

	if (const auto boolValue = ParseBoolLiteral(expression); boolValue.has_value()) {
		writer.WriteU8(0x18);
		writer.WriteI16(static_cast<std::int16_t>(*boolValue ? 1 : 0));
		return true;
	}

	double doubleValue = 0.0;
	if (TryParseDouble(expression, doubleValue)) {
		// IDE 生成的数值字面量使用 0x17 + double；0x3B int32 在部分支持库命令实参中会被 IDE 当成空参数。
		writer.WriteU8(0x17);
		writer.WriteDouble(doubleValue);
		return true;
	}

	std::string operatorError;
	if (TryEncodeNativeOperatorExpression(
			expression,
			context,
			writer,
			methodReferences,
			variableReferences,
			constantReferences,
			&operatorError)) {
		return true;
	}
	if (!operatorError.empty()) {
		if (outError != nullptr) *outError = operatorError;
		return false;
	}

	ParsedNativeFunctionCallExpression functionCall;
	if (ParseNativeFunctionCallExpression(expression, functionCall)) {
		ParsedNativeObjectCallLine memberCall;
		const auto qualified = context.functionsByName.find(TypeResolver::NormalizeTypeName(functionCall.name));
		std::int32_t targetTypeId = 0;
		const bool isMemberCall = ParseNativeObjectCallLine(expression, memberCall);
		const bool hasObjectTarget = isMemberCall &&
			TryResolveNativeExpressionType(memberCall.objectName, context, targetTypeId);
		if (isMemberCall && (hasObjectTarget || qualified == context.functionsByName.end() || !qualified->second.qualified)) {
			if (!hasObjectTarget && !context.referenceFunctions.contains(TypeResolver::NormalizeTypeName(memberCall.methodName))) {
				if (outError != nullptr) {
					*outError = "member_call_target_type_not_found: " + memberCall.objectName;
				}
				return false;
			}
			NativeFunctionSymbol methodSymbol;
			if (!TryResolveNativeOwnerMethod(targetTypeId, memberCall.methodName, context, methodSymbol)) {
				if (outError != nullptr) {
					*outError = "member_call_method_not_found: " + memberCall.objectName + "." + memberCall.methodName +
						" type=" + std::to_string(targetTypeId);
				}
				return false;
			}
			return TryEncodeNativeCallExpression(
				methodSymbol,
				memberCall.objectName,
				memberCall.args,
				context,
				writer,
				methodReferences,
				variableReferences,
				constantReferences,
				outError);
		}

		NativeFunctionSymbol functionSymbol;
		if (!TryResolveNativeFunction(functionCall.name, context, functionSymbol, functionCall.args.size())) {
			if (outError != nullptr) {
				*outError = "function_not_found: " + functionCall.name;
			}
			return false;
		}
		return TryEncodeNativeCallExpression(
			functionSymbol,
			std::nullopt,
			functionCall.args,
			context,
			writer,
			methodReferences,
			variableReferences,
			constantReferences,
			outError);
	}

	if (outError != nullptr) {
		*outError = "unsupported_expression: " + expression + " (" + accessError + ")";
	}
	return false;
}

bool TryEncodeNativeCallExpression(
	const NativeFunctionSymbol& functionSymbol,
	const std::optional<std::string>& targetExpression,
	const std::vector<std::string>& args,
	const NativeObjectMethodEncodeContext& context,
	ByteWriter& writer,
	std::vector<std::int32_t>& methodReferences,
	std::vector<std::int32_t>& variableReferences,
	std::vector<std::int32_t>& constantReferences,
	std::string* outError)
{
	const auto callOffset = static_cast<std::int32_t>(writer.position());
	if (targetExpression.has_value()) {
		variableReferences.push_back(callOffset);
	}
	if (functionSymbol.libraryId == -2 || functionSymbol.libraryId == -3) {
		methodReferences.push_back(callOffset);
	}

	writer.WriteU8(0x21);
	WriteNativeCallHeader(writer, functionSymbol.methodId, functionSymbol.libraryId, functionSymbol.qualified ? 0x10 : 0);
	if (targetExpression.has_value()) {
		writer.WriteU8(0x38);
		if (!TryEncodeNativeIn38Expression(
				*targetExpression,
				context,
				writer,
				methodReferences,
				variableReferences,
				constantReferences,
				false,
				outError)) {
			return false;
		}
		writer.WriteU8(0x37);
	}
	else {
		writer.WriteU8(0x36);
	}
	for (const auto& arg : args) {
		if (!TryEncodeNativeExpression(arg, context, writer, methodReferences, variableReferences, constantReferences, outError)) {
			if (outError != nullptr && outError->empty()) {
				*outError = "call_argument_encode_failed: " + arg;
			}
			return false;
		}
	}
	writer.WriteU8(0x01);
	return true;
}

bool TryEncodeNativeObjectMethodCallLine(
	const BodyStatement& statement,
	const NativeObjectMethodEncodeContext& context,
	EncodedNativeExpression& outExpression,
	std::string* outError = nullptr)
{
	outExpression = {};
	if (statement.kind != BodyStatementKind::Raw) {
		if (outError != nullptr) {
			*outError = "statement_is_not_raw";
		}
		return false;
	}

	ParsedNativeObjectCallLine call;
	if (!ParseNativeObjectCallLine(statement.code, call)) {
		if (outError != nullptr) {
			*outError = "object_call_parse_failed: " + statement.code;
		}
		return false;
	}

	std::int32_t targetTypeId = 0;
	if (!TryResolveNativeExpressionType(call.objectName, context, targetTypeId) &&
		!context.referenceFunctions.contains(TypeResolver::NormalizeTypeName(call.methodName))) {
		if (outError != nullptr) {
			*outError = "object_target_type_not_found: " + call.objectName;
		}
		return false;
	}

	NativeFunctionSymbol methodSymbol;
	if (!TryResolveNativeOwnerMethod(targetTypeId, call.methodName, context, methodSymbol)) {
		if (outError != nullptr) {
			*outError = "object_method_not_found: " + call.objectName + "." + call.methodName +
				" type=" + std::to_string(targetTypeId);
		}
		return false;
	}

	ByteWriter writer;
	writer.WriteU8(0x6A);
	WriteNativeCallHeader(writer, methodSymbol.methodId, methodSymbol.libraryId, static_cast<std::int16_t>(statement.mask ? 0x20 : 0), statement.fixedComment);
	if (methodSymbol.libraryId == -2 || methodSymbol.libraryId == -3) {
		outExpression.methodReferences.push_back(0);
	}
	outExpression.variableReferences.push_back(0);

	writer.WriteU8(0x38);
	if (!TryEncodeNativeIn38Expression(
			call.objectName,
			context,
			writer,
			outExpression.methodReferences,
			outExpression.variableReferences,
			outExpression.constantReferences,
			false,
			outError)) {
		return false;
	}
	writer.WriteU8(0x37);
	for (const auto& arg : call.args) {
		std::string expressionError;
		if (!TryEncodeNativeExpression(arg, context, writer, outExpression.methodReferences, outExpression.variableReferences, outExpression.constantReferences, &expressionError)) {
			if (outError != nullptr) {
				*outError = "argument_encode_failed: " + call.objectName + "." + call.methodName +
					" arg=\"" + arg + "\" " + expressionError;
			}
			return false;
		}
	}
	writer.WriteU8(0x01);
	outExpression.data = writer.TakeBytes();
	return true;
}

bool TryEncodeNativeFunctionCallStatementLine(
	const BodyStatement& statement,
	const NativeObjectMethodEncodeContext& context,
	EncodedNativeExpression& outExpression,
	std::string* outError = nullptr)
{
	outExpression = {};
	if (statement.kind != BodyStatementKind::Raw) {
		if (outError != nullptr) {
			*outError = "statement_is_not_raw";
		}
		return false;
	}

	ParsedNativeFunctionCallExpression call;
	if (!ParseNativeFunctionCallExpression(statement.code, call)) {
		if (outError != nullptr) {
			*outError = "function_call_parse_failed: " + statement.code;
		}
		return false;
	}

	// 类型限定的基类/程序集调用没有对象接收者；变量同名时仍走对象调用。
	if (const auto dot = call.name.rfind('.'); dot != std::string::npos) {
		std::int32_t receiverType = 0;
		const auto qualified = context.functionsByName.find(TypeResolver::NormalizeTypeName(call.name));
		if (TryResolveNativeExpressionType(call.name.substr(0, dot), context, receiverType) ||
			qualified == context.functionsByName.end() || !qualified->second.qualified) return false;
	}
	NativeFunctionSymbol functionSymbol;
	if (!TryResolveNativeFunction(call.name, context, functionSymbol, call.args.size())) {
		if (outError != nullptr) {
			*outError = "function_not_found: " + call.name;
		}
		return false;
	}

	ByteWriter writer;
	const auto callOffset = static_cast<std::int32_t>(writer.position());
	if (functionSymbol.libraryId == -2 || functionSymbol.libraryId == -3) {
		outExpression.methodReferences.push_back(callOffset);
	}
	writer.WriteU8(0x6A);
	WriteNativeCallHeader(writer, functionSymbol.methodId, functionSymbol.libraryId,
		static_cast<std::int16_t>((statement.mask ? 0x20 : 0) | (functionSymbol.qualified ? 0x10 : 0)), statement.fixedComment);
	writer.WriteU8(0x36);
	const bool needsDefaultReturnValue =
		functionSymbol.libraryId == 0 &&
		functionSymbol.methodId == 13 &&
		call.args.empty();
	if (needsDefaultReturnValue) {
		writer.WriteU8(0x16);
	}
	for (const auto& arg : call.args) {
		std::string expressionError;
		if (!TryEncodeNativeExpression(arg, context, writer, outExpression.methodReferences, outExpression.variableReferences, outExpression.constantReferences, &expressionError)) {
			if (outError != nullptr) {
				*outError = "function_argument_encode_failed: " + call.name +
					" arg=\"" + arg + "\" " + expressionError;
			}
			return false;
		}
	}
	writer.WriteU8(0x01);
	outExpression.data = writer.TakeBytes();
	return true;
}

bool TryEncodeNativeAssignmentLine(
	const BodyStatement& statement,
	const NativeObjectMethodEncodeContext& context,
	EncodedNativeExpression& outExpression,
	std::string* outError = nullptr)
{
	outExpression = {};
	if (statement.kind != BodyStatementKind::Raw) {
		if (outError != nullptr) {
			*outError = "statement_is_not_raw";
		}
		return false;
	}

	size_t assignOffset = std::string::npos;
	size_t assignLength = 0;
	if (!FindSourceTopLevelAssignment(statement.code, assignOffset, assignLength)) {
		if (outError != nullptr) {
			*outError = "assignment_parse_failed: " + statement.code;
		}
		return false;
	}
	const std::string leftExpression = TrimAsciiCopy(statement.code.substr(0, assignOffset));
	const std::string rightExpression = TrimAsciiCopy(statement.code.substr(assignOffset + assignLength));
	if (leftExpression.empty() || rightExpression.empty()) {
		if (outError != nullptr) {
			*outError = "assignment_empty_side: " + statement.code;
		}
		return false;
	}

	ByteWriter writer;
	writer.WriteU8(0x6A);
	WriteNativeCallHeader(writer, 52, 0, static_cast<std::int16_t>(statement.mask ? 0x20 : 0), statement.fixedComment);
	writer.WriteU8(0x36);
	std::string expressionError;
	if (!TryEncodeNativeExpression(leftExpression, context, writer, outExpression.methodReferences, outExpression.variableReferences, outExpression.constantReferences, &expressionError)) {
		if (outError != nullptr) {
			*outError = "assignment_left_encode_failed: " + leftExpression + " " + expressionError;
		}
		return false;
	}
	expressionError.clear();
	if (!TryEncodeNativeExpression(rightExpression, context, writer, outExpression.methodReferences, outExpression.variableReferences, outExpression.constantReferences, &expressionError)) {
		if (outError != nullptr) {
			*outError = "assignment_right_encode_failed: " + rightExpression + " " + expressionError;
		}
		return false;
	}
	writer.WriteU8(0x01);
	outExpression.data = writer.TakeBytes();
	return true;
}

bool TryEncodeNativeRawStatementLine(
	const BodyStatement& sourceStatement,
	const NativeObjectMethodEncodeContext& context,
	EncodedNativeExpression& outExpression,
	std::string* outError = nullptr)
{
	// 只在语义编码入口拆分注释，原始代码仍用于原生快照比较和未检查行输出。
	BodyStatement statement = sourceStatement;
	const auto split = SplitFixedCodeComment(statement.code);
	if (split->first != statement.code) {
		statement.code = split->first;
		statement.fixedComment = split->second;
	}

	std::string lastError;
	std::string objectCallError;
	std::string assignmentError;
	ParsedNativeObjectCallLine objectCall;
	const bool objectCallLike = ParseNativeObjectCallLine(statement.code, objectCall);
	if (TryEncodeNativeObjectMethodCallLine(statement, context, outExpression, &lastError)) {
		return true;
	}
	objectCallError = lastError;
	if (TryEncodeNativeAssignmentLine(statement, context, outExpression, &lastError)) {
		return true;
	}
	assignmentError = lastError;
	if (TryEncodeNativeFunctionCallStatementLine(statement, context, outExpression, &lastError)) {
		return true;
	}
	// 原生操作符本身也是核心库调用，允许单独作为语句。参数由表达式
	// 编码器重新生成，语句头使用与其它命令同样的标志和注释布局。
	const auto parsed = ParseSourceExpression(statement.code);
	if (parsed.IsValid() && parsed.root->kind == SourceExpressionKind::Binary) {
		ByteWriter writer;
		outExpression = {};
		std::string error;
		if (TryEncodeNativeOperatorExpression(NormalizeNativeOperatorSyntaxForParsing(statement.code), context,
				writer, outExpression.methodReferences, outExpression.variableReferences,
				outExpression.constantReferences, &error, &statement)) {
			outExpression.data = writer.TakeBytes();
			return true;
		}
	}
	if (outError != nullptr) {
		size_t assignmentOffset = std::string::npos;
		size_t assignmentLength = 0;
		if (FindSourceTopLevelAssignment(statement.code, assignmentOffset, assignmentLength) &&
			!assignmentError.empty()) {
			*outError = assignmentError;
		}
		else {
			*outError = objectCallLike && !objectCallError.empty() ? objectCallError : lastError;
		}
	}
	return false;
}

bool RequiresSemanticRawStatementEncoding(
	const BodyStatement& statement,
	const NativeObjectMethodEncodeContext& context,
	std::string* outSemanticOnlyCommandName = nullptr)
{
	if (outSemanticOnlyCommandName != nullptr) {
		outSemanticOnlyCommandName->clear();
	}
	if (LooksLikeReusableObjectMethodLine(statement.code)) {
		return true;
	}
	std::string semanticOnlyCommandName;
	if (IsSemanticOnlyCoreSupportCommandLine(statement, context, &semanticOnlyCommandName)) {
		if (outSemanticOnlyCommandName != nullptr) {
			*outSemanticOnlyCommandName = std::move(semanticOnlyCommandName);
		}
		return true;
	}
	return false;
}

bool CanWriteUnexaminedRawStatement(const BodyStatement& statement)
{
	const std::string code = TrimAsciiCopy(statement.code);
	return (statement.mask && !statement.explicitMaskedExpression) || code.empty() || code.front() == '\'';
}

bool TryEncodeNativeStructuredCall(
	const std::uint8_t type,
	const std::int32_t methodId,
	const bool mask,
	const std::string& code,
	const std::string& expectedName,
	const NativeObjectMethodEncodeContext& context,
	EncodedNativeExpression& outExpression,
	std::string* outError = nullptr)
{
	outExpression = {};
	ParsedNativeFunctionCallExpression call;
	const auto split = SplitFixedCodeComment(code);
	if (!ParseNativeFunctionCallExpression(split->first, call)) {
		if (outError != nullptr) {
			*outError = "structured_call_parse_failed: " + code;
		}
		return false;
	}
	if (TrimAsciiCopy(call.name) != expectedName) {
		if (outError != nullptr) {
			*outError = "structured_call_name_mismatch: " + call.name;
		}
		return false;
	}

	ByteWriter writer;
	writer.WriteU8(type);
	WriteNativeCallHeader(writer, methodId, 0, static_cast<std::int16_t>(mask ? 0x20 : 0), split->second);
	writer.WriteU8(0x36);
	for (const auto& arg : call.args) {
		std::string expressionError;
		if (!TryEncodeNativeExpression(
				arg,
				context,
				writer,
				outExpression.methodReferences,
				outExpression.variableReferences,
				outExpression.constantReferences,
				&expressionError)) {
			if (outError != nullptr) {
				*outError = expressionError.empty()
					? "structured_call_argument_encode_failed: " + arg
					: expressionError;
			}
			return false;
		}
	}
	writer.WriteU8(0x01);
	outExpression.data = writer.TakeBytes();
	return true;
}

bool IsNativeConditionTokenChar(const unsigned char ch)
{
	return ch >= 0x80 ||
		std::isalnum(ch) != 0 ||
		ch == '_' ||
		ch == '.' ||
		ch == '[' ||
		ch == ']';
}

bool ContainsPotentialObjectMethodCall(const std::string& text)
{
	for (size_t index = 0; index < text.size(); ++index) {
		if (text[index] != '(') {
			continue;
		}
		size_t tokenEnd = index;
		while (tokenEnd > 0 && std::isspace(static_cast<unsigned char>(text[tokenEnd - 1])) != 0) {
			--tokenEnd;
		}
		size_t tokenStart = tokenEnd;
		while (tokenStart > 0 && IsNativeConditionTokenChar(static_cast<unsigned char>(text[tokenStart - 1]))) {
			--tokenStart;
		}
		if (tokenStart < tokenEnd &&
			text.find('.', tokenStart) != std::string::npos &&
			text.find('.', tokenStart) < tokenEnd) {
			return true;
		}
	}
	return false;
}

bool ShouldEncodeStructuredConditionSemantically(const std::string& code)
{
	(void)code;
	return true;
}

// 仅保留表达式编码器无法解析的源码；结构错误及内部不变量失败仍然拒绝。
bool PreserveUnencodedSource(const std::string& code, const std::string& reason)
{
	if (reason.empty() || reason == "statement_is_not_raw" ||
		StartsWith(reason, "structured_call_name_mismatch:")) return false;
	AddRuntimeWarning("source_preserved_unexamined: detail=" + LocalTextToUtf8(reason) +
		", source=" + LocalTextToUtf8(code));
	return true;
}

template <typename RawWriter>
bool WriteBlockWithStructuredControlEncoding(
	MethodCodeWriter& writer,
	const std::vector<BodyStatement>& statements,
	RawWriter& writeRaw,
	const NativeObjectMethodEncodeContext& context,
	std::string* outError)
{
	const auto failStructuredEncode = [&](const std::string& code, const std::string& encodeError) {
		if (outError != nullptr) {
			*outError = encodeError.empty()
				? "structured_control_encode_failed: " + code
				: encodeError;
		}
	};

	for (const auto& statement : statements) {
		context.binding.At(statement.line);
		switch (statement.kind) {
		case BodyStatementKind::Raw:
			writeRaw(statement);
			break;
		case BodyStatementKind::IfTrue: {
			EncodedNativeExpression header;
			std::string encodeError;
			const bool encoded =
				ShouldEncodeStructuredConditionSemantically(statement.code) &&
				TryEncodeNativeStructuredCall(
					0x6C,
					1,
					statement.mask,
					statement.code,
					"如果真",
					context,
					header,
					&encodeError);
			writer.BeginBlock(2);
			if (encoded) {
				writer.WriteNativeExpressionStatement(
					header.data,
					header.methodReferences,
					header.variableReferences,
					header.constantReferences);
			}
			else if (!statement.mask && PreserveUnencodedSource(statement.code, encodeError)) {
				writer.WriteCurrentLineOffset();
				writer.WriteUnexaminedCallPublic(0x6C, 0, 1, statement.mask, statement.code);
			}
			else {
				failStructuredEncode(statement.code, encodeError);
				return false;
			}
			if (!WriteBlockWithStructuredControlEncoding(writer, statement.block, writeRaw, context, outError)) {
				return false;
			}
			writer.WriteMarker(0x52);
			writer.EndBlock();
			writer.WriteMarker(0x73);
			break;
		}
		case BodyStatementKind::IfElse: {
			EncodedNativeExpression header;
			std::string encodeError;
			const bool encoded =
				ShouldEncodeStructuredConditionSemantically(statement.code) &&
				TryEncodeNativeStructuredCall(
					0x6B,
					0,
					statement.mask,
					statement.code,
					"如果",
					context,
					header,
					&encodeError);
			writer.BeginBlock(1);
			if (encoded) {
				writer.WriteNativeExpressionStatement(
					header.data,
					header.methodReferences,
					header.variableReferences,
					header.constantReferences);
			}
			else if (!statement.mask && PreserveUnencodedSource(statement.code, encodeError)) {
				writer.WriteCurrentLineOffset();
				writer.WriteUnexaminedCallPublic(0x6B, 0, 0, statement.mask, statement.code);
			}
			else {
				failStructuredEncode(statement.code, encodeError);
				return false;
			}
			if (!WriteBlockWithStructuredControlEncoding(writer, statement.block, writeRaw, context, outError)) {
				return false;
			}
			writer.WriteMarker(0x50);
			if (!WriteBlockWithStructuredControlEncoding(writer, statement.elseBlock, writeRaw, context, outError)) {
				return false;
			}
			writer.WriteMarker(0x51);
			writer.EndBlock();
			writer.WriteMarker(0x72);
			break;
		}
		case BodyStatementKind::WhileLoop: {
			EncodedNativeExpression header;
			std::string encodeError;
			const bool encoded =
				ShouldEncodeStructuredConditionSemantically(statement.code) &&
				TryEncodeNativeStructuredCall(
					0x70,
					3,
					statement.mask,
					statement.code,
					"判断循环首",
					context,
					header,
					&encodeError);
			writer.BeginBlock(3);
			if (encoded) {
				writer.WriteNativeExpressionStatement(
					header.data,
					header.methodReferences,
					header.variableReferences,
					header.constantReferences);
			}
			else if (!statement.mask && PreserveUnencodedSource(statement.code, encodeError)) {
				writer.WriteCurrentLineOffset();
				writer.WriteUnexaminedCallPublic(0x70, 0, 3, statement.mask, statement.code);
			}
			else {
				failStructuredEncode(statement.code, encodeError);
				return false;
			}
			if (!WriteBlockWithStructuredControlEncoding(writer, statement.block, writeRaw, context, outError)) {
				return false;
			}
			writer.WriteMarker(0x55);
			writer.EndBlock();
			writer.WriteFixedCallPublic(0x71, 0, 4, statement.maskOnEnd, statement.fixedEndComment);
			break;
		}
		case BodyStatementKind::DoWhileLoop: {
			context.binding.At(statement.endLine);
			EncodedNativeExpression tail;
			std::string encodeError;
			const bool encoded =
				ShouldEncodeStructuredConditionSemantically(statement.endCode) &&
				TryEncodeNativeStructuredCall(
					0x71,
					6,
					statement.maskOnEnd,
					statement.endCode,
					"循环判断尾",
					context,
					tail,
					&encodeError);
			writer.BeginBlock(3);
			writer.WriteFixedCallPublic(0x70, 0, 5, statement.mask, statement.fixedComment);
			if (!WriteBlockWithStructuredControlEncoding(writer, statement.block, writeRaw, context, outError)) {
				return false;
			}
			writer.WriteMarker(0x55);
			writer.EndBlock();
			if (encoded) {
				writer.WriteNativeExpressionStatement(
					tail.data,
					tail.methodReferences,
					tail.variableReferences,
					tail.constantReferences);
			}
			else if (!statement.maskOnEnd && PreserveUnencodedSource(statement.endCode, encodeError)) {
				writer.WriteCurrentLineOffset();
				writer.WriteUnexaminedCallPublic(0x71, 0, 6, statement.maskOnEnd, statement.endCode);
			}
			else {
				failStructuredEncode(statement.endCode, encodeError);
				return false;
			}
			break;
		}
		case BodyStatementKind::CounterLoop: {
			EncodedNativeExpression header;
			std::string encodeError;
			const bool encoded =
				ShouldEncodeStructuredConditionSemantically(statement.code) &&
				TryEncodeNativeStructuredCall(
					0x70,
					7,
					statement.mask,
					statement.code,
					"计次循环首",
					context,
					header,
					&encodeError);
			writer.BeginBlock(3);
			if (encoded) {
				writer.WriteNativeExpressionStatement(
					header.data,
					header.methodReferences,
					header.variableReferences,
					header.constantReferences);
			}
			else if (!statement.mask && PreserveUnencodedSource(statement.code, encodeError)) {
				writer.WriteCurrentLineOffset();
				writer.WriteUnexaminedCallPublic(0x70, 0, 7, statement.mask, statement.code);
			}
			else {
				failStructuredEncode(statement.code, encodeError);
				return false;
			}
			if (!WriteBlockWithStructuredControlEncoding(writer, statement.block, writeRaw, context, outError)) {
				return false;
			}
			writer.WriteMarker(0x55);
			writer.EndBlock();
			writer.WriteFixedCallPublic(0x71, 0, 8, statement.maskOnEnd, statement.fixedEndComment);
			break;
		}
		case BodyStatementKind::ForLoop: {
			EncodedNativeExpression header;
			std::string encodeError;
			const bool encoded =
				ShouldEncodeStructuredConditionSemantically(statement.code) &&
				TryEncodeNativeStructuredCall(
					0x70,
					9,
					statement.mask,
					statement.code,
					"变量循环首",
					context,
					header,
					&encodeError);
			writer.BeginBlock(3);
			if (encoded) {
				writer.WriteNativeExpressionStatement(
					header.data,
					header.methodReferences,
					header.variableReferences,
					header.constantReferences);
			}
			else if (!statement.mask && PreserveUnencodedSource(statement.code, encodeError)) {
				writer.WriteCurrentLineOffset();
				writer.WriteUnexaminedCallPublic(0x70, 0, 9, statement.mask, statement.code);
			}
			else {
				failStructuredEncode(statement.code, encodeError);
				return false;
			}
			if (!WriteBlockWithStructuredControlEncoding(writer, statement.block, writeRaw, context, outError)) {
				return false;
			}
			writer.WriteMarker(0x55);
			writer.EndBlock();
			writer.WriteFixedCallPublic(0x71, 0, 10, statement.maskOnEnd, statement.fixedEndComment);
			break;
		}
		case BodyStatementKind::SwitchBlock:
			writer.BeginBlock(4);
			writer.WriteMarker(0x6D);
			for (const auto& caseItem : statement.cases) {
				context.binding.At(caseItem.line);
				EncodedNativeExpression header;
				std::string encodeError;
				const bool encoded =
					ShouldEncodeStructuredConditionSemantically(caseItem.code) &&
					TryEncodeNativeStructuredCall(
						0x6E,
						2,
						caseItem.mask,
						caseItem.code,
						"判断",
						context,
						header,
						&encodeError);
				if (encoded) {
					writer.WriteNativeExpressionStatement(
						header.data,
						header.methodReferences,
						header.variableReferences,
						header.constantReferences);
				}
				else if (!caseItem.mask && PreserveUnencodedSource(caseItem.code, encodeError)) {
					writer.WriteCurrentLineOffset();
					writer.WriteUnexaminedCallPublic(0x6E, 0, 2, caseItem.mask, caseItem.code);
				}
				else {
					failStructuredEncode(caseItem.code, encodeError);
					return false;
				}
				if (!WriteBlockWithStructuredControlEncoding(writer, caseItem.block, writeRaw, context, outError)) {
					return false;
				}
				writer.WriteMarker(0x53);
			}
			writer.WriteMarker(0x6F);
			if (!WriteBlockWithStructuredControlEncoding(writer, statement.defaultBlock, writeRaw, context, outError)) {
				return false;
			}
			writer.WriteMarker(0x54);
			writer.EndBlock();
			writer.WriteMarker(0x74);
			break;
		}
	}
	return true;
}

bool LooksLikeReusableObjectMethodLine(const std::string& code)
{
	return ContainsPotentialObjectMethodCall(code);
}

enum class ReusableObjectMethodLineKind {
	Raw,
	IfTrue,
	IfElse,
	While,
	DoWhileEnd,
	Counter,
	For,
	SwitchCase,
};

struct ReusableObjectMethodLine {
	ReusableObjectMethodLineKind kind = ReusableObjectMethodLineKind::Raw;
	std::string normalizedLine;
	std::string methodKey;
};

void AppendReusableObjectMethodLine(
	std::vector<ReusableObjectMethodLine>& outLines,
	const ReusableObjectMethodLineKind kind,
	const std::string& code)
{
	if (!ContainsPotentialObjectMethodCall(code)) {
		return;
	}
	ReusableObjectMethodLine item;
	item.kind = kind;
	item.normalizedLine = NormalizeNativeSourceLineForReuse(code);
	if (kind == ReusableObjectMethodLineKind::Raw) {
		item.methodKey = ExtractReusableObjectMethodKey(code);
	}
	outLines.push_back(std::move(item));
}

void CollectTopLevelReusableObjectMethodLines(
	const std::vector<BodyStatement>& statements,
	std::vector<ReusableObjectMethodLine>& outLines)
{
	for (const auto& statement : statements) {
		switch (statement.kind) {
		case BodyStatementKind::Raw:
			AppendReusableObjectMethodLine(outLines, ReusableObjectMethodLineKind::Raw, statement.code);
			break;
		case BodyStatementKind::IfTrue:
			AppendReusableObjectMethodLine(outLines, ReusableObjectMethodLineKind::IfTrue, statement.code);
			CollectTopLevelReusableObjectMethodLines(statement.block, outLines);
			break;
		case BodyStatementKind::IfElse:
			AppendReusableObjectMethodLine(outLines, ReusableObjectMethodLineKind::IfElse, statement.code);
			CollectTopLevelReusableObjectMethodLines(statement.block, outLines);
			CollectTopLevelReusableObjectMethodLines(statement.elseBlock, outLines);
			break;
		case BodyStatementKind::WhileLoop:
			AppendReusableObjectMethodLine(outLines, ReusableObjectMethodLineKind::While, statement.code);
			CollectTopLevelReusableObjectMethodLines(statement.block, outLines);
			break;
		case BodyStatementKind::DoWhileLoop:
			CollectTopLevelReusableObjectMethodLines(statement.block, outLines);
			AppendReusableObjectMethodLine(outLines, ReusableObjectMethodLineKind::DoWhileEnd, statement.endCode);
			break;
		case BodyStatementKind::CounterLoop:
			AppendReusableObjectMethodLine(outLines, ReusableObjectMethodLineKind::Counter, statement.code);
			CollectTopLevelReusableObjectMethodLines(statement.block, outLines);
			break;
		case BodyStatementKind::ForLoop:
			AppendReusableObjectMethodLine(outLines, ReusableObjectMethodLineKind::For, statement.code);
			CollectTopLevelReusableObjectMethodLines(statement.block, outLines);
			break;
		case BodyStatementKind::SwitchBlock:
			for (const auto& caseItem : statement.cases) {
				AppendReusableObjectMethodLine(outLines, ReusableObjectMethodLineKind::SwitchCase, caseItem.code);
				CollectTopLevelReusableObjectMethodLines(caseItem.block, outLines);
			}
			CollectTopLevelReusableObjectMethodLines(statement.defaultBlock, outLines);
			break;
		}
	}
}

bool ParseTopLevelReusableObjectMethodLines(
	const std::vector<std::string>& lines,
	std::vector<ReusableObjectMethodLine>& outLines)
{
	outLines.clear();
	const EffectiveMethodBodyLines effectiveLines = BuildEffectiveMethodBodyLinesForEncoding(lines);
	std::vector<BodyStatement> statements;
	size_t index = 0;
	std::string ignoredError;
	if (!ParseBodyBlock(effectiveLines.lines, index, 0, {}, statements, &ignoredError, nullptr) ||
		index < effectiveLines.lines.size()) {
		return false;
	}
	CollectTopLevelReusableObjectMethodLines(statements, outLines);
	return true;
}

bool BuildNativeMethodReferenceSegments(
	const BundleNativeMethodSnapshot& nativeMethod,
	std::vector<NativeExpressionSegment>& outSegments);

bool HasChangedNativeObjectMethodLine(
	const std::vector<std::string>& currentLines,
	const std::vector<std::string>& originalLines,
	const BundleNativeMethodSnapshot& nativeMethod,
	const NativeObjectMethodEncodeContext* encodeContext,
	std::string* outUnsupportedReason = nullptr)
{
	if (outUnsupportedReason != nullptr) {
		outUnsupportedReason->clear();
	}
	std::vector<NativeExpressionSegment> nativeSegments;
	if (!BuildNativeMethodReferenceSegments(nativeMethod, nativeSegments)) {
		return false;
	}

	std::vector<ReusableObjectMethodLine> currentObjectLines;
	std::vector<ReusableObjectMethodLine> originalObjectLines;
	if (!ParseTopLevelReusableObjectMethodLines(currentLines, currentObjectLines) ||
		!ParseTopLevelReusableObjectMethodLines(originalLines, originalObjectLines) ||
		originalObjectLines.empty()) {
		return false;
	}

	const size_t reusableSegmentCount = (std::min)(nativeSegments.size(), originalObjectLines.size());
	size_t originalIndex = 0;
	for (const auto& currentLine : currentObjectLines) {
		size_t exactMatch = reusableSegmentCount;
		for (size_t candidateIndex = originalIndex; candidateIndex < reusableSegmentCount; ++candidateIndex) {
			if (originalObjectLines[candidateIndex].normalizedLine == currentLine.normalizedLine) {
				exactMatch = candidateIndex;
				break;
			}
		}
		if (exactMatch < reusableSegmentCount) {
			originalIndex = exactMatch + 1;
			continue;
		}

		if (encodeContext != nullptr) {
			BodyStatement syntheticStatement;
			syntheticStatement.kind = BodyStatementKind::Raw;
			syntheticStatement.code = currentLine.normalizedLine;
			EncodedNativeExpression ignoredExpression;
			std::string encodeError;
			if (TryEncodeNativeObjectMethodCallLine(syntheticStatement, *encodeContext, ignoredExpression, &encodeError)) {
				for (size_t candidateIndex = originalIndex; candidateIndex < reusableSegmentCount; ++candidateIndex) {
					if (originalObjectLines[candidateIndex].methodKey == currentLine.methodKey) {
						originalIndex = candidateIndex + 1;
						break;
					}
				}
				continue;
			}
			if (outUnsupportedReason != nullptr && outUnsupportedReason->empty()) {
				*outUnsupportedReason = encodeError;
			}
		}

		for (size_t candidateIndex = originalIndex; candidateIndex < reusableSegmentCount; ++candidateIndex) {
			if (originalObjectLines[candidateIndex].methodKey == currentLine.methodKey) {
				return true;
			}
		}

		return true;
	}
	return false;
}

bool BuildNativeMethodReferenceSegments(
	const BundleNativeMethodSnapshot& nativeMethod,
	std::vector<NativeExpressionSegment>& outSegments)
{
	outSegments.clear();
	std::vector<std::int32_t> lineOffsets;
	std::vector<std::int32_t> methodReferences;
	if (!DecodeNativeLineOffsets(nativeMethod.lineOffset, lineOffsets) ||
		!DecodeNativeLineOffsets(nativeMethod.methodReference, methodReferences) ||
		lineOffsets.empty()) {
		return false;
	}

	std::unordered_set<size_t> usedBegins;
	for (const auto reference : methodReferences) {
		if (reference < 0) {
			continue;
		}
		const size_t refOffset = static_cast<size_t>(reference);
		for (size_t lineIndex = 0; lineIndex < lineOffsets.size(); ++lineIndex) {
			const size_t begin = static_cast<size_t>(lineOffsets[lineIndex]);
			const size_t end =
				lineIndex + 1 < lineOffsets.size()
					? static_cast<size_t>(lineOffsets[lineIndex + 1])
					: nativeMethod.expressionData.size();
			if (refOffset < begin || refOffset >= end) {
				continue;
			}
			if (begin <= end &&
				end <= nativeMethod.expressionData.size() &&
				usedBegins.insert(begin).second) {
				outSegments.push_back(NativeExpressionSegment{ begin, end });
			}
			break;
		}
	}
	return !outSegments.empty();
}

bool TryBuildMethodCodeDataWithNativeObjectCallReuse(
	const std::vector<std::string>& currentLines,
	const std::vector<std::string>& originalLines,
	const BundleNativeMethodSnapshot& nativeMethod,
	RestoreMethod& outMethod,
	const NativeObjectMethodEncodeContext* encodeContext)
{
	const EffectiveMethodBodyLines effectiveCurrentLines = BuildEffectiveMethodBodyLinesForEncoding(currentLines);
	const EffectiveMethodBodyLines effectiveOriginalLines = BuildEffectiveMethodBodyLinesForEncoding(originalLines);
	std::vector<BodyStatement> statements;
	size_t index = 0;
	std::string ignoredError;
	if (!ParseBodyBlock(effectiveCurrentLines.lines, index, 0, {}, statements, &ignoredError, nullptr) ||
		index < effectiveCurrentLines.lines.size()) {
		return false;
	}

	std::vector<BodyStatement> originalStatements;
	index = 0;
	if (!ParseBodyBlock(effectiveOriginalLines.lines, index, 0, {}, originalStatements, &ignoredError, nullptr) ||
		index < effectiveOriginalLines.lines.size()) {
		return false;
	}

	std::vector<NativeExpressionSegment> nativeSegments;
	if (!BuildNativeMethodReferenceSegments(nativeMethod, nativeSegments)) {
		return false;
	}

	std::vector<ReusableObjectMethodLine> originalObjectLines;
	CollectTopLevelReusableObjectMethodLines(originalStatements, originalObjectLines);
	const size_t reusableSegmentCount = (std::min)(nativeSegments.size(), originalObjectLines.size());
	if (reusableSegmentCount == 0) {
		return false;
	}

	std::vector<std::int32_t> methodReferences;
	std::vector<std::int32_t> variableReferences;
	std::vector<std::int32_t> constantReferences;
	if (!DecodeNativeLineOffsets(nativeMethod.methodReference, methodReferences) ||
		!DecodeNativeLineOffsets(nativeMethod.variableReference, variableReferences) ||
		!DecodeNativeLineOffsets(nativeMethod.constantReference, constantReferences)) {
		return false;
	}

	MethodCodeWriter writer;
	size_t nativeSegmentIndex = 0;
	size_t reusedNativeSegmentCount = 0;
	size_t encodedNativeSegmentCount = 0;
	bool unsupportedChangedObjectCall = false;
	const auto writeOriginalSegment = [&](const size_t segmentIndex) {
		const auto segment = nativeSegments[segmentIndex];
		writer.WriteNativeExpressionStatement(
			std::vector<std::uint8_t>(
				nativeMethod.expressionData.begin() + static_cast<std::ptrdiff_t>(segment.begin),
				nativeMethod.expressionData.begin() + static_cast<std::ptrdiff_t>(segment.end)),
			CollectRelativeReferencesForSegment(methodReferences, segment.begin, segment.end),
			CollectRelativeReferencesForSegment(variableReferences, segment.begin, segment.end),
			CollectRelativeReferencesForSegment(constantReferences, segment.begin, segment.end));
	};
	const auto tryWriteReusableLine =
		[&](
			const ReusableObjectMethodLineKind kind,
			const bool mask,
			const std::string& code,
			const BodyStatement* rawStatement) -> bool {
			if (!ContainsPotentialObjectMethodCall(code)) {
				return false;
			}

			const std::string normalizedLine = NormalizeNativeSourceLineForReuse(code);
			for (size_t candidateIndex = nativeSegmentIndex; candidateIndex < reusableSegmentCount; ++candidateIndex) {
				if (originalObjectLines[candidateIndex].kind == kind &&
					originalObjectLines[candidateIndex].normalizedLine == normalizedLine) {
					nativeSegmentIndex = candidateIndex + 1;
					++reusedNativeSegmentCount;
					writeOriginalSegment(candidateIndex);
					return true;
				}
			}

			if (kind == ReusableObjectMethodLineKind::Raw &&
				rawStatement != nullptr &&
				encodeContext != nullptr &&
				nativeSegmentIndex < reusableSegmentCount) {
				const std::string methodKey = ExtractReusableObjectMethodKey(code);
				if (!methodKey.empty() &&
					originalObjectLines[nativeSegmentIndex].kind == ReusableObjectMethodLineKind::Raw &&
					originalObjectLines[nativeSegmentIndex].methodKey == methodKey) {
					EncodedNativeExpression encodedExpression;
					if (TryEncodeNativeObjectMethodCallLine(*rawStatement, *encodeContext, encodedExpression)) {
						++nativeSegmentIndex;
						++encodedNativeSegmentCount;
						writer.WriteNativeExpressionStatement(
							encodedExpression.data,
							encodedExpression.methodReferences,
							encodedExpression.variableReferences,
							encodedExpression.constantReferences);
						return true;
					}
				}
			}

			unsupportedChangedObjectCall = true;
			return false;
		};
	const auto writeBlock =
		[&](auto& self, const std::vector<BodyStatement>& blockStatements) -> void {
			for (const auto& statement : blockStatements) {
				switch (statement.kind) {
				case BodyStatementKind::Raw:
					if (!tryWriteReusableLine(ReusableObjectMethodLineKind::Raw, statement.mask, statement.code, &statement)) {
						std::string semanticOnlyCommandName;
						if (encodeContext != nullptr &&
							IsSemanticOnlyCoreSupportCommandLine(statement, *encodeContext, &semanticOnlyCommandName)) {
							EncodedNativeExpression encodedExpression;
							if (!TryEncodeNativeRawStatementLine(statement, *encodeContext, encodedExpression)) {
								unsupportedChangedObjectCall = true;
								return;
							}
							writer.WriteNativeExpressionStatement(
								encodedExpression.data,
								encodedExpression.methodReferences,
								encodedExpression.variableReferences,
								encodedExpression.constantReferences);
							break;
						}
						writer.WriteRawStatement(statement.mask, statement.code);
					}
					break;
				case BodyStatementKind::IfTrue:
					writer.BeginBlock(2);
					if (!tryWriteReusableLine(ReusableObjectMethodLineKind::IfTrue, statement.mask, statement.code, nullptr)) {
						writer.WriteCurrentLineOffset();
						writer.WriteUnexaminedCallPublic(0x6C, 0, 1, statement.mask, statement.code);
					}
					self(self, statement.block);
					writer.WriteMarker(0x52);
					writer.EndBlock();
					writer.WriteMarker(0x73);
					break;
				case BodyStatementKind::IfElse:
					writer.BeginBlock(1);
					if (!tryWriteReusableLine(ReusableObjectMethodLineKind::IfElse, statement.mask, statement.code, nullptr)) {
						writer.WriteCurrentLineOffset();
						writer.WriteUnexaminedCallPublic(0x6B, 0, 0, statement.mask, statement.code);
					}
					self(self, statement.block);
					writer.WriteMarker(0x50);
					self(self, statement.elseBlock);
					writer.WriteMarker(0x51);
					writer.EndBlock();
					writer.WriteMarker(0x72);
					break;
				case BodyStatementKind::WhileLoop:
					writer.BeginBlock(3);
					if (!tryWriteReusableLine(ReusableObjectMethodLineKind::While, statement.mask, statement.code, nullptr)) {
						writer.WriteCurrentLineOffset();
						writer.WriteUnexaminedCallPublic(0x70, 0, 3, statement.mask, statement.code);
					}
					self(self, statement.block);
					writer.WriteMarker(0x55);
					writer.EndBlock();
					writer.WriteFixedCallPublic(0x71, 0, 4, statement.maskOnEnd, statement.fixedEndComment);
					break;
				case BodyStatementKind::DoWhileLoop:
					writer.BeginBlock(3);
					writer.WriteFixedCallPublic(0x70, 0, 5, statement.mask, statement.fixedComment);
					self(self, statement.block);
					writer.WriteMarker(0x55);
					writer.EndBlock();
					if (!tryWriteReusableLine(ReusableObjectMethodLineKind::DoWhileEnd, statement.maskOnEnd, statement.endCode, nullptr)) {
						writer.WriteCurrentLineOffset();
						writer.WriteUnexaminedCallPublic(0x71, 0, 6, statement.maskOnEnd, statement.endCode);
					}
					break;
				case BodyStatementKind::CounterLoop:
					writer.BeginBlock(3);
					if (!tryWriteReusableLine(ReusableObjectMethodLineKind::Counter, statement.mask, statement.code, nullptr)) {
						writer.WriteCurrentLineOffset();
						writer.WriteUnexaminedCallPublic(0x70, 0, 7, statement.mask, statement.code);
					}
					self(self, statement.block);
					writer.WriteMarker(0x55);
					writer.EndBlock();
					writer.WriteFixedCallPublic(0x71, 0, 8, statement.maskOnEnd, statement.fixedEndComment);
					break;
				case BodyStatementKind::ForLoop:
					writer.BeginBlock(3);
					if (!tryWriteReusableLine(ReusableObjectMethodLineKind::For, statement.mask, statement.code, nullptr)) {
						writer.WriteCurrentLineOffset();
						writer.WriteUnexaminedCallPublic(0x70, 0, 9, statement.mask, statement.code);
					}
					self(self, statement.block);
					writer.WriteMarker(0x55);
					writer.EndBlock();
					writer.WriteFixedCallPublic(0x71, 0, 10, statement.maskOnEnd, statement.fixedEndComment);
					break;
				case BodyStatementKind::SwitchBlock:
					writer.BeginBlock(4);
					writer.WriteMarker(0x6D);
					for (const auto& caseItem : statement.cases) {
						if (!tryWriteReusableLine(ReusableObjectMethodLineKind::SwitchCase, caseItem.mask, caseItem.code, nullptr)) {
							writer.WriteCurrentLineOffset();
							writer.WriteUnexaminedCallPublic(0x6E, 0, 2, caseItem.mask, caseItem.code);
						}
						self(self, caseItem.block);
						writer.WriteMarker(0x53);
					}
					writer.WriteMarker(0x6F);
					self(self, statement.defaultBlock);
					writer.WriteMarker(0x54);
					writer.EndBlock();
					writer.WriteMarker(0x74);
					break;
				}
			}
		};
	writeBlock(writeBlock, statements);

	if (unsupportedChangedObjectCall) {
		return false;
	}
	if (nativeSegmentIndex == 0 && encodedNativeSegmentCount == 0) {
		return false;
	}
	if (reusedNativeSegmentCount == 0 && encodedNativeSegmentCount == 0) {
		return false;
	}
	outMethod.lineOffset = writer.TakeLineOffset();
	outMethod.blockOffset = writer.TakeBlockOffset();
	outMethod.methodReference = writer.TakeMethodReference();
	outMethod.variableReference = writer.TakeVariableReference();
	outMethod.constantReference = writer.TakeConstantReference();
	outMethod.expressionData = writer.TakeExpressionData();
	return true;
}

bool TryBuildMethodCodeDataWithReusableNativeLineSegments(
	const std::vector<std::string>& currentLines,
	const std::vector<std::string>& originalLines,
	const BundleNativeMethodSnapshot& nativeMethod,
	RestoreMethod& outMethod,
	const NativeObjectMethodEncodeContext& encodeContext,
	std::string* outError)
{
	const EffectiveMethodBodyLines effectiveCurrentLines = BuildEffectiveMethodBodyLinesForEncoding(currentLines);
	const EffectiveMethodBodyLines effectiveOriginalLines = BuildEffectiveMethodBodyLinesForEncoding(originalLines);
	std::vector<BodyStatement> currentStatements;
	std::vector<BodyStatement> originalStatements;
	size_t index = 0;
	std::string parseError;
	if (!ParseBodyBlock(effectiveCurrentLines.lines, index, 0, {}, currentStatements, &parseError, nullptr) ||
		index < effectiveCurrentLines.lines.size()) {
		if (outError != nullptr) {
			*outError = parseError.empty() ? "current_method_body_parse_failed" : parseError;
		}
		return false;
	}

	index = 0;
	if (!ParseBodyBlock(effectiveOriginalLines.lines, index, 0, {}, originalStatements, &parseError, nullptr) ||
		index < effectiveOriginalLines.lines.size()) {
		if (outError != nullptr) {
			*outError = parseError.empty() ? "original_method_body_parse_failed" : parseError;
		}
		return false;
	}

	std::vector<FlatReusableNativeLine> currentReusableLines;
	CollectReusableNativeLines(currentStatements, currentReusableLines);
	if (currentReusableLines.empty()) {
		return false;
	}

	std::vector<ReusableNativeLineSegment> originalSegments;
	if (!CollectOriginalReusableNativeLineSegments(originalStatements, nativeMethod, originalSegments) ||
		originalSegments.empty()) {
		return false;
	}

	const std::vector<size_t> reuseMatches =
		BuildReusableNativeLineMatches(currentReusableLines, originalSegments);
	const bool hasAnyReuse = std::any_of(
		reuseMatches.begin(),
		reuseMatches.end(),
		[](const size_t indexValue) { return indexValue != (std::numeric_limits<size_t>::max)(); });
	if (!hasAnyReuse) {
		return false;
	}

	MethodCodeWriter writer;
	bool ok = true;
	size_t reusableLineIndex = 0;
	std::string semanticError;
	const auto takeReusableLine = [&](const ReusableNativeLineKind kind, const bool mask, const std::string& code) -> std::optional<size_t> {
		if (!ok) {
			return std::nullopt;
		}
		if (reusableLineIndex >= currentReusableLines.size()) {
			ok = false;
			semanticError = "reusable_line_index_out_of_range";
			return std::nullopt;
		}

		const auto& expectedLine = currentReusableLines[reusableLineIndex];
		if (expectedLine.kind != kind || expectedLine.mask != mask || expectedLine.code != code) {
			ok = false;
			semanticError = "reusable_line_sequence_mismatch";
			return std::nullopt;
		}

		const size_t matchedIndex = reuseMatches[reusableLineIndex++];
		if (matchedIndex == (std::numeric_limits<size_t>::max)()) {
			return std::nullopt;
		}
		return matchedIndex;
	};
	const auto writeRawLine = [&](const BodyStatement& statement) {
		if (!ok) {
			return;
		}
		const auto matchedIndex = takeReusableLine(ReusableNativeLineKind::Raw, statement.mask, statement.code);
		if (matchedIndex.has_value()) {
			const auto& segment = originalSegments[*matchedIndex];
			writer.WriteNativeExpressionStatement(
				segment.data,
				segment.methodReferences,
				segment.variableReferences,
				segment.constantReferences);
			return;
		}

		if (CanWriteUnexaminedRawStatement(statement)) {
			writer.WriteRawStatement(statement.mask, statement.code);
			return;
		}

		EncodedNativeExpression encodedExpression;
		std::string encodeError;
		if (TryEncodeNativeRawStatementLine(statement, encodeContext, encodedExpression, &encodeError)) {
			writer.WriteNativeExpressionStatement(
				encodedExpression.data,
				encodedExpression.methodReferences,
				encodedExpression.variableReferences,
				encodedExpression.constantReferences);
			return;
		}

		ok = false;
		semanticError = encodeError.empty()
			? "native_statement_encode_failed: " + statement.code
			: encodeError;
	};

	const auto writeStructuredHeader =
		[&](
			const ReusableNativeLineKind lineKind,
			const BodyStatement& statement,
			const std::uint8_t type,
			const std::int32_t methodId,
			const char* expectedName) {
			const auto matchedIndex = takeReusableLine(lineKind, statement.mask, statement.code);
			if (matchedIndex.has_value()) {
				const auto& segment = originalSegments[*matchedIndex];
				writer.WriteNativeExpressionStatement(
					segment.data,
					segment.methodReferences,
					segment.variableReferences,
					segment.constantReferences);
				return;
			}

			EncodedNativeExpression header;
			std::string encodeError;
			const bool encoded =
				ShouldEncodeStructuredConditionSemantically(statement.code) &&
				TryEncodeNativeStructuredCall(
					type,
					methodId,
					statement.mask,
					statement.code,
					expectedName,
					encodeContext,
					header,
					&encodeError);
			if (encoded) {
				writer.WriteNativeExpressionStatement(
					header.data,
					header.methodReferences,
					header.variableReferences,
					header.constantReferences);
				return;
			}

			if (statement.mask) {
				writer.WriteCurrentLineOffset();
				writer.WriteUnexaminedCallPublic(type, 0, methodId, statement.mask, statement.code);
				return;
			}
			ok = false;
			semanticError = encodeError.empty()
				? "structured_control_encode_failed: " + statement.code
				: encodeError;
		};

	const auto writeDoWhileEnd = [&](const BodyStatement& statement) {
		const auto matchedIndex = takeReusableLine(ReusableNativeLineKind::DoWhileEnd, statement.maskOnEnd, statement.endCode);
		if (matchedIndex.has_value()) {
			const auto& segment = originalSegments[*matchedIndex];
			writer.WriteNativeExpressionStatement(
				segment.data,
				segment.methodReferences,
				segment.variableReferences,
				segment.constantReferences);
			return;
		}

		EncodedNativeExpression tail;
		std::string encodeError;
		const bool encoded =
			ShouldEncodeStructuredConditionSemantically(statement.endCode) &&
			TryEncodeNativeStructuredCall(
				0x71,
				6,
				statement.maskOnEnd,
				statement.endCode,
				"循环判断尾",
				encodeContext,
				tail,
				&encodeError);
		if (encoded) {
			writer.WriteNativeExpressionStatement(
				tail.data,
				tail.methodReferences,
				tail.variableReferences,
				tail.constantReferences);
			return;
		}

		if (statement.maskOnEnd) {
			writer.WriteCurrentLineOffset();
			writer.WriteUnexaminedCallPublic(0x71, 0, 6, statement.maskOnEnd, statement.endCode);
			return;
		}
		ok = false;
		semanticError = encodeError.empty()
			? "structured_control_encode_failed: " + statement.endCode
			: encodeError;
	};

	const auto writeSwitchCaseHeader = [&](const BodySwitchCase& caseItem) {
		const auto matchedIndex = takeReusableLine(ReusableNativeLineKind::SwitchCaseHeader, caseItem.mask, caseItem.code);
		if (matchedIndex.has_value()) {
			const auto& segment = originalSegments[*matchedIndex];
			writer.WriteNativeExpressionStatement(
				segment.data,
				segment.methodReferences,
				segment.variableReferences,
				segment.constantReferences);
			return;
		}

		EncodedNativeExpression header;
		std::string encodeError;
		const bool encoded =
			ShouldEncodeStructuredConditionSemantically(caseItem.code) &&
			TryEncodeNativeStructuredCall(
				0x6E,
				2,
				caseItem.mask,
				caseItem.code,
				"判断",
				encodeContext,
				header,
				&encodeError);
		if (encoded) {
			writer.WriteNativeExpressionStatement(
				header.data,
				header.methodReferences,
				header.variableReferences,
				header.constantReferences);
			return;
		}

		if (caseItem.mask) {
			writer.WriteCurrentLineOffset();
			writer.WriteUnexaminedCallPublic(0x6E, 0, 2, caseItem.mask, caseItem.code);
			return;
		}
		ok = false;
		semanticError = encodeError.empty()
			? "structured_control_encode_failed: " + caseItem.code
			: encodeError;
	};

	const auto writeBlock =
		[&](auto& self, const std::vector<BodyStatement>& statements) -> void {
			for (const auto& statement : statements) {
				if (!ok) {
					return;
				}
				switch (statement.kind) {
				case BodyStatementKind::Raw:
					writeRawLine(statement);
					break;
				case BodyStatementKind::IfTrue:
					writer.BeginBlock(2);
					writeStructuredHeader(ReusableNativeLineKind::IfTrueHeader, statement, 0x6C, 1, "如果真");
					self(self, statement.block);
					writer.WriteMarker(0x52);
					writer.EndBlock();
					writer.WriteMarker(0x73);
					break;
				case BodyStatementKind::IfElse:
					writer.BeginBlock(1);
					writeStructuredHeader(ReusableNativeLineKind::IfElseHeader, statement, 0x6B, 0, "如果");
					self(self, statement.block);
					writer.WriteMarker(0x50);
					self(self, statement.elseBlock);
					writer.WriteMarker(0x51);
					writer.EndBlock();
					writer.WriteMarker(0x72);
					break;
				case BodyStatementKind::WhileLoop:
					writer.BeginBlock(3);
					writeStructuredHeader(ReusableNativeLineKind::WhileHeader, statement, 0x70, 3, "判断循环首");
					self(self, statement.block);
					writer.WriteMarker(0x55);
					writer.EndBlock();
					writer.WriteFixedCallPublic(0x71, 0, 4, statement.maskOnEnd, statement.fixedEndComment);
					break;
				case BodyStatementKind::DoWhileLoop:
					writer.BeginBlock(3);
					writer.WriteFixedCallPublic(0x70, 0, 5, statement.mask, statement.fixedComment);
					self(self, statement.block);
					writer.WriteMarker(0x55);
					writer.EndBlock();
					writeDoWhileEnd(statement);
					break;
				case BodyStatementKind::CounterLoop:
					writer.BeginBlock(3);
					writeStructuredHeader(ReusableNativeLineKind::CounterHeader, statement, 0x70, 7, "计次循环首");
					self(self, statement.block);
					writer.WriteMarker(0x55);
					writer.EndBlock();
					writer.WriteFixedCallPublic(0x71, 0, 8, statement.maskOnEnd, statement.fixedEndComment);
					break;
				case BodyStatementKind::ForLoop:
					writer.BeginBlock(3);
					writeStructuredHeader(ReusableNativeLineKind::ForHeader, statement, 0x70, 9, "变量循环首");
					self(self, statement.block);
					writer.WriteMarker(0x55);
					writer.EndBlock();
					writer.WriteFixedCallPublic(0x71, 0, 10, statement.maskOnEnd, statement.fixedEndComment);
					break;
				case BodyStatementKind::SwitchBlock:
					writer.BeginBlock(4);
					writer.WriteMarker(0x6D);
					for (const auto& caseItem : statement.cases) {
						writeSwitchCaseHeader(caseItem);
						self(self, caseItem.block);
						writer.WriteMarker(0x53);
					}
					writer.WriteMarker(0x6F);
					self(self, statement.defaultBlock);
					writer.WriteMarker(0x54);
					writer.EndBlock();
					writer.WriteMarker(0x74);
					break;
				}
			}
		};
	writeBlock(writeBlock, currentStatements);

	if (!ok || reusableLineIndex != currentReusableLines.size()) {
		if (outError != nullptr) {
			*outError = semanticError.empty()
				? "reusable_native_line_rebuild_failed"
				: semanticError;
		}
		return false;
	}

	outMethod.lineOffset = writer.TakeLineOffset();
	outMethod.blockOffset = writer.TakeBlockOffset();
	outMethod.methodReference = writer.TakeMethodReference();
	outMethod.variableReference = writer.TakeVariableReference();
	outMethod.constantReference = writer.TakeConstantReference();
	outMethod.expressionData = writer.TakeExpressionData();
	return true;
}

bool TryBuildMethodCodeDataWithRawStatementReuse(
	const std::vector<std::string>& currentLines,
	const std::vector<std::string>& originalLines,
	const BundleNativeMethodSnapshot& nativeMethod,
	RestoreMethod& outMethod,
	const NativeObjectMethodEncodeContext& encodeContext,
	std::string* outError)
{
	const EffectiveMethodBodyLines effectiveCurrentLines = BuildEffectiveMethodBodyLinesForEncoding(currentLines);
	const EffectiveMethodBodyLines effectiveOriginalLines = BuildEffectiveMethodBodyLinesForEncoding(originalLines);
	std::vector<BodyStatement> currentStatements;
	std::vector<BodyStatement> originalStatements;
	size_t index = 0;
	std::string parseError;
	if (!ParseBodyBlock(effectiveCurrentLines.lines, index, 0, {}, currentStatements, &parseError, nullptr) ||
		index < effectiveCurrentLines.lines.size()) {
		if (outError != nullptr) {
			*outError = parseError.empty() ? "current_method_body_parse_failed" : parseError;
		}
		return false;
	}

	index = 0;
	if (!ParseBodyBlock(effectiveOriginalLines.lines, index, 0, {}, originalStatements, &parseError, nullptr) ||
		index < effectiveOriginalLines.lines.size()) {
		if (outError != nullptr) {
			*outError = parseError.empty() ? "original_method_body_parse_failed" : parseError;
		}
		return false;
	}

	std::vector<FlatNativeReuseStatement> currentRawStatements;
	if (!CollectRawStatementsForSemanticReuse(currentStatements, currentRawStatements) ||
		currentRawStatements.empty()) {
		return false;
	}

	std::vector<RawStatementNativeSegment> originalRawSegments;
	if (!CollectOriginalRawStatementNativeSegments(originalStatements, nativeMethod, originalRawSegments) ||
		originalRawSegments.empty()) {
		return false;
	}

	const std::vector<size_t> reuseMatches =
		BuildRawStatementReuseMatches(currentRawStatements, originalRawSegments);
	const bool hasAnyReuse = std::any_of(
		reuseMatches.begin(),
		reuseMatches.end(),
		[](const size_t index) { return index != (std::numeric_limits<size_t>::max)(); });
	if (!hasAnyReuse) {
		return false;
	}

	MethodCodeWriter writer;
	bool ok = true;
	size_t rawStatementIndex = 0;
	std::string semanticError;
	auto writeRaw = [&](const BodyStatement& statement) {
		if (!ok) {
			return;
		}
		if (rawStatementIndex >= currentRawStatements.size()) {
			ok = false;
			semanticError = "raw_statement_index_out_of_range";
			return;
		}

		const size_t matchedIndex = reuseMatches[rawStatementIndex++];
		if (matchedIndex != (std::numeric_limits<size_t>::max)()) {
			const auto& segment = originalRawSegments[matchedIndex];
			writer.WriteNativeExpressionStatement(
				segment.data,
				segment.methodReferences,
				segment.variableReferences,
				segment.constantReferences);
			return;
		}

		if (CanWriteUnexaminedRawStatement(statement)) {
			writer.WriteRawStatement(statement.mask, statement.code);
			return;
		}

		EncodedNativeExpression encodedExpression;
		std::string encodeError;
		if (TryEncodeNativeRawStatementLine(statement, encodeContext, encodedExpression, &encodeError)) {
			writer.WriteNativeExpressionStatement(
				encodedExpression.data,
				encodedExpression.methodReferences,
				encodedExpression.variableReferences,
				encodedExpression.constantReferences);
			return;
		}
		ok = false;
		semanticError = encodeError.empty()
			? "native_statement_encode_failed: " + statement.code
			: encodeError;
	};

	std::string structuredError;
	if (!WriteBlockWithStructuredControlEncoding(
			writer,
			currentStatements,
			writeRaw,
			encodeContext,
			&structuredError)) {
		ok = false;
		if (semanticError.empty()) {
			semanticError = std::move(structuredError);
		}
	}
	if (!ok || rawStatementIndex != currentRawStatements.size()) {
		if (outError != nullptr) {
			*outError = semanticError.empty()
				? "raw_statement_reuse_failed"
				: semanticError;
		}
		return false;
	}

	outMethod.lineOffset = writer.TakeLineOffset();
	outMethod.blockOffset = writer.TakeBlockOffset();
	outMethod.methodReference = writer.TakeMethodReference();
	outMethod.variableReference = writer.TakeVariableReference();
	outMethod.constantReference = writer.TakeConstantReference();
	outMethod.expressionData = writer.TakeExpressionData();
	return true;
}

bool BuildMethodCodeDataWithSemanticNativeObjectCalls(
	const std::vector<std::string>& lines,
	RestoreMethod& outMethod,
	const NativeObjectMethodEncodeContext& encodeContext,
	std::string* outError)
{
	const EffectiveMethodBodyLines effectiveLines = BuildEffectiveMethodBodyLinesForEncoding(lines);
	std::vector<BodyStatement> statements;
	size_t index = 0;
	std::string parseError;
	if (!ParseBodyBlock(effectiveLines.lines, index, 0, {}, statements, &parseError, nullptr) ||
		index < effectiveLines.lines.size()) {
		if (outError != nullptr) {
			*outError = parseError.empty() ? "method_body_parse_failed" : parseError;
		}
		return false;
	}

	MethodCodeWriter writer;
	bool ok = true;
	std::string semanticError;
	auto writeRaw = [&](const BodyStatement& statement) {
		if (!ok) {
			return;
		}
		if (CanWriteUnexaminedRawStatement(statement)) {
			writer.WriteRawStatement(statement.mask, statement.code);
			return;
		}
		EncodedNativeExpression encodedExpression;
		std::string encodeError;
		if (TryEncodeNativeRawStatementLine(statement, encodeContext, encodedExpression, &encodeError)) {
			writer.WriteNativeExpressionStatement(
				encodedExpression.data,
				encodedExpression.methodReferences,
				encodedExpression.variableReferences,
				encodedExpression.constantReferences);
			return;
		}
		if (PreserveUnencodedSource(statement.code, encodeError)) {
			writer.WriteRawStatement(statement.mask, statement.code);
			return;
		}
		ok = false;
		semanticError = encodeError.empty()
			? "native_statement_encode_failed: " + statement.code
			: encodeError;
	};
	std::string structuredError;
	if (!WriteBlockWithStructuredControlEncoding(
			writer,
			statements,
			writeRaw,
			encodeContext,
			&structuredError)) {
		ok = false;
		if (semanticError.empty()) {
			semanticError = std::move(structuredError);
		}
	}
	if (!ok) {
		if (outError != nullptr) {
			*outError = semanticError;
		}
		return false;
	}

	outMethod.lineOffset = writer.TakeLineOffset();
	outMethod.blockOffset = writer.TakeBlockOffset();
	outMethod.methodReference = writer.TakeMethodReference();
	outMethod.variableReference = writer.TakeVariableReference();
	outMethod.constantReference = writer.TakeConstantReference();
	outMethod.expressionData = writer.TakeExpressionData();
	return true;
}

bool TryBuildMethodCodeDataWithNativeLineReuse(
	const std::vector<std::string>& currentLines,
	const std::vector<std::string>& originalLines,
	const BundleNativeMethodSnapshot& nativeMethod,
	RestoreMethod& outMethod)
{
	if (nativeMethod.expressionData.empty()) {
		return false;
	}

	const EffectiveMethodBodyLines effectiveCurrentLines = BuildEffectiveMethodBodyLinesForEncoding(currentLines);
	const EffectiveMethodBodyLines effectiveOriginalLines = BuildEffectiveMethodBodyLinesForEncoding(originalLines);
	std::vector<BodyStatement> currentStatements;
	std::vector<BodyStatement> originalStatements;
	size_t index = 0;
	std::string ignoredError;
	if (!ParseBodyBlock(effectiveCurrentLines.lines, index, 0, {}, currentStatements, &ignoredError, nullptr) ||
		index < effectiveCurrentLines.lines.size()) {
		return false;
	}
	index = 0;
	if (!ParseBodyBlock(effectiveOriginalLines.lines, index, 0, {}, originalStatements, &ignoredError, nullptr) ||
		index < effectiveOriginalLines.lines.size()) {
		return false;
	}
	std::vector<FlatNativeReuseStatement> currentFlatStatements;
	std::vector<FlatNativeReuseStatement> originalFlatStatements;
	if (!FlattenStatementsForNativeReuse(currentStatements, currentFlatStatements) ||
		!FlattenStatementsForNativeReuse(originalStatements, originalFlatStatements) ||
		currentFlatStatements.size() != originalFlatStatements.size()) {
		return false;
	}

	std::vector<std::int32_t> offsets;
	if (!DecodeNativeLineOffsets(nativeMethod.lineOffset, offsets) ||
		offsets.size() != originalFlatStatements.size()) {
		return false;
	}

	std::int32_t maxBlockEnd = 0;
	if (!DecodeNativeBlockMaxEnd(nativeMethod.blockOffset, maxBlockEnd)) {
		return false;
	}

	MethodCodeWriter writer;
	bool changedInsideNativeBlock = false;
	for (size_t statementIndex = 0; statementIndex < currentFlatStatements.size(); ++statementIndex) {
		if (AreFlatStatementsEquivalent(currentFlatStatements[statementIndex], originalFlatStatements[statementIndex])) {
			const size_t begin = static_cast<size_t>(offsets[statementIndex]);
			const size_t end =
				statementIndex + 1 < offsets.size()
					? static_cast<size_t>(offsets[statementIndex + 1])
					: nativeMethod.expressionData.size();
			if (begin > end || end > nativeMethod.expressionData.size()) {
				return false;
			}
			writer.WriteNativeExpressionStatement(std::vector<std::uint8_t>(
				nativeMethod.expressionData.begin() + static_cast<std::ptrdiff_t>(begin),
				nativeMethod.expressionData.begin() + static_cast<std::ptrdiff_t>(end)));
		}
		else {
			if (offsets[statementIndex] < maxBlockEnd) {
				changedInsideNativeBlock = true;
			}
			if (currentFlatStatements[statementIndex].kind != BodyStatementKind::Raw ||
				currentFlatStatements[statementIndex].source == nullptr) {
				return false;
			}
			if (LooksLikeReusableObjectMethodLine(currentFlatStatements[statementIndex].source->code)) {
				return false;
			}
			writer.WriteRawStatement(
				currentFlatStatements[statementIndex].source->mask,
				currentFlatStatements[statementIndex].source->code);
		}
	}

	outMethod.lineOffset = writer.TakeLineOffset();
	outMethod.blockOffset = changedInsideNativeBlock ? writer.TakeBlockOffset() : nativeMethod.blockOffset;
	outMethod.methodReference = nativeMethod.methodReference;
	outMethod.variableReference = nativeMethod.variableReference;
	outMethod.constantReference = nativeMethod.constantReference;
	outMethod.expressionData = writer.TakeExpressionData();
	return true;
}

struct ParsedVariableDef {
	std::string name;
	std::string typeName;
	std::string flagsText;
	std::string arrayText;
	std::string comment;
};

std::optional<size_t> FindReusableVariableIndexByName(
	const std::vector<ParsedVariableDef>& originalVariables,
	const size_t availableCount,
	std::vector<bool>& usedOriginalVariables,
	const ParsedVariableDef& currentVariable)
{
	const std::string currentName = TypeResolver::NormalizeTypeName(currentVariable.name);
	const size_t limit = (std::min)(originalVariables.size(), availableCount);
	if (usedOriginalVariables.size() < limit) {
		usedOriginalVariables.resize(limit, false);
	}
	for (size_t index = 0; index < limit; ++index) {
		if (usedOriginalVariables[index]) {
			continue;
		}
		if (TypeResolver::NormalizeTypeName(originalVariables[index].name) != currentName) {
			continue;
		}
		// IDE 的空声明行也有原生 ID。无名称时仅按相同声明的出现顺序
		// 保留身份；改变类型、属性或备注后的空行不能借用旧声明类型。
		const auto& original = originalVariables[index];
		if (currentName.empty() &&
			(original.typeName != currentVariable.typeName || original.flagsText != currentVariable.flagsText ||
				original.arrayText != currentVariable.arrayText || original.comment != currentVariable.comment)) {
			continue;
		}
		usedOriginalVariables[index] = true;
		return index;
	}
	return std::nullopt;
}

std::int32_t FindReusableVariableIdByName(
	const std::vector<ParsedVariableDef>& originalVariables,
	const std::vector<std::int32_t>& originalIds,
	std::vector<bool>& usedOriginalVariables,
	const ParsedVariableDef& currentVariable)
{
	const std::optional<size_t> index =
		FindReusableVariableIndexByName(originalVariables, originalIds.size(), usedOriginalVariables, currentVariable);
	if (!index.has_value() || *index >= originalIds.size()) {
		return 0;
	}
	return originalIds[*index];
}

struct ParsedMethodDef {
	std::string name;
	std::string returnTypeName;
	bool isPublic = false;
	std::string comment;
	size_t bodyStartLineIndex = 0;
	std::vector<ParsedVariableDef> params;
	std::vector<ParsedVariableDef> locals;
	std::vector<std::string> bodyLines;
};

std::int32_t ComputeDefaultMethodAttr(const ParsedMethodDef& method);

struct ParsedClassDef {
	std::string name;
	std::string sourcePath;
	std::string baseClassName;
	bool hasBaseClassField = false;
	bool isPublic = false;
	bool isFormClass = false;
	bool isUserClass = false;
	std::string comment;
	std::vector<ParsedVariableDef> vars;
	std::vector<ParsedMethodDef> methods;
};

struct ParsedStructDef {
	std::string name;
	bool isPublic = false;
	std::string comment;
	std::vector<ParsedVariableDef> members;
};

struct ParsedDllDef {
	std::string name;
	std::string returnTypeName;
	std::string fileName;
	std::string commandName;
	bool isPublic = false;
	std::string comment;
	std::vector<ParsedVariableDef> params;
};

struct ParsedConstantDef {
	std::string name;
	std::string valueText;
	bool isLongText = false;
	bool isPublic = false;
	std::string comment;
};

struct ParsedFormDef {
	std::string name;
	std::string comment;
	const FormXml* formXml = nullptr;
};

size_t NormalizeErrorLineIndex(const size_t preferredIndex, const size_t lineCount)
{
	if (lineCount == 0) {
		return 0;
	}
	return (std::min)(preferredIndex, lineCount - 1);
}

int ToDisplayLineNumber(const size_t lineIndex)
{
	return static_cast<int>(lineIndex) + 1;
}

std::string BuildSourceLocationLabel(
	const std::string& sourcePath,
	const std::string& pageType,
	const std::string& pageName)
{
	if (!sourcePath.empty()) {
		return sourcePath;
	}
	if (!pageType.empty() && !pageName.empty()) {
		return pageType + ":" + pageName;
	}
	return pageName;
}

std::string FormatPageSyntaxError(
	const Page& page,
	const size_t lineIndex,
	const std::string& detail,
	const std::string& methodName = std::string())
{
	std::ostringstream stream;
	stream << "source_syntax_error: file="
		<< LocalTextToUtf8(BuildSourceLocationLabel(page.sourcePath, page.typeName, page.name))
		<< ", line=" << ToDisplayLineNumber(lineIndex)
		<< ", page_type=" << LocalTextToUtf8(page.typeName)
		<< ", page_name=" << LocalTextToUtf8(page.name);
	if (!methodName.empty()) {
		stream << ", method=" << LocalTextToUtf8(methodName);
	}
	if (!detail.empty()) {
		stream << ", detail=" << LocalTextToUtf8(detail);
	}
	return stream.str();
}

std::string FormatFormXmlSyntaxError(
	const FormXml& formXml,
	const size_t lineIndex,
	const std::string& detail)
{
	std::ostringstream stream;
	stream << "xml_syntax_error: file="
		<< BuildSourceLocationLabel(formXml.sourcePath, "窗口XML", formXml.name)
		<< ", line=" << ToDisplayLineNumber(lineIndex)
		<< ", form_name=" << formXml.name;
	if (!detail.empty()) {
		stream << ", detail=" << detail;
	}
	return stream.str();
}

// 身份摘要沿用原生快照的备注空白规范；仅用于匹配 ID，不修改实际备注内容。
std::string ComputeParsedVariableDigest(const ParsedVariableDef& variable)
{
	std::ostringstream stream;
	stream << "name=" << variable.name << "\n";
	stream << "type=" << variable.typeName << "\n";
	stream << "flags=" << variable.flagsText << "\n";
	stream << "array=" << variable.arrayText << "\n";
	stream << "comment=" << TrimAsciiCopy(variable.comment);
	return ComputeTextDigest(stream.str());
}

bool AreParsedVariablesCodeEquivalent(const ParsedVariableDef& left, const ParsedVariableDef& right)
{
	return left.name == right.name &&
		left.typeName == right.typeName &&
		left.flagsText == right.flagsText &&
		left.arrayText == right.arrayText;
}

std::vector<std::string> BuildExecutableBodyLines(const ParsedMethodDef& method)
{
	std::vector<std::string> lines;
	lines.reserve(method.bodyLines.size());
	for (const auto& line : method.bodyLines) {
		const std::string trimmed = TrimAsciiCopy(line);
		if (trimmed.empty() || trimmed.front() == '\'') {
			continue;
		}
		lines.push_back(line);
	}
	return lines;
}

bool AreParsedMethodsCodeEquivalent(const ParsedMethodDef& left, const ParsedMethodDef& right)
{
	if (left.returnTypeName != right.returnTypeName ||
		left.params.size() != right.params.size() ||
		left.locals.size() != right.locals.size()) {
		return false;
	}

	for (size_t index = 0; index < left.params.size(); ++index) {
		if (!AreParsedVariablesCodeEquivalent(left.params[index], right.params[index])) {
			return false;
		}
	}
	for (size_t index = 0; index < left.locals.size(); ++index) {
		if (!AreParsedVariablesCodeEquivalent(left.locals[index], right.locals[index])) {
			return false;
		}
	}

	return BuildExecutableBodyLines(left) == BuildExecutableBodyLines(right);
}

bool AreParsedVariablesTextEquivalent(const ParsedVariableDef& left, const ParsedVariableDef& right)
{
	return left.name == right.name &&
		left.typeName == right.typeName &&
		left.flagsText == right.flagsText &&
		left.arrayText == right.arrayText &&
		left.comment == right.comment;
}

bool AreParsedMethodsTextuallyEquivalent(const ParsedMethodDef& left, const ParsedMethodDef& right)
{
	if (left.name != right.name ||
		left.returnTypeName != right.returnTypeName ||
		left.isPublic != right.isPublic ||
		left.comment != right.comment ||
		left.params.size() != right.params.size() ||
		left.locals.size() != right.locals.size() ||
		left.bodyLines != right.bodyLines) {
		return false;
	}

	for (size_t index = 0; index < left.params.size(); ++index) {
		if (!AreParsedVariablesTextEquivalent(left.params[index], right.params[index])) {
			return false;
		}
	}
	for (size_t index = 0; index < left.locals.size(); ++index) {
		if (!AreParsedVariablesTextEquivalent(left.locals[index], right.locals[index])) {
			return false;
		}
	}
	return true;
}

void CollectReusableNativeLines(
	const std::vector<BodyStatement>& statements,
	std::vector<FlatReusableNativeLine>& out)
{
	for (const auto& statement : statements) {
		switch (statement.kind) {
		case BodyStatementKind::Raw:
			out.push_back(FlatReusableNativeLine{
				ReusableNativeLineKind::Raw,
				statement.mask,
				statement.code,
				&statement,
				nullptr });
			break;
		case BodyStatementKind::IfTrue:
			out.push_back(FlatReusableNativeLine{
				ReusableNativeLineKind::IfTrueHeader,
				statement.mask,
				statement.code,
				&statement,
				nullptr });
			CollectReusableNativeLines(statement.block, out);
			break;
		case BodyStatementKind::IfElse:
			out.push_back(FlatReusableNativeLine{
				ReusableNativeLineKind::IfElseHeader,
				statement.mask,
				statement.code,
				&statement,
				nullptr });
			CollectReusableNativeLines(statement.block, out);
			CollectReusableNativeLines(statement.elseBlock, out);
			break;
		case BodyStatementKind::WhileLoop:
			out.push_back(FlatReusableNativeLine{
				ReusableNativeLineKind::WhileHeader,
				statement.mask,
				statement.code,
				&statement,
				nullptr });
			CollectReusableNativeLines(statement.block, out);
			out.push_back(FlatReusableNativeLine{
				ReusableNativeLineKind::WhileTail,
				statement.maskOnEnd,
				".判断循环尾 ()",
				&statement,
				nullptr });
			break;
		case BodyStatementKind::DoWhileLoop:
			CollectReusableNativeLines(statement.block, out);
			out.push_back(FlatReusableNativeLine{
				ReusableNativeLineKind::DoWhileEnd,
				statement.maskOnEnd,
				statement.endCode,
				&statement,
				nullptr });
			break;
		case BodyStatementKind::CounterLoop:
			out.push_back(FlatReusableNativeLine{
				ReusableNativeLineKind::CounterHeader,
				statement.mask,
				statement.code,
				&statement,
				nullptr });
			CollectReusableNativeLines(statement.block, out);
			out.push_back(FlatReusableNativeLine{
				ReusableNativeLineKind::CounterTail,
				statement.maskOnEnd,
				".计次循环尾 ()",
				&statement,
				nullptr });
			break;
		case BodyStatementKind::ForLoop:
			out.push_back(FlatReusableNativeLine{
				ReusableNativeLineKind::ForHeader,
				statement.mask,
				statement.code,
				&statement,
				nullptr });
			CollectReusableNativeLines(statement.block, out);
			out.push_back(FlatReusableNativeLine{
				ReusableNativeLineKind::ForTail,
				statement.maskOnEnd,
				".变量循环尾 ()",
				&statement,
				nullptr });
			break;
		case BodyStatementKind::SwitchBlock:
			for (const auto& caseItem : statement.cases) {
				out.push_back(FlatReusableNativeLine{
					ReusableNativeLineKind::SwitchCaseHeader,
					caseItem.mask,
					caseItem.code,
					nullptr,
					&caseItem });
				CollectReusableNativeLines(caseItem.block, out);
			}
			CollectReusableNativeLines(statement.defaultBlock, out);
			break;
		}
	}
}

bool AreReusableNativeLinesEquivalent(
	const FlatReusableNativeLine& left,
	const ReusableNativeLineSegment& right)
{
	return left.kind == right.kind &&
		left.mask == right.mask &&
		left.code == right.code;
}

bool CollectOriginalReusableNativeLineSegmentsRecursive(
	const std::vector<BodyStatement>& statements,
	const BundleNativeMethodSnapshot& nativeMethod,
	const std::vector<std::int32_t>& lineOffsets,
	const std::vector<std::int32_t>& methodReferences,
	const std::vector<std::int32_t>& variableReferences,
	const std::vector<std::int32_t>& constantReferences,
	size_t& ioLineIndex,
	std::vector<ReusableNativeLineSegment>& outSegments)
{
	auto pushSegment =
		[&](
			const ReusableNativeLineKind kind,
			const bool mask,
			const std::string& code) -> bool {
			ReusableNativeLineSegment segment;
			segment.kind = kind;
			segment.mask = mask;
			segment.code = code;
			if (!TryGetNativeLineSegment(
					nativeMethod,
					lineOffsets,
					methodReferences,
					variableReferences,
					constantReferences,
					ioLineIndex,
					segment.data,
					segment.methodReferences,
					segment.variableReferences,
					segment.constantReferences)) {
				return false;
			}
			outSegments.push_back(std::move(segment));
			++ioLineIndex;
			return true;
		};

	for (const auto& statement : statements) {
		switch (statement.kind) {
		case BodyStatementKind::Raw:
			if (!pushSegment(ReusableNativeLineKind::Raw, statement.mask, statement.code)) {
				return false;
			}
			break;
		case BodyStatementKind::IfTrue:
			if (!pushSegment(ReusableNativeLineKind::IfTrueHeader, statement.mask, statement.code)) {
				return false;
			}
			if (!CollectOriginalReusableNativeLineSegmentsRecursive(
					statement.block,
					nativeMethod,
					lineOffsets,
					methodReferences,
					variableReferences,
					constantReferences,
					ioLineIndex,
					outSegments)) {
				return false;
			}
			break;
		case BodyStatementKind::IfElse:
			if (!pushSegment(ReusableNativeLineKind::IfElseHeader, statement.mask, statement.code)) {
				return false;
			}
			if (!CollectOriginalReusableNativeLineSegmentsRecursive(
					statement.block,
					nativeMethod,
					lineOffsets,
					methodReferences,
					variableReferences,
					constantReferences,
					ioLineIndex,
					outSegments) ||
				!CollectOriginalReusableNativeLineSegmentsRecursive(
					statement.elseBlock,
					nativeMethod,
					lineOffsets,
					methodReferences,
					variableReferences,
					constantReferences,
					ioLineIndex,
					outSegments)) {
				return false;
			}
			break;
		case BodyStatementKind::WhileLoop:
			if (!pushSegment(ReusableNativeLineKind::WhileHeader, statement.mask, statement.code)) {
				return false;
			}
			if (!CollectOriginalReusableNativeLineSegmentsRecursive(
					statement.block,
					nativeMethod,
					lineOffsets,
					methodReferences,
					variableReferences,
					constantReferences,
					ioLineIndex,
					outSegments)) {
				return false;
			}
			if (!pushSegment(ReusableNativeLineKind::WhileTail, statement.maskOnEnd, ".判断循环尾 ()")) {
				return false;
			}
			break;
		case BodyStatementKind::DoWhileLoop:
			++ioLineIndex;
			if (!CollectOriginalReusableNativeLineSegmentsRecursive(
					statement.block,
					nativeMethod,
					lineOffsets,
					methodReferences,
					variableReferences,
					constantReferences,
					ioLineIndex,
					outSegments)) {
				return false;
			}
			if (!pushSegment(ReusableNativeLineKind::DoWhileEnd, statement.maskOnEnd, statement.endCode)) {
				return false;
			}
			break;
		case BodyStatementKind::CounterLoop:
			if (!pushSegment(ReusableNativeLineKind::CounterHeader, statement.mask, statement.code)) {
				return false;
			}
			if (!CollectOriginalReusableNativeLineSegmentsRecursive(
					statement.block,
					nativeMethod,
					lineOffsets,
					methodReferences,
					variableReferences,
					constantReferences,
					ioLineIndex,
					outSegments)) {
				return false;
			}
			if (!pushSegment(ReusableNativeLineKind::CounterTail, statement.maskOnEnd, ".计次循环尾 ()")) {
				return false;
			}
			break;
		case BodyStatementKind::ForLoop:
			if (!pushSegment(ReusableNativeLineKind::ForHeader, statement.mask, statement.code)) {
				return false;
			}
			if (!CollectOriginalReusableNativeLineSegmentsRecursive(
					statement.block,
					nativeMethod,
					lineOffsets,
					methodReferences,
					variableReferences,
					constantReferences,
					ioLineIndex,
					outSegments)) {
				return false;
			}
			if (!pushSegment(ReusableNativeLineKind::ForTail, statement.maskOnEnd, ".变量循环尾 ()")) {
				return false;
			}
			break;
		case BodyStatementKind::SwitchBlock:
			for (const auto& caseItem : statement.cases) {
				if (!pushSegment(ReusableNativeLineKind::SwitchCaseHeader, caseItem.mask, caseItem.code)) {
					return false;
				}
				if (!CollectOriginalReusableNativeLineSegmentsRecursive(
						caseItem.block,
						nativeMethod,
						lineOffsets,
						methodReferences,
						variableReferences,
						constantReferences,
						ioLineIndex,
						outSegments)) {
					return false;
				}
			}
			if (!CollectOriginalReusableNativeLineSegmentsRecursive(
					statement.defaultBlock,
					nativeMethod,
					lineOffsets,
					methodReferences,
					variableReferences,
					constantReferences,
					ioLineIndex,
					outSegments)) {
				return false;
			}
			break;
		}
	}
	return true;
}

bool CollectOriginalReusableNativeLineSegments(
	const std::vector<BodyStatement>& statements,
	const BundleNativeMethodSnapshot& nativeMethod,
	std::vector<ReusableNativeLineSegment>& outSegments)
{
	outSegments.clear();

	std::vector<std::int32_t> lineOffsets;
	std::vector<std::int32_t> methodReferences;
	std::vector<std::int32_t> variableReferences;
	std::vector<std::int32_t> constantReferences;
	if (!DecodeNativeLineOffsets(nativeMethod.lineOffset, lineOffsets) ||
		!DecodeNativeLineOffsets(nativeMethod.methodReference, methodReferences) ||
		!DecodeNativeLineOffsets(nativeMethod.variableReference, variableReferences) ||
		!DecodeNativeLineOffsets(nativeMethod.constantReference, constantReferences)) {
		return false;
	}

	size_t lineIndex = 0;
	return CollectOriginalReusableNativeLineSegmentsRecursive(
		statements,
		nativeMethod,
		lineOffsets,
		methodReferences,
		variableReferences,
		constantReferences,
		lineIndex,
		outSegments);
}

std::vector<size_t> BuildReusableNativeLineMatches(
	const std::vector<FlatReusableNativeLine>& currentLines,
	const std::vector<ReusableNativeLineSegment>& originalSegments)
{
	const size_t currentCount = currentLines.size();
	const size_t originalCount = originalSegments.size();
	std::vector<int> lcs((currentCount + 1) * (originalCount + 1), 0);
	const auto cell = [&](const size_t currentIndex, const size_t originalIndex) -> int& {
		return lcs[currentIndex * (originalCount + 1) + originalIndex];
	};

	for (size_t currentIndex = currentCount; currentIndex > 0; --currentIndex) {
		for (size_t originalIndex = originalCount; originalIndex > 0; --originalIndex) {
			const size_t i = currentIndex - 1;
			const size_t j = originalIndex - 1;
			if (AreReusableNativeLinesEquivalent(currentLines[i], originalSegments[j])) {
				cell(i, j) = cell(i + 1, j + 1) + 1;
			}
			else {
				cell(i, j) = (std::max)(cell(i + 1, j), cell(i, j + 1));
			}
		}
	}

	std::vector<size_t> matches(currentCount, (std::numeric_limits<size_t>::max)());
	size_t currentIndex = 0;
	size_t originalIndex = 0;
	while (currentIndex < currentCount && originalIndex < originalCount) {
		if (AreReusableNativeLinesEquivalent(currentLines[currentIndex], originalSegments[originalIndex])) {
			matches[currentIndex] = originalIndex;
			++currentIndex;
			++originalIndex;
			continue;
		}
		if (cell(currentIndex + 1, originalIndex) >= cell(currentIndex, originalIndex + 1)) {
			++currentIndex;
		}
		else {
			++originalIndex;
		}
	}
	return matches;
}

bool AreParsedMethodsExecutableEquivalentWithTrailingLocals(
	const ParsedMethodDef& currentMethod,
	const ParsedMethodDef& originalMethod)
{
	if (currentMethod.returnTypeName != originalMethod.returnTypeName ||
		currentMethod.comment != originalMethod.comment ||
		currentMethod.isPublic != originalMethod.isPublic ||
		currentMethod.params.size() != originalMethod.params.size() ||
		currentMethod.locals.size() < originalMethod.locals.size()) {
		return false;
	}

	for (size_t index = 0; index < currentMethod.params.size(); ++index) {
		if (!AreParsedVariablesCodeEquivalent(currentMethod.params[index], originalMethod.params[index])) {
			return false;
		}
	}
	for (size_t index = 0; index < originalMethod.locals.size(); ++index) {
		if (!AreParsedVariablesCodeEquivalent(currentMethod.locals[index], originalMethod.locals[index])) {
			return false;
		}
	}

	return BuildExecutableBodyLines(currentMethod) == BuildExecutableBodyLines(originalMethod);
}

bool HasStableNativeMethodVariableLayout(
	const RestoreMethod& method,
	const BundleNativeMethodSnapshot& snapshot)
{
	if (method.params.size() != snapshot.paramIds.size() ||
		method.locals.size() < snapshot.localIds.size()) {
		return false;
	}

	for (size_t index = 0; index < method.params.size(); ++index) {
		if (snapshot.paramIds[index] == 0 || method.params[index].id != snapshot.paramIds[index]) {
			return false;
		}
	}
	for (size_t index = 0; index < snapshot.localIds.size(); ++index) {
		if (snapshot.localIds[index] == 0 || method.locals[index].id != snapshot.localIds[index]) {
			return false;
		}
	}
	return true;
}

std::string ComputeParsedMethodDigest(const ParsedMethodDef& method)
{
	std::ostringstream stream;
	stream << "name=" << method.name << "\n";
	stream << "return=" << method.returnTypeName << "\n";
	stream << "public=" << (method.isPublic ? 1 : 0) << "\n";
	stream << "comment=" << method.comment << "\n";
	stream << "params=" << method.params.size() << "\n";
	for (const auto& item : method.params) {
		stream << ComputeParsedVariableDigest(item) << "\n";
	}
	stream << "locals=" << method.locals.size() << "\n";
	for (const auto& item : method.locals) {
		stream << ComputeParsedVariableDigest(item) << "\n";
	}
	stream << "body=";
	for (size_t lineIndex = 0; lineIndex < method.bodyLines.size(); ++lineIndex) {
		if (lineIndex != 0) {
			stream << "\r\n";
		}
		stream << method.bodyLines[lineIndex];
	}
	return ComputeTextDigest(stream.str());
}

std::string ComputeParsedClassShapeDigest(const ParsedClassDef& parsedClass)
{
	std::ostringstream stream;
	stream << "name=" << parsedClass.name << "\n";
	stream << "base=" << (parsedClass.hasBaseClassField && parsedClass.baseClassName.empty()
		? std::string("<对象>")
		: parsedClass.baseClassName) << "\n";
	stream << "public=" << (parsedClass.isPublic ? 1 : 0) << "\n";
	stream << "comment=" << parsedClass.comment << "\n";
	stream << "vars=" << parsedClass.vars.size() << "\n";
	for (const auto& item : parsedClass.vars) {
		stream << ComputeParsedVariableDigest(item) << "\n";
	}
	return ComputeTextDigest(stream.str());
}

std::string ComputeParsedDllDigest(const ParsedDllDef& dll)
{
	std::ostringstream stream;
	stream << "name=" << dll.name << "\n";
	stream << "return=" << dll.returnTypeName << "\n";
	stream << "file=" << dll.fileName << "\n";
	stream << "command=" << dll.commandName << "\n";
	stream << "public=" << (dll.isPublic ? 1 : 0) << "\n";
	stream << "comment=" << TrimAsciiCopy(dll.comment) << "\n";
	stream << "params=" << dll.params.size() << "\n";
	for (const auto& item : dll.params) {
		stream << ComputeParsedVariableDigest(item) << "\n";
	}
	return ComputeTextDigest(stream.str());
}

std::string ComputeParsedStructDigest(const ParsedStructDef& item)
{
	std::ostringstream stream;
	stream << "name=" << item.name << "\n";
	stream << "public=" << (item.isPublic ? 1 : 0) << "\n";
	stream << "comment=" << TrimAsciiCopy(item.comment) << "\n";
	stream << "members=" << item.members.size() << "\n";
	for (const auto& member : item.members) {
		stream << ComputeParsedVariableDigest(member) << "\n";
	}
	return ComputeTextDigest(stream.str());
}

std::string ComputeParsedConstantDigest(const ParsedConstantDef& item)
{
	std::ostringstream stream;
	stream << "name=" << item.name << "\n";
	stream << "value=" << item.valueText << "\n";
	stream << "longText=" << (item.isLongText ? 1 : 0) << "\n";
	stream << "public=" << (item.isPublic ? 1 : 0) << "\n";
	stream << "comment=" << TrimAsciiCopy(item.comment);
	return ComputeTextDigest(stream.str());
}

std::string ComputeBundleResourceDigest(const BundleBinaryResource& resource)
{
	const std::string dataDigest = ComputeTextDigest(std::string(
		reinterpret_cast<const char*>(resource.data.data()),
		resource.data.size()));
	std::ostringstream stream;
	stream << "pageType=" << (resource.kind == BundleResourceKind::Image ? kConstPageImage : kConstPageSound) << "\n";
	stream << "name=" << resource.logicalName << "\n";
	stream << "public=" << (resource.isPublic ? 1 : 0) << "\n";
	stream << "comment=" << TrimAsciiCopy(resource.comment) << "\n";
	stream << "data=" << dataDigest;
	return ComputeTextDigest(stream.str());
}

bool IsLikelyFormClassName(const std::string& rawName)
{
	return StartsWith(TypeResolver::NormalizeTypeName(rawName), "窗口程序集");
}

bool ParseDefinitionFields(
	const std::string& line,
	const std::string& keyword,
	std::vector<std::string>& outFields)
{
	const std::string prefix = "." + keyword;
	if (!StartsWith(line, prefix)) {
		return false;
	}
	std::string rest = TrimAsciiCopy(line.substr(prefix.size()));
	if (rest.empty()) {
		outFields.clear();
		return true;
	}
	outFields = SplitTopLevelCommaFields(rest);
	return true;
}

std::string GetFieldOrEmpty(const std::vector<std::string>& fields, const size_t index)
{
	return index < fields.size() ? fields[index] : std::string();
}

std::string JoinRemainingFields(const std::vector<std::string>& fields, const size_t startIndex)
{
	if (startIndex >= fields.size()) {
		return std::string();
	}

	std::string text = fields[startIndex];
	for (size_t index = startIndex + 1; index < fields.size(); ++index) {
		text += ", ";
		text += fields[index];
	}
	return text;
}

std::string ExtractRemainingDefinitionFieldText(
	const std::string& line,
	const std::string& keyword,
	const size_t startFieldIndex)
{
	const size_t first = line.find_first_not_of(" \t");
	const std::string definition = first == std::string::npos ? std::string() : line.substr(first);
	const std::string prefix = "." + keyword;
	if (!StartsWith(definition, prefix)) {
		return std::string();
	}

	const std::string rest = definition.substr(prefix.size());
	if (rest.empty()) {
		return std::string();
	}
	if (startFieldIndex == 0) {
		return rest;
	}

	size_t currentFieldIndex = 0;
	bool inQuote = false;
	for (size_t index = 0; index < rest.size(); ++index) {
		const char ch = rest[index];
		if (ch == '"') {
			inQuote = !inQuote;
			continue;
		}
		if (ch == ',' && !inQuote) {
			++currentFieldIndex;
			if (currentFieldIndex == startFieldIndex) {
				// 逗号后的一个空格是导出格式分隔符，其余空白属于备注正文。
				size_t begin = index + 1;
				if (begin < rest.size() && rest[begin] == ' ') ++begin;
				return rest.substr(begin);
			}
		}
	}
	return std::string();
}

std::vector<std::int32_t> ParseArrayBounds(const std::string& text)
{
	std::vector<std::int32_t> bounds;
	const std::string raw = Unquote(TrimAsciiCopy(text));
	if (raw.empty()) {
		return bounds;
	}

	size_t start = 0;
	while (start <= raw.size()) {
		const size_t commaPos = raw.find(',', start);
		const std::string part = raw.substr(start, commaPos == std::string::npos ? std::string::npos : commaPos - start);
		if (TrimAsciiCopy(part).empty()) {
			bounds.push_back(0);
		}
		else {
			std::int32_t value = 0;
			bounds.push_back(TryParseInt32(part, value) ? value : 0);
		}
		if (commaPos == std::string::npos) {
			break;
		}
		start = commaPos + 1;
	}
	return bounds;
}

bool HasWordFlag(const std::string& flagsText, const std::string& word)
{
	if (flagsText.empty()) {
		return false;
	}
	std::istringstream stream(flagsText);
	std::string token;
	while (stream >> token) {
		if (token == word) {
			return true;
		}
	}
	return false;
}

bool ParseProgramPage(const Page& page, const std::unordered_set<std::string>& formNames, ParsedClassDef& outClass, std::string* outError)
{
	outClass = {};
	size_t index = 0;
	while (index < page.lines.size() && TrimAsciiCopy(page.lines[index]) != ".版本 2") {
		++index;
	}
	if (index < page.lines.size()) {
		++index;
	}
	while (index < page.lines.size()) {
		const std::string trimmed = TrimAsciiCopy(page.lines[index]);
		if (trimmed.empty() || StartsWith(trimmed, ".支持库 ")) {
			++index;
			continue;
		}
		break;
	}

	std::vector<std::string> fields;
	if (index >= page.lines.size() || !ParseDefinitionFields(TrimAsciiCopy(page.lines[index]), "程序集", fields)) {
		if (outError != nullptr) {
			const size_t lineIndex = page.lines.empty() ? 0 : NormalizeErrorLineIndex(index, page.lines.size());
			*outError = FormatPageSyntaxError(page, lineIndex, "program_page_header_missing");
		}
		return false;
	}

	outClass.sourcePath = page.sourcePath;
	outClass.name = fields.size() > 0 ? fields[0] : page.name;
	outClass.baseClassName = GetFieldOrEmpty(fields, 1);
	// 普通程序集的公开/备注字段也会补齐空基类列；仅旧式双字段标题保留根类含义。
	outClass.hasBaseClassField = fields.size() == 2 || !outClass.baseClassName.empty();
	outClass.isPublic = GetFieldOrEmpty(fields, 2) == "公开";
	outClass.comment = ExtractRemainingDefinitionFieldText(page.lines[index], "程序集", 3);
	const std::string normalizedBaseClassName = TypeResolver::NormalizeTypeName(outClass.baseClassName);
	outClass.isFormClass =
		formNames.contains(outClass.name) ||
		normalizedBaseClassName == "窗口" ||
		IsLikelyFormClassName(outClass.name);
	outClass.isUserClass = !outClass.isFormClass && (outClass.hasBaseClassField || !normalizedBaseClassName.empty());
	++index;

	while (index < page.lines.size()) {
		const std::string trimmed = TrimAsciiCopy(page.lines[index]);
		if (trimmed.empty()) {
			++index;
			continue;
		}
		if (StartsWith(trimmed, ".程序集变量")) {
			if (!ParseDefinitionFields(trimmed, "程序集变量", fields)) {
				++index;
				continue;
			}
			ParsedVariableDef variable;
			variable.name = GetFieldOrEmpty(fields, 0);
			variable.typeName = GetFieldOrEmpty(fields, 1);
			variable.arrayText = GetFieldOrEmpty(fields, 3);
			variable.comment = ExtractRemainingDefinitionFieldText(page.lines[index], "程序集变量", 4);
			outClass.vars.push_back(std::move(variable));
			++index;
			continue;
		}
		if (StartsWith(trimmed, ".子程序")) {
			ParsedMethodDef method;
			ParseDefinitionFields(trimmed, "子程序", fields);
			method.name = GetFieldOrEmpty(fields, 0);
			method.returnTypeName = GetFieldOrEmpty(fields, 1);
			method.isPublic = GetFieldOrEmpty(fields, 2) == "公开";
			method.comment = ExtractRemainingDefinitionFieldText(page.lines[index], "子程序", 3);
			++index;

			while (index < page.lines.size()) {
				const std::string line = TrimAsciiCopy(page.lines[index]);
				if (StartsWith(line, ".参数")) {
					ParseDefinitionFields(line, "参数", fields);
					ParsedVariableDef variable;
					variable.name = GetFieldOrEmpty(fields, 0);
					variable.typeName = GetFieldOrEmpty(fields, 1);
					variable.flagsText = GetFieldOrEmpty(fields, 2);
					variable.comment = ExtractRemainingDefinitionFieldText(page.lines[index], "参数", 3);
					method.params.push_back(std::move(variable));
					++index;
					continue;
				}
				if (StartsWith(line, ".局部变量")) {
					ParseDefinitionFields(line, "局部变量", fields);
					ParsedVariableDef variable;
					variable.name = GetFieldOrEmpty(fields, 0);
					variable.typeName = GetFieldOrEmpty(fields, 1);
					variable.flagsText = GetFieldOrEmpty(fields, 2);
					variable.arrayText = GetFieldOrEmpty(fields, 3);
					variable.comment = ExtractRemainingDefinitionFieldText(page.lines[index], "局部变量", 4);
					method.locals.push_back(std::move(variable));
					++index;
					continue;
				}
				break;
			}

			const size_t bodyStartIndex = index;
			method.bodyStartLineIndex = bodyStartIndex;
			while (index < page.lines.size()) {
				const std::string line = page.lines[index];
				const std::string trimmedLine = TrimAsciiCopy(line);
				if (StartsWith(trimmedLine, ".子程序")) {
					break;
				}
				method.bodyLines.push_back(line);
				++index;
			}

			if (page.legacyFlow) NormalizeLegacyFlow(method.bodyLines);
			if (!method.bodyLines.empty()) {
				RestoreMethod methodProbe;
				std::string methodError;
				size_t methodErrorLineIndex = 0;
				if (!BuildMethodCodeData(method.bodyLines, methodProbe, &methodError, &methodErrorLineIndex)) {
					if (outError != nullptr) {
						const size_t pageLineIndex =
							bodyStartIndex + NormalizeErrorLineIndex(methodErrorLineIndex, method.bodyLines.size());
						*outError = FormatPageSyntaxError(page, pageLineIndex, methodError, method.name);
					}
					return false;
				}
			}

			outClass.methods.push_back(std::move(method));
			continue;
		}
		// 子程序之外的独立注释属于最近的声明备注，保留换行及注释标记。
		if (StartsWith(trimmed, "'")) {
			std::string& comment = outClass.vars.empty() ? outClass.comment : outClass.vars.back().comment;
			comment += "\r\n" + page.lines[index];
		}
		++index;
	}
	return true;
}

void ParseGlobalPage(const Page& page, std::vector<ParsedVariableDef>& outGlobals)
{
	std::vector<std::string> fields;
	for (const auto& line : page.lines) {
		const std::string trimmed = TrimAsciiCopy(line);
		if (!StartsWith(trimmed, ".全局变量")) {
			continue;
		}
		ParseDefinitionFields(trimmed, "全局变量", fields);
		ParsedVariableDef variable;
		variable.name = GetFieldOrEmpty(fields, 0);
		variable.typeName = GetFieldOrEmpty(fields, 1);
		variable.flagsText = GetFieldOrEmpty(fields, 2);
		variable.arrayText = GetFieldOrEmpty(fields, 3);
		variable.comment = ExtractRemainingDefinitionFieldText(line, "全局变量", 4);
		outGlobals.push_back(std::move(variable));
	}
}

void ParseStructPage(const Page& page, std::vector<ParsedStructDef>& outStructs)
{
	std::vector<std::string> fields;
	ParsedStructDef* current = nullptr;
	ParsedVariableDef* currentMember = nullptr;
	for (const auto& line : page.lines) {
		const std::string trimmed = TrimAsciiCopy(line);
		if (StartsWith(trimmed, ".数据类型")) {
			ParseDefinitionFields(trimmed, "数据类型", fields);
			ParsedStructDef item;
			item.name = GetFieldOrEmpty(fields, 0);
			item.isPublic = GetFieldOrEmpty(fields, 1) == "公开";
			item.comment = ExtractRemainingDefinitionFieldText(line, "数据类型", 2);
			outStructs.push_back(std::move(item));
			current = &outStructs.back();
			currentMember = nullptr;
			continue;
		}
		if (current != nullptr && StartsWith(trimmed, ".成员")) {
			ParseDefinitionFields(trimmed, "成员", fields);
			ParsedVariableDef member;
			member.name = GetFieldOrEmpty(fields, 0);
			member.typeName = GetFieldOrEmpty(fields, 1);
			member.flagsText = GetFieldOrEmpty(fields, 2);
			member.arrayText = GetFieldOrEmpty(fields, 3);
			member.comment = ExtractRemainingDefinitionFieldText(line, "成员", 4);
			current->members.push_back(std::move(member));
			currentMember = &current->members.back();
			continue;
		}
		if (!line.empty() && current != nullptr && (trimmed.empty() || trimmed.front() != '.')) {
			std::string& comment = currentMember != nullptr ? currentMember->comment : current->comment;
			if (!comment.empty()) comment += "\r\n";
			comment += line;
		}
	}
}

void ParseDllPage(const Page& page, std::vector<ParsedDllDef>& outDlls)
{
	std::vector<std::string> fields;
	ParsedDllDef* current = nullptr;
	ParsedVariableDef* currentParam = nullptr;
	for (const auto& line : page.lines) {
		const std::string trimmed = TrimAsciiCopy(line);
		if (StartsWith(trimmed, ".DLL命令")) {
			ParseDefinitionFields(trimmed, "DLL命令", fields);
			ParsedDllDef dll;
			dll.name = GetFieldOrEmpty(fields, 0);
			dll.returnTypeName = GetFieldOrEmpty(fields, 1);
			dll.fileName = Unquote(GetFieldOrEmpty(fields, 2));
			dll.commandName = Unquote(GetFieldOrEmpty(fields, 3));
			dll.isPublic = GetFieldOrEmpty(fields, 4) == "公开";
			dll.comment = ExtractRemainingDefinitionFieldText(line, "DLL命令", 5);
			outDlls.push_back(std::move(dll));
			current = &outDlls.back();
			currentParam = nullptr;
			continue;
		}
		if (current != nullptr && StartsWith(trimmed, ".参数")) {
			ParseDefinitionFields(trimmed, "参数", fields);
			ParsedVariableDef param;
			param.name = GetFieldOrEmpty(fields, 0);
			param.typeName = GetFieldOrEmpty(fields, 1);
			param.flagsText = GetFieldOrEmpty(fields, 2);
			param.comment = ExtractRemainingDefinitionFieldText(line, "参数", 3);
			current->params.push_back(std::move(param));
			currentParam = &current->params.back();
			continue;
		}
		if (!line.empty() && current != nullptr && (trimmed.empty() || trimmed.front() != '.')) {
			std::string& comment = currentParam != nullptr ? currentParam->comment : current->comment;
			if (!comment.empty()) comment += "\r\n";
			comment += line;
		}
	}
}

bool ParseConstantPage(
	const Page& page,
	std::vector<ParsedConstantDef>& outConstants,
	std::string* outError,
	const bool allowLegacyFiveFields = false)
{
	std::vector<std::string> fields;
	for (size_t lineIndex = 0; lineIndex < page.lines.size(); ++lineIndex) {
		const auto& line = page.lines[lineIndex];
		const std::string trimmed = TrimAsciiCopy(line);
		if (!StartsWith(trimmed, ".常量")) {
			continue;
		}
		ParseDefinitionFields(trimmed, "常量", fields);
		ParsedConstantDef item;
		item.name = GetFieldOrEmpty(fields, 0);
		item.valueText = Unquote(GetFieldOrEmpty(fields, 1));
		std::string decodedText;
		bool decodedLongText = false;
		if (TryDecodeDumpTextLiteral(item.valueText, decodedText, decodedLongText)) {
			item.isLongText = decodedLongText;
		}
		else if (StartsWith(item.valueText, "<文本长度:") && EndsWith(item.valueText, ">")) {
			// 依赖公开表也可能只有 IDE 的占位显示；真正写出前再要求完整内容。
			item.isLongText = true;
		}
		(void)decodedText;

		const std::string publicField = GetFieldOrEmpty(fields, 2);
		size_t commentFieldIndex = 3;
		if (publicField == "公开") {
			item.isPublic = true;
		}
		else if (!publicField.empty()) {
			if (outError != nullptr) {
				*outError = FormatPageSyntaxError(page, lineIndex, "constant_public_flag_invalid");
			}
			return false;
		}
		else {
			const std::string legacyPublicField = GetFieldOrEmpty(fields, 3);
			const bool usesLegacyFiveFields = allowLegacyFiveFields && legacyPublicField == "公开";
			if (usesLegacyFiveFields) {
				item.isPublic = legacyPublicField == "公开";
				commentFieldIndex = 4;
			}
		}
		item.comment = ExtractRemainingDefinitionFieldText(line, "常量", commentFieldIndex);
		outConstants.push_back(std::move(item));
	}
	return true;
}

void ParseWindowPage(const Page& page, std::vector<ParsedFormDef>& outForms)
{
	std::vector<std::string> fields;
	for (const auto& line : page.lines) {
		const std::string trimmed = TrimAsciiCopy(line);
		if (!StartsWith(trimmed, ".窗口")) {
			continue;
		}
		ParseDefinitionFields(trimmed, "窗口", fields);
		ParsedFormDef item;
		item.name = GetFieldOrEmpty(fields, 0);
		item.comment = ExtractRemainingDefinitionFieldText(line, "窗口", 1);
		outForms.push_back(std::move(item));
	}
}

std::string GetXmlAttribute(const SimpleXmlNode& node, const std::string& key)
{
	if (const auto it = node.attributes.find(key); it != node.attributes.end()) {
		return it->second;
	}
	return std::string();
}

std::size_t CountFormControlTabHeaders(const SimpleXmlNode& node)
{
	for (const auto& child : node.children) {
		if (child.name != node.name + ".子夹管理") {
			continue;
		}
		std::size_t count = 0;
		for (const auto& tab : child.children) {
			if (tab.name == "子夹") {
				++count;
			}
		}
		return count;
	}
	return 0;
}

std::int32_t GetXmlIntAttribute(const SimpleXmlNode& node, const std::string& key, const std::int32_t defaultValue)
{
	std::int32_t value = 0;
	return TryParseInt32(GetXmlAttribute(node, key), value) ? value : defaultValue;
}

bool GetXmlBoolAttribute(const SimpleXmlNode& node, const std::string& key, const bool defaultValue)
{
	const auto value = ParseBoolLiteral(GetXmlAttribute(node, key));
	return value.has_value() ? *value : defaultValue;
}

bool SplitQualifiedHandlerName(const std::string& rawText, std::string& outOwnerName, std::string& outMethodName)
{
	const std::string trimmed = TrimAsciiCopy(rawText);
	if (trimmed.empty()) {
		outOwnerName.clear();
		outMethodName.clear();
		return false;
	}

	const size_t sepPos = trimmed.rfind("::");
	if (sepPos == std::string::npos) {
		outOwnerName.clear();
		outMethodName = TypeResolver::NormalizeTypeName(trimmed);
		return !outMethodName.empty();
	}

	outOwnerName = TypeResolver::NormalizeTypeName(trimmed.substr(0, sepPos));
	outMethodName = TypeResolver::NormalizeTypeName(trimmed.substr(sepPos + 2));
	return !outMethodName.empty();
}

std::int32_t ResolveHandlerMethodId(
	const std::string& rawHandlerName,
	const std::int32_t preferredOwnerClassId,
	const RestoreDocumentModel& model)
{
	std::string ownerName;
	std::string methodName;
	if (!SplitQualifiedHandlerName(rawHandlerName, ownerName, methodName)) {
		return 0;
	}

	std::int32_t resolvedOwnerClassId = 0;
	if (!ownerName.empty()) {
		for (const auto& item : model.classes) {
			if (TypeResolver::NormalizeTypeName(item.name) == ownerName) {
				resolvedOwnerClassId = item.id;
				break;
			}
		}
	}

	if (!ownerName.empty() && resolvedOwnerClassId == 0) return 0;
	if (resolvedOwnerClassId == 0 && preferredOwnerClassId != 0) {
		for (const auto& method : model.methods) {
			if (method.ownerClass == preferredOwnerClassId &&
				TypeResolver::NormalizeTypeName(method.name) == methodName) {
				return method.id;
			}
		}
	}

	if (resolvedOwnerClassId != 0) {
		for (const auto& method : model.methods) {
			if (method.ownerClass == resolvedOwnerClassId &&
				TypeResolver::NormalizeTypeName(method.name) == methodName) {
				return method.id;
			}
		}
	}

	if (!ownerName.empty()) return 0;
	std::int32_t uniqueMatch = 0;
	for (const auto& method : model.methods) {
		if (TypeResolver::NormalizeTypeName(method.name) != methodName) {
			continue;
		}
		if (uniqueMatch != 0) {
			return 0;
		}
		uniqueMatch = method.id;
	}
	return uniqueMatch;
}

bool ReadFormControlEventsFromXml(
    const SimpleXmlNode& node, const std::string& eventNodeName,
    const std::int32_t preferredOwnerClassId, const RestoreDocumentModel& model,
    FormControlPropertyCodec& codec, const std::int32_t dataType,
    std::vector<std::pair<std::int32_t, std::int32_t>>& events, std::string* outError)
{
    events.clear();
    std::vector<FormControlEventDefinition> definitions;
    bool loaded = false;
    bool metadataAvailable = false;
    const auto fail = [&](const std::string& reason) {
        if (outError) *outError = "window_event[" + GetXmlAttribute(node, "名称") + "]: " + reason;
        return false;
    };
    for (const auto& child : node.children) {
        if (child.name != eventNodeName) continue;
        if (!loaded) {
            std::string metadataError;
            metadataAvailable = codec.ReadEvents(dataType, definitions, &metadataError);
            if (!metadataAvailable) {
                AddRuntimeWarning("window_event_metadata_unavailable: " + LocalTextToUtf8(metadataError));
            }
            loaded = true;
        }
        const auto name = GetXmlAttribute(child, "名称");
        const auto indexText = GetXmlAttribute(child, "索引");
        std::int32_t index = 0;
        auto definition = definitions.end();
        if (!indexText.empty()) {
            if (!TryParseInt32(indexText, index)) return fail("invalid_index: " + indexText);
            definition = std::find_if(definitions.begin(), definitions.end(), [&](const auto& item) { return item.index == index; });
        } else {
            definition = std::find_if(definitions.begin(), definitions.end(), [&](const auto& item) { return item.name == name; });
        }
        if (definition == definitions.end()) {
            // 显式索引与处理器已完整表达原生事件；缺库时只保留该绑定，不猜测事件名。
            if (metadataAvailable || indexText.empty()) return fail("unknown_event: " + name + " / " + indexText);
            const auto handler = ResolveHandlerMethodId(GetXmlAttribute(child, "处理器"), preferredOwnerClassId, model);
            if (handler == 0) return fail("handler_not_found_or_ambiguous: " + GetXmlAttribute(child, "处理器"));
            if (std::any_of(events.begin(), events.end(), [&](const auto& item) { return item.first == index; }))
                return fail("duplicate_event: " + name);
            events.emplace_back(index, handler);
            continue;
        }
        index = definition->index;
        // 兼容旧拆包器导出的占位名称；可读名称必须与索引一致。
        if (!name.empty() && name != definition->name && !StartsWith(name, "_Lib"))
            return fail("name_index_mismatch: " + name);
        if (std::any_of(events.begin(), events.end(), [&](const auto& item) { return item.first == index; }))
            return fail("duplicate_event: " + name);
        const auto handlerName = GetXmlAttribute(child, "处理器");
        const auto handler = ResolveHandlerMethodId(handlerName, preferredOwnerClassId, model);
        if (handler == 0) return fail("handler_not_found_or_ambiguous: " + handlerName);
        const auto method = std::find_if(model.methods.begin(), model.methods.end(), [&](const auto& item) { return item.id == handler; });
        if (method == model.methods.end() || method->params.size() != definition->parameters.size())
            return fail("handler_parameter_count_mismatch: " + handlerName);
        if (method->returnType != 0 && method->returnType != definition->returnType)
            return fail("handler_return_type_mismatch: " + handlerName);
        for (size_t arg = 0; arg < definition->parameters.size(); ++arg) {
            const auto& expected = definition->parameters[arg];
            const auto& actual = method->params[arg];
            if (actual.dataType != expected.type || ((actual.attr & kVarAttrByRef) != 0) != expected.byReference ||
                (actual.attr & (kVarAttrArray | kVarAttrNullable)) != 0)
                return fail("handler_parameter_type_mismatch: " + handlerName + " / " + expected.name);
        }
        events.emplace_back(index, handler);
    }
    return true;
}

bool ReadFormMenuClickEventFromXml(const SimpleXmlNode& node,
    const std::int32_t preferredOwnerClassId, const RestoreDocumentModel& model,
    std::int32_t& handlerId, std::string* outError)
{
    handlerId = 0;
    for (const auto& child : node.children) {
        if (child.name != "菜单.事件") continue;
        const auto name = GetXmlAttribute(child, "名称");
        const auto index = GetXmlAttribute(child, "索引");
        if (handlerId != 0 || (!name.empty() && name != "单击" && name != "被单击") ||
            (!index.empty() && index != "0")) {
            if (outError) *outError = "window_menu_event_invalid_or_duplicate: " + GetXmlAttribute(node, "名称");
            return false;
        }
        const auto handler = GetXmlAttribute(child, "处理器");
        handlerId = ResolveHandlerMethodId(handler, preferredOwnerClassId, model);
        const auto method = std::find_if(model.methods.begin(), model.methods.end(), [&](const auto& item) { return item.id == handlerId; });
        if (handlerId == 0 || method == model.methods.end() || !method->params.empty() || method->returnType != 0) {
            if (outError) *outError = "window_menu_handler_invalid: " + handler;
            return false;
        }
    }
    return true;
}

std::int16_t BuildVariableAttr(const ParsedVariableDef& definition, const bool allowStatic, const bool allowPublic)
{
	std::int16_t attr = 0;
	if (allowStatic && HasWordFlag(definition.flagsText, "静态")) {
		attr |= kVarAttrStatic;
	}
	if (HasWordFlag(definition.flagsText, "参考") || HasWordFlag(definition.flagsText, "传址")) {
		attr |= kVarAttrByRef;
	}
	if (HasWordFlag(definition.flagsText, "可空")) {
		attr |= kVarAttrNullable;
	}
	if (HasWordFlag(definition.flagsText, "数组")) {
		attr |= kVarAttrArray;
	}
	if (allowPublic && HasWordFlag(definition.flagsText, "公开")) {
		attr |= kGlobalAttrPublic;
	}
	if (!definition.arrayText.empty()) {
		attr |= kVarAttrArray;
	}
	return attr;
}

std::int32_t ResolveFormElementTypeId(const std::string& tagName, TypeResolver& resolver)
{
	const std::string normalized = TypeResolver::NormalizeTypeName(tagName);
	if (StartsWith(normalized, "未知类型.Lib")) {
		const size_t dotPos = normalized.find('.', std::string("未知类型.Lib").size());
		if (dotPos != std::string::npos) {
			std::int32_t libraryId = 0;
			std::int32_t typeId = 0;
			if (TryParseInt32(normalized.substr(std::string("未知类型.Lib").size(), dotPos - std::string("未知类型.Lib").size()), libraryId) &&
				TryParseInt32(normalized.substr(dotPos + 1), typeId)) {
				return ((libraryId + 1) << 16) | (typeId + 1);
			}
		}
	}
	if (StartsWith(normalized, "未知类型.")) {
		std::int32_t rawType = 0;
		if (TryParseInt32(normalized.substr(std::string("未知类型.").size()), rawType)) {
			return rawType;
		}
	}
	return resolver.ResolveTypeId(normalized);
}

bool BuildFormControlTree(
	const SimpleXmlNode& node,
	const std::uint32_t formId,
	const std::int32_t parentId,
	const std::int32_t preferredOwnerClassId,
	const RestoreDocumentModel& model,
	TypeResolver& resolver,
	IdAllocator& allocator,
	FormControlPropertyCodec& propertyCodec,
	std::vector<RestoreFormElement>& outElements,
	std::vector<std::int32_t>& outChildren,
	std::string* outError)
{
	RestoreFormElement element;
	element.id = allocator.Alloc(epl_system_id::kTypeFormControl);
	element.dataType = ResolveFormElementTypeId(node.name, resolver);
	element.name = GetXmlAttribute(node, "名称");
	element.comment = GetXmlAttribute(node, "备注");
	element.parent = parentId;
	element.left = GetXmlIntAttribute(node, "左边", 0);
	element.top = GetXmlIntAttribute(node, "顶边", 0);
	element.width = GetXmlIntAttribute(node, "宽度", 0);
	element.height = GetXmlIntAttribute(node, "高度", 0);
	element.tag = GetXmlAttribute(node, "标记");
	element.disable = GetXmlBoolAttribute(node, "禁止", false);
	element.visible = GetXmlBoolAttribute(node, "可视", true);
	element.cursor = DecodeBase64(GetXmlAttribute(node, "鼠标指针"));
	element.tabStop = GetXmlBoolAttribute(node, "可停留焦点", true);
	element.tabIndex = GetXmlIntAttribute(node, "停留顺序", 0);
	element.locked = GetXmlBoolAttribute(node, "锁定", false);
	// 省略“扩展属性数据”时为空，由 Apply 以支持库默认实例为基底按 XML 属性重建。
	element.extensionData = DecodeBase64(GetXmlAttribute(node, "扩展属性数据"));
	const auto xmlAttributes = CopyFormControlXmlAttributes(node);
	const auto xmlChildren = CollectFormControlPropertyXmlNodes(node, node.name);
	std::vector<std::uint8_t> updatedPropertyData;
	if (!propertyCodec.Apply(
				element.dataType,
				element.extensionData,
				formId,
				static_cast<std::uint32_t>(element.id),
				xmlAttributes,
				updatedPropertyData,
				outError,
				xmlChildren)) {
		if (outError != nullptr && !outError->empty()) {
			*outError = "window_control[" + node.name + ", name=" + element.name + "]: " + *outError;
		}
		return false;
	}
	element.extensionData = std::move(updatedPropertyData);
	if (!ReadFormControlEventsFromXml(node, node.name + ".事件", preferredOwnerClassId, model,
		propertyCodec, element.dataType, element.events, outError)) return false;

	std::vector<std::int32_t> childIds;
	const bool isTabControl = resolver.IsTabControlType(element.dataType);
	if (isTabControl) {
		bool firstTab = true;
		std::size_t tabGroupCount = 0;
		for (const auto& child : node.children) {
			if (child.name != node.name + ".子夹") {
				continue;
			}
			++tabGroupCount;
			if (!firstTab) {
				childIds.push_back(0);
			}
			firstTab = false;
			for (const auto& tabChild : child.children) {
				if (StartsWith(tabChild.name, node.name + ".")) {
					continue;
				}
				if (!BuildFormControlTree(
						tabChild,
						formId,
						element.id,
						preferredOwnerClassId,
						model,
						resolver,
						allocator,
						propertyCodec,
						outElements,
						childIds,
						outError)) {
					return false;
				}
			}
		}
		const std::size_t tabHeaderCount = CountFormControlTabHeaders(node);
		if (tabHeaderCount > tabGroupCount) {
			const std::size_t missingGroupCount = tabGroupCount == 0
				? tabHeaderCount - 1
				: tabHeaderCount - tabGroupCount;
			for (std::size_t index = 0; index < missingGroupCount; ++index) {
				childIds.push_back(0);
			}
		}
	}
	else {
		for (const auto& child : node.children) {
			if (StartsWith(child.name, node.name + ".")) {
				continue;
			}
			if (!BuildFormControlTree(
					child,
					formId,
					element.id,
					preferredOwnerClassId,
					model,
					resolver,
					allocator,
					propertyCodec,
					outElements,
					childIds,
					outError)) {
				return false;
			}
		}
	}
	element.children = std::move(childIds);
	outChildren.push_back(element.id);
	outElements.push_back(std::move(element));
	return true;
}

bool BuildFormMenus(
	const SimpleXmlNode& node,
	const int level,
	const std::int32_t preferredOwnerClassId,
	const RestoreDocumentModel& model,
	IdAllocator& allocator,
	std::vector<RestoreFormElement>& outElements,
	std::string* outError)
{
	for (const auto& child : node.children) {
		if (child.name != "菜单") {
			continue;
		}
		RestoreFormElement element;
		element.id = allocator.Alloc(epl_system_id::kTypeFormMenu);
		element.dataType = 65539;
		element.isMenu = true;
		element.name = GetXmlAttribute(child, "名称");
		element.text = GetXmlAttribute(child, "标题");
		element.visible = GetXmlBoolAttribute(child, "可视", true);
		element.disable = GetXmlBoolAttribute(child, "禁止", false);
		element.selected = GetXmlBoolAttribute(child, "选中", false);
		element.hotKey = GetXmlIntAttribute(child, "快捷键", 0);
		element.level = level;
		if (!ReadFormMenuClickEventFromXml(child, preferredOwnerClassId, model, element.clickEvent, outError)) return false;
		outElements.push_back(std::move(element));
		if (!BuildFormMenus(child, level + 1, preferredOwnerClassId, model, allocator, outElements, outError)) return false;
	}
	return true;
}

bool BuildFormsFromXml(
	const std::vector<ParsedFormDef>& parsedForms,
	const std::unordered_map<std::string, std::int32_t>& formClassIds,
	const std::unordered_map<std::string, std::int32_t>& preferredFormIds,
	const RestoreDocumentModel& model,
	TypeResolver& resolver,
	IdAllocator& allocator,
	std::vector<RestoreForm>& outForms,
	std::string* outError)
{
	outForms.clear();
	std::vector<FormControlSupportLibrary> supportLibraries;
	for (const auto& dependency : model.dependencies) {
		if (!dependency.isSupportLibrary) {
			continue;
		}
		supportLibraries.push_back(FormControlSupportLibrary {
			.fileName = dependency.fileName,
			.resolvedPath = dependency.resolvedPath,
		});
	}
	FormControlPropertyCodec propertyCodec(model.sourcePath, supportLibraries);
	for (const auto& formDef : parsedForms) {
		RestoreForm form;
		const std::string normalizedFormName = TypeResolver::NormalizeTypeName(formDef.name);
		if (const auto preferredIt = preferredFormIds.find(normalizedFormName);
			preferredIt != preferredFormIds.end() && preferredIt->second != 0) {
			form.id = preferredIt->second;
			allocator.Observe(form.id);
		}
		else {
			form.id = allocator.Alloc(epl_system_id::kTypeForm);
		}
		form.classId = 0;
		if (const auto it = formClassIds.find(normalizedFormName); it != formClassIds.end()) {
			form.classId = it->second;
		}
		form.name = formDef.name;
		form.comment = formDef.comment;

		RestoreFormElement selfElement;
		selfElement.id = allocator.Alloc(epl_system_id::kTypeFormSelf);
		selfElement.dataType = 65537;

		if (formDef.formXml != nullptr) {
			const std::string xmlText = [&]() {
				std::ostringstream stream;
				for (size_t i = 0; i < formDef.formXml->lines.size(); ++i) {
					if (i != 0) {
						stream << "\n";
					}
					stream << formDef.formXml->lines[i];
				}
				return stream.str();
			}();

			SimpleXmlNode root;
			SimpleXmlParseError parseError;
			if (!ParseSimpleXmlDocument(xmlText, root, &parseError)) {
				if (outError != nullptr) {
					*outError = FormatFormXmlSyntaxError(
						*formDef.formXml,
						parseError.lineIndex,
						parseError.code);
				}
				return false;
			}
			form.name = GetXmlAttribute(root, "名称").empty() ? form.name : GetXmlAttribute(root, "名称");
			form.comment = GetXmlAttribute(root, "备注").empty() ? form.comment : GetXmlAttribute(root, "备注");
			selfElement.left = GetXmlIntAttribute(root, "左边", 0);
			selfElement.top = GetXmlIntAttribute(root, "顶边", 0);
			selfElement.width = GetXmlIntAttribute(root, "宽度", 0);
			selfElement.height = GetXmlIntAttribute(root, "高度", 0);
			selfElement.tag = GetXmlAttribute(root, "标记");
			selfElement.disable = GetXmlBoolAttribute(root, "禁止", false);
			selfElement.visible = GetXmlBoolAttribute(root, "可视", true);
			selfElement.cursor = DecodeBase64(GetXmlAttribute(root, "鼠标指针"));
			selfElement.tabStop = GetXmlBoolAttribute(root, "可停留焦点", true);
			selfElement.tabIndex = GetXmlIntAttribute(root, "停留顺序", 0);
			selfElement.locked = GetXmlBoolAttribute(root, "锁定", false);
			selfElement.extensionData = DecodeBase64(GetXmlAttribute(root, "扩展属性数据"));
			const auto rootAttributes = CopyFormControlXmlAttributes(root);
			const auto rootPropertyChildren = CollectFormControlPropertyXmlNodes(root, "窗口");
			std::vector<std::uint8_t> updatedRootPropertyData;
			if (!propertyCodec.Apply(
						selfElement.dataType,
						selfElement.extensionData,
						static_cast<std::uint32_t>(form.id),
						static_cast<std::uint32_t>(selfElement.id),
						rootAttributes,
						updatedRootPropertyData,
						outError,
						rootPropertyChildren)) {
				if (outError != nullptr && !outError->empty()) {
					*outError = LocalTextToUtf8("window_control[窗口, name=" + selfElement.name +
						"], file=" + formDef.formXml->sourcePath + ": " + *outError);
				}
				return false;
			}
			selfElement.extensionData = std::move(updatedRootPropertyData);
			if (!ReadFormControlEventsFromXml(root, "窗口.事件", form.classId, model,
				propertyCodec, selfElement.dataType, selfElement.events, outError)) return false;

			form.elements.push_back(selfElement);
			for (const auto& child : root.children) {
				if (child.name == "窗口.菜单") {
					if (!BuildFormMenus(child, 0, form.classId, model, allocator, form.elements, outError)) return false;
				}
			}
			std::vector<std::int32_t> rootChildren;
			for (const auto& child : root.children) {
				if (child.name == "窗口.菜单" || StartsWith(child.name, root.name + ".")) {
					continue;
				}
				if (!BuildFormControlTree(
						child,
						static_cast<std::uint32_t>(form.id),
						0,
						form.classId,
						model,
						resolver,
						allocator,
						propertyCodec,
						form.elements,
						rootChildren,
						outError)) {
					if (outError != nullptr && !outError->empty()) {
						*outError = LocalTextToUtf8("window_form[" + formDef.name +
							"], file=" + formDef.formXml->sourcePath + ": " + *outError);
					}
					return false;
				}
			}
		}
		else {
			form.elements.push_back(selfElement);
		}
		outForms.push_back(std::move(form));
	}
	return true;
}

std::unordered_map<std::string, size_t> BuildFormClassMatchTable(
	const std::vector<ParsedFormDef>& parsedForms,
	const std::vector<ParsedClassDef>& parsedClasses)
{
	std::unordered_map<std::string, size_t> matches;
	std::vector<bool> classAssigned(parsedClasses.size(), false);

	const auto tryMatch = [&](const size_t formIndex, const std::string& candidateClassName) -> bool {
		const std::string normalizedFormName = TypeResolver::NormalizeTypeName(parsedForms[formIndex].name);
		if (normalizedFormName.empty()) {
			return false;
		}

		const std::string normalizedCandidate = TypeResolver::NormalizeTypeName(candidateClassName);
		if (normalizedCandidate.empty()) {
			return false;
		}

		for (size_t classIndex = 0; classIndex < parsedClasses.size(); ++classIndex) {
			if (classAssigned[classIndex] || !parsedClasses[classIndex].isFormClass) {
				continue;
			}
			if (TypeResolver::NormalizeTypeName(parsedClasses[classIndex].name) != normalizedCandidate) {
				continue;
			}
			classAssigned[classIndex] = true;
			matches.insert_or_assign(normalizedFormName, classIndex);
			return true;
		}
		return false;
	};

	for (size_t formIndex = 0; formIndex < parsedForms.size(); ++formIndex) {
		tryMatch(formIndex, parsedForms[formIndex].name);
	}

	for (size_t formIndex = 0; formIndex < parsedForms.size(); ++formIndex) {
		const std::string normalizedFormName = TypeResolver::NormalizeTypeName(parsedForms[formIndex].name);
		if (matches.contains(normalizedFormName)) {
			continue;
		}
		tryMatch(formIndex, "窗口程序集_" + parsedForms[formIndex].name);
	}

	for (size_t formIndex = 0; formIndex < parsedForms.size(); ++formIndex) {
		const std::string normalizedFormName = TypeResolver::NormalizeTypeName(parsedForms[formIndex].name);
		if (matches.contains(normalizedFormName)) {
			continue;
		}

		if (StartsWith(normalizedFormName, "窗口")) {
			tryMatch(formIndex, "窗口程序集" + normalizedFormName.substr(std::string("窗口").size()));
		}
	}

	std::vector<size_t> remainingForms;
	std::vector<size_t> remainingClasses;
	for (size_t formIndex = 0; formIndex < parsedForms.size(); ++formIndex) {
		const std::string normalizedFormName = TypeResolver::NormalizeTypeName(parsedForms[formIndex].name);
		if (!matches.contains(normalizedFormName)) {
			remainingForms.push_back(formIndex);
		}
	}
	for (size_t classIndex = 0; classIndex < parsedClasses.size(); ++classIndex) {
		if (!classAssigned[classIndex] && parsedClasses[classIndex].isFormClass) {
			remainingClasses.push_back(classIndex);
		}
	}

	if (remainingForms.size() == remainingClasses.size()) {
		for (size_t i = 0; i < remainingForms.size(); ++i) {
			const size_t formIndex = remainingForms[i];
			const size_t classIndex = remainingClasses[i];
			matches.insert_or_assign(TypeResolver::NormalizeTypeName(parsedForms[formIndex].name), classIndex);
			classAssigned[classIndex] = true;
		}
	}

	return matches;
}

std::string BuildBundleItemKey(
	const std::string& prefix,
	const std::string& rawName,
	std::unordered_map<std::string, int>& counters)
{
	std::string logicalName = TypeResolver::NormalizeTypeName(rawName);
	if (logicalName.empty()) {
		logicalName = prefix;
	}

	const std::string baseKey = prefix + ":" + logicalName;
	int& counter = counters[baseKey];
	++counter;
	if (counter == 1) {
		return baseKey;
	}
	return baseKey + "#" + std::to_string(counter);
}

void AppendBundlePage(
	Document& document,
	const std::string& typeName,
	const std::string& pageName,
	const std::string& sourcePath,
	const std::string& text)
{
	if (TrimAsciiCopy(text).empty()) {
		return;
	}

	Page page;
	page.typeName = typeName;
	page.name = pageName;
	page.sourcePath = sourcePath;
	page.lines = SplitLines(RemoveUtf8Bom(text));
	document.pages.push_back(std::move(page));
}

Document BuildDocumentFromBundle(const ProjectBundle& bundle)
{
	Document document;
	document.sourcePath = bundle.sourcePath;
	document.projectName = bundle.projectName;
	document.versionText = bundle.versionText;
	document.dependencies = bundle.dependencies;

	for (const auto& file : bundle.sourceFiles) {
		Page page;
		page.typeName = "程序集";
		page.legacyFlow = file.displayedContent.empty();
		page.name = file.logicalName;
		page.sourcePath = file.relativePath;
		page.lines = SplitLines(RemoveUtf8Bom(file.content));
		document.pages.push_back(std::move(page));
	}

	AppendBundlePage(document, "全局变量", "全局变量", "src/.全局变量.txt", bundle.globalText);
	AppendBundlePage(document, "自定义数据类型", "自定义数据类型", "src/.数据类型.txt", bundle.dataTypeText);
	AppendBundlePage(document, "DLL命令", "Dll命令", "src/.DLL声明.txt", bundle.dllDeclareText);
	AppendBundlePage(document, "常量资源", "常量表...", "src/.常量.txt", bundle.constantText);

	if (!bundle.formFiles.empty()) {
		Page page;
		page.typeName = "窗口/表单";
		page.name = "窗口";
		page.lines.push_back(".版本 2");
		page.lines.push_back("");
		for (const auto& file : bundle.formFiles) {
			page.lines.push_back(".窗口 " + file.logicalName);
		}
		document.pages.push_back(std::move(page));
	}

	for (const auto& file : bundle.formFiles) {
		FormXml formXml;
		formXml.name = file.logicalName;
		formXml.sourcePath = file.relativePath;
		formXml.lines = SplitLines(RemoveUtf8Bom(file.xmlText));
		document.formXmls.push_back(std::move(formXml));
	}
	return document;
}

bool HasPersistedEComPathOverride(const ProjectBundle& bundle);

bool CanReuseNativeBytesForSemanticEquivalentSources(
	const ProjectBundle& bundle,
	const ProjectBundle& originalBundle,
	const Document& document)
{
	if (bundle.nativeSourceBytes.empty() || bundle.nativeSourceSnapshots.empty()) {
		return false;
	}
	if (HasPersistedEComPathOverride(bundle)) {
		return false;
	}
	if (bundle.projectSubsystem != originalBundle.projectSubsystem) {
		return false;
	}
	// GUI projects may intentionally remove every form while retaining the
	// Windows subsystem. Their native snapshot cannot be reused as a complete
	// replacement because it may still carry the original form-oriented header.
	if (bundle.projectSubsystem == ProjectSubsystem::WindowsGui) {
		return false;
	}
	if (ComputeBundleDigestWithoutSourceFiles(bundle) !=
		ComputeBundleDigestWithoutSourceFiles(originalBundle)) {
		return false;
	}
	// Native method snapshots are only safe when the source text itself is
	// unchanged.  The semantic-shape digest intentionally ignores some
	// statement details (including comments); using it as the sole reuse gate
	// can therefore return an old native method body after an edited source
	// line such as `返回 (0)  ' comment` has been added or changed.
	if (ComputeBundleDigest(bundle) != ComputeBundleDigest(originalBundle)) {
		return false;
	}

	std::unordered_set<std::string> formNames;
	for (const auto& form : document.formXmls) {
		const std::string name = TypeResolver::NormalizeTypeName(form.name);
		if (!name.empty()) {
			formNames.insert(name);
		}
	}

	size_t classIndex = 0;
	for (const auto& page : document.pages) {
		if (page.typeName != "程序集") {
			continue;
		}
		if (classIndex >= bundle.nativeSourceSnapshots.size()) {
			return false;
		}

		ParsedClassDef parsedClass;
		std::string ignoredError;
		if (!ParseProgramPage(page, formNames, parsedClass, &ignoredError)) {
			return false;
		}

		const auto& snapshot = bundle.nativeSourceSnapshots[classIndex++];
		if (snapshot.classShapeDigest.empty() ||
			snapshot.classShapeDigest != ComputeParsedClassShapeDigest(parsedClass) ||
			snapshot.methods.size() != parsedClass.methods.size()) {
			return false;
		}
		for (size_t methodIndex = 0; methodIndex < parsedClass.methods.size(); ++methodIndex) {
			const auto& methodSnapshot = snapshot.methods[methodIndex];
			if (methodSnapshot.textDigest.empty() ||
				methodSnapshot.textDigest != ComputeParsedMethodDigest(parsedClass.methods[methodIndex])) {
				return false;
			}
		}
	}

	return classIndex == bundle.nativeSourceSnapshots.size();
}

bool ResolveDependencyModulePath(
	const std::string& sourcePath,
	const std::string& modulePathText,
	std::string& outResolvedPath)
{
	outResolvedPath.clear();
	for (const auto& candidate : BuildModuleFileLookupCandidates(Utf8PathToPath(sourcePath), LocalTextToUtf8(modulePathText))) {
		std::error_code ec;
		if (!std::filesystem::is_regular_file(candidate, ec)) {
			continue;
		}
		outResolvedPath = PathToUtf8(candidate);
		return true;
	}
	return false;
}

bool HaveSameEComDependencyIdentities(const ProjectBundle& left, const ProjectBundle& right)
{
	std::vector<const Dependency*> lhs, rhs;
	for (const auto& item : left.dependencies)
		if (item.kind == DependencyKind::ECom) lhs.push_back(&item);
	for (const auto& item : right.dependencies)
		if (item.kind == DependencyKind::ECom) rhs.push_back(&item);
	if (lhs.size() != rhs.size()) return false;
	for (size_t index = 0; index < lhs.size(); ++index) {
		// resolvedPath 是环境搜索结果，不代表用户更改了工程的模块引用。
		if (lhs[index]->name != rhs[index]->name || lhs[index]->path != rhs[index]->path ||
			lhs[index]->reExport != rhs[index]->reExport) return false;
	}
	return true;
}

// 语义编码使用显示名。只有保留为未检查文本的引用仍需要由编译器按名称查找。
bool HasUnexaminedReference(const RestoreMethod& method, const std::string& name)
{
	const auto& bytes = method.expressionData;
	if (bytes.empty() || std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()).find(name) ==
		std::string_view::npos) return false;
	std::vector<std::int32_t> offsets;
	if (!DecodeNativeLineOffsets(method.lineOffset, offsets)) return true;
	for (const size_t start : offsets) {
		// 行头为标记、命令号、库号、标志，之后是带长度的未检查文本。
		if (start > bytes.size() || bytes.size() - start < 13 || !(bytes[start + 7] & 0x40)) continue;
		std::uint32_t size;
		std::memcpy(&size, bytes.data() + start + 9, sizeof(size));
		if (size <= 1 || size > bytes.size() - start - 13) continue;
		const std::string text(reinterpret_cast<const char*>(bytes.data() + start + 13), size - 1);
		if (text.find(name) != std::string::npos && RewriteSourceIdentifiers(text, {{name, ""}}) != text)
			return true;
	}
	return false;
}

bool IsInDefinedRanges(const RestoreDependencyInfo& dependency, const std::int32_t id)
{
	const auto group = [](const std::int32_t value) {
		const auto type = epl_system_id::GetType(value);
		return type == epl_system_id::kTypeStaticClass || type == epl_system_id::kTypeFormClass
			? epl_system_id::kTypeClass : type;
	};
	const auto number = id & epl_system_id::kMaskNum;
	return std::any_of(dependency.definedIds.begin(), dependency.definedIds.end(), [&](const auto& range) {
		const auto first = range.start & epl_system_id::kMaskNum;
		return group(range.start) == group(id) && number >= first && number < first + range.count;
	});
}

// 模块的私有结构、空的私有类和没有子程序的隐藏页只在解析模块声明时需要，IDE 不把它们写入工程。
// 没有被引用的在此去掉，否则每次回包都会多出一份。optionalIds 是本次从模块带入、可以不写的声明。
void RemoveUnusedModuleDeclarations(
	RestoreDocumentModel& model,
	const std::unordered_set<std::int32_t>& optionalIds)
{
	if (optionalIds.empty()) return;

	// 旧版回包留下的副本不属于任何模块，名称和成员与这次带入的结构相同。其它隐藏声明仍属于工程。
	std::unordered_map<std::int32_t, std::string> structNames;
	for (const auto& item : model.structs) structNames.emplace(item.id, item.name);
	const auto layout = [&](const RestoreStruct& item) {
		std::string text = item.name;
		for (const auto& member : item.members) {
			// 副本引用的编号已经失效，结构按名称比较，类只比较种类。
			const auto type = epl_system_id::GetType(member.dataType);
			const auto name = structNames.find(member.dataType);
			text += '\n' + member.name + '|' + std::to_string(member.attr) + '|' +
				(name != structNames.end() ? name->second : std::to_string(
					type == epl_system_id::kTypeStruct || type == epl_system_id::kTypeClass ? type : member.dataType));
			for (const auto bound : member.arrayBounds) text += ',' + std::to_string(bound);
		}
		return text;
	};
	std::unordered_set<std::string> optionalLayouts;
	for (const auto& item : model.structs)
		if (optionalIds.contains(item.id)) optionalLayouts.insert(layout(item));
	const auto isLeftover = [&](const RestoreStruct& item) {
		return (item.attr & 0x2) != 0 && optionalLayouts.contains(layout(item)) &&
			std::none_of(model.dependencies.begin(), model.dependencies.end(),
				[&](const auto& dependency) { return IsInDefinedRanges(dependency, item.id); });
	};

	// 先列出可以去掉的声明及其引用的类型，再逐个排除仍被使用的。
	std::unordered_set<std::int32_t> ownerClasses;
	for (const auto& method : model.methods) ownerClasses.insert(method.ownerClass);
	std::unordered_map<std::int32_t, std::vector<std::int32_t>> unused;
	for (const auto& item : model.structs) {
		if (!optionalIds.contains(item.id) && !isLeftover(item)) continue;
		auto& types = unused[item.id];
		for (const auto& member : item.members) types.push_back(member.dataType);
	}
	for (const auto& item : model.classes) {
		if (optionalIds.contains(item.id) && item.vars.empty() && !ownerClasses.contains(item.id))
			unused[item.id].push_back(item.baseClass);
	}
	if (unused.empty()) return;

	std::vector<std::int32_t> pending;
	const auto use = [&](const std::int32_t id) {
		if (unused.contains(id)) pending.push_back(id);
	};
	const auto useVariables = [&](const std::vector<RestoreVariable>& variables) {
		for (const auto& variable : variables) use(variable.dataType);
	};
	for (const auto& item : model.classes) {
		if (unused.contains(item.id)) continue;
		use(item.baseClass);
		useVariables(item.vars);
	}
	for (const auto& item : model.structs)
		if (!unused.contains(item.id)) useVariables(item.members);
	useVariables(model.globals);
	for (const auto& item : model.dlls) {
		use(item.returnType);
		useVariables(item.params);
	}
	for (const auto& item : model.methods) {
		use(item.returnType);
		useVariables(item.params);
		useVariables(item.locals);
		// 成员访问等指令直接记录类型编号。
		for (size_t offset = 0; offset + sizeof(std::int32_t) <= item.expressionData.size(); ++offset) {
			std::int32_t id = 0;
			std::memcpy(&id, item.expressionData.data() + offset, sizeof(id));
			use(id);
		}
	}
	while (!pending.empty()) {
		const auto found = unused.find(pending.back());
		pending.pop_back();
		if (found == unused.end()) continue;
		const auto types = std::move(found->second);
		unused.erase(found);
		for (const auto type : types) use(type);
	}

	const auto isUnused = [&](const auto& item) { return unused.contains(item.id); };
	std::erase_if(model.structs, isUnused);
	std::erase_if(model.classes, isUnused);
	for (auto& dependency : model.dependencies) {
		std::vector<RestoreDependencyInfo::DefinedIdRange> kept;
		for (const auto& range : dependency.definedIds) {
			kept.push_back({ range.start, 0 });
			for (std::int32_t index = 0; index < range.count; ++index) {
				if (!unused.contains(range.start + index)) ++kept.back().count;
				else if (kept.back().count == 0) ++kept.back().start;
				else kept.push_back({ range.start + index + 1, 0 });
			}
			if (kept.back().count == 0) kept.pop_back();
		}
		dependency.definedIds = std::move(kept);
	}
}

bool BuildRestoreModel(
	const Document& document,
	const ProjectBundle* bundle,
	RestoreDocumentModel& outModel,
	std::string* outError,
	const ProjectBundle* originalBundle = nullptr,
	const bool preferNativeMethodSnapshots = false,
	const bool allowNativeExecutableReuse = true)
{
	RestoreDocumentModel model;
	model.sourcePath = document.sourcePath;
	if (!document.projectName.empty()) {
		model.projectName = document.projectName;
	}
	else if (bundle != nullptr && bundle->projectNameStored) {
		model.projectName = bundle->projectName;
	}
	model.versionText = document.versionText.empty() ? "1.0" : document.versionText;
	if (bundle != nullptr) {
		model.projectSubsystem = bundle->projectSubsystem;
		if (!ResolveProjectSystemInfo(bundle->systemInfo, bundle->projectSubsystem, model.systemInfo, outError)) return false;
	}
	for (const auto& dependency : document.dependencies) {
		RestoreDependencyInfo item;
		item.name = dependency.name;
		item.fileName = dependency.fileName;
		item.guid = dependency.guid;
		item.versionText = dependency.versionText;
		item.path = dependency.path;
		item.resolvedPath = dependency.resolvedPath;
		item.localWorkspace = dependency.localWorkspace;
		item.reExport = dependency.reExport;
		item.isSupportLibrary = dependency.kind == DependencyKind::ELib;
		item.definedIds.reserve(dependency.definedIds.size());
		for (const auto& range : dependency.definedIds) {
			if (range.count > 0) {
				item.definedIds.push_back(RestoreDependencyInfo::DefinedIdRange{
					range.start,
					range.count,
				});
			}
		}
		if (!item.isSupportLibrary) {
			std::string resolved;
			if (ResolveDependencyModulePath(document.sourcePath, item.path, resolved))
				item.resolvedPath = std::move(resolved);
		}
		model.dependencies.push_back(std::move(item));
	}
	if (bundle != nullptr) {
		ApplyNativeDependencyDefinedIds(originalBundle != nullptr ? *originalBundle : *bundle, model.dependencies);
	}
	for (auto& dependency : model.dependencies) {
		if (!dependency.originalFileStamp) continue;
		// 只有 IDE 依原引用实际命中的文件与当前使用的文件相同，才能保留原记录。
		for (const auto& candidate : BuildIdeModuleLookupCandidates(
				Utf8PathToPath(document.sourcePath), LocalTextToUtf8(dependency.path))) {
			std::error_code ec;
			if (!std::filesystem::is_regular_file(candidate, ec)) continue;
			dependency.keepOriginalModulePath = std::filesystem::equivalent(
				candidate, Utf8PathToPath(dependency.resolvedPath), ec);
			break;
		}
	}
	AssignDependencyChildIdSpans(model.dependencies);

	std::unordered_map<std::string, std::string> explicitWindowBindings;
	std::unordered_set<std::string> explicitFormClassNames;
	if (bundle != nullptr) {
		for (const auto& binding : bundle->windowBindings) {
			const std::string formName = TypeResolver::NormalizeTypeName(binding.formName);
			const std::string className = TypeResolver::NormalizeTypeName(binding.className);
			if (formName.empty() || className.empty()) {
				continue;
			}
			explicitWindowBindings.insert_or_assign(formName, className);
			explicitFormClassNames.insert(className);
		}
	}

	std::vector<ParsedClassDef> parsedClasses;
	std::vector<ParsedVariableDef> parsedGlobals;
	std::vector<ParsedStructDef> parsedStructs;
	std::vector<ParsedDllDef> parsedDlls;
	std::vector<ParsedConstantDef> parsedConstants;
	std::vector<ParsedFormDef> parsedForms;
	for (const auto& page : document.pages) {
		if (page.typeName == "窗口/表单") {
			ParseWindowPage(page, parsedForms);
		}
	}
	for (const auto& formXml : document.formXmls) {
		const std::string normalized = TypeResolver::NormalizeTypeName(formXml.name);
		auto it = std::find_if(
			parsedForms.begin(),
			parsedForms.end(),
			[&](const ParsedFormDef& item) { return item.formXml == nullptr && TypeResolver::NormalizeTypeName(item.name) == normalized; });
		if (it == parsedForms.end()) {
			ParsedFormDef item;
			item.name = formXml.name;
			item.formXml = &formXml;
			parsedForms.push_back(item);
		}
		else {
			it->formXml = &formXml;
		}
	}

	std::unordered_set<std::string> formNames;
	for (const auto& form : parsedForms) {
		formNames.insert(TypeResolver::NormalizeTypeName(form.name));
	}

	for (const auto& page : document.pages) {
		if (page.typeName == "程序集") {
			ParsedClassDef parsedClass;
			if (!ParseProgramPage(page, formNames, parsedClass, outError)) {
				return false;
			}
			if (explicitFormClassNames.contains(TypeResolver::NormalizeTypeName(parsedClass.name))) {
				parsedClass.isFormClass = true;
			}
			parsedClasses.push_back(std::move(parsedClass));
		}
		else if (page.typeName == "全局变量") {
			ParseGlobalPage(page, parsedGlobals);
		}
		else if (page.typeName == "自定义数据类型") {
			ParseStructPage(page, parsedStructs);
		}
		else if (page.typeName == "DLL命令") {
			ParseDllPage(page, parsedDlls);
		}
		else if (page.typeName == "常量资源") {
			if (!ParseConstantPage(page, parsedConstants, outError,
				bundle && bundle->bundleFormatVersion > 0 && bundle->bundleFormatVersion < 5)) {
				return false;
			}
		}
	}

	std::vector<ParsedClassDef> originalParsedClasses;
	if (originalBundle != nullptr && !originalBundle->sourceFiles.empty()) {
		// 原始声明也必须使用原始窗口绑定判定页面种类，否则显式绑定的
		// 窗口程序集会被当作普通程序集，丢失原生声明及类型身份。
		std::unordered_set<std::string> originalFormNames;
		std::unordered_set<std::string> originalFormClassNames;
		for (const auto& form : originalBundle->formFiles) {
			originalFormNames.insert(TypeResolver::NormalizeTypeName(form.logicalName));
		}
		for (const auto& binding : originalBundle->windowBindings) {
			originalFormNames.insert(TypeResolver::NormalizeTypeName(binding.formName));
			originalFormClassNames.insert(TypeResolver::NormalizeTypeName(binding.className));
		}
		originalParsedClasses.reserve(originalBundle->sourceFiles.size());
		for (const auto& file : originalBundle->sourceFiles) {
			Page originalPage;
			originalPage.typeName = "程序集";
			originalPage.name = file.logicalName;
			originalPage.sourcePath = file.relativePath;
			originalPage.lines = SplitLines(RemoveUtf8Bom(file.content));
			ParsedClassDef parsedClass;
			std::string ignoredError;
			if (!ParseProgramPage(originalPage, originalFormNames, parsedClass, &ignoredError)) {
				originalParsedClasses.clear();
				break;
			}
			if (originalFormClassNames.contains(TypeResolver::NormalizeTypeName(parsedClass.name))) {
				parsedClass.isFormClass = true;
			}
			originalParsedClasses.push_back(std::move(parsedClass));
		}
	}

	auto formClassMatches = BuildFormClassMatchTable(parsedForms, parsedClasses);
	if (!explicitWindowBindings.empty()) {
		std::unordered_map<std::string, size_t> classIndexByName;
		for (size_t classIndex = 0; classIndex < parsedClasses.size(); ++classIndex) {
			classIndexByName.insert_or_assign(TypeResolver::NormalizeTypeName(parsedClasses[classIndex].name), classIndex);
		}
		for (const auto& [formName, className] : explicitWindowBindings) {
			if (const auto it = classIndexByName.find(className); it != classIndexByName.end()) {
				formClassMatches.insert_or_assign(formName, it->second);
			}
		}
	}

	IdAllocator allocator;
	// 原生已分配编号包含仍被引用的外部/已移除符号，新增声明不能重用这些编号。
	if (originalBundle != nullptr && originalBundle->nativeProgramHeader.has_value())
		allocator.Observe(originalBundle->nativeProgramHeader->versionFlag1);
	TypeResolver resolver(document.sourcePath, model.dependencies);
	// `.ec` 的公开源码可能引用原生快照中存在、但公开头文件未声明的
	// 匿名类型。先注册快照名称，确保后续类型解析优先复用原生 ID。
	if (bundle != nullptr && bundle->sourceFileKind == SourceFileKind::EC) {
		for (const auto& snapshot : bundle->nativeStructSnapshots) {
			if (snapshot.id != 0 && !snapshot.name.empty()) {
				resolver.RegisterUserType(snapshot.name, snapshot.id);
			}
		}
		const size_t classLimit = (std::min)(bundle->sourceFiles.size(), bundle->nativeSourceSnapshots.size());
		for (size_t index = 0; index < classLimit; ++index) {
			const auto& sourceFile = bundle->sourceFiles[index];
			const auto& snapshot = bundle->nativeSourceSnapshots[index];
			if (snapshot.classId != 0 && !sourceFile.logicalName.empty()) {
				resolver.RegisterUserType(sourceFile.logicalName, snapshot.classId);
			}
		}
	}

	std::vector<const BundleNativeSourceFileSnapshot*> nativeSourceSnapshotsByIndex(parsedClasses.size(), nullptr);
	std::vector<size_t> originalClassIndices(parsedClasses.size(), originalParsedClasses.size());
	if (bundle != nullptr) {
		for (const auto& snapshot : bundle->nativeSourceSnapshots) {
			allocator.Observe(snapshot.classId);
			for (const auto id : snapshot.classVarIds) {
				allocator.Observe(id);
			}
			for (const auto& method : snapshot.methods) {
				allocator.Observe(method.id);
				for (const auto id : method.paramIds) {
					allocator.Observe(id);
				}
				for (const auto id : method.localIds) {
					allocator.Observe(id);
				}
			}
		}
		for (const auto& snapshot : bundle->nativeGlobalSnapshots) {
			allocator.Observe(snapshot.id);
		}
		for (const auto& snapshot : bundle->nativeStructSnapshots) {
			allocator.Observe(snapshot.id);
			for (const auto id : snapshot.memberIds) {
				allocator.Observe(id);
			}
		}
		for (const auto& snapshot : bundle->nativeDllSnapshots) {
			allocator.Observe(snapshot.id);
			for (const auto id : snapshot.paramIds) {
				allocator.Observe(id);
			}
		}
		for (const auto& snapshot : bundle->nativeConstantSnapshots) {
			allocator.Observe(snapshot.id);
		}

		// 以页面稳定 key 对齐原始声明；插入、删除或重排页面不能串用位置上的 ID。
		if (originalBundle != nullptr) {
			for (size_t index = 0; index < parsedClasses.size() && index < bundle->sourceFiles.size(); ++index) {
				for (size_t old = 0; old < originalBundle->sourceFiles.size() && old < originalBundle->nativeSourceSnapshots.size(); ++old) {
					if (bundle->sourceFiles[index].key == originalBundle->sourceFiles[old].key &&
						old < originalParsedClasses.size() &&
						parsedClasses[index].isUserClass == originalParsedClasses[old].isUserClass &&
						parsedClasses[index].isFormClass == originalParsedClasses[old].isFormClass) {
						nativeSourceSnapshotsByIndex[index] = &originalBundle->nativeSourceSnapshots[old];
						originalClassIndices[index] = old;
						break;
					}
				}
			}
		}
	}
	for (const auto& dependency : model.dependencies) {
		for (const auto& range : dependency.definedIds) {
			if (range.count <= 0) {
				continue;
			}
			const std::int32_t endNum = (range.start & epl_system_id::kMaskNum) + range.count - 1;
			allocator.Observe(epl_system_id::GetType(range.start) | endNum);
		}
	}

	std::vector<std::string> unresolvedTypeNames;
	std::string missingModuleLibraries;
	std::unordered_set<std::int32_t> optionalModuleIds;
	auto ensureTypeId = [&](const std::string& rawTypeName) -> std::int32_t {
		const std::string typeName = TypeResolver::NormalizeTypeName(rawTypeName);
		if (typeName.empty()) {
			return 0;
		}
		if (const std::int32_t typeId = resolver.ResolveTypeId(typeName); typeId != 0) {
			return typeId;
		}
		if (bundle != nullptr && bundle->sourceFileKind != SourceFileKind::EC) {
			if (std::find(unresolvedTypeNames.begin(), unresolvedTypeNames.end(), typeName) == unresolvedTypeNames.end()) {
				unresolvedTypeNames.push_back(typeName);
			}
			return 0;
		}

		RestoreStruct placeholder;
		placeholder.id = allocator.Alloc(epl_system_id::kTypeStruct);
		placeholder.name = typeName;
		placeholder.comment = "txt2e placeholder";
		placeholder.attr = 0;
		placeholder.isPlaceholder = true;
		model.structs.push_back(std::move(placeholder));
		resolver.RegisterPlaceholderType(typeName, model.structs.back().id);
		return model.structs.back().id;
	};

	auto resolveTypeIdWithNativeFallback = [&](const std::string& rawTypeName, const std::int32_t nativeTypeId) -> std::int32_t {
		const std::string typeName = TypeResolver::NormalizeTypeName(rawTypeName);
		if (typeName.empty()) {
			return nativeTypeId;
		}
		if (const std::int32_t typeId = resolver.ResolveTypeId(typeName); typeId != 0) {
			// 多个依赖有同名类型时，未改名的声明仍使用宿主中有效的原类型。
			if (const auto* candidates = resolver.types.Find(typeName); candidates && candidates->size() > 1) {
				const bool addedType = originalBundle && !originalBundle->nativeNames.contains(typeId) &&
					(std::any_of(parsedClasses.begin(), parsedClasses.end(), [&](const auto& c) { return c.name == typeName; }) ||
					 std::any_of(parsedStructs.begin(), parsedStructs.end(), [&](const auto& t) { return t.name == typeName; }));
				for (const auto& candidate : *candidates)
					if (candidate.id == nativeTypeId) return addedType ? typeId : nativeTypeId;
			}
			return typeId;
		}
		// 未修改声明可复用原生类型 ID；新声明或改名后的未知类型必须失败。
		return nativeTypeId != 0 ? nativeTypeId : ensureTypeId(typeName);
	};

	auto convertVariableWithId = [&](
		const ParsedVariableDef& definition,
		const std::int32_t idType,
		const bool allowStatic,
		const bool allowPublic,
		const std::optional<std::int32_t> explicitId,
		const std::int32_t nativeTypeId = 0,
		const std::optional<std::int32_t> dependencyTypeId = std::nullopt) {
		RestoreVariable variable;
		variable.id = explicitId.value_or(allocator.Alloc(idType));
		variable.name = definition.name;
		variable.comment = definition.comment;
		variable.dataType = dependencyTypeId ? *dependencyTypeId : resolveTypeIdWithNativeFallback(definition.typeName, nativeTypeId);
		variable.attr = BuildVariableAttr(definition, allowStatic, allowPublic);
		variable.arrayBounds = ParseArrayBounds(definition.arrayText);
		return variable;
	};
	auto convertVariable = [&](const ParsedVariableDef& definition, const std::int32_t idType, const bool allowStatic, const bool allowPublic) {
		return convertVariableWithId(definition, idType, allowStatic, allowPublic, std::nullopt);
	};

	const auto peekReusableGlobalSnapshot = [&](const ParsedVariableDef& definition) -> const BundleNativeGlobalSnapshot* {
		if (bundle == nullptr) {
			return nullptr;
		}
		const std::string normalizedName = TypeResolver::NormalizeTypeName(definition.name);
		const std::string digest = ComputeParsedVariableDigest(definition);
		for (const auto& candidate : bundle->nativeGlobalSnapshots) {
			if (!candidate.name.empty() &&
				TypeResolver::NormalizeTypeName(candidate.name) != normalizedName) {
				continue;
			}
			if (candidate.textDigest != digest) {
				continue;
			}
			return &candidate;
		}
		return nullptr;
	};
	const auto vectorTypeAt = [](const std::vector<std::int32_t>& values, const size_t index) -> std::int32_t {
		return index < values.size() ? values[index] : 0;
	};

	std::unordered_set<const BundleNativeGlobalSnapshot*> reusedGlobalSnapshots;
	const auto findReusableGlobalSnapshot = [&](const ParsedVariableDef& definition) -> const BundleNativeGlobalSnapshot* {
		if (bundle == nullptr) {
			return nullptr;
		}
		const std::string normalizedName = TypeResolver::NormalizeTypeName(definition.name);
		const std::string digest = ComputeParsedVariableDigest(definition);
		for (const auto& candidate : bundle->nativeGlobalSnapshots) {
			if (reusedGlobalSnapshots.contains(&candidate)) {
				continue;
			}
			if (!candidate.name.empty() &&
				TypeResolver::NormalizeTypeName(candidate.name) != normalizedName) {
				continue;
			}
			if (candidate.textDigest != digest) {
				continue;
			}
			reusedGlobalSnapshots.insert(&candidate);
			return &candidate;
		}
		return nullptr;
	};

	std::unordered_set<const BundleNativeStructSnapshot*> reusedStructSnapshots;
	const auto findReusableStructSnapshot = [&](const ParsedStructDef& definition) -> const BundleNativeStructSnapshot* {
		if (bundle == nullptr) {
			return nullptr;
		}
		const std::string normalizedName = TypeResolver::NormalizeTypeName(definition.name);
		const std::string digest = ComputeParsedStructDigest(definition);
		for (const auto& candidate : bundle->nativeStructSnapshots) {
			if (reusedStructSnapshots.contains(&candidate)) {
				continue;
			}
			if (!candidate.name.empty() &&
				TypeResolver::NormalizeTypeName(candidate.name) != normalizedName) {
				continue;
			}
			if (candidate.textDigest != digest) {
				// 兼容旧工作区按原生名生成的摘要；成员及其余声明字段仍须完全匹配。
				ParsedStructDef nativeNamedDefinition = definition;
				nativeNamedDefinition.name = candidate.symbolName;
				if (candidate.symbolName.empty() ||
					candidate.textDigest != ComputeParsedStructDigest(nativeNamedDefinition)) {
					continue;
				}
			}
			reusedStructSnapshots.insert(&candidate);
			return &candidate;
		}
		return nullptr;
	};

	std::unordered_set<const BundleNativeDllSnapshot*> reusedDllSnapshots;
	const auto findReusableDllSnapshot = [&](const ParsedDllDef& definition) -> const BundleNativeDllSnapshot* {
		if (bundle == nullptr) {
			return nullptr;
		}
		const std::string normalizedName = TypeResolver::NormalizeTypeName(definition.name);
		const std::string digest = ComputeParsedDllDigest(definition);
		for (const auto& candidate : bundle->nativeDllSnapshots) {
			if (reusedDllSnapshots.contains(&candidate)) {
				continue;
			}
			if (!candidate.name.empty() &&
				TypeResolver::NormalizeTypeName(candidate.name) != normalizedName) {
				continue;
			}
			if (candidate.textDigest != digest) {
				continue;
			}
			reusedDllSnapshots.insert(&candidate);
			return &candidate;
		}
		return nullptr;
	};

	std::unordered_set<const BundleNativeConstantSnapshot*> reusedValueConstantSnapshots;
	const auto findReusableValueConstantSnapshot = [&](const ParsedConstantDef& definition) -> const BundleNativeConstantSnapshot* {
		if (bundle == nullptr) {
			return nullptr;
		}
		const std::string normalizedName = TypeResolver::NormalizeTypeName(definition.name);
		const std::string digest = ComputeParsedConstantDigest(definition);
		for (const auto& candidate : bundle->nativeConstantSnapshots) {
			if (reusedValueConstantSnapshots.contains(&candidate)) {
				continue;
			}
			if (candidate.pageType != kConstPageValue) {
				continue;
			}
			if (!candidate.name.empty() &&
				TypeResolver::NormalizeTypeName(candidate.name) != normalizedName) {
				continue;
			}
			if (candidate.textDigest != digest) {
				continue;
			}
			reusedValueConstantSnapshots.insert(&candidate);
			return &candidate;
		}
		return nullptr;
	};

	std::unordered_set<const BundleNativeConstantSnapshot*> reusedResourceSnapshots;
	const auto findReusableResourceSnapshot = [&](const BundleBinaryResource& resource) -> const BundleNativeConstantSnapshot* {
		if (bundle == nullptr) {
			return nullptr;
		}
		const std::int32_t pageType =
			resource.kind == BundleResourceKind::Image ? kConstPageImage : kConstPageSound;
		const std::string digest = ComputeBundleResourceDigest(resource);
		for (const auto& candidate : bundle->nativeConstantSnapshots) {
			if (reusedResourceSnapshots.contains(&candidate)) {
				continue;
			}
			if (candidate.pageType != pageType) {
				continue;
			}
			if (!candidate.key.empty() && candidate.key != resource.key) {
				continue;
			}
			if (candidate.textDigest != digest) {
				continue;
			}
			reusedResourceSnapshots.insert(&candidate);
			return &candidate;
		}
		return nullptr;
	};

	std::vector<size_t> localClassModelIndices;
	localClassModelIndices.reserve(parsedClasses.size());
	struct NativeMethodSnapshotMatch {
		const BundleNativeMethodSnapshot* snapshot = nullptr;
		const ParsedMethodDef* originalParsedMethod = nullptr;
	};
	struct PreparedLocalMethod {
		size_t modelIndex = 0;
		NativeMethodSnapshotMatch reusableMatch;
		NativeMethodSnapshotMatch identityMatch;
		std::int32_t id = 0;
		std::int32_t memoryAddress = 0;
	};
	std::vector<std::vector<PreparedLocalMethod>> preparedLocalMethods(parsedClasses.size());
	std::vector<size_t> localStructModelIndices;
	localStructModelIndices.reserve(parsedStructs.size());
	std::vector<const BundleNativeStructSnapshot*> nativeStructSnapshotsByIndex(parsedStructs.size(), nullptr);
	std::vector<std::vector<std::int32_t>> localStructMemberIds(parsedStructs.size());
	std::vector<size_t> localGlobalModelIndices;
	localGlobalModelIndices.reserve(parsedGlobals.size());
	std::vector<size_t> localDllModelIndices;
	localDllModelIndices.reserve(parsedDlls.size());
	std::vector<size_t> localConstantModelIndices;
	localConstantModelIndices.reserve(parsedConstants.size());
	std::vector<std::int32_t> localConstantIds(parsedConstants.size(), 0);
	const auto appendDefinedIdRange = [](RestoreDependencyInfo& dependency, const std::int32_t start, const std::int32_t count) {
		if (count <= 0) {
			return;
		}
		dependency.definedIds.push_back(RestoreDependencyInfo::DefinedIdRange { start, count });
	};

	auto importDependencyBundle = [&](RestoreDependencyInfo& dependency) -> bool {
		if (dependency.isSupportLibrary) {
			return true;
		}
		ProjectBundle dependencyBundle;
		std::string dependencyError;
		bool dependencyLoaded = false;
		if (!dependency.resolvedPath.empty()) {
			std::error_code ec;
			if (std::filesystem::exists(Utf8PathToPath(dependency.resolvedPath), ec)) {
				Generator dependencyGenerator;
				dependencyLoaded = dependencyGenerator.GenerateBundle(dependency.resolvedPath, dependencyBundle, &dependencyError);
			}
		}
		if (!dependencyLoaded && !dependency.localWorkspace.empty()) {
			std::error_code ec;
			if (std::filesystem::exists(Utf8PathToPath(dependency.localWorkspace), ec)) {
				BundleDirectoryCodec dependencyCodec;
				dependencyLoaded = dependencyCodec.ReadBundle(dependency.localWorkspace, dependencyBundle, &dependencyError);
			}
		}
		if (!dependencyLoaded) {
			if (!dependency.nativeClasses.empty() || !dependency.nativeStructs.empty() ||
				!dependency.nativeMethods.empty() || !dependency.nativeConstants.empty() || !dependency.nativeDlls.empty()) {
				DependencyImportIdCursor dependencyIds(dependency);
				if (dependencyIds.HasOriginalRanges()) {
					dependencyIds.ObserveAll(allocator);
				}

				std::unordered_map<std::int32_t, size_t> classIndexById;
				std::unordered_map<std::string, size_t> classIndexByName;
				const auto addNativeOnlyClass = [&](const std::int32_t preferredId, const std::string& rawName, const std::int32_t memoryAddress, const std::int32_t baseClass) -> size_t {
					if (preferredId != 0) {
						if (const auto it = classIndexById.find(preferredId); it != classIndexById.end()) {
							return it->second;
						}
					}
					const std::string normalizedName = TypeResolver::NormalizeTypeName(rawName);
					if (!normalizedName.empty()) {
						if (const auto it = classIndexByName.find(normalizedName); it != classIndexByName.end()) {
							if (preferredId != 0) {
								classIndexById.insert_or_assign(preferredId, it->second);
							}
							return it->second;
						}
					}

					RestoreClass item;
					const std::int32_t preferredType = epl_system_id::GetType(preferredId);
					const bool preferredIsClass =
						preferredType == epl_system_id::kTypeClass ||
						preferredType == epl_system_id::kTypeStaticClass ||
						preferredType == epl_system_id::kTypeFormClass;
					item.id = preferredIsClass
						? preferredId
						: dependencyIds.AllocTopLevel(allocator, epl_system_id::kTypeStaticClass);
					allocator.Observe(item.id);
					item.memoryAddress = memoryAddress;
					item.baseClass = baseClass;
					item.name = rawName.empty()
						? std::string("__HIDDEN_DEP_") + std::to_string(model.classes.size())
						: rawName;
					item.isHidden = true;
					const size_t modelIndex = model.classes.size();
					model.classes.push_back(std::move(item));
					resolver.RegisterUserType(model.classes.back().name, model.classes.back().id);
					classIndexById.insert_or_assign(model.classes.back().id, modelIndex);
					if (preferredId != 0) {
						classIndexById.insert_or_assign(preferredId, modelIndex);
					}
					if (!normalizedName.empty()) {
						classIndexByName.insert_or_assign(normalizedName, modelIndex);
					}
					return modelIndex;
				};

				const auto restoreVariableIdentity = [&](const NativeDependencyVariableSymbol& source) {
					RestoreVariable variable;
					variable.id = source.id;
					allocator.Observe(variable.id);
					variable.dataType = source.dataType;
					variable.attr = source.attr;
					variable.arrayBounds = source.arrayBounds;
					variable.name = source.name;
					variable.comment = source.comment;
					return variable;
				};
				// 缺少外部模块时，导入表中的 DLL 声明仍完整可用；必须与类、结构一并恢复。
				for (const auto& source : dependency.nativeDlls) {
					RestoreDll dll;
					dll.id = source.id;
					allocator.Observe(dll.id);
					dll.memoryAddress = source.memoryAddress;
					dll.attr = source.attr;
					dll.returnType = source.returnType;
					dll.name = source.name;
					dll.comment = source.comment;
					dll.fileName = source.fileName;
					dll.commandName = source.commandName;
					for (const auto& param : source.params) dll.params.push_back(restoreVariableIdentity(param));
					model.dlls.push_back(std::move(dll));
				}
				for (const auto& classSymbol : dependency.nativeClasses) {
					const auto index = addNativeOnlyClass(classSymbol.id, classSymbol.name, classSymbol.memoryAddress, classSymbol.baseClass);
					for (const auto& variable : classSymbol.variables)
						model.classes[index].vars.push_back(restoreVariableIdentity(variable));
				}
				// 原始导入表里的结构布局已是语义声明，缺失外部 .ec 不应将其丢弃。
				for (const auto& source : dependency.nativeStructs) {
					RestoreStruct item;
					item.id = source.id;
					allocator.Observe(item.id);
					item.memoryAddress = source.memoryAddress;
					item.name = source.name;
					item.attr = 0x2;
					for (const auto& member : source.members) item.members.push_back(restoreVariableIdentity(member));
					resolver.RegisterUserType(item.name, item.id);
					model.structs.push_back(std::move(item));
				}

				size_t hiddenTempClassIndex = (std::numeric_limits<size_t>::max)();
				const auto ensureNativeOnlyOwnerClass = [&](const NativeDependencyMethodSymbol& methodSymbol) -> size_t {
					if (methodSymbol.ownerClassId != 0) {
						if (const auto it = classIndexById.find(methodSymbol.ownerClassId); it != classIndexById.end()) {
							return it->second;
						}
					}
					const std::string ownerName = TypeResolver::NormalizeTypeName(methodSymbol.ownerClassName);
					if (!ownerName.empty()) {
						if (const auto it = classIndexByName.find(ownerName); it != classIndexByName.end()) {
							if (methodSymbol.ownerClassId != 0) {
								classIndexById.insert_or_assign(methodSymbol.ownerClassId, it->second);
							}
							return it->second;
						}
						return addNativeOnlyClass(methodSymbol.ownerClassId, methodSymbol.ownerClassName, 0, -1);
					}
					if (hiddenTempClassIndex == (std::numeric_limits<size_t>::max)()) {
						hiddenTempClassIndex = addNativeOnlyClass(0, "__HIDDEN_TEMP_MOD__", 0, -1);
					}
					return hiddenTempClassIndex;
				};

				for (const auto& methodSymbol : dependency.nativeMethods) {
					if (methodSymbol.id == 0 || methodSymbol.name.empty()) {
						continue;
					}
					const size_t ownerIndex = ensureNativeOnlyOwnerClass(methodSymbol);
					RestoreMethod method;
					method.id = methodSymbol.id;
					allocator.Observe(method.id);
					method.memoryAddress = methodSymbol.memoryAddress;
					method.ownerClass = model.classes[ownerIndex].id;
					method.attr = (methodSymbol.attr != 0 ? methodSymbol.attr : 0x80) | 0x80;
					method.returnType = methodSymbol.returnType;
					method.name = methodSymbol.name;
					const size_t paramCount = (std::max)(methodSymbol.params.size(), methodSymbol.paramIds.size());
					for (size_t paramIndex = 0; paramIndex < paramCount; ++paramIndex) {
						RestoreVariable param;
						const NativeDependencyMethodParamSymbol* nativeParam =
							paramIndex < methodSymbol.params.size() ? &methodSymbol.params[paramIndex] : nullptr;
						const std::int32_t nativeParamId =
							nativeParam != nullptr && nativeParam->id != 0
								? nativeParam->id
								: (paramIndex < methodSymbol.paramIds.size() ? methodSymbol.paramIds[paramIndex] : 0);
						param.id = dependencyIds.AllocChild(allocator, epl_system_id::kTypeLocal, nativeParamId);
						param.dataType = nativeParam != nullptr ? nativeParam->dataType : 0;
						param.attr = nativeParam != nullptr ? nativeParam->attr : 0;
						if (nativeParam != nullptr) {
							param.arrayBounds = nativeParam->arrayBounds;
						}
						method.params.push_back(std::move(param));
					}
					model.classes[ownerIndex].functionIds.push_back(method.id);
					model.methods.push_back(std::move(method));
				}
				for (const auto& constantSymbol : dependency.nativeConstants) {
					if (constantSymbol.id == 0 || constantSymbol.name.empty()) {
						continue;
					}
					RestoreConstant constant;
					const std::int32_t idType = epl_system_id::GetType(constantSymbol.id);
					if (idType == epl_system_id::kTypeImageResource) {
						constant.pageType = kConstPageImage;
					}
					else if (idType == epl_system_id::kTypeSoundResource) {
						constant.pageType = kConstPageSound;
					}
					constant.id = constantSymbol.id;
					allocator.Observe(constant.id);
					constant.attr = kConstAttrHidden;
					constant.name = constantSymbol.name;
					model.constants.push_back(std::move(constant));
				}
				return true;
			}
			if (outError != nullptr) {
				*outError = "dependency_module_not_found: " + dependency.path;
				if (!dependency.resolvedPath.empty()) {
					*outError += " resolvedPath=" + dependency.resolvedPath;
				}
				if (!dependency.localWorkspace.empty()) {
					*outError += " localWorkspace=" + dependency.localWorkspace;
				}
				if (!dependencyError.empty()) {
					*outError += " => " + dependencyError;
				}
			}
			return false;
		}

		DependencyImportIdCursor dependencyIds(dependency);
		const bool preserveDefinedIds = dependencyIds.HasOriginalRanges();
		if (preserveDefinedIds) {
			dependencyIds.ObserveAll(allocator);
		}
		Document dependencyDocument = BuildDocumentFromBundle(dependencyBundle);
		std::vector<ParsedClassDef> dependencyClasses;
		std::vector<ParsedVariableDef> dependencyGlobals;
		std::vector<ParsedStructDef> dependencyStructs;
		std::vector<ParsedDllDef> dependencyDlls;
		std::vector<ParsedConstantDef> dependencyConstants;
		const std::unordered_set<std::string> emptyFormNames;
		for (const auto& page : dependencyDocument.pages) {
			if (page.typeName == "程序集") {
				ParsedClassDef parsedClass;
				if (!ParseProgramPage(page, emptyFormNames, parsedClass, outError)) {
					return false;
				}
				dependencyClasses.push_back(std::move(parsedClass));
			}
			else if (page.typeName == "全局变量") {
				ParseGlobalPage(page, dependencyGlobals);
			}
			else if (page.typeName == "自定义数据类型") {
				ParseStructPage(page, dependencyStructs);
			}
			else if (page.typeName == "DLL命令") {
				ParseDllPage(page, dependencyDlls);
			}
			else if (page.typeName == "常量资源") {
				if (!ParseConstantPage(page, dependencyConstants, outError)) {
					return false;
				}
			}
		}

		// 常规源码页隐藏导入结构；公开接口闭包仍须参加依赖类型注册。
		Page interfaceStructPage;
		interfaceStructPage.typeName = "自定义数据类型";
		bool inStruct = false;
		for (const auto& rawLine : SplitLines(dependencyBundle.publicHeaderText)) {
			const auto line = TrimAsciiCopy(rawLine);
			if (line.starts_with(".数据类型 ")) inStruct = true;
			else if (line.starts_with(".") && !line.starts_with(".成员 ")) inStruct = false;
			if (inStruct) interfaceStructPage.lines.push_back(rawLine);
		}
		std::vector<ParsedStructDef> interfaceStructs;
		ParseStructPage(interfaceStructPage, interfaceStructs);
		for (auto& item : interfaceStructs) {
			if (std::none_of(dependencyStructs.begin(), dependencyStructs.end(),
				[&](const auto& existing) { return existing.name == item.name; }))
				dependencyStructs.push_back(std::move(item));
		}

		std::unordered_map<std::string, const ParsedStructDef*> dependencyStructByName;
		for (const auto& parsedStruct : dependencyStructs) {
			const std::string normalizedName = TypeResolver::NormalizeTypeName(parsedStruct.name);
			if (normalizedName.empty()) {
				continue;
			}
			dependencyStructByName.insert_or_assign(normalizedName, &parsedStruct);
		}

		std::unordered_map<std::string, const ParsedClassDef*> dependencyClassByName;
		for (const auto& parsedClass : dependencyClasses) {
			dependencyClassByName.insert_or_assign(TypeResolver::NormalizeTypeName(parsedClass.name), &parsedClass);
		}

		std::unordered_map<std::string, const NativeDependencyStructSymbol*> dependencyImportedStructSymbolsByName;
		for (const auto& symbol : dependency.nativeStructs) {
			const std::string normalizedName = TypeResolver::NormalizeTypeName(symbol.name);
			if (normalizedName.empty()) {
				continue;
			}
			dependencyImportedStructSymbolsByName.insert_or_assign(normalizedName, &symbol);
		}

		std::vector<const BundleNativeStructSnapshot*> dependencyNativeStructSnapshotsByIndex(dependencyStructs.size(), nullptr);
		std::vector<const NativeDependencyStructSymbol*> dependencyImportedStructSymbolsByIndex(dependencyStructs.size(), nullptr);
		const auto findDependencyImportedStructSymbol = [&](const ParsedStructDef& parsedStruct) -> const NativeDependencyStructSymbol* {
			const auto it = dependencyImportedStructSymbolsByName.find(TypeResolver::NormalizeTypeName(parsedStruct.name));
			return it == dependencyImportedStructSymbolsByName.end() ? nullptr : it->second;
		};
		const auto findDependencyNativeStructSnapshot = [&](const ParsedStructDef& parsedStruct) -> const BundleNativeStructSnapshot* {
			if (dependencyBundle.nativeStructSnapshots.empty()) {
				return nullptr;
			}

			const std::string normalizedName = TypeResolver::NormalizeTypeName(parsedStruct.name);
			const std::string digest = ComputeParsedStructDigest(parsedStruct);
			const BundleNativeStructSnapshot* fallback = nullptr;
			for (const auto& candidate : dependencyBundle.nativeStructSnapshots) {
				if (TypeResolver::NormalizeTypeName(candidate.name) != normalizedName) {
					continue;
				}
				if (fallback == nullptr) {
					fallback = &candidate;
				}
				if (!candidate.textDigest.empty() && candidate.textDigest == digest) {
					return &candidate;
				}
			}
			return fallback;
		};
		for (size_t structIndex = 0; structIndex < dependencyStructs.size(); ++structIndex) {
			const auto* importedStructSymbol = findDependencyImportedStructSymbol(dependencyStructs[structIndex]);
			const auto* nativeSnapshot = findDependencyNativeStructSnapshot(dependencyStructs[structIndex]);
			if (!importedStructSymbol && nativeSnapshot && !nativeSnapshot->symbolName.empty()) {
				const auto original = dependencyImportedStructSymbolsByName.find(
					TypeResolver::NormalizeTypeName(nativeSnapshot->symbolName));
				if (original != dependencyImportedStructSymbolsByName.end()) importedStructSymbol = original->second;
			}
			dependencyImportedStructSymbolsByIndex[structIndex] = importedStructSymbol;
			dependencyNativeStructSnapshotsByIndex[structIndex] = nativeSnapshot;
		}

		const auto isDependencyStructIdInDefinedRanges = [&](const std::int32_t typeId) {
			if (typeId == 0 || epl_system_id::GetType(typeId) != epl_system_id::kTypeStruct) {
				return false;
			}
			const std::int32_t idNum = typeId & epl_system_id::kMaskNum;
			for (const auto& range : dependency.definedIds) {
				if (range.count <= 0 || epl_system_id::GetType(range.start) != epl_system_id::kTypeStruct) {
					continue;
				}
				const std::int32_t startNum = range.start & epl_system_id::kMaskNum;
				const std::int32_t endNum = startNum + range.count - 1;
				if (idNum >= startNum && idNum <= endNum) {
					return true;
				}
			}
			return false;
		};

		struct DependencyNativeClassBinding {
			std::int32_t classId = 0;
			std::int32_t memoryAddress = 0;
			std::int32_t baseClass = 0;
			std::unordered_map<std::string, std::vector<NativeDependencyMethodSymbol>> methodsByName;
			std::unordered_map<std::string, size_t> methodOffsetsByName;

			const NativeDependencyMethodSymbol* TakeMethod(const std::string& name)
			{
				const std::string key = TypeResolver::NormalizeTypeName(name);
				const auto it = methodsByName.find(key);
				if (it == methodsByName.end()) {
					return nullptr;
				}
				size_t& offset = methodOffsetsByName[key];
				if (offset >= it->second.size()) {
					return nullptr;
				}
				return &it->second[offset++];
			}
		};

		std::unordered_map<std::string, DependencyNativeClassBinding> nativeClassBindings;
		for (const auto& classSymbol : dependency.nativeClasses) {
			const std::string className = TypeResolver::NormalizeTypeName(classSymbol.name);
			if (className.empty()) {
				continue;
			}
			nativeClassBindings[className].classId = classSymbol.id;
			nativeClassBindings[className].memoryAddress = classSymbol.memoryAddress;
			nativeClassBindings[className].baseClass = classSymbol.baseClass;
		}
		for (const auto& methodSymbol : dependency.nativeMethods) {
			const std::string methodName = TypeResolver::NormalizeTypeName(methodSymbol.name);
			if (methodName.empty()) {
				continue;
			}
			const std::string ownerName = TypeResolver::NormalizeTypeName(methodSymbol.ownerClassName);
			if (!ownerName.empty()) {
				nativeClassBindings[ownerName].methodsByName[methodName].push_back(methodSymbol);
			}
			nativeClassBindings[std::string()].methodsByName[methodName].push_back(methodSymbol);
		}

		const size_t nativeClassCount = (std::min)(
			dependencyBundle.sourceFiles.size(),
			dependencyBundle.nativeSourceSnapshots.size());
		for (size_t classIndex = 0; classIndex < nativeClassCount; ++classIndex) {
			const std::string className = TypeResolver::NormalizeTypeName(dependencyBundle.sourceFiles[classIndex].logicalName);
			if (className.empty()) {
				continue;
			}

			auto& binding = nativeClassBindings[className];
			const auto* snapshot = &dependencyBundle.nativeSourceSnapshots[classIndex];
			if (binding.classId == 0) {
				binding.classId = snapshot->classId;
			}
			if (binding.memoryAddress == 0) {
				binding.memoryAddress = snapshot->classMemoryAddress;
			}
			if (binding.baseClass == 0) {
				// 既有模块保留原来的编号映射。新导入的类已展开继承的公开方法，
				// 与 IDE 一样以对象为基类，不能把模块内的基类编号直接带入宿主。
				binding.baseClass = (preserveDefinedIds || snapshot->baseClass == 0) ? snapshot->baseClass : -1;
			}
			const auto parsedClassIt = dependencyClassByName.find(className);
			const ParsedClassDef* parsedClass = parsedClassIt == dependencyClassByName.end() ? nullptr : parsedClassIt->second;
			for (size_t methodIndex = 0; methodIndex < snapshot->methods.size(); ++methodIndex) {
				const auto& methodSnapshot = snapshot->methods[methodIndex];
				std::string methodName = methodSnapshot.name;
				if (methodName.empty() && parsedClass != nullptr && methodIndex < parsedClass->methods.size()) {
					methodName = parsedClass->methods[methodIndex].name;
				}
				methodName = TypeResolver::NormalizeTypeName(methodName);
				const auto globalNativeIt = nativeClassBindings.find(std::string());
				const bool hasOriginalGlobalMethod =
					globalNativeIt != nativeClassBindings.end() &&
					globalNativeIt->second.methodsByName.contains(methodName);
				if (!methodName.empty() && !binding.methodsByName.contains(methodName) && !hasOriginalGlobalMethod) {
					NativeDependencyMethodSymbol methodSymbol;
					methodSymbol.id = methodSnapshot.id;
					methodSymbol.ownerClassId = snapshot->classId;
					methodSymbol.memoryAddress = methodSnapshot.memoryAddress;
					methodSymbol.ownerClassName = dependencyBundle.sourceFiles[classIndex].logicalName;
					methodSymbol.name = methodName;
					methodSymbol.paramIds = methodSnapshot.paramIds;
					binding.methodsByName[methodName].push_back(std::move(methodSymbol));
				}
			}
		}

		const auto findNativeClassBinding = [&](const ParsedClassDef& parsedClass) -> DependencyNativeClassBinding* {
			const auto it = nativeClassBindings.find(TypeResolver::NormalizeTypeName(parsedClass.name));
			return it == nativeClassBindings.end() ? nullptr : &it->second;
		};

		std::vector<size_t> importedDependencyStructIndices;
		importedDependencyStructIndices.reserve(dependencyStructs.size());
		for (size_t structIndex = 0; structIndex < dependencyStructs.size(); ++structIndex) {
			importedDependencyStructIndices.push_back(structIndex);
		}

		struct ImportedDependencyStructBinding {
			size_t parsedStructIndex = 0;
			size_t modelStructIndex = 0;
			const NativeDependencyStructSymbol* importedSymbol = nullptr;
			const BundleNativeStructSnapshot* nativeSnapshot = nullptr;
		};
		std::vector<ImportedDependencyStructBinding> importedDependencyStructBindings;
		importedDependencyStructBindings.reserve(importedDependencyStructIndices.size());
		// 参数和隐藏类也会占用宿主编号，逐个记录实际导入的顶层声明，
		// 仅合并连续的同类编号，不能由首项加声明数推算整个模块的范围。
		const auto recordImportedId = [&](const std::int32_t id, const bool isPrivate = false) {
			// 既有模块按原来的范围写入，范围以外的声明只在被引用时保留。
			if (preserveDefinedIds ? !IsInDefinedRanges(dependency, id) : isPrivate) optionalModuleIds.insert(id);
			if (preserveDefinedIds) return;
			if (!dependency.definedIds.empty()) {
				auto& last = dependency.definedIds.back();
				if (last.start + last.count == id) {
					++last.count;
					return;
				}
			}
			appendDefinedIdRange(dependency, id, 1);
		};
		for (const size_t parsedStructIndex : importedDependencyStructIndices) {
			const auto& parsedStruct = dependencyStructs[parsedStructIndex];
			const auto* importedStructSymbol = parsedStructIndex < dependencyImportedStructSymbolsByIndex.size()
				? dependencyImportedStructSymbolsByIndex[parsedStructIndex]
				: nullptr;
			const auto* nativeSnapshot = parsedStructIndex < dependencyNativeStructSnapshotsByIndex.size()
				? dependencyNativeStructSnapshotsByIndex[parsedStructIndex]
				: nullptr;
			const std::int32_t preferredStructId =
				importedStructSymbol != nullptr && importedStructSymbol->id != 0
					? importedStructSymbol->id
					: (!preserveDefinedIds && nativeSnapshot != nullptr ? nativeSnapshot->id : 0);
			size_t modelStructIndex = (std::numeric_limits<size_t>::max)();
			const std::int32_t existingTypeId = resolver.ResolveTypeId(parsedStruct.name);
			if (existingTypeId != 0 && resolver.IsPlaceholderType(parsedStruct.name)) {
				for (size_t existingIndex = 0; existingIndex < model.structs.size(); ++existingIndex) {
					auto& existing = model.structs[existingIndex];
					if (existing.id != existingTypeId || !existing.isPlaceholder) {
						continue;
					}
					existing.memoryAddress =
						importedStructSymbol != nullptr && importedStructSymbol->memoryAddress != 0
							? importedStructSymbol->memoryAddress
							: (nativeSnapshot != nullptr ? nativeSnapshot->memoryAddress : 0);
					existing.name = parsedStruct.name;
					existing.comment = parsedStruct.comment;
					existing.attr = 0x2;
					existing.isPlaceholder = false;
					modelStructIndex = existingIndex;
					break;
				}
			}
			if (modelStructIndex == (std::numeric_limits<size_t>::max)()) {
				RestoreStruct item;
				item.id =
					preferredStructId != 0
						? dependencyIds.AllocTopLevel(allocator, epl_system_id::kTypeStruct, preferredStructId)
						: dependencyIds.AllocTopLevel(allocator, epl_system_id::kTypeStruct);
				item.memoryAddress =
					importedStructSymbol != nullptr && importedStructSymbol->memoryAddress != 0
						? importedStructSymbol->memoryAddress
						: (nativeSnapshot != nullptr ? nativeSnapshot->memoryAddress : 0);
				// 与程序集同名的公开结构在模块源码里使用别名，写入工程的仍是原名。
				item.name = importedStructSymbol ? importedStructSymbol->name
					: parsedStruct.isPublic && nativeSnapshot && !nativeSnapshot->symbolName.empty()
					? nativeSnapshot->symbolName : parsedStruct.name;
				item.comment = parsedStruct.comment;
				item.attr = 0x2;
				modelStructIndex = model.structs.size();
				model.structs.push_back(std::move(item));
			}
			resolver.RegisterUserType(parsedStruct.name, model.structs[modelStructIndex].id);
			resolver.ClearPlaceholderType(parsedStruct.name);
			importedDependencyStructBindings.push_back(ImportedDependencyStructBinding{
				parsedStructIndex,
				modelStructIndex,
				importedStructSymbol,
				nativeSnapshot,
			});
			recordImportedId(model.structs[modelStructIndex].id, !parsedStruct.isPublic);
		}

		std::unordered_map<std::string, size_t> importedClassModelIndices;
		std::vector<std::pair<std::string, size_t>> importedClassModelOrder;
		size_t hiddenTempClassIndex = (std::numeric_limits<size_t>::max)();
		{
			RestoreClass hiddenTemp;
			const auto hiddenNativeIt = nativeClassBindings.find(TypeResolver::NormalizeTypeName("__HIDDEN_TEMP_MOD__"));
			const DependencyNativeClassBinding* hiddenNative =
				hiddenNativeIt == nativeClassBindings.end() ? nullptr : &hiddenNativeIt->second;
			hiddenTemp.id = dependencyIds.AllocTopLevel(
				allocator,
				epl_system_id::kTypeStaticClass,
				hiddenNative != nullptr ? hiddenNative->classId : 0);
			hiddenTemp.memoryAddress = hiddenNative != nullptr ? hiddenNative->memoryAddress : 0;
			hiddenTemp.name = "__HIDDEN_TEMP_MOD__";
			hiddenTemp.comment = "dependency hidden module";
			// 普通程序集没有基类，与 IDE 写入的记录一致。
			hiddenTemp.baseClass = hiddenNative != nullptr ? hiddenNative->baseClass : 0;
			hiddenTemp.isHidden = true;
			hiddenTempClassIndex = model.classes.size();
			model.classes.push_back(std::move(hiddenTemp));
			recordImportedId(model.classes.back().id, true);
		}
		for (const auto& parsedClass : dependencyClasses) {
			if (parsedClass.isFormClass || (!parsedClass.isPublic &&
				!std::any_of(dependencyClasses.begin(), dependencyClasses.end(), [&](const ParsedClassDef& derived) {
					return TypeResolver::NormalizeTypeName(derived.baseClassName) == TypeResolver::NormalizeTypeName(parsedClass.name);
				}))) {
				continue;
			}
			DependencyNativeClassBinding* nativeClass = findNativeClassBinding(parsedClass);
			RestoreClass item;
			item.id = dependencyIds.AllocTopLevel(
				allocator,
				parsedClass.isUserClass ? epl_system_id::kTypeClass : epl_system_id::kTypeStaticClass,
				nativeClass != nullptr ? nativeClass->classId : 0);
			item.memoryAddress = nativeClass != nullptr ? nativeClass->memoryAddress : 0;
			item.name = parsedClass.name;
			item.comment = parsedClass.comment;
			item.baseClass = nativeClass != nullptr ? nativeClass->baseClass : -1;
			item.isHidden = true;
			const std::string normalizedClassName = TypeResolver::NormalizeTypeName(parsedClass.name);
			importedClassModelIndices.insert_or_assign(normalizedClassName, model.classes.size());
			importedClassModelOrder.emplace_back(normalizedClassName, model.classes.size());
			model.classes.push_back(std::move(item));
			if (parsedClass.isUserClass || parsedClass.isFormClass) {
				resolver.RegisterUserType(parsedClass.name, model.classes.back().id);
			}
			recordImportedId(model.classes.back().id, !parsedClass.isPublic);
		}
		// 程序集不是类型。公开结构与它同名时，原名未被其它类型占用就仍可直接使用。
		for (const auto& binding : importedDependencyStructBindings) {
			const auto& item = model.structs[binding.modelStructIndex];
			if (dependencyStructs[binding.parsedStructIndex].isPublic && resolver.ResolveTypeId(item.name) == 0)
				resolver.RegisterUserType(item.name, item.id);
		}

		// 外部模块可能已改名或删去旧接口；工程中的既有导入身份不能随之消失。
		// 仅补齐声明，不取回旧的可执行方法体。
		for (const auto& nativeClass : dependency.nativeClasses) {
			if (std::any_of(model.classes.begin(), model.classes.end(), [&](const RestoreClass& item) {
				return item.id == nativeClass.id;
			})) continue;
			RestoreClass item;
			item.id = nativeClass.id;
			allocator.Observe(item.id);
			item.memoryAddress = nativeClass.memoryAddress;
			item.name = nativeClass.name;
			item.baseClass = nativeClass.baseClass;
			item.isHidden = true;
			for (const auto& source : nativeClass.variables) {
				RestoreVariable variable;
				variable.id = source.id;
				allocator.Observe(variable.id);
				variable.dataType = source.dataType;
				variable.attr = source.attr;
				variable.arrayBounds = source.arrayBounds;
				variable.name = source.name;
				variable.comment = source.comment;
				item.vars.push_back(std::move(variable));
			}
			const auto name = TypeResolver::NormalizeTypeName(item.name);
			importedClassModelIndices.insert_or_assign(name, model.classes.size());
			importedClassModelOrder.emplace_back(name, model.classes.size());
			resolver.RegisterUserType(item.name, item.id);
			model.classes.push_back(std::move(item));
		}

		bool unresolvedModuleType = false;
		std::unordered_map<std::string, size_t> privateDependencyTypes;
		std::vector<std::pair<const ParsedClassDef*, size_t>> privateDependencyClasses;
		const auto resolveDependencyType = [&](const std::string& rawName) -> std::int32_t {
			const auto name = TypeResolver::NormalizeTypeName(rawName);
			if (const auto id = resolver.ResolveTypeId(name); id != 0) return id;
			if (const auto imported = privateDependencyTypes.find(name); imported != privateDependencyTypes.end())
				return model.classes[imported->second].id;
			const auto source = dependencyClassByName.find(name);
			if (source == dependencyClassByName.end() || !source->second->isUserClass) {
				const auto id = ensureTypeId(rawName);
				if (id == 0 && !name.empty()) unresolvedModuleType = true;
				return id;
			}

			// 私有类可出现在模块声明的类型布局里。只为该模块绑定其真实声明，
			// 不将这个名称注册为工程中的公开类型，也不带入模块方法实现。
			RestoreClass item;
			item.id = allocator.Alloc(epl_system_id::kTypeClass);
			item.name = source->second->name;
			item.comment = source->second->comment;
			item.baseClass = -1;
			item.isHidden = true;
			const size_t index = model.classes.size();
			privateDependencyTypes.emplace(name, index);
			privateDependencyClasses.emplace_back(source->second, index);
			appendDefinedIdRange(dependency, item.id, 1);
			model.classes.push_back(std::move(item));
			return model.classes[index].id;
		};
		const auto convertDependencyVariableWithId = [&](const ParsedVariableDef& definition,
			const std::int32_t idType, const std::int32_t id) {
			return convertVariableWithId(definition, idType, false, false, id, 0,
				resolveDependencyType(definition.typeName));
		};

		for (const auto& binding : importedDependencyStructBindings) {
			const auto& parsedStruct = dependencyStructs[binding.parsedStructIndex];
			for (size_t memberIndex = 0; memberIndex < parsedStruct.members.size(); ++memberIndex) {
				const auto& member = parsedStruct.members[memberIndex];
				std::int32_t preferredMemberId = 0;
				if (binding.importedSymbol != nullptr &&
					memberIndex < binding.importedSymbol->memberIds.size()) {
					preferredMemberId = binding.importedSymbol->memberIds[memberIndex];
				}
				else if (!preserveDefinedIds &&
					binding.nativeSnapshot != nullptr &&
					memberIndex < binding.nativeSnapshot->memberIds.size()) {
					preferredMemberId = binding.nativeSnapshot->memberIds[memberIndex];
				}
				const std::int32_t memberId =
					preferredMemberId != 0
					? dependencyIds.AllocChild(allocator, epl_system_id::kTypeStructMember, preferredMemberId)
					: dependencyIds.AllocChild(allocator, epl_system_id::kTypeStructMember);
				auto variable = convertDependencyVariableWithId(member, epl_system_id::kTypeStructMember, memberId);
				model.structs[binding.modelStructIndex].members.push_back(std::move(variable));
			}
		}

		for (const auto& variable : dependencyGlobals) {
			if (!HasWordFlag(variable.flagsText, "公开")) {
				continue;
			}
			const std::int32_t importedId = dependencyIds.AllocTopLevel(allocator, epl_system_id::kTypeGlobal);
			RestoreVariable imported = convertDependencyVariableWithId(variable, epl_system_id::kTypeGlobal, importedId);
			imported.attr |= kGlobalAttrHidden;
			recordImportedId(imported.id);
			model.globals.push_back(std::move(imported));
		}

		for (const auto& parsedConstant : dependencyConstants) {
			if (!parsedConstant.isPublic) {
				continue;
			}
			RestoreConstant constant;
			constant.id = dependencyIds.AllocTopLevel(allocator, epl_system_id::kTypeConstant);
			constant.attr = kConstAttrHidden;
			if (parsedConstant.isLongText) {
				constant.attr |= kConstAttrLongText;
			}
			constant.name = parsedConstant.name;
			constant.comment = parsedConstant.comment;
			constant.valueText = parsedConstant.valueText;
			recordImportedId(constant.id);
			model.constants.push_back(std::move(constant));
		}
		for (const auto& resource : dependencyBundle.resources) {
			if (!resource.isPublic) {
				continue;
			}
			RestoreConstant constant;
			constant.id = dependencyIds.AllocTopLevel(
				allocator,
				resource.kind == BundleResourceKind::Image
					? epl_system_id::kTypeImageResource
					: epl_system_id::kTypeSoundResource);
			constant.attr = kConstAttrHidden;
			constant.pageType = resource.kind == BundleResourceKind::Image ? kConstPageImage : kConstPageSound;
			constant.name = resource.logicalName;
			constant.comment = resource.comment;
			constant.rawData = resource.data;
			recordImportedId(constant.id);
			model.constants.push_back(std::move(constant));
		}

		for (const auto& parsedDll : dependencyDlls) {
			if (!parsedDll.isPublic) {
				continue;
			}
			RestoreDll dll;
			dll.id = dependencyIds.AllocTopLevel(allocator, epl_system_id::kTypeDll);
			dll.attr = 0x4;
			dll.returnType = resolveDependencyType(parsedDll.returnTypeName);
			dll.name = parsedDll.name;
			dll.comment = parsedDll.comment;
			dll.fileName = parsedDll.fileName;
			dll.commandName = parsedDll.commandName;
			for (const auto& param : parsedDll.params) {
				dll.params.push_back(convertDependencyVariableWithId(param, epl_system_id::kTypeDllParameter,
					dependencyIds.AllocChild(allocator, epl_system_id::kTypeDllParameter)));
			}
			recordImportedId(dll.id);
			model.dlls.push_back(std::move(dll));
		}

		const auto appendImportedMethod = [&](
			const ParsedMethodDef& parsedMethod,
			const size_t ownerIndex,
			const bool preservePublic,
			DependencyNativeClassBinding* nativeClass) {
			const NativeDependencyMethodSymbol* nativeMethod =
				nativeClass == nullptr ? nullptr : nativeClass->TakeMethod(parsedMethod.name);
			if (nativeMethod == nullptr) {
				if (auto globalNativeIt = nativeClassBindings.find(std::string()); globalNativeIt != nativeClassBindings.end()) {
					nativeMethod = globalNativeIt->second.TakeMethod(parsedMethod.name);
				}
			}
			RestoreMethod method;
			method.id = dependencyIds.AllocTopLevel(
				allocator,
				epl_system_id::kTypeMethod,
				nativeMethod != nullptr ? nativeMethod->id : 0);
			method.memoryAddress = nativeMethod != nullptr ? nativeMethod->memoryAddress : 0;
			method.ownerClass = model.classes[ownerIndex].id;
			method.attr =
				nativeMethod != nullptr && nativeMethod->attr != 0
					? nativeMethod->attr
					: 0x80;
			method.attr |= 0x80;
			if (preservePublic && parsedMethod.isPublic) {
				method.attr |= 0x8;
			}
			method.returnType =
				nativeMethod != nullptr && nativeMethod->returnType != 0
					? nativeMethod->returnType
					: resolveDependencyType(parsedMethod.returnTypeName);
			method.name = parsedMethod.name;
			method.comment = parsedMethod.comment;
			method.lineOffset = nativeMethod != nullptr ? nativeMethod->lineOffset : std::vector<std::uint8_t>{};
			method.blockOffset = nativeMethod != nullptr ? nativeMethod->blockOffset : std::vector<std::uint8_t>{};
			method.methodReference = nativeMethod != nullptr ? nativeMethod->methodReference : std::vector<std::uint8_t>{};
			method.variableReference = nativeMethod != nullptr ? nativeMethod->variableReference : std::vector<std::uint8_t>{};
			method.constantReference = nativeMethod != nullptr ? nativeMethod->constantReference : std::vector<std::uint8_t>{};
			method.expressionData = nativeMethod != nullptr ? nativeMethod->expressionData : std::vector<std::uint8_t>{};
			const size_t paramCount =
				nativeMethod != nullptr
					? (std::max)(parsedMethod.params.size(), nativeMethod->params.size())
					: parsedMethod.params.size();
			for (size_t paramIndex = 0; paramIndex < paramCount; ++paramIndex) {
				const ParsedVariableDef* parsedParam =
					paramIndex < parsedMethod.params.size() ? &parsedMethod.params[paramIndex] : nullptr;
				const NativeDependencyMethodParamSymbol* nativeParam =
					nativeMethod != nullptr && paramIndex < nativeMethod->params.size()
						? &nativeMethod->params[paramIndex]
						: nullptr;
				const std::int32_t nativeParamId =
					nativeParam != nullptr && nativeParam->id != 0
						? nativeParam->id
						: (nativeMethod != nullptr && paramIndex < nativeMethod->paramIds.size()
							? nativeMethod->paramIds[paramIndex]
							: 0);
				const std::int32_t paramId = dependencyIds.AllocChild(allocator, epl_system_id::kTypeLocal, nativeParamId);
				if (nativeParam != nullptr) {
					RestoreVariable param;
					param.id = paramId;
					param.dataType =
						nativeParam->dataType != 0
							? nativeParam->dataType
						: (parsedParam != nullptr ? resolveDependencyType(parsedParam->typeName) : 0);
					param.attr =
						nativeParam->attr != 0 || parsedParam == nullptr
							? nativeParam->attr
							: BuildVariableAttr(*parsedParam, false, false);
					param.arrayBounds =
						!nativeParam->arrayBounds.empty() || parsedParam == nullptr
							? nativeParam->arrayBounds
							: ParseArrayBounds(parsedParam->arrayText);
					if (parsedParam != nullptr) {
						param.name = parsedParam->name;
						param.comment = parsedParam->comment;
					}
					method.params.push_back(std::move(param));
				}
				else if (parsedParam != nullptr) {
					method.params.push_back(convertDependencyVariableWithId(*parsedParam, epl_system_id::kTypeLocal, paramId));
				}
			}
			model.classes[ownerIndex].functionIds.push_back(method.id);
			recordImportedId(method.id);
			model.methods.push_back(std::move(method));
		};
		if (!dependency.nativeMethods.empty()) {
			struct ParsedMethodCatalog {
				std::unordered_map<std::string, std::vector<const ParsedMethodDef*>> methodsByName;
				std::unordered_map<std::string, size_t> offsetsByName;

				const ParsedMethodDef* Take(const std::string& rawName)
				{
					const std::string key = TypeResolver::NormalizeTypeName(rawName);
					const auto it = methodsByName.find(key);
					if (it == methodsByName.end()) {
						return nullptr;
					}
					size_t& offset = offsetsByName[key];
					if (offset >= it->second.size()) {
						return nullptr;
					}
					return it->second[offset++];
				}
			};

			std::unordered_map<std::string, ParsedMethodCatalog> parsedMethodCatalogs;
			for (const auto& parsedClass : dependencyClasses) {
				if (parsedClass.isFormClass) {
					continue;
				}
				const std::string ownerName = TypeResolver::NormalizeTypeName(parsedClass.name);
				auto& ownerCatalog = parsedMethodCatalogs[ownerName];
				for (const auto& parsedMethod : parsedClass.methods) {
					const std::string methodName = TypeResolver::NormalizeTypeName(parsedMethod.name);
					if (methodName.empty()) {
						continue;
					}
					ownerCatalog.methodsByName[methodName].push_back(&parsedMethod);
					if (!parsedClass.isUserClass) {
						parsedMethodCatalogs[std::string()].methodsByName[methodName].push_back(&parsedMethod);
					}
				}
			}

			std::unordered_map<std::int32_t, size_t> importedOwnerById;
			std::unordered_map<std::string, size_t> importedOwnerByName;
			importedOwnerById.insert_or_assign(model.classes[hiddenTempClassIndex].id, hiddenTempClassIndex);
			importedOwnerByName.insert_or_assign(
				TypeResolver::NormalizeTypeName(model.classes[hiddenTempClassIndex].name),
				hiddenTempClassIndex);
			for (const auto& [normalizedName, modelIndex] : importedClassModelOrder) {
				if (modelIndex >= model.classes.size()) {
					continue;
				}
				importedOwnerById.insert_or_assign(model.classes[modelIndex].id, modelIndex);
				importedOwnerByName.insert_or_assign(normalizedName, modelIndex);
			}

			const auto findParsedMethodForNative = [&](const NativeDependencyMethodSymbol& nativeMethod) -> const ParsedMethodDef* {
				const std::string ownerName = TypeResolver::NormalizeTypeName(nativeMethod.ownerClassName);
				const std::string methodName = TypeResolver::NormalizeTypeName(nativeMethod.name);
				if (!ownerName.empty()) {
					if (auto ownerIt = parsedMethodCatalogs.find(ownerName); ownerIt != parsedMethodCatalogs.end()) {
						if (const ParsedMethodDef* parsedMethod = ownerIt->second.Take(methodName); parsedMethod != nullptr) {
							return parsedMethod;
						}
					}
				}
				if (auto globalIt = parsedMethodCatalogs.find(std::string()); globalIt != parsedMethodCatalogs.end()) {
					return globalIt->second.Take(methodName);
				}
				return nullptr;
			};

			for (const auto& nativeMethod : dependency.nativeMethods) {
				if (nativeMethod.id == 0 || nativeMethod.name.empty()) {
					continue;
				}

				const ParsedMethodDef* parsedMethod = findParsedMethodForNative(nativeMethod);
				size_t ownerIndex = hiddenTempClassIndex;
				if (nativeMethod.ownerClassId != 0) {
					if (const auto ownerIt = importedOwnerById.find(nativeMethod.ownerClassId); ownerIt != importedOwnerById.end()) {
						ownerIndex = ownerIt->second;
					}
				}
				if (ownerIndex == hiddenTempClassIndex) {
					const std::string ownerName = TypeResolver::NormalizeTypeName(nativeMethod.ownerClassName);
					if (!ownerName.empty()) {
						if (const auto ownerIt = importedOwnerByName.find(ownerName); ownerIt != importedOwnerByName.end()) {
							ownerIndex = ownerIt->second;
						}
					}
				}

				RestoreMethod method;
				method.id = dependencyIds.AllocTopLevel(allocator, epl_system_id::kTypeMethod, nativeMethod.id);
				method.memoryAddress = nativeMethod.memoryAddress;
				method.ownerClass = model.classes[ownerIndex].id;
				method.attr = nativeMethod.attr != 0
					? nativeMethod.attr
					: (parsedMethod != nullptr ? ComputeDefaultMethodAttr(*parsedMethod) : 0x80);
				method.attr |= 0x80;
				if (parsedMethod != nullptr && parsedMethod->isPublic) {
					method.attr |= 0x8;
				}
				method.returnType = nativeMethod.returnType != 0
					? nativeMethod.returnType
					: (parsedMethod != nullptr ? resolveDependencyType(parsedMethod->returnTypeName) : 0);
				method.name = nativeMethod.name;
				method.comment = parsedMethod != nullptr ? parsedMethod->comment : std::string();
				method.lineOffset = nativeMethod.lineOffset;
				method.blockOffset = nativeMethod.blockOffset;
				method.methodReference = nativeMethod.methodReference;
				method.variableReference = nativeMethod.variableReference;
				method.constantReference = nativeMethod.constantReference;
				method.expressionData = nativeMethod.expressionData;

				const size_t parsedParamCount = parsedMethod != nullptr ? parsedMethod->params.size() : 0;
				const size_t nativeParamCount = (std::max)(nativeMethod.params.size(), nativeMethod.paramIds.size());
				const size_t paramCount = (std::max)(parsedParamCount, nativeParamCount);
				for (size_t paramIndex = 0; paramIndex < paramCount; ++paramIndex) {
					const ParsedVariableDef* parsedParam =
						parsedMethod != nullptr && paramIndex < parsedMethod->params.size()
							? &parsedMethod->params[paramIndex]
							: nullptr;
					const NativeDependencyMethodParamSymbol* nativeParam =
						paramIndex < nativeMethod.params.size() ? &nativeMethod.params[paramIndex] : nullptr;
					const std::int32_t nativeParamId =
						nativeParam != nullptr && nativeParam->id != 0
							? nativeParam->id
							: (paramIndex < nativeMethod.paramIds.size() ? nativeMethod.paramIds[paramIndex] : 0);
					const std::int32_t paramId = dependencyIds.AllocChild(allocator, epl_system_id::kTypeLocal, nativeParamId);
					if (nativeParam != nullptr) {
						RestoreVariable param;
						param.id = paramId;
						param.dataType = nativeParam->dataType != 0
							? nativeParam->dataType
							: (parsedParam != nullptr ? resolveDependencyType(parsedParam->typeName) : 0);
						param.attr =
							nativeParam->attr != 0 || parsedParam == nullptr
								? nativeParam->attr
								: BuildVariableAttr(*parsedParam, false, false);
						param.arrayBounds =
							!nativeParam->arrayBounds.empty() || parsedParam == nullptr
								? nativeParam->arrayBounds
								: ParseArrayBounds(parsedParam->arrayText);
						if (parsedParam != nullptr) {
							param.name = parsedParam->name;
							param.comment = parsedParam->comment;
						}
						method.params.push_back(std::move(param));
					}
					else if (parsedParam != nullptr) {
						method.params.push_back(convertDependencyVariableWithId(*parsedParam, epl_system_id::kTypeLocal, paramId));
					}
				}

				model.classes[ownerIndex].functionIds.push_back(method.id);
				recordImportedId(method.id);
				model.methods.push_back(std::move(method));
			}
		}
		else {
			for (const auto& parsedClass : dependencyClasses) {
				// 普通程序集按子程序的公开属性导出，不要求程序集自身公开。
				if (parsedClass.isFormClass || parsedClass.isUserClass) {
					continue;
				}
				DependencyNativeClassBinding* nativeClass = findNativeClassBinding(parsedClass);
				const std::string normalizedClassName = TypeResolver::NormalizeTypeName(parsedClass.name);
				size_t ownerIndex = hiddenTempClassIndex;
				if (const auto classIt = importedClassModelIndices.find(normalizedClassName);
					classIt != importedClassModelIndices.end()) {
					ownerIndex = classIt->second;
				}
				for (const auto& parsedMethod : parsedClass.methods) {
					if (!parsedMethod.isPublic) {
						continue;
					}
					appendImportedMethod(parsedMethod, ownerIndex, true, nativeClass);
				}
			}

			for (const auto& [normalizedName, modelIndex] : importedClassModelOrder) {
				auto depClassIt = dependencyClassByName.find(normalizedName);
				if (depClassIt == dependencyClassByName.end() ||
					depClassIt->second == nullptr ||
					!depClassIt->second->isUserClass) {
					continue;
				}

				std::unordered_set<std::string> addedMethodNames;
				const ParsedClassDef* currentClass = depClassIt->second;
				while (currentClass != nullptr) {
					DependencyNativeClassBinding* nativeClass = findNativeClassBinding(*currentClass);
					for (const auto& parsedMethod : currentClass->methods) {
						const std::string methodName = TypeResolver::NormalizeTypeName(parsedMethod.name);
						if (!parsedMethod.isPublic ||
							methodName == "_初始化" ||
							methodName == "_销毁" ||
							!addedMethodNames.insert(methodName).second) {
							continue;
						}
						appendImportedMethod(parsedMethod, modelIndex, true, nativeClass);
					}

					const std::string baseClassName = TypeResolver::NormalizeTypeName(currentClass->baseClassName);
					if (baseClassName.empty() || baseClassName == "对象" || baseClassName == "<对象>") {
						break;
					}
					const auto baseIt = dependencyClassByName.find(baseClassName);
					currentClass = baseIt == dependencyClassByName.end() ? nullptr : baseIt->second;
				}
			}
		}
		for (size_t pending = 0; pending < privateDependencyClasses.size(); ++pending) {
			const auto [source, index] = privateDependencyClasses[pending];
			const auto base = TypeResolver::NormalizeTypeName(source->baseClassName);
			if (!base.empty() && base != "对象" && base != "<对象>") {
				const auto baseId = resolveDependencyType(base);
				model.classes[index].baseClass = baseId;
			}
			for (const auto& variable : source->vars) {
				auto member = convertDependencyVariableWithId(variable, epl_system_id::kTypeClassMember,
					dependencyIds.AllocChild(allocator, epl_system_id::kTypeClassMember));
				model.classes[index].vars.push_back(std::move(member));
			}
		}
		// 仅在模块声明确实无法解析时列出它登记、而宿主未引用的库。
		if (unresolvedModuleType) {
			for (const auto& required : dependencyBundle.dependencies) {
				if (required.kind != DependencyKind::ELib || required.fileName.empty()) continue;
				const auto key = NormalizeDependencyMatchText(required.fileName);
				if (std::any_of(model.dependencies.begin(), model.dependencies.end(), [&](const auto& present) {
					return present.isSupportLibrary && (NormalizeDependencyMatchText(present.fileName) == key ||
						(!required.guid.empty() && present.guid == required.guid));
				})) continue;
				const auto& module = dependency.path.empty() ? dependency.name : dependency.path;
				missingModuleLibraries += "\n" + LocalTextToUtf8("模块 " + module + " 需要支持库 " +
					required.fileName + "，可执行 update <目录> --add-elib \"" + required.fileName + "\"");
			}
		}
		return true;
	};

	// 仅同类模块声明之间按模块先后选择。
	std::unordered_map<std::int32_t, size_t> moduleOrder;
	for (size_t i = 0; i < model.dependencies.size(); ++i) {
		auto& dependency = model.dependencies[i];
		if (dependency.isSupportLibrary) continue;
		const size_t firstMethod = model.methods.size(), firstDll = model.dlls.size();
		if (!importDependencyBundle(dependency)) return false;
		for (size_t j = firstMethod; j < model.methods.size(); ++j) moduleOrder.emplace(model.methods[j].id, i);
		for (size_t j = firstDll; j < model.dlls.size(); ++j) moduleOrder.emplace(model.dlls[j].id, i);
	}

	// 依赖未变时，隐藏声明仍属于原工程；外部模块的新接口不能使历史身份消失。
	// 可编辑声明不从这里恢复，因此删除源码声明仍会正常生效。
	if (originalBundle != nullptr && bundle != nullptr &&
		HaveSameEComDependencyIdentities(*bundle, *originalBundle)) {
		const auto restoreHiddenVariable = [&](const NativeDependencyVariableSymbol& source) {
			RestoreVariable item;
			item.id = source.id;
			allocator.Observe(item.id);
			item.dataType = source.dataType;
			item.attr = source.attr;
			item.arrayBounds = source.arrayBounds;
			item.name = source.name;
			item.comment = source.comment;
			return item;
		};
		for (const auto& source : originalBundle->nativeHiddenStructs) {
			const auto existing = std::find_if(model.structs.begin(), model.structs.end(),
				[&](const auto& item) { return item.id == source.id; });
			RestoreStruct item;
			item.id = source.id;
			allocator.Observe(item.id);
			item.memoryAddress = source.memoryAddress;
			item.attr = source.attr;
			item.name = source.name;
			item.comment = source.comment;
			for (const auto& member : source.members) item.members.push_back(restoreHiddenVariable(member));
			// 同名类型的可见绑定由接口及源码负责，隐藏历史声明只补齐身份。
			if (existing == model.structs.end()) model.structs.push_back(std::move(item));
			else *existing = std::move(item);
		}
		for (const auto& source : originalBundle->nativeHiddenDlls) {
			const auto existing = std::find_if(model.dlls.begin(), model.dlls.end(),
				[&](const auto& item) { return item.id == source.id; });
			RestoreDll item;
			item.id = source.id;
			allocator.Observe(item.id);
			item.memoryAddress = source.memoryAddress;
			item.attr = source.attr;
			item.returnType = source.returnType;
			item.name = source.name;
			item.comment = source.comment;
			item.fileName = source.fileName;
			item.commandName = source.commandName;
			for (const auto& param : source.params) item.params.push_back(restoreHiddenVariable(param));
			if (existing == model.dlls.end()) model.dlls.push_back(std::move(item));
			else *existing = std::move(item);
		}
	}

	// 必需基类可同时出现在模块接口和可编辑源码页中，每个原生身份只构造一次。
	std::unordered_set<std::int32_t> localIdentityClasses, localIdentityMethods;
	for (const auto* identity : nativeSourceSnapshotsByIndex) {
		if (identity == nullptr) continue;
		localIdentityClasses.insert(identity->classId);
		for (const auto& method : identity->methods) localIdentityMethods.insert(method.id);
	}
	std::unordered_map<std::int32_t, RestoreClass> localImportedClasses;
	for (auto& item : model.classes) {
		if (localIdentityClasses.contains(item.id)) {
			localImportedClasses.emplace(item.id, item);
		}
	}
	std::erase_if(model.classes, [&](const auto& item) { return localIdentityClasses.contains(item.id); });
	std::erase_if(model.methods, [&](const auto& item) { return localIdentityMethods.contains(item.id); });

	for (size_t classIndex = 0; classIndex < parsedClasses.size(); ++classIndex) {
		const auto& parsedClass = parsedClasses[classIndex];
		const BundleNativeSourceFileSnapshot* nativeSourceSnapshot =
			classIndex < nativeSourceSnapshotsByIndex.size() ? nativeSourceSnapshotsByIndex[classIndex] : nullptr;
		RestoreClass item;
		if (nativeSourceSnapshot != nullptr && nativeSourceSnapshot->classId != 0) {
			// 导入类可以附有本地扩展方法：重建可编辑部分，保留其余导入成员的归属。
			if (const auto it = localImportedClasses.find(nativeSourceSnapshot->classId);
				it != localImportedClasses.end()) {
				item = it->second;
				item.vars.clear();
				std::erase_if(item.functionIds, [&](const auto id) { return localIdentityMethods.contains(id); });
			}
			item.id = nativeSourceSnapshot->classId;
			item.memoryAddress = nativeSourceSnapshot->classMemoryAddress;
			item.formId = nativeSourceSnapshot->formId;
		}
		else {
			item.id = allocator.Alloc(
				parsedClass.isFormClass
					? epl_system_id::kTypeFormClass
					: (parsedClass.isUserClass ? epl_system_id::kTypeClass : epl_system_id::kTypeStaticClass));
		}
		item.name = parsedClass.name;
		item.comment = parsedClass.comment;
		item.isPublic = parsedClass.isPublic;
		item.isFormClass = parsedClass.isFormClass;
		localClassModelIndices.push_back(model.classes.size());
		model.classes.push_back(std::move(item));
		if (parsedClass.isUserClass || parsedClass.isFormClass) {
			resolver.RegisterUserType(parsedClass.name, model.classes.back().id);
		}
	}

	for (size_t structIndex = 0; structIndex < parsedStructs.size(); ++structIndex) {
		const auto& parsedStruct = parsedStructs[structIndex];
		const BundleNativeStructSnapshot* reusableStructSnapshot = findReusableStructSnapshot(parsedStruct);
		nativeStructSnapshotsByIndex[structIndex] = reusableStructSnapshot;
		size_t modelStructIndex = (std::numeric_limits<size_t>::max)();
		const std::int32_t existingTypeId = resolver.ResolveTypeId(parsedStruct.name);
		if (existingTypeId != 0 && resolver.IsPlaceholderType(parsedStruct.name)) {
			for (size_t existingIndex = 0; existingIndex < model.structs.size(); ++existingIndex) {
				auto& existing = model.structs[existingIndex];
				if (existing.id != existingTypeId || !existing.isPlaceholder) {
					continue;
				}
				existing.memoryAddress = reusableStructSnapshot != nullptr ? reusableStructSnapshot->memoryAddress : 0;
				existing.name = reusableStructSnapshot != nullptr && !reusableStructSnapshot->symbolName.empty()
				? reusableStructSnapshot->symbolName : parsedStruct.name;
				existing.comment = parsedStruct.comment;
				existing.attr = parsedStruct.isPublic ? 0x1 : 0;
				existing.isPlaceholder = false;
				modelStructIndex = existingIndex;
				break;
			}
		}
		if (modelStructIndex == (std::numeric_limits<size_t>::max)()) {
			RestoreStruct item;
			item.id =
				reusableStructSnapshot != nullptr && reusableStructSnapshot->id != 0
					? reusableStructSnapshot->id
					: allocator.Alloc(epl_system_id::kTypeStruct);
			item.memoryAddress = reusableStructSnapshot != nullptr ? reusableStructSnapshot->memoryAddress : 0;
			item.name = reusableStructSnapshot != nullptr && !reusableStructSnapshot->symbolName.empty()
				? reusableStructSnapshot->symbolName : parsedStruct.name;
			item.comment = parsedStruct.comment;
			item.attr = parsedStruct.isPublic ? 0x1 : 0;
			modelStructIndex = model.structs.size();
			model.structs.push_back(std::move(item));
		}
		localStructModelIndices.push_back(modelStructIndex);
		resolver.RegisterUserType(parsedStruct.name, model.structs[modelStructIndex].id);
		resolver.ClearPlaceholderType(parsedStruct.name);
	}

	for (size_t structIndex = 0; structIndex < parsedStructs.size(); ++structIndex) {
		const auto& parsedStruct = parsedStructs[structIndex];
		const BundleNativeStructSnapshot* reusableStructSnapshot =
			structIndex < nativeStructSnapshotsByIndex.size() ? nativeStructSnapshotsByIndex[structIndex] : nullptr;
		auto& memberIds = localStructMemberIds[structIndex];
		memberIds.reserve(parsedStruct.members.size());
		for (size_t memberIndex = 0; memberIndex < parsedStruct.members.size(); ++memberIndex) {
			std::int32_t memberId = 0;
			if (reusableStructSnapshot != nullptr &&
				memberIndex < reusableStructSnapshot->memberIds.size() &&
				reusableStructSnapshot->memberIds[memberIndex] != 0) {
				memberId = reusableStructSnapshot->memberIds[memberIndex];
			}
			else {
				memberId = allocator.Alloc(epl_system_id::kTypeStructMember);
			}
			memberIds.push_back(memberId);
		}
	}

	for (size_t constantIndex = 0; constantIndex < parsedConstants.size(); ++constantIndex) {
		const BundleNativeConstantSnapshot* reusableConstantSnapshot =
			findReusableValueConstantSnapshot(parsedConstants[constantIndex]);
		localConstantIds[constantIndex] =
			reusableConstantSnapshot != nullptr && reusableConstantSnapshot->id != 0
				? reusableConstantSnapshot->id
				: allocator.Alloc(epl_system_id::kTypeConstant);
	}

	for (const auto& variable : parsedGlobals) {
		localGlobalModelIndices.push_back(model.globals.size());
		const auto* snapshot = findReusableGlobalSnapshot(variable);
		RestoreVariable converted =
			convertVariableWithId(
				variable,
				epl_system_id::kTypeGlobal,
				false,
				true,
				std::nullopt,
				snapshot != nullptr ? snapshot->dataType : 0);
		if (snapshot != nullptr && snapshot->id != 0) {
			converted.id = snapshot->id;
		}
		model.globals.push_back(std::move(converted));
	}

	for (size_t structIndex = 0; structIndex < parsedStructs.size(); ++structIndex) {
		const auto& parsedStruct = parsedStructs[structIndex];
		const BundleNativeStructSnapshot* reusableStructSnapshot =
			structIndex < nativeStructSnapshotsByIndex.size() ? nativeStructSnapshotsByIndex[structIndex] : nullptr;
		for (size_t memberIndex = 0; memberIndex < parsedStruct.members.size(); ++memberIndex) {
			RestoreVariable convertedMember =
				convertVariableWithId(
					parsedStruct.members[memberIndex],
					epl_system_id::kTypeStructMember,
					false,
					false,
					std::nullopt,
					reusableStructSnapshot != nullptr ? vectorTypeAt(reusableStructSnapshot->memberTypes, memberIndex) : 0);
			if (structIndex < localStructMemberIds.size() &&
				memberIndex < localStructMemberIds[structIndex].size() &&
				localStructMemberIds[structIndex][memberIndex] != 0) {
				convertedMember.id = localStructMemberIds[structIndex][memberIndex];
			}
			model.structs[localStructModelIndices[structIndex]].members.push_back(std::move(convertedMember));
		}
	}

	for (const auto& parsedDll : parsedDlls) {
		const BundleNativeDllSnapshot* reusableDllSnapshot = findReusableDllSnapshot(parsedDll);
		RestoreDll dll;
		dll.id =
			reusableDllSnapshot != nullptr && reusableDllSnapshot->id != 0
			? reusableDllSnapshot->id
			: allocator.Alloc(epl_system_id::kTypeDll);
		dll.memoryAddress = reusableDllSnapshot != nullptr ? reusableDllSnapshot->memoryAddress : 0;
		dll.attr = parsedDll.isPublic ? 0x2 : 0;
		dll.returnType =
			reusableDllSnapshot != nullptr && reusableDllSnapshot->returnType != 0
				? reusableDllSnapshot->returnType
				: ensureTypeId(parsedDll.returnTypeName);
		dll.name = parsedDll.name;
		dll.comment = parsedDll.comment;
		dll.fileName = parsedDll.fileName;
		dll.commandName = parsedDll.commandName;
		for (size_t paramIndex = 0; paramIndex < parsedDll.params.size(); ++paramIndex) {
			RestoreVariable converted =
				convertVariableWithId(
					parsedDll.params[paramIndex],
					epl_system_id::kTypeDllParameter,
					false,
					false,
					std::nullopt,
					reusableDllSnapshot != nullptr ? vectorTypeAt(reusableDllSnapshot->paramTypes, paramIndex) : 0);
			if (reusableDllSnapshot != nullptr &&
				paramIndex < reusableDllSnapshot->paramIds.size() &&
				reusableDllSnapshot->paramIds[paramIndex] != 0) {
				converted.id = reusableDllSnapshot->paramIds[paramIndex];
			}
			dll.params.push_back(std::move(converted));
		}
		localDllModelIndices.push_back(model.dlls.size());
		model.dlls.push_back(std::move(dll));
	}

	for (size_t constantIndex = 0; constantIndex < parsedConstants.size(); ++constantIndex) {
		const auto& parsedConstant = parsedConstants[constantIndex];
		RestoreConstant constant;
		constant.id =
			constantIndex < localConstantIds.size() && localConstantIds[constantIndex] != 0
				? localConstantIds[constantIndex]
				: allocator.Alloc(epl_system_id::kTypeConstant);
		constant.attr = parsedConstant.isPublic ? kConstAttrPublic : 0;
		if (parsedConstant.isLongText) {
			constant.attr |= kConstAttrLongText;
		}
		constant.name = parsedConstant.name;
		constant.comment = parsedConstant.comment;
		constant.valueText = parsedConstant.valueText;
		localConstantModelIndices.push_back(model.constants.size());
		model.constants.push_back(std::move(constant));
	}

	std::vector<size_t> resourceModelIndices;
	if (bundle != nullptr) {
		resourceModelIndices.reserve(bundle->resources.size());
		for (const auto& resource : bundle->resources) {
			RestoreConstant constant;
			const BundleNativeConstantSnapshot* reusableResourceSnapshot = findReusableResourceSnapshot(resource);
			constant.id =
				reusableResourceSnapshot != nullptr && reusableResourceSnapshot->id != 0
				? reusableResourceSnapshot->id
				: allocator.Alloc(resource.kind == BundleResourceKind::Image
					? epl_system_id::kTypeImageResource
					: epl_system_id::kTypeSoundResource);
			constant.attr = resource.isPublic ? kConstAttrPublic : 0;
			constant.pageType = resource.kind == BundleResourceKind::Image ? kConstPageImage : kConstPageSound;
			constant.name = resource.logicalName;
			constant.comment = resource.comment;
			constant.rawData = resource.data;
			resourceModelIndices.push_back(model.constants.size());
			model.constants.push_back(std::move(constant));
		}
	}

	// 先为所有本地方法分配稳定 ID，方法体编码才能正确解析前向调用、递归和跨页调用。
	for (size_t classIndex = 0; classIndex < parsedClasses.size(); ++classIndex) {
		const auto& parsedClass = parsedClasses[classIndex];
		const BundleNativeSourceFileSnapshot* nativeSourceSnapshot =
			classIndex < nativeSourceSnapshotsByIndex.size() ? nativeSourceSnapshotsByIndex[classIndex] : nullptr;
		std::unordered_set<const BundleNativeMethodSnapshot*> usedNativeMethodSnapshots;
		const auto originalMethodForSnapshot = [&](const size_t snapshotIndex) -> const ParsedMethodDef* {
			const size_t originalClassIndex = originalClassIndices[classIndex];
			if (originalClassIndex >= originalParsedClasses.size() ||
				snapshotIndex >= originalParsedClasses[originalClassIndex].methods.size()) {
				return nullptr;
			}
			return &originalParsedClasses[originalClassIndex].methods[snapshotIndex];
		};
		const auto snapshotMethodName = [&](const size_t snapshotIndex, const BundleNativeMethodSnapshot& snapshot) {
			std::string methodName = snapshot.name;
			if (methodName.empty()) {
				if (const ParsedMethodDef* originalMethod = originalMethodForSnapshot(snapshotIndex);
					originalMethod != nullptr) {
					methodName = originalMethod->name;
				}
			}
			return TypeResolver::NormalizeTypeName(methodName);
		};
		const auto findNativeMethodSnapshot = [&](const ParsedMethodDef& parsedMethod, const bool requireDigest) -> NativeMethodSnapshotMatch {
			if (nativeSourceSnapshot == nullptr) {
				return {};
			}
			const std::string normalizedName = TypeResolver::NormalizeTypeName(parsedMethod.name);
			const std::string methodDigest = ComputeParsedMethodDigest(parsedMethod);
			for (size_t snapshotIndex = 0; snapshotIndex < nativeSourceSnapshot->methods.size(); ++snapshotIndex) {
				const auto& candidate = nativeSourceSnapshot->methods[snapshotIndex];
				if (usedNativeMethodSnapshots.contains(&candidate)) {
					continue;
				}
				if (snapshotMethodName(snapshotIndex, candidate) != normalizedName) {
					continue;
				}
				if (requireDigest &&
					(candidate.textDigest.empty() || candidate.textDigest != methodDigest)) {
					continue;
				}
				usedNativeMethodSnapshots.insert(&candidate);
				return NativeMethodSnapshotMatch{ &candidate, originalMethodForSnapshot(snapshotIndex) };
			}
			return {};
		};

		auto& preparedMethods = preparedLocalMethods[classIndex];
		preparedMethods.reserve(parsedClass.methods.size());
		for (const auto& parsedMethod : parsedClass.methods) {
			PreparedLocalMethod prepared;
			prepared.reusableMatch = findNativeMethodSnapshot(parsedMethod, true);
			prepared.identityMatch = prepared.reusableMatch.snapshot != nullptr
				? prepared.reusableMatch
				: findNativeMethodSnapshot(parsedMethod, false);
			if (prepared.identityMatch.snapshot != nullptr && prepared.identityMatch.snapshot->id != 0) {
				prepared.id = prepared.identityMatch.snapshot->id;
				prepared.memoryAddress = prepared.identityMatch.snapshot->memoryAddress;
			}
			else {
				prepared.id = allocator.Alloc(epl_system_id::kTypeMethod);
			}
			// 方法声明先进入模型，窗口事件和方法体共享同一组稳定 ID。
			prepared.modelIndex = model.methods.size();
			RestoreMethod declaration;
			declaration.id = prepared.id;
			declaration.ownerClass = model.classes[localClassModelIndices[classIndex]].id;
			declaration.name = parsedMethod.name;
			const auto* originalMethod = prepared.identityMatch.originalParsedMethod;
			const auto* methodIdentity = prepared.identityMatch.snapshot;
			const bool sameReturnType = originalMethod != nullptr &&
				originalMethod->returnTypeName == parsedMethod.returnTypeName;
			declaration.returnType = resolveTypeIdWithNativeFallback(parsedMethod.returnTypeName,
				methodIdentity != nullptr && sameReturnType ? methodIdentity->returnType : 0);
			std::vector<bool> usedParameters;
			for (const auto& parameter : parsedMethod.params) {
				std::int32_t nativeType = 0;
				if (originalMethod != nullptr && methodIdentity != nullptr) {
					const auto old = FindReusableVariableIndexByName(originalMethod->params,
						methodIdentity->paramTypes.size(), usedParameters, parameter);
					if (old && originalMethod->params[*old].typeName == parameter.typeName)
						nativeType = methodIdentity->paramTypes[*old];
				}
				RestoreVariable variable;
				variable.dataType = resolveTypeIdWithNativeFallback(parameter.typeName, nativeType);
				variable.attr = BuildVariableAttr(parameter, false, false);
				declaration.params.push_back(std::move(variable));
			}
			model.methods.push_back(std::move(declaration));
			preparedMethods.push_back(prepared);
		}
	}

	for (size_t classIndex = 0; classIndex < parsedClasses.size(); ++classIndex) {
		const auto& parsedClass = parsedClasses[classIndex];
		const BundleNativeSourceFileSnapshot* nativeSourceSnapshot =
			classIndex < nativeSourceSnapshotsByIndex.size() ? nativeSourceSnapshotsByIndex[classIndex] : nullptr;
		auto& targetClass = model.classes[localClassModelIndices[classIndex]];
		if (nativeSourceSnapshot != nullptr && originalClassIndices[classIndex] < originalParsedClasses.size() &&
			parsedClass.baseClassName == originalParsedClasses[originalClassIndices[classIndex]].baseClassName) {
			targetClass.baseClass = nativeSourceSnapshot->baseClass;
		}
		else {
			const std::string normalizedBaseClassName = TypeResolver::NormalizeTypeName(parsedClass.baseClassName);
			// 窗口程序集是静态程序集；窗口控件类型 65537 不是程序集的基类。
			targetClass.baseClass = parsedClass.isFormClass && normalizedBaseClassName.empty()
				? 0
				: ((parsedClass.isUserClass && normalizedBaseClassName.empty()) ||
					normalizedBaseClassName == "对象" ||
					normalizedBaseClassName == "<对象>"
					? -1
					: ensureTypeId(parsedClass.baseClassName));
		}
	}
	std::unordered_map<std::string, std::int32_t> formClassIds;
	std::unordered_map<std::string, std::int32_t> preferredFormIds;
	for (const auto& [formName, classIndex] : formClassMatches) {
		if (classIndex < localClassModelIndices.size()) {
			const auto& matchedClass = model.classes[localClassModelIndices[classIndex]];
			formClassIds.insert_or_assign(formName, matchedClass.id);
			if (matchedClass.formId != 0) {
				preferredFormIds.insert_or_assign(formName, matchedClass.formId);
			}
		}
	}
	if (!BuildFormsFromXml(parsedForms, formClassIds, preferredFormIds, model, resolver, allocator, model.forms, outError)) {
		return false;
	}

	for (auto& item : model.classes) {
		if (!item.isFormClass) {
			continue;
		}
		for (const auto& form : model.forms) {
			if (form.classId == item.id) {
				item.formId = form.id;
				break;
			}
		}
	}

	// Resolve the complete inheritance graph before encoding any method;
	// base classes can occur after their callers in the source file order.
	for (size_t classIndex = 0; classIndex < parsedClasses.size(); ++classIndex) {
		const auto& parsedClass = parsedClasses[classIndex];
		const BundleNativeSourceFileSnapshot* nativeSourceSnapshot =
			classIndex < nativeSourceSnapshotsByIndex.size() ? nativeSourceSnapshotsByIndex[classIndex] : nullptr;
		auto& targetClass = model.classes[localClassModelIndices[classIndex]];
		std::vector<bool> usedOriginalVariables;
		for (const auto& definition : parsedClass.vars) {
			std::int32_t nativeType = 0;
			std::optional<std::int32_t> nativeId;
			if (nativeSourceSnapshot != nullptr && originalClassIndices[classIndex] < originalParsedClasses.size()) {
				const auto& oldVariables = originalParsedClasses[originalClassIndices[classIndex]].vars;
				const auto old = FindReusableVariableIndexByName(oldVariables,
					nativeSourceSnapshot->classVarIds.size(), usedOriginalVariables, definition);
				if (old) {
					nativeId = nativeSourceSnapshot->classVarIds[*old];
					if (oldVariables[*old].typeName == definition.typeName)
						nativeType = vectorTypeAt(nativeSourceSnapshot->classVarTypes, *old);
				}
			}
			targetClass.vars.push_back(convertVariableWithId(definition,
				epl_system_id::kTypeClassMember, false, false, nativeId, nativeType));
		}
	}

	// 仅工程自身新增或改名的声明能遮蔽旧目标。模块变化和库顺序变化另行处理。
	std::unordered_set<std::int32_t> projectIds;
	for (auto i : localClassModelIndices) {
		projectIds.insert(model.classes[i].id);
		for (const auto& v : model.classes[i].vars) projectIds.insert(v.id);
	}
	for (const auto& methods : preparedLocalMethods)
		for (const auto& method : methods) projectIds.insert(method.id);
	for (auto i : localGlobalModelIndices) projectIds.insert(model.globals[i].id);
	for (auto i : localDllModelIndices) projectIds.insert(model.dlls[i].id);
	for (auto i : localConstantModelIndices) projectIds.insert(model.constants[i].id);
	for (auto i : resourceModelIndices) projectIds.insert(model.constants[i].id);
	for (auto i : localStructModelIndices)
		for (const auto& v : model.structs[i].members) projectIds.insert(v.id);
	const auto added = [&](std::int32_t id, const std::string& name, bool local = false) {
		if (!originalBundle || (!local && !projectIds.contains(id))) return false;
		const auto it = originalBundle->nativeNames.find(id);
		return it == originalBundle->nativeNames.end() || it->second != name;
	};
	std::vector<std::int16_t> libraries;
	if (originalBundle) {
		for (const auto& old : originalBundle->dependencies) {
			if (old.kind != DependencyKind::ELib) continue;
			std::int16_t index = 0;
			libraries.push_back(-1);
			for (const auto& dependency : model.dependencies) {
				if (!dependency.isSupportLibrary) continue;
				if ((!old.guid.empty() && old.guid == dependency.guid) ||
					(old.guid.empty() && old.fileName == dependency.fileName)) {
					libraries.back() = index;
					break;
				}
				++index;
			}
		}
	}

	BindingCandidates projectReferences;
	// 改名或搬页后会失去编号匹配，仍要识别没有对应声明的原生解析失败注释。
	std::unordered_set<std::string> unmatchedParseFailures;
	if (originalBundle) {
		for (const auto& page : originalBundle->nativeSourceSnapshots) {
			for (const auto& method : page.methods) {
				if (!method.nativeParseError.empty() && !method.expressionData.empty() && !projectIds.contains(method.id))
					unmatchedParseFailures.insert(method.nativeParseError);
				for (const auto& ref : method.bindings) {
					auto library = ref.library;
					if (library >= 0) {
						if (static_cast<size_t>(library) >= libraries.size() || libraries[library] < 0) continue;
						library = libraries[library];
					}
					projectReferences.Add(ref.name, {library, ref.id});
				}
			}
		}
	}

	// 控件由窗口 XML 重新分配编号。按所属窗口、种类和名称恢复逻辑身份。
	std::unordered_map<std::int32_t, std::int32_t> windowIds;
	if (originalBundle) {
		for (const auto& [id, owner] : originalBundle->nativeControlOwners) {
			const auto found = originalBundle->nativeNames.find(id);
			const auto form = originalBundle->nativeNames.find(owner);
			if (found == originalBundle->nativeNames.end() || form == originalBundle->nativeNames.end()) continue;
			for (const auto& current : model.forms) {
				if (current.name != form->second) continue;
				windowIds.emplace(owner, current.id);
				for (const auto& element : current.elements) {
					if (element.name == found->second && epl_system_id::GetType(element.id) == epl_system_id::GetType(id))
						windowIds.emplace(id, element.id);
				}
			}
		}
	}

	// 成员声明必须全部完成，方法才可引用排在后面的窗口或类。
	for (size_t classIndex = 0; classIndex < parsedClasses.size(); ++classIndex) {
		const auto& parsedClass = parsedClasses[classIndex];
		auto& targetClass = model.classes[localClassModelIndices[classIndex]];
		// 工程声明在此已固定，类级索引复用于全部方法；局部变量不跨方法泄漏。
		NativeObjectMethodEncodeContext nativeObjectEncodeContext;
		nativeObjectEncodeContext.typeResolver = &resolver;
		nativeObjectEncodeContext.binding.projectReferences = &projectReferences;
		nativeObjectEncodeContext.currentOwnerTypeId = targetClass.id;
		for (const auto& ownerClass : model.classes) {
			nativeObjectEncodeContext.baseTypes.emplace(ownerClass.id, ownerClass.baseClass);
			for (auto id : ownerClass.functionIds) nativeObjectEncodeContext.binding.owners.emplace(id, ownerClass.name);
		}
		const auto addNativeObjectVariable = [&](const std::string& name, const std::int32_t id, const std::int32_t typeId, bool local = false) {
			const std::string key = TypeResolver::NormalizeTypeName(name);
			if (key.empty() || id == 0) {
				return;
			}
			auto& candidates = local ? nativeObjectEncodeContext.locals : nativeObjectEncodeContext.variables;
			candidates.Add(key, {-2, id, typeId, added(id, key, local)});
			nativeObjectEncodeContext.variablesByName.insert_or_assign(
				key,
				NativeObjectVariableSymbol{ id, typeId });
		};
		const auto addNativeObjectMember = [&](
			const std::int32_t ownerTypeId,
			const std::string& name,
			const std::int32_t id,
			const std::int32_t typeId) {
			const std::string key = TypeResolver::NormalizeTypeName(name);
			if (ownerTypeId == 0 || key.empty() || id == 0) {
				return;
			}
			nativeObjectEncodeContext.members[ownerTypeId].Add(key, {-2, id, typeId, added(id, key)});
			nativeObjectEncodeContext
				.membersByOwnerType[ownerTypeId]
				.insert_or_assign(
					key,
					NativeObjectMemberSymbol{ id, ownerTypeId, typeId });
		};
		const auto addNativeConstant = [&](const std::string& name, const std::int32_t id) {
			const std::string key = TypeResolver::NormalizeTypeName(name);
			if (key.empty() || id == 0) {
				return;
			}
			nativeObjectEncodeContext.constants.Add(key, {-2, id, 0, added(id, key)});
			if (projectIds.contains(id)) nativeObjectEncodeContext.constantsByName.insert_or_assign(key, NativeConstantSymbol{ -2, id });
			else nativeObjectEncodeContext.constantsByName.try_emplace(key, NativeConstantSymbol{ -2, id });
		};
		for (const auto& item : model.structs) {
			for (const auto& member : item.members) {
				addNativeObjectMember(item.id, member.name, member.id, member.dataType);
			}
		}
		for (size_t structIndex = 0; structIndex < parsedStructs.size() && structIndex < localStructModelIndices.size(); ++structIndex) {
			const auto& parsedStruct = parsedStructs[structIndex];
			const std::int32_t ownerTypeId = model.structs[localStructModelIndices[structIndex]].id;
			for (size_t memberIndex = 0; memberIndex < parsedStruct.members.size(); ++memberIndex) {
				const std::int32_t memberId =
					structIndex < localStructMemberIds.size() &&
					memberIndex < localStructMemberIds[structIndex].size()
						? localStructMemberIds[structIndex][memberIndex]
						: 0;
				addNativeObjectMember(
					ownerTypeId,
					parsedStruct.members[memberIndex].name,
					memberId,
					model.structs[localStructModelIndices[structIndex]].members[memberIndex].dataType);
			}
		}
		for (const auto& item : model.classes) {
			for (const auto& member : item.vars) {
				addNativeObjectMember(item.id, member.name, member.id, member.dataType);
			}
		}
		for (const auto& constant : model.constants) {
			addNativeConstant(constant.name, constant.id);
		}
		for (size_t constantIndex = 0; constantIndex < parsedConstants.size() && constantIndex < localConstantIds.size(); ++constantIndex) {
			addNativeConstant(parsedConstants[constantIndex].name, localConstantIds[constantIndex]);
		}
		// 窗口先于方法体重建，控件引用必须使用本次生成的控件 ID。
		for (const auto& form : model.forms) {
			// 窗口程序集继承窗口命令，允许省略当前窗口限定名称。
			if (form.classId != 0) {
				nativeObjectEncodeContext.baseTypes.insert_or_assign(form.classId, 65537);
			}
			// 每个窗口有独立的控件成员表，同时继承核心窗口的公共属性。
			nativeObjectEncodeContext.baseTypes.insert_or_assign(form.id, form.classId != 0 ? form.classId : 65537);
			addNativeObjectVariable(form.name, form.id, form.id);
			for (const auto& element : form.elements) {
				const auto elementKind = element.id & epl_system_id::kMaskType;
				if (form.classId == targetClass.id && elementKind == epl_system_id::kTypeFormSelf) {
					nativeObjectEncodeContext.currentWindowSelf = { element.id, element.dataType };
				}
				if (elementKind == epl_system_id::kTypeFormControl ||
					elementKind == epl_system_id::kTypeFormMenu) {
					addNativeObjectMember(form.id, element.name, element.id, element.dataType);
				}
				// 菜单与控件都是所属窗口程序集可直接引用的对象。
				if (form.classId == targetClass.id &&
					(elementKind == epl_system_id::kTypeFormControl ||
					 elementKind == epl_system_id::kTypeFormMenu)) {
					addNativeObjectVariable(element.name, element.id, element.dataType);
				}
			}
		}
		for (const auto& global : model.globals) {
			addNativeObjectVariable(global.name, global.id, global.dataType);
		}
		const auto registerFunction = [&](const std::string& name, const NativeFunctionSymbol& symbol) {
			auto [it, inserted] = nativeObjectEncodeContext.functionsByName.try_emplace(name, symbol);
			if (inserted) return;
			// 工程优先于模块，各自的子程序优先于 DLL 命令，最后才比较模块顺序。
			const auto priority = [&](const NativeFunctionSymbol& item) {
				const auto found = moduleOrder.find(item.methodId);
				return std::tuple{!projectIds.contains(item.methodId), item.libraryId == -3,
					found != moduleOrder.end() ? found->second : model.dependencies.size()};
			};
			if (priority(symbol) < priority(it->second)) it->second = symbol;
		};
		for (const auto& dep : model.dependencies)
			if (dep.isSupportLibrary) nativeObjectEncodeContext.binding.libraryNames.push_back(dep.fileName);
		for (const auto& dll : model.dlls) {
			nativeObjectEncodeContext.functions.Add(TypeResolver::NormalizeTypeName(dll.name),
				{-3, dll.id, dll.returnType, added(dll.id, dll.name)});
			registerFunction(TypeResolver::NormalizeTypeName(dll.name), NativeFunctionSymbol{ -3, dll.id, dll.returnType });
		}
		for (const auto& classVariable : targetClass.vars) {
			addNativeObjectVariable(classVariable.name, classVariable.id, classVariable.dataType);
		}
		// 只索引当前模型，已删除和已改名的方法不能再从旧快照注册。
		for (const auto& existingMethod : model.methods) {
			if (existingMethod.id == 0 || existingMethod.name.empty()) {
				continue;
			}
			const auto key = TypeResolver::NormalizeTypeName(existingMethod.name);
			const BindingTarget symbol{-2, existingMethod.id, existingMethod.returnType, added(existingMethod.id, key)};
			if (existingMethod.ownerClass == targetClass.id ||
				(existingMethod.ownerClass & epl_system_id::kMaskType) != epl_system_id::kTypeClass)
				nativeObjectEncodeContext.functions.Add(key, symbol);
			if ((existingMethod.ownerClass & epl_system_id::kMaskType) != epl_system_id::kTypeClass) {
				registerFunction(key,
					NativeFunctionSymbol{ -2, existingMethod.id, existingMethod.returnType });
			}
			if (existingMethod.ownerClass == 0) {
				continue;
			}
			nativeObjectEncodeContext
				.methodsByOwnerType[existingMethod.ownerClass]
				.insert_or_assign(
					TypeResolver::NormalizeTypeName(existingMethod.name),
					NativeFunctionSymbol{ -2, existingMethod.id, existingMethod.returnType });
		}
		for (size_t sourceClassIndex = 0; sourceClassIndex < parsedClasses.size(); ++sourceClassIndex) {
			const auto& sourceClass = parsedClasses[sourceClassIndex];
			const std::int32_t sourceOwnerTypeId = model.classes[localClassModelIndices[sourceClassIndex]].id;
			for (size_t sourceMethodIndex = 0; sourceMethodIndex < sourceClass.methods.size(); ++sourceMethodIndex) {
				const std::string sourceMethodKey =
					TypeResolver::NormalizeTypeName(sourceClass.methods[sourceMethodIndex].name);
				const std::int32_t sourceMethodId = preparedLocalMethods[sourceClassIndex][sourceMethodIndex].id;
				if (sourceMethodKey.empty() || sourceMethodId == 0) {
					continue;
				}
				nativeObjectEncodeContext.binding.owners.emplace(sourceMethodId, sourceClass.name);
				NativeFunctionSymbol sourceMethodSymbol{ -2, sourceMethodId,
					model.methods[preparedLocalMethods[sourceClassIndex][sourceMethodIndex].modelIndex].returnType };
				const auto& sourceParams = sourceClass.methods[sourceMethodIndex].params;
				sourceMethodSymbol.maximumArguments = static_cast<std::int32_t>(sourceParams.size());
				for (size_t parameterIndex = 0; parameterIndex < sourceParams.size(); ++parameterIndex) {
					if (!HasWordFlag(sourceParams[parameterIndex].flagsText, "可空")) {
						sourceMethodSymbol.minimumArguments = static_cast<std::int32_t>(parameterIndex + 1);
					}
				}
				NativeFunctionSymbol qualifiedSymbol = sourceMethodSymbol;
				qualifiedSymbol.qualified = true;
				nativeObjectEncodeContext.functionsByName.insert_or_assign(
					TypeResolver::NormalizeTypeName(sourceClass.name) + "." + sourceMethodKey, qualifiedSymbol);
				if ((sourceOwnerTypeId & epl_system_id::kMaskType) != epl_system_id::kTypeClass) {
					nativeObjectEncodeContext.functionsByName.insert_or_assign(sourceMethodKey, sourceMethodSymbol);
				}
				nativeObjectEncodeContext
					.methodsByOwnerType[sourceOwnerTypeId]
					.insert_or_assign(sourceMethodKey, sourceMethodSymbol);
			}
		}
		const auto classVariables = nativeObjectEncodeContext.variablesByName;
		for (size_t methodIndex = 0; methodIndex < parsedClass.methods.size(); ++methodIndex) {
			const auto& parsedMethod = parsedClass.methods[methodIndex];
			const PreparedLocalMethod& preparedMethod = preparedLocalMethods[classIndex][methodIndex];
			const NativeMethodSnapshotMatch& reusableNativeMethodMatch = preparedMethod.reusableMatch;
			const NativeMethodSnapshotMatch& identityNativeMethodMatch = preparedMethod.identityMatch;
			const BundleNativeMethodSnapshot* reusableNativeMethodSnapshot =
				reusableNativeMethodMatch.snapshot;
			const BundleNativeMethodSnapshot* identityNativeMethodSnapshot =
				identityNativeMethodMatch.snapshot;
			const ParsedMethodDef* originalParsedMethod =
				identityNativeMethodMatch.originalParsedMethod;
			RestoreMethod method;
			method.id = preparedMethod.id;
			method.memoryAddress = preparedMethod.memoryAddress;
			method.ownerClass = targetClass.id;
			const std::int32_t defaultMethodAttr = ComputeDefaultMethodAttr(parsedMethod);
			method.attr = defaultMethodAttr;
			if (identityNativeMethodSnapshot != nullptr) {
				method.attr = identityNativeMethodSnapshot->attr;
				if (parsedMethod.isPublic) {
					method.attr |= 0x8;
				}
				else {
					method.attr &= ~0x8;
				}
			}
			method.returnType = model.methods[preparedMethod.modelIndex].returnType;
			method.name = parsedMethod.name;
			method.comment = parsedMethod.comment;
			std::vector<bool> usedOriginalParamIds;
			std::vector<bool> usedOriginalLocalIds;
			for (size_t paramIndex = 0; paramIndex < parsedMethod.params.size(); ++paramIndex) {
				std::int32_t nativeParamType = 0;
				std::int32_t reusableId = 0;
				if (identityNativeMethodSnapshot != nullptr && originalParsedMethod != nullptr) {
					if (const std::optional<size_t> originalIndex =
							FindReusableVariableIndexByName(
								originalParsedMethod->params,
								identityNativeMethodSnapshot->paramIds.size(),
								usedOriginalParamIds,
								parsedMethod.params[paramIndex]);
						originalIndex.has_value()) {
						if (*originalIndex < identityNativeMethodSnapshot->paramIds.size()) {
							reusableId = identityNativeMethodSnapshot->paramIds[*originalIndex];
						}
						if (originalParsedMethod->params[*originalIndex].typeName == parsedMethod.params[paramIndex].typeName)
							nativeParamType = vectorTypeAt(identityNativeMethodSnapshot->paramTypes, *originalIndex);
					}
				}
				if (reusableId == 0 &&
					identityNativeMethodSnapshot != nullptr &&
					originalParsedMethod == nullptr &&
					paramIndex < identityNativeMethodSnapshot->paramIds.size()) {
					reusableId = identityNativeMethodSnapshot->paramIds[paramIndex];
					nativeParamType = vectorTypeAt(identityNativeMethodSnapshot->paramTypes, paramIndex);
				}
				RestoreVariable param =
					convertVariableWithId(
						parsedMethod.params[paramIndex],
						epl_system_id::kTypeLocal,
						false,
						false,
						std::nullopt,
						nativeParamType);
				if (reusableId != 0) {
					param.id = reusableId;
				}
				method.params.push_back(std::move(param));
			}
			for (size_t localIndex = 0; localIndex < parsedMethod.locals.size(); ++localIndex) {
				std::int32_t nativeLocalType = 0;
				std::int32_t reusableId = 0;
				if (identityNativeMethodSnapshot != nullptr && originalParsedMethod != nullptr) {
					if (const std::optional<size_t> originalIndex =
							FindReusableVariableIndexByName(
								originalParsedMethod->locals,
								identityNativeMethodSnapshot->localIds.size(),
								usedOriginalLocalIds,
								parsedMethod.locals[localIndex]);
						originalIndex.has_value()) {
						if (*originalIndex < identityNativeMethodSnapshot->localIds.size()) {
							reusableId = identityNativeMethodSnapshot->localIds[*originalIndex];
						}
						if (originalParsedMethod->locals[*originalIndex].typeName == parsedMethod.locals[localIndex].typeName)
							nativeLocalType = vectorTypeAt(identityNativeMethodSnapshot->localTypes, *originalIndex);
					}
				}
				if (reusableId == 0 &&
					identityNativeMethodSnapshot != nullptr &&
					originalParsedMethod == nullptr &&
					localIndex < identityNativeMethodSnapshot->localIds.size()) {
					reusableId = identityNativeMethodSnapshot->localIds[localIndex];
					nativeLocalType = vectorTypeAt(identityNativeMethodSnapshot->localTypes, localIndex);
				}
				RestoreVariable local =
					convertVariableWithId(
						parsedMethod.locals[localIndex],
						epl_system_id::kTypeLocal,
						true,
						false,
						std::nullopt,
						nativeLocalType);
				if (reusableId != 0) {
					local.id = reusableId;
				}
				method.locals.push_back(std::move(local));
			}
			nativeObjectEncodeContext.locals = {};
			// 原样返回和 EC 内部转换会保留原生字节。编辑重建时不能把失败占位注释当成方法体。
			if (!allowNativeExecutableReuse && (identityNativeMethodSnapshot || !unmatchedParseFailures.empty())) {
				constexpr std::string_view marker = "' native_parse_failed: ";
				for (size_t i = 0; i < parsedMethod.bodyLines.size(); ++i) {
					const auto& line = parsedMethod.bodyLines[i];
					if (line.find(marker) == std::string::npos) continue;
					const auto trimmed = TrimAsciiCopy(line);
					if (!trimmed.starts_with(marker)) continue;
					const auto reason = trimmed.substr(marker.size());
					if (identityNativeMethodSnapshot) {
						if (identityNativeMethodSnapshot->expressionData.empty()) break;
						auto error = identityNativeMethodSnapshot->nativeParseError;
						// 旧目录可能仍留着从头解析失败的注释，即使新版现在能从首行恢复原件。
						if (error.empty() && ValidateNativeMethodBodyBytes(identityNativeMethodSnapshot->expressionData, &error))
							break;
						if (reason != error) continue;
					}
					else if (!unmatchedParseFailures.contains(reason)) continue;
					if (outError) {
						*outError = LocalTextToUtf8("native_parse_failed: file=" + parsedClass.sourcePath +
							", line=" + std::to_string(parsedMethod.bodyStartLineIndex + i + 1) +
							", method=" + parsedMethod.name + ", reason=" + reason +
							"。删除这行注释表示确认不要原来的代码，也可以将这行注释改写成新代码。");
					}
					return false;
				}
			}
			const auto effectiveBody = BuildEffectiveMethodBodyLinesForEncoding(parsedMethod.bodyLines);
			nativeObjectEncodeContext.binding.SetLocation(parsedClass.sourcePath, parsedMethod.name,
				parsedMethod.bodyStartLineIndex + effectiveBody.leadingTrimmed + 1);
			nativeObjectEncodeContext.binding.Reset(identityNativeMethodSnapshot,
				originalParsedMethod ? BuildEffectiveMethodBodyLinesForEncoding(originalParsedMethod->bodyLines).lines
					: std::vector<std::string>{},
				effectiveBody.lines, libraries, windowIds);
			nativeObjectEncodeContext.referenceFunctions.clear();
			nativeObjectEncodeContext.referenceConstants.clear();
			nativeObjectEncodeContext.referenceMembers.clear();
			nativeObjectEncodeContext.variablesByName = classVariables;
			for (size_t paramIndex = 0; paramIndex < parsedMethod.params.size() && paramIndex < method.params.size(); ++paramIndex) {
				addNativeObjectVariable(parsedMethod.params[paramIndex].name, method.params[paramIndex].id, method.params[paramIndex].dataType, true);
			}
			for (size_t localIndex = 0; localIndex < parsedMethod.locals.size() && localIndex < method.locals.size(); ++localIndex) {
				addNativeObjectVariable(parsedMethod.locals[localIndex].name, method.locals[localIndex].id, method.locals[localIndex].dataType, true);
			}
			// 缺失声明的引用来自原生符号身份，而非按占位名称猜测 ID。
			// 仅补充当前方法已存在的引用，不覆盖用户声明，不复用任何方法体字节。
			if (identityNativeMethodSnapshot != nullptr) {
				for (const auto& ref : identityNativeMethodSnapshot->identityReferences) {
					const auto name = TypeResolver::NormalizeTypeName(ref.name);
					auto library = ref.library;
					if (library >= 0) {
						if (static_cast<size_t>(library) >= libraries.size() || libraries[library] < 0) {
							AddRuntimeWarning("native_reference_library_not_found: " +
								LocalTextToUtf8(parsedClass.sourcePath + " " + parsedMethod.name + " " + ref.name));
							continue;
						}
						library = libraries[library];
					}
					if (nativeObjectEncodeContext.variablesByName.contains(name) ||
						nativeObjectEncodeContext.functionsByName.contains(name) ||
						nativeObjectEncodeContext.constantsByName.contains(name)) {
						if (outError) *outError = "native_identity_name_conflict: " + parsedMethod.name + ":" + ref.name;
						return false;
					}
					if (ref.kind == "variable") nativeObjectEncodeContext.variablesByName.emplace(name, NativeObjectVariableSymbol{ref.id, ref.type});
					else if (ref.kind == "function") nativeObjectEncodeContext.referenceFunctions.emplace(name, NativeFunctionSymbol{library, ref.id, ref.type});
					else if (ref.kind == "member") {
						const auto owner = library >= 0 ? ((library + 1) << 16) | (ref.ownerType & 0xffff) : ref.ownerType;
						nativeObjectEncodeContext.referenceMembers.emplace(name, NativeObjectMemberSymbol{ref.id, owner, ref.type});
					}
					else if (ref.kind == "constant") nativeObjectEncodeContext.referenceConstants.emplace(name, NativeConstantSymbol{library, ref.id});
					else { if (outError) *outError = "native_reference_kind_invalid:" + ref.kind; return false; }
				}
				for (const auto& reference : identityNativeMethodSnapshot->unresolvedVariables) {
					const auto [entry, inserted] = nativeObjectEncodeContext.variablesByName.try_emplace(
						TypeResolver::NormalizeTypeName(reference.name), NativeObjectVariableSymbol{ reference.id, 0 });
					if (!inserted && entry->second.id != reference.id) {
						if (outError != nullptr) *outError = "native_identity_name_conflict: " +
							parsedMethod.name + ":" + reference.name;
						return false;
					}
				}
			}
			const bool canReuseIdentityNativeMethodSnapshot =
				identityNativeMethodSnapshot != nullptr &&
				originalParsedMethod != nullptr &&
				(AreParsedMethodsCodeEquivalent(parsedMethod, *originalParsedMethod) ||
					AreParsedMethodsExecutableEquivalentWithTrailingLocals(parsedMethod, *originalParsedMethod)) &&
				HasStableNativeMethodVariableLayout(method, *identityNativeMethodSnapshot);
			const bool methodTextUnchanged =
				originalParsedMethod != nullptr &&
				AreParsedMethodsTextuallyEquivalent(parsedMethod, *originalParsedMethod);
			if (allowNativeExecutableReuse && ((reusableNativeMethodSnapshot != nullptr && methodTextUnchanged) ||
				(canReuseIdentityNativeMethodSnapshot &&
					methodTextUnchanged) ||
				(preferNativeMethodSnapshots && identityNativeMethodSnapshot != nullptr &&
					methodTextUnchanged))) {
				const BundleNativeMethodSnapshot* nativeMethodSnapshot =
					(reusableNativeMethodSnapshot != nullptr && methodTextUnchanged)
						? reusableNativeMethodSnapshot
						: identityNativeMethodSnapshot;
				method.lineOffset = nativeMethodSnapshot->lineOffset;
				method.blockOffset = nativeMethodSnapshot->blockOffset;
				method.methodReference = nativeMethodSnapshot->methodReference;
				method.variableReference = nativeMethodSnapshot->variableReference;
				method.constantReference = nativeMethodSnapshot->constantReference;
				method.expressionData = nativeMethodSnapshot->expressionData;
			}
			else if (allowNativeExecutableReuse && identityNativeMethodSnapshot != nullptr) {
				std::string semanticError;
				std::string reusableLineError;
				const bool rebuiltWithReusableNativeLines =
					originalParsedMethod != nullptr &&
					TryBuildMethodCodeDataWithReusableNativeLineSegments(
						parsedMethod.bodyLines,
						originalParsedMethod->bodyLines,
						*identityNativeMethodSnapshot,
						method,
						nativeObjectEncodeContext,
						&reusableLineError);
				const bool rebuiltWithSemantic =
					!rebuiltWithReusableNativeLines &&
					BuildMethodCodeDataWithSemanticNativeObjectCalls(
						parsedMethod.bodyLines,
						method,
						nativeObjectEncodeContext,
						&semanticError);
				if (!rebuiltWithReusableNativeLines && !rebuiltWithSemantic) {
					if (semanticError.empty()) {
						semanticError = reusableLineError;
					}
					else if (!reusableLineError.empty()) {
						semanticError += " | reusable_line_rebuild_failed: " + reusableLineError;
					}
					if (outError != nullptr) {
						*outError = LocalTextToUtf8(
							"semantic_method_rebuild_failed: " +
							parsedClass.name + "." + parsedMethod.name +
							" (" + parsedClass.sourcePath + ":" +
							std::to_string(parsedMethod.bodyStartLineIndex + 1) + ")");
						if (!semanticError.empty()) {
							*outError += " => " + LocalTextToUtf8(semanticError);
						}
					}
					return false;
				}
			}
			else {
				std::string semanticError;
				if (!BuildMethodCodeDataWithSemanticNativeObjectCalls(
						parsedMethod.bodyLines,
						method,
						nativeObjectEncodeContext,
						&semanticError)) {
					if (outError != nullptr && !semanticError.empty()) {
						*outError = LocalTextToUtf8(
							"semantic_method_rebuild_failed: " +
							parsedClass.name + "." + parsedMethod.name +
							" (" + parsedClass.sourcePath + ":" +
							std::to_string(parsedMethod.bodyStartLineIndex + 1) + ") => " +
							semanticError);
					}
					return false;
				}
			}
			if (originalBundle && identityNativeMethodSnapshot && !originalBundle->nativePlaceholderNames.empty()) {
				const auto& ids = identityNativeMethodSnapshot->localIds;
				for (auto& local : method.locals) {
					const auto old = originalBundle->nativePlaceholderNames.find(local.id);
					if (old != originalBundle->nativePlaceholderNames.end() && old->second == local.name &&
						std::find(ids.begin(), ids.end(), local.id) != ids.end() && !HasUnexaminedReference(method, local.name))
						local.name.clear();
				}
			}
			targetClass.functionIds.push_back(method.id);
			model.methods[preparedMethod.modelIndex] = std::move(method);
		}
	}

	// 子程序也可被后面的页引用，全部编码完成后才能还原空名。
	if (originalBundle && !originalBundle->nativePlaceholderNames.empty()) {
		for (const auto& page : preparedLocalMethods) {
			for (const auto& prepared : page) {
				if (!prepared.identityMatch.snapshot) continue;
				auto& method = model.methods[prepared.modelIndex];
				const auto old = originalBundle->nativePlaceholderNames.find(method.id);
				if (old != originalBundle->nativePlaceholderNames.end() && old->second == method.name &&
					std::none_of(model.methods.begin(), model.methods.end(),
						[&](const auto& caller) { return HasUnexaminedReference(caller, method.name); }))
					method.name.clear();
			}
		}
	}

	if (bundle != nullptr) {
		std::unordered_map<std::string, std::int32_t> keyToId;
		for (size_t index = 0; index < bundle->sourceFiles.size() && index < localClassModelIndices.size(); ++index) {
			keyToId.insert_or_assign(bundle->sourceFiles[index].key, model.classes[localClassModelIndices[index]].id);
		}
		for (size_t index = 0; index < bundle->formFiles.size() && index < model.forms.size(); ++index) {
			keyToId.insert_or_assign(bundle->formFiles[index].key, model.forms[index].id);
		}

		std::unordered_map<std::string, int> fixedKeyCounters;
		for (size_t index = 0; index < parsedGlobals.size() && index < localGlobalModelIndices.size(); ++index) {
			keyToId.insert_or_assign(BuildBundleItemKey("global", parsedGlobals[index].name, fixedKeyCounters), model.globals[localGlobalModelIndices[index]].id);
		}
		for (size_t index = 0; index < parsedStructs.size() && index < localStructModelIndices.size(); ++index) {
			keyToId.insert_or_assign(BuildBundleItemKey("struct", parsedStructs[index].name, fixedKeyCounters), model.structs[localStructModelIndices[index]].id);
		}
		for (size_t index = 0; index < parsedDlls.size() && index < localDllModelIndices.size(); ++index) {
			keyToId.insert_or_assign(BuildBundleItemKey("dll", parsedDlls[index].name, fixedKeyCounters), model.dlls[localDllModelIndices[index]].id);
		}
		for (size_t index = 0; index < parsedConstants.size() && index < localConstantModelIndices.size(); ++index) {
			keyToId.insert_or_assign(BuildBundleItemKey("constant", parsedConstants[index].name, fixedKeyCounters), model.constants[localConstantModelIndices[index]].id);
		}
		for (size_t index = 0; index < bundle->resources.size(); ++index) {
			keyToId.insert_or_assign(bundle->resources[index].key, model.constants[resourceModelIndices[index]].id);
		}

		for (const auto& folder : bundle->folders) {
			RestoreFolder modelFolder;
			modelFolder.key = folder.key;
			modelFolder.parentKey = folder.parentKey;
			modelFolder.expand = folder.expand;
			modelFolder.name = folder.name;
			for (const auto& childKey : folder.childKeys) {
				if (StartsWith(childKey, "folder:")) {
					std::int32_t value = 0;
					if (TryParseInt32(childKey.substr(std::string("folder:").size()), value)) {
						modelFolder.children.push_back(value);
					}
					continue;
				}
				if (const auto it = keyToId.find(childKey); it != keyToId.end()) {
					modelFolder.children.push_back(it->second);
				}
			}
			model.folders.push_back(std::move(modelFolder));
		}
		model.folderAllocatedKey = bundle->folderAllocatedKey;
		if (model.folderAllocatedKey == 0) {
			for (const auto& folder : model.folders) {
				model.folderAllocatedKey = (std::max)(model.folderAllocatedKey, folder.key);
				model.folderAllocatedKey = (std::max)(model.folderAllocatedKey, folder.parentKey);
			}
		}

		const auto constantOrder = BuildConstantResourceOrder(
			*bundle, localConstantModelIndices, resourceModelIndices, model.constants.size());
		std::vector<RestoreConstant> reorderedConstants;
		reorderedConstants.reserve(model.constants.size());
		for (const size_t index : constantOrder) {
			reorderedConstants.push_back(std::move(model.constants[index]));
		}
		model.constants = std::move(reorderedConstants);
	}

	if (!unresolvedTypeNames.empty()) {
		if (outError != nullptr) {
			*outError = "type_id_resolution_failed: ";
			for (size_t index = 0; index < unresolvedTypeNames.size(); ++index) {
				if (index != 0) {
					*outError += ", ";
				}
				*outError += LocalTextToUtf8(unresolvedTypeNames[index]);
			}
			*outError += missingModuleLibraries;
		}
		return false;
	}

	// 模块自己的私有声明属于其源码，不在此列。
	if (bundle == nullptr || bundle->sourceFileKind != SourceFileKind::EC)
		RemoveUnusedModuleDeclarations(model, optionalModuleIds);
	outModel = std::move(model);
	return true;
}

bool CanReuseNativeBundleSnapshot(const ProjectBundle& bundle)
{
	if (bundle.nativeSourceBytes.empty() || bundle.nativeBundleDigest.empty()) {
		return false;
	}
	// The digest includes the subsystem and forms, so an actual conversion
	// already invalidates reuse; an unchanged form-less GUI is still lossless.
	return ComputeBundleDigest(bundle) == bundle.nativeBundleDigest;
}

struct SectionEmitInfo {
	std::uint32_t key = 0;
	std::string name;
	std::int32_t flags = 0;
	std::vector<std::uint8_t> data;
};

const NativeSectionSnapshot* FindNativeSectionSnapshot(
	const std::vector<NativeSectionSnapshot>& snapshots,
	const std::uint32_t key)
{
	for (const auto& snapshot : snapshots) {
		if (snapshot.key == key) {
			return &snapshot;
		}
	}
	return nullptr;
}

bool AreWindowBindingsEquivalent(const ProjectBundle& left, const ProjectBundle& right)
{
	if (left.windowBindings.size() != right.windowBindings.size()) {
		return false;
	}
	for (size_t index = 0; index < left.windowBindings.size(); ++index) {
		const auto& lhs = left.windowBindings[index];
		const auto& rhs = right.windowBindings[index];
		if (lhs.formName != rhs.formName || lhs.className != rhs.className) {
			return false;
		}
	}
	return true;
}

bool AreFormFilesEquivalent(const ProjectBundle& left, const ProjectBundle& right)
{
	if (left.formFiles.size() != right.formFiles.size()) {
		return false;
	}
	for (size_t index = 0; index < left.formFiles.size(); ++index) {
		const auto& lhs = left.formFiles[index];
		const auto& rhs = right.formFiles[index];
		if (lhs.key != rhs.key ||
			lhs.logicalName != rhs.logicalName ||
			lhs.xmlText != rhs.xmlText) {
			return false;
		}
	}
	return true;
}

bool AreResourcesEquivalent(const ProjectBundle& left, const ProjectBundle& right)
{
	if (left.resources.size() != right.resources.size()) {
		return false;
	}
	for (size_t index = 0; index < left.resources.size(); ++index) {
		const auto& lhs = left.resources[index];
		const auto& rhs = right.resources[index];
		if (lhs.kind != rhs.kind ||
			lhs.key != rhs.key ||
			lhs.logicalName != rhs.logicalName ||
			lhs.comment != rhs.comment ||
			lhs.isPublic != rhs.isPublic ||
			lhs.data != rhs.data) {
			return false;
		}
	}
	return true;
}

bool AreFolderEntriesEquivalent(const BundleFolder& left, const BundleFolder& right)
{
	return left.key == right.key &&
		left.parentKey == right.parentKey &&
		left.expand == right.expand &&
		left.name == right.name &&
		left.childKeys == right.childKeys;
}

bool AreFolderSectionsEquivalent(const ProjectBundle& left, const ProjectBundle& right)
{
	if (left.folderAllocatedKey != right.folderAllocatedKey ||
		left.rootChildKeys != right.rootChildKeys ||
		left.folders.size() != right.folders.size()) {
		return false;
	}
	for (size_t index = 0; index < left.folders.size(); ++index) {
		if (!AreFolderEntriesEquivalent(left.folders[index], right.folders[index])) {
			return false;
		}
	}
	return true;
}

std::vector<const Dependency*> CollectEComDependencies(const ProjectBundle& bundle)
{
	std::vector<const Dependency*> out;
	for (const auto& dependency : bundle.dependencies) {
		if (dependency.kind == DependencyKind::ECom) {
			out.push_back(&dependency);
		}
	}
	return out;
}

std::string GetPersistedDependencyModulePath(const Dependency& dependency)
{
	return !dependency.resolvedPath.empty() ? dependency.resolvedPath : dependency.path;
}

bool AreEComDependenciesEquivalent(const ProjectBundle& left, const ProjectBundle& right)
{
	const auto lhs = CollectEComDependencies(left);
	const auto rhs = CollectEComDependencies(right);
	if (lhs.size() != rhs.size()) {
		return false;
	}
	for (size_t index = 0; index < lhs.size(); ++index) {
		const std::string leftPersistedPath = GetPersistedDependencyModulePath(*lhs[index]);
		const std::string rightPersistedPath = GetPersistedDependencyModulePath(*rhs[index]);
		if (lhs[index]->name != rhs[index]->name ||
			leftPersistedPath != rightPersistedPath ||
			lhs[index]->reExport != rhs[index]->reExport) {
			return false;
		}
	}
	return true;
}

bool CanReuseOriginalEComSection(const ProjectBundle& originalBundle)
{
	for (const auto* dependency : CollectEComDependencies(originalBundle)) {
		if (dependency == nullptr) {
			continue;
		}

		const std::string originalPath = TrimAsciiCopy(dependency->path);
		const std::string persistedPath = TrimAsciiCopy(GetPersistedDependencyModulePath(*dependency));
		if (originalPath.empty() || persistedPath.empty()) {
			continue;
		}
		if (originalPath != persistedPath) {
			return false;
		}
	}
	return true;
}

bool HasPersistedEComPathOverride(const ProjectBundle& bundle)
{
	for (const auto* dependency : CollectEComDependencies(bundle)) {
		if (dependency == nullptr) {
			continue;
		}

		const std::string originalPath = TrimAsciiCopy(dependency->path);
		const std::string persistedPath = TrimAsciiCopy(GetPersistedDependencyModulePath(*dependency));
		if (originalPath.empty() || persistedPath.empty()) {
			continue;
		}
		if (originalPath != persistedPath) {
			return true;
		}
	}
	return false;
}

bool AreProjectConfigEquivalent(const ProjectBundle& left, const ProjectBundle& right)
{
	if (!left.projectNameStored || !right.projectNameStored) {
		return !left.projectNameStored &&
			!right.projectNameStored &&
			left.versionText == right.versionText;
	}
	return left.projectName == right.projectName && left.versionText == right.versionText;
}

bool AreResourceSectionsEquivalent(const ProjectBundle& left, const ProjectBundle& right)
{
	return left.constantText == right.constantText &&
		AreFormFilesEquivalent(left, right) &&
		AreResourcesEquivalent(left, right) &&
		AreWindowBindingsEquivalent(left, right);
}

bool IsStandardSerializedSectionKey(const std::uint32_t key)
{
	return key == kSectionSystemInfo ||
		key == kSectionProjectConfig ||
		key == kSectionResource ||
		key == kSectionCode ||
		key == kSectionLosable ||
		key == kSectionInitEc ||
		key == kSectionEditorInfo ||
		key == kSectionEventIndices ||
		key == kSectionEPackageInfo ||
		key == kSectionClassPublicity ||
		key == kSectionEcDependencies ||
		key == kSectionFolder ||
		key == kSectionProjectConfigEx ||
		key == kSectionConditionalCompilation;
}

bool ParseLengthPrefixedTextArray(
	const std::vector<std::uint8_t>& data,
	std::vector<std::string>& outValues)
{
	outValues.clear();
	size_t offset = 0;
	while (offset < data.size()) {
		if (offset + sizeof(std::int32_t) > data.size()) {
			return false;
		}

		std::int32_t length = 0;
		std::memcpy(&length, data.data() + offset, sizeof(length));
		offset += sizeof(length);
		if (length < 0 || offset + static_cast<size_t>(length) > data.size()) {
			return false;
		}

		outValues.emplace_back(
			reinterpret_cast<const char*>(data.data() + offset),
			static_cast<size_t>(length));
		offset += static_cast<size_t>(length);
	}
	return true;
}

std::vector<std::uint8_t> BuildEPackageInfoSection(
	const RestoreDocumentModel& model,
	const ProjectBundle* originalBundle,
	const NativeSectionSnapshot* originalSection)
{
	std::vector<std::string> currentEntries(model.methods.size());
	if (originalBundle != nullptr && originalSection != nullptr) {
		std::vector<std::string> originalEntries;
		const auto& originalMethodIds = originalBundle->nativeMethodOrder;
		if (ParseLengthPrefixedTextArray(originalSection->data, originalEntries) &&
			originalMethodIds.size() == originalEntries.size()) {
			std::unordered_map<std::int32_t, std::string> entryByMethodId;
			entryByMethodId.reserve(originalEntries.size());
			for (size_t index = 0; index < originalEntries.size(); ++index) {
				entryByMethodId.insert_or_assign(originalMethodIds[index], originalEntries[index]);
			}
			// 易包导入关系属于链接元数据，语义重建后方法 ID 已改变，按所属程序集和名称重绑。
			std::unordered_map<std::string, std::string> entriesByName;
			for (size_t fileIndex = 0; fileIndex < originalBundle->nativeSourceSnapshots.size() &&
				fileIndex < originalBundle->sourceFiles.size(); ++fileIndex) {
				for (const auto& method : originalBundle->nativeSourceSnapshots[fileIndex].methods) {
					const auto entry = entryByMethodId.find(method.id);
					if (entry != entryByMethodId.end()) entriesByName.emplace(
						originalBundle->sourceFiles[fileIndex].logicalName + "::" + method.name, entry->second);
				}
			}
			for (size_t index = 0; index < model.methods.size(); ++index) {
				const auto& method = model.methods[index];
				const auto owner = std::find_if(model.classes.begin(), model.classes.end(),
					[&](const auto& item) { return item.id == method.ownerClass; });
				if (owner == model.classes.end()) continue;
				const auto entry = entriesByName.find(owner->name + "::" + method.name);
				if (entry != entriesByName.end()) currentEntries[index] = entry->second;
			}
		}
	}

	ByteWriter writer;
	for (const auto& entry : currentEntries) {
		writer.WriteDynamicText(entry);
	}
	return writer.TakeBytes();
}

std::vector<std::uint8_t> BuildEventIndicesSection(
	const RestoreDocumentModel& model,
	const ProjectBundle* currentBundle,
	const NativeSectionSnapshot* originalSection)
{
	ByteWriter writer;
	size_t eventCount = 0;
	for (const auto& form : model.forms) {
		for (const auto& element : form.elements) {
			if (element.isMenu) {
				if (element.clickEvent != 0) {
					writer.WriteI32(form.id);
					writer.WriteI32(element.id);
					writer.WriteI32(0);
					writer.WriteI32(element.clickEvent);
					++eventCount;
				}
				continue;
			}

			for (const auto& [eventKey, handlerId] : element.events) {
				writer.WriteI32(form.id);
				writer.WriteI32(element.id);
				writer.WriteI32(eventKey);
				writer.WriteI32(handlerId);
				++eventCount;
			}
		}
	}

	if (eventCount == 0 &&
		currentBundle != nullptr &&
		currentBundle->bundleFormatVersion < 2 &&
		originalSection != nullptr) {
		return originalSection->data;
	}

	return writer.TakeBytes();
}

void WriteInt32ArrayPayload(ByteWriter& writer, const std::vector<std::int32_t>& values)
{
	for (const auto value : values) {
		writer.WriteI32(value);
	}
}

void WriteInt16ArrayPayload(ByteWriter& writer, const std::vector<std::int16_t>& values)
{
	for (const auto value : values) {
		writer.WriteI16(value);
	}
}

void WriteInt32ArrayWithByteSizePrefix(ByteWriter& writer, const std::vector<std::int32_t>& values)
{
	ByteWriter payload;
	WriteInt32ArrayPayload(payload, values);
	writer.WriteDynamicBytes(payload.bytes());
}

void WriteInt16ArrayWithByteSizePrefix(ByteWriter& writer, const std::vector<std::int16_t>& values)
{
	ByteWriter payload;
	WriteInt16ArrayPayload(payload, values);
	writer.WriteDynamicBytes(payload.bytes());
}

void WriteVariableBlockPayload(ByteWriter& writer, const std::vector<RestoreVariable>& variables)
{
	if (variables.empty()) {
		writer.WriteI32(0);
		writer.WriteDynamicBytes({});
		return;
	}

	ByteWriter payload;
	for (const auto& variable : variables) {
		payload.WriteI32(variable.id);
	}

	std::vector<std::int32_t> offsets;
	offsets.reserve(variables.size());
	ByteWriter body;
	for (const auto& variable : variables) {
		offsets.push_back(static_cast<std::int32_t>(body.position()));
		ByteWriter item;
		item.WriteI32(0);
		item.WriteI32(variable.dataType);
		item.WriteI16(variable.attr);
		item.WriteU8(static_cast<std::uint8_t>(variable.arrayBounds.size()));
		for (const auto bound : variable.arrayBounds) {
			item.WriteI32(bound);
		}
		item.WriteStandardText(variable.name);
		item.WriteStandardText(variable.comment);
		const std::int32_t itemLength = static_cast<std::int32_t>(item.position() - sizeof(std::int32_t));
		item.PatchI32(0, itemLength);
		body.WriteBytes(item.bytes());
	}
	for (const auto offset : offsets) {
		payload.WriteI32(offset);
	}
	payload.WriteBytes(body.bytes());

	writer.WriteI32(static_cast<std::int32_t>(variables.size()));
	writer.WriteDynamicBytes(payload.bytes());
}

std::int32_t ComputeDefaultMethodAttr(const ParsedMethodDef& method)
{
	if (method.name == "_启动子程序" ||
		method.name == "_临时子程序" ||
		method.name == "template_DownProgFunc") {
		return 0;
	}
	return 0x30 | (method.isPublic ? 0x8 : 0);
}

template <typename TItem, typename TWriter>
void WriteBlocksWithIdAndMemoryAddress(
	ByteWriter& writer,
	const std::vector<TItem>& items,
	TWriter&& itemWriter)
{
	writer.WriteI32(static_cast<std::int32_t>(items.size() * 8));
	for (const auto& item : items) {
		writer.WriteI32(item.id);
	}
	for (const auto& item : items) {
		writer.WriteI32(item.memoryAddress);
	}
	for (const auto& item : items) {
		itemWriter(writer, item);
	}
}

template <typename TItem, typename TWriter>
void WriteBlocksWithIdAndOffset(
	ByteWriter& writer,
	const std::vector<TItem>& items,
	TWriter&& itemWriter)
{
	writer.WriteI32(static_cast<std::int32_t>(items.size()));
	if (items.empty()) {
		writer.WriteI32(0);
		return;
	}

	std::vector<std::vector<std::uint8_t>> encodedItems;
	encodedItems.reserve(items.size());
	for (const auto& item : items) {
		ByteWriter itemData;
		itemWriter(itemData, item);
		ByteWriter withLength;
		withLength.WriteI32(static_cast<std::int32_t>(itemData.position()));
		withLength.WriteBytes(itemData.bytes());
		encodedItems.push_back(withLength.TakeBytes());
	}

	std::int32_t totalSize = static_cast<std::int32_t>(items.size() * 8);
	std::vector<std::int32_t> offsets;
	offsets.reserve(items.size());
	std::int32_t offset = 0;
	for (const auto& encoded : encodedItems) {
		offsets.push_back(offset);
		offset += static_cast<std::int32_t>(encoded.size());
		totalSize += static_cast<std::int32_t>(encoded.size());
	}

	writer.WriteI32(totalSize);
	for (const auto& item : items) {
		writer.WriteI32(item.id);
	}
	for (const auto itemOffset : offsets) {
		writer.WriteI32(itemOffset);
	}
	for (const auto& encoded : encodedItems) {
		writer.WriteBytes(encoded);
	}
}

void WriteFormElements(ByteWriter& writer, const std::vector<RestoreFormElement>& elements)
{
	WriteBlocksWithIdAndOffset(writer, elements, [](ByteWriter& itemWriter, const RestoreFormElement& element) {
		itemWriter.WriteI32(element.dataType);
		itemWriter.WriteBytes(std::vector<std::uint8_t>(20, 0));
		itemWriter.WriteStandardText(element.name);
		if (element.isMenu) {
			itemWriter.WriteStandardText(std::string());
			itemWriter.WriteI32(element.hotKey);
			itemWriter.WriteI32(element.level);
			std::int32_t showStatus = (element.visible ? 0 : 0x1) | (element.disable ? 0x2 : 0) | (element.selected ? 0x4 : 0);
			itemWriter.WriteI32(showStatus);
			itemWriter.WriteStandardText(element.text);
			// 事件统一写入辅助索引段，避免 IDE 重建子程序后资源段残留旧 ID。
			itemWriter.WriteI32(0);
			itemWriter.WriteBytes(std::vector<std::uint8_t>(16, 0));
			return;
		}

		itemWriter.WriteStandardText(element.comment);
		itemWriter.WriteI32(element.cWndAddress);
		itemWriter.WriteI32(element.left);
		itemWriter.WriteI32(element.top);
		itemWriter.WriteI32(element.width);
		itemWriter.WriteI32(element.height);
		itemWriter.WriteI32(element.unknownBeforeParent);
		itemWriter.WriteI32(element.parent);
		itemWriter.WriteI32(static_cast<std::int32_t>(element.children.size()));
		for (const auto child : element.children) {
			itemWriter.WriteI32(child);
		}
		itemWriter.WriteDynamicBytes(element.cursor);
		itemWriter.WriteStandardText(element.tag);
		itemWriter.WriteI32(element.unknownBeforeVisible);
		std::int32_t showStatus = (element.visible ? 0x1 : 0) | (element.disable ? 0x2 : 0) |
			(element.tabStop ? 0x4 : 0) | (element.locked ? 0x10 : 0);
		itemWriter.WriteI32(showStatus);
		itemWriter.WriteI32(element.tabIndex);
		// 与 IDE 保存格式一致：控件事件只写辅助索引段，资源段事件数为零。
		itemWriter.WriteI32(0);
		itemWriter.WriteBytes(std::vector<std::uint8_t>(20, 0));
		itemWriter.WriteBytes(element.extensionData);
	});
}

void WriteForms(ByteWriter& writer, const std::vector<RestoreForm>& forms)
{
	WriteBlocksWithIdAndMemoryAddress(writer, forms, [](ByteWriter& out, const RestoreForm& form) {
		out.WriteI32(form.unknown1);
		out.WriteI32(form.classId);
		out.WriteDynamicText(form.name);
		out.WriteDynamicText(form.comment);
		WriteFormElements(out, form.elements);
	});
}

void WriteConstants(ByteWriter& writer, const std::vector<RestoreConstant>& constants, std::string* outError)
{
	WriteBlocksWithIdAndOffset(writer, constants, [&](ByteWriter& out, const RestoreConstant& constant) {
		out.WriteI16(constant.attr);
		out.WriteStandardText(constant.name);
		out.WriteStandardText(constant.comment);
		if (constant.pageType == kConstPageImage || constant.pageType == kConstPageSound) {
			out.WriteDynamicBytes(constant.rawData);
			return;
		}

		const std::string valueText = constant.valueText;
		std::string decodedText;
		bool decodedLongText = false;
		if (TryDecodeDumpTextLiteral(valueText, decodedText, decodedLongText)) {
			out.WriteU8(kConstTypeText);
			out.WriteBStr(std::make_optional(decodedText));
			return;
		}
		(void)decodedLongText;
		if (valueText.empty()) {
			out.WriteU8(kConstTypeEmpty);
			return;
		}
		if (StartsWith(valueText, "[") && EndsWith(valueText, "]")) {
			// 与代码中的日期字面量同一语义：按日历严格解析为 OLE 日期值，非法日期直接报错。
			double dateValue = 0.0;
			if (!ParseSourceDateLiteral(valueText, dateValue)) {
				if (outError) *outError = "invalid_date_constant: " + LocalTextToUtf8(constant.name + " = " + valueText);
				return;
			}
			out.WriteU8(kConstTypeDate);
			out.WriteDouble(dateValue);
			return;
		}
		if (StartsWith(valueText, "“") && EndsWith(valueText, "”")) {
			out.WriteU8(kConstTypeText);
			out.WriteBStr(std::make_optional(StripWrappedText(valueText, "“", "”")));
			return;
		}

		if (StartsWith(valueText, "<文本长度:") && EndsWith(valueText, ">")) {
			if (outError) *outError = "long_text_content_missing";
			return;
		}

		double numberValue = 0.0;
		if (TryParseDouble(valueText, numberValue)) {
			out.WriteU8(kConstTypeNumber);
			out.WriteDouble(numberValue);
			return;
		}
		if (const auto boolValue = ParseBoolLiteral(valueText); boolValue.has_value()) {
			out.WriteU8(kConstTypeBool);
			out.WriteI16(*boolValue ? static_cast<std::int16_t>(-1) : static_cast<std::int16_t>(0));
			return;
		}

		out.WriteU8(kConstTypeText);
		out.WriteBStr(std::make_optional(valueText));
	});
	(void)outError;
}

std::uint32_t ComputeChecksum(const std::vector<std::uint8_t>& data)
{
	std::array<std::uint8_t, 4> checksum = {};
	for (size_t i = 0; i < data.size(); ++i) {
		checksum[i & 0x3] ^= data[i];
	}
	return
		(static_cast<std::uint32_t>(checksum[3]) << 24) |
		(static_cast<std::uint32_t>(checksum[2]) << 16) |
		(static_cast<std::uint32_t>(checksum[1]) << 8) |
		static_cast<std::uint32_t>(checksum[0]);
}

std::array<std::uint8_t, 30> EncodeSectionName(const std::uint32_t key, const std::string& name)
{
	std::array<std::uint8_t, 30> encoded = {};
	if (!name.empty()) {
		std::memcpy(encoded.data(), name.data(), (std::min)(encoded.size(), name.size()));
	}
	if (key != kSectionEndOfFile) {
		const auto* keyBytes = reinterpret_cast<const std::uint8_t*>(&key);
		for (size_t i = 0; i < encoded.size(); ++i) {
			encoded[i] ^= keyBytes[(i + 1) % 4];
		}
	}
	return encoded;
}

void WriteSection(
	ByteWriter& writer,
	const std::uint32_t key,
	const std::string& name,
	const std::int32_t flags,
	const std::int32_t index,
	const std::vector<std::uint8_t>& data)
{
	ByteWriter headerInfo;
	headerInfo.WriteU32(key);
	const auto encodedName = EncodeSectionName(key, name);
	headerInfo.WriteRaw(encodedName.data(), encodedName.size());
	headerInfo.WriteI16(0);
	headerInfo.WriteI32(index);
	headerInfo.WriteI32(flags);
	headerInfo.WriteI32(static_cast<std::int32_t>(ComputeChecksum(data)));
	headerInfo.WriteI32(static_cast<std::int32_t>(data.size()));
	for (int i = 0; i < 10; ++i) {
		headerInfo.WriteI32(0);
	}

	writer.WriteU32(kMagicSection);
	writer.WriteU32(ComputeChecksum(headerInfo.bytes()));
	writer.WriteBytes(headerInfo.bytes());
	writer.WriteBytes(data);
}

std::pair<std::int32_t, std::int32_t> ParseVersionPair(const std::string& versionText)
{
	std::int32_t major = 1;
	std::int32_t minor = 0;
	const size_t dotPos = versionText.find('.');
	if (dotPos == std::string::npos) {
		TryParseInt32(versionText, major);
		return { major, minor };
	}
	TryParseInt32(versionText.substr(0, dotPos), major);
	TryParseInt32(versionText.substr(dotPos + 1), minor);
	return { major, minor };
}

std::vector<std::string> BuildSupportLibraryInfoText(const std::vector<RestoreDependencyInfo>& dependencies)
{
	std::vector<std::string> values;
	for (const auto& dependency : dependencies) {
		if (!dependency.isSupportLibrary) {
			continue;
		}
		auto [major, minor] = ParseVersionPair(dependency.versionText);
		values.push_back(
			NormalizeUtf8OrLocalTextToLocal(dependency.fileName) + "\r" +
			NormalizeUtf8OrLocalTextToLocal(dependency.guid) + "\r" +
			std::to_string(major) + "\r" +
			std::to_string(minor) + "\r" +
			NormalizeUtf8OrLocalTextToLocal(dependency.name));
	}
	return values;
}

std::int32_t ComputeStartupMethodId(const RestoreDocumentModel& model)
{
	std::unordered_map<std::int32_t, const RestoreClass*> classById;
	classById.reserve(model.classes.size());
	for (const auto& item : model.classes) {
		classById.emplace(item.id, &item);
	}

	std::int32_t fallbackId = 0;
	for (const auto& method : model.methods) {
		if (method.name != "_启动子程序") {
			continue;
		}
		if (fallbackId == 0) {
			fallbackId = method.id;
		}

		const auto classIt = classById.find(method.ownerClass);
		if (classIt == classById.end() || classIt->second == nullptr) {
			continue;
		}

		const RestoreClass& owner = *classIt->second;
		if (!owner.isHidden && !owner.isPublic && !owner.isFormClass) {
			return method.id;
		}
	}

	return fallbackId;
}

std::int32_t ComputeAllocatedIdNum(const RestoreDocumentModel& model)
{
	std::int32_t maxId = 0xFFFF;
	const auto update = [&](const std::int32_t id) {
		if ((id & epl_system_id::kMaskType) != 0) {
			maxId = (std::max)(maxId, id & epl_system_id::kMaskNum);
		}
	};

	for (const auto& item : model.classes) {
		update(item.id);
		for (const auto& variable : item.vars) {
			update(variable.id);
		}
	}
	for (const auto& item : model.methods) {
		update(item.id);
		for (const auto& variable : item.params) {
			update(variable.id);
		}
		for (const auto& variable : item.locals) {
			update(variable.id);
		}
	}
	for (const auto& item : model.globals) {
		update(item.id);
	}
	for (const auto& item : model.structs) {
		update(item.id);
		for (const auto& member : item.members) {
			update(member.id);
		}
	}
	for (const auto& item : model.dlls) {
		update(item.id);
		for (const auto& param : item.params) {
			update(param.id);
		}
	}
	for (const auto& item : model.constants) {
		update(item.id);
	}
	for (const auto& item : model.forms) {
		update(item.id);
		for (const auto& element : item.elements) {
			update(element.id);
		}
	}
	return maxId;
}

std::vector<std::uint8_t> BuildSystemInfoSection(const RestoreDocumentModel& model)
{
	// 语义序列化生成带编辑信息的源码；不能沿用编译后 EC 的文件种类。
	// 仍保留 projectType（如模块 1000）、版本和其它元数据。未修改快照不走此路径。
	ProjectSystemInfo sourceInfo = model.systemInfo;
	sourceInfo.fileType = kEditableSourceFileType;
	return EncodeProjectSystemInfo(sourceInfo);
}

std::vector<std::uint8_t> BuildProjectConfigSection(const RestoreDocumentModel& model)
{
	const auto [major, minor] = ParseVersionPair(model.versionText);
	ByteWriter writer;
	writer.WriteDynamicText(model.projectName);
	writer.WriteDynamicText(std::string());
	writer.WriteDynamicText(std::string());
	writer.WriteDynamicText(std::string());
	writer.WriteDynamicText(std::string());
	writer.WriteDynamicText(std::string());
	writer.WriteDynamicText(std::string());
	writer.WriteDynamicText(std::string());
	writer.WriteDynamicText(std::string());
	writer.WriteDynamicText(std::string());
	writer.WriteI32(major);
	writer.WriteI32(minor);
	writer.WriteI32(0);
	writer.WriteI32(0);
	writer.WriteI32(0);
	writer.WriteRaw(std::vector<std::uint8_t>(20, 0).data(), 20);
	writer.WriteI32(0);
	writer.WriteI32(0);
	return writer.TakeBytes();
}

std::vector<std::uint8_t> BuildCodeSection(
	const RestoreDocumentModel& model,
	const BundleNativeProgramHeaderSnapshot* nativeProgramHeader)
{
	ByteWriter writer;
	const std::vector<std::string> supportLibraryInfo = BuildSupportLibraryInfoText(model.dependencies);
	const bool canReuseNativeProgramHeader =
		nativeProgramHeader != nullptr &&
		nativeProgramHeader->supportLibraryInfo == supportLibraryInfo;
	const std::int32_t allocatedIdNum = ComputeAllocatedIdNum(model);
	const std::int32_t startupMethodId = ComputeStartupMethodId(model);

	writer.WriteI32(canReuseNativeProgramHeader
		? (std::max)(allocatedIdNum, nativeProgramHeader->versionFlag1)
		: allocatedIdNum);
	writer.WriteI32(canReuseNativeProgramHeader
		? nativeProgramHeader->unk1
		: kProgramHeaderUnk1);

	if (canReuseNativeProgramHeader) {
		writer.WriteDynamicBytes(nativeProgramHeader->unk2_1);
		writer.WriteDynamicBytes(nativeProgramHeader->unk2_2);
		writer.WriteDynamicBytes(nativeProgramHeader->unk2_3);
	}
	else {
		const size_t supportCount = std::count_if(
			model.dependencies.begin(),
			model.dependencies.end(),
			[](const RestoreDependencyInfo& item) { return item.isSupportLibrary; });
		std::vector<std::int32_t> minCmd(static_cast<size_t>(supportCount), 0);
		std::vector<std::int16_t> minType(static_cast<size_t>(supportCount), 0);
		std::vector<std::int16_t> minConst(static_cast<size_t>(supportCount), 0);
		WriteInt32ArrayWithByteSizePrefix(writer, minCmd);
		WriteInt16ArrayWithByteSizePrefix(writer, minType);
		WriteInt16ArrayWithByteSizePrefix(writer, minConst);
	}
	writer.WriteTextArray(supportLibraryInfo);
	writer.WriteI32(canReuseNativeProgramHeader ? nativeProgramHeader->flag1 : 0);
	// 启动入口引用必须指向本次语义重建分配的方法 ID。
	writer.WriteI32(startupMethodId);
	if (canReuseNativeProgramHeader && (nativeProgramHeader->flag1 & 0x1) != 0) {
		writer.WriteBytes(nativeProgramHeader->unk3Op);
	}
	writer.WriteDynamicBytes(nativeProgramHeader != nullptr ? nativeProgramHeader->icon : std::vector<std::uint8_t>{});
	writer.WriteDynamicText(canReuseNativeProgramHeader ? nativeProgramHeader->debugCommandLine : std::string());

	WriteBlocksWithIdAndMemoryAddress(writer, model.classes, [](ByteWriter& out, const RestoreClass& item) {
		out.WriteI32(item.formId);
		out.WriteI32(item.baseClass);
		out.WriteDynamicText(item.name);
		out.WriteDynamicText(item.comment);
		out.WriteI32(static_cast<std::int32_t>(item.functionIds.size() * 4));
		for (const auto functionId : item.functionIds) {
			out.WriteI32(functionId);
		}
		WriteVariableBlockPayload(out, item.vars);
	});

	WriteBlocksWithIdAndMemoryAddress(writer, model.methods, [](ByteWriter& out, const RestoreMethod& item) {
		out.WriteI32(item.ownerClass);
		out.WriteI32(item.attr);
		out.WriteI32(item.returnType);
		out.WriteDynamicText(item.name);
		out.WriteDynamicText(item.comment);
		WriteVariableBlockPayload(out, item.locals);
		WriteVariableBlockPayload(out, item.params);
		out.WriteDynamicBytes(item.lineOffset);
		out.WriteDynamicBytes(item.blockOffset);
		out.WriteDynamicBytes(item.methodReference);
		out.WriteDynamicBytes(item.variableReference);
		out.WriteDynamicBytes(item.constantReference);
		out.WriteDynamicBytes(item.expressionData);
	});

	WriteVariableBlockPayload(writer, model.globals);

	WriteBlocksWithIdAndMemoryAddress(writer, model.structs, [](ByteWriter& out, const RestoreStruct& item) {
		out.WriteI32(item.attr);
		out.WriteDynamicText(item.name);
		out.WriteDynamicText(item.comment);
		WriteVariableBlockPayload(out, item.members);
	});

	WriteBlocksWithIdAndMemoryAddress(writer, model.dlls, [](ByteWriter& out, const RestoreDll& item) {
		out.WriteI32(item.attr);
		out.WriteI32(item.returnType);
		out.WriteDynamicText(item.name);
		out.WriteDynamicText(item.comment);
		out.WriteDynamicText(item.fileName);
		out.WriteDynamicText(item.commandName);
		WriteVariableBlockPayload(out, item.params);
	});

	writer.WriteBytes(std::vector<std::uint8_t>(40, 0));
	return writer.TakeBytes();
}

std::vector<std::uint8_t> BuildResourceSection(const RestoreDocumentModel& model, std::string* outError)
{
	ByteWriter writer;
	WriteForms(writer, model.forms);
	WriteConstants(writer, model.constants, outError);
	writer.WriteI32(0);
	return writer.TakeBytes();
}

std::vector<std::uint8_t> BuildClassPublicitySection(const RestoreDocumentModel& model)
{
	ByteWriter writer;
	for (const auto& item : model.classes) {
		std::int32_t flags = 0;
		if (item.isPublic) {
			flags |= 0x1;
		}
		if (item.isHidden) {
			flags |= 0x2;
		}
		if (flags == 0) {
			continue;
		}
		writer.WriteI32(item.id);
		writer.WriteI32(flags);
	}
	return writer.TakeBytes();
}

std::vector<std::uint8_t> BuildFolderSection(const RestoreDocumentModel& model)
{
	ByteWriter writer;
	writer.WriteI32(model.folderAllocatedKey);
	for (const auto& folder : model.folders) {
		writer.WriteI32(folder.expand ? 1 : 0);
		writer.WriteI32(folder.key);
		writer.WriteI32(folder.parentKey);
		writer.WriteDynamicText(folder.name);
		writer.WriteI32(static_cast<std::int32_t>(folder.children.size() * sizeof(std::int32_t)));
		for (const auto child : folder.children) {
			writer.WriteI32(child);
		}
	}
	return writer.TakeBytes();
}

std::vector<std::uint8_t> BuildLosableSection()
{
	ByteWriter writer;
	writer.WriteDynamicText(std::string());
	writer.WriteI32(0);
	writer.WriteI32(0);
	writer.WriteBytes(std::vector<std::uint8_t>(16, 0));
	writer.WriteI32(-1);
	return writer.TakeBytes();
}

std::vector<std::uint8_t> BuildEcDependenciesSection(const RestoreDocumentModel& model)
{
	ByteWriter writer;
	std::vector<const RestoreDependencyInfo*> ecomDependencies;
	for (const auto& dependency : model.dependencies) {
		if (!dependency.isSupportLibrary) {
			ecomDependencies.push_back(&dependency);
		}
	}
	if (ecomDependencies.empty()) {
		return {};
	}

	writer.WriteI32(static_cast<std::int32_t>(ecomDependencies.size()));
	for (const auto* dependency : ecomDependencies) {
		writer.WriteI32(2);

		std::int64_t fileTime = 0;
		std::int32_t fileSize = 0;
		const DependencyModulePathSelection persistedModulePath = SelectPersistedDependencyModulePath(*dependency);
		const std::string statsPath = persistedModulePath.pathText;
		// 没有找到任何文件时只能保留原记录，不能把原大小、时间覆盖为零。
		if (dependency->originalFileStamp && (dependency->keepOriginalModulePath ||
			(!persistedModulePath.pathIsUtf8 && statsPath == dependency->path))) {
			fileSize = dependency->originalFileStamp->size;
			fileTime = dependency->originalFileStamp->time;
		}
		else if (!statsPath.empty()) {
			const std::filesystem::path path =
				persistedModulePath.pathIsUtf8
					? Utf8PathToPath(statsPath)
					: std::filesystem::path(statsPath);
			WIN32_FILE_ATTRIBUTE_DATA attributes{};
			if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &attributes) &&
				(attributes.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
				fileSize = static_cast<std::int32_t>(attributes.nFileSizeLow);
				fileTime = static_cast<std::int64_t>(
					(static_cast<std::uint64_t>(attributes.ftLastWriteTime.dwHighDateTime) << 32) |
					attributes.ftLastWriteTime.dwLowDateTime);
			}
		}
		writer.WriteI32(fileSize);
		writer.WriteI64(fileTime);
		writer.WriteI32(dependency->reExport ? 1 : 0);
		writer.WriteDynamicText(NormalizeUtf8OrLocalTextToLocal(dependency->name));
		writer.WriteDynamicText(persistedModulePath.pathIsUtf8
			? Utf8ToLocalText(persistedModulePath.pathText)
			: NormalizeUtf8OrLocalTextToLocal(persistedModulePath.pathText));
		std::vector<std::int32_t> starts;
		std::vector<std::int32_t> counts;
		starts.reserve(dependency->definedIds.size());
		counts.reserve(dependency->definedIds.size());
		for (const auto& range : dependency->definedIds) {
			if (range.count <= 0) {
				continue;
			}
			starts.push_back(range.start);
			counts.push_back(range.count);
		}
		WriteInt32ArrayWithByteSizePrefix(writer, starts);
		WriteInt32ArrayWithByteSizePrefix(writer, counts);
	}
	return writer.TakeBytes();
}

std::vector<std::uint8_t> BuildInitEcSection()
{
	// 存在易模块依赖时，原生工程通常会携带一个极小的初始模块段。
	// 即使易模块记录段发生重建，也不能把该段直接省掉，否则 IDE/编译期
	// 可能出现模块关联异常。
	return std::vector<std::uint8_t>(6, 0);
}

std::vector<std::uint8_t> BuildMinimalEditorInfoSection(
	const RestoreDocumentModel& model,
	const ProjectBundle* currentBundle)
{
	struct EditorClassTab {
		std::int32_t classId = 0;
		std::int16_t elemId = 0;
		std::int32_t offset = 0;
		std::uint8_t column = 0;
		std::int32_t selectionStart = 0;
		std::int32_t selectionCurrent = 0;
	};

	struct EditorPureTableTab {
		std::uint8_t typeId = 0;
		std::int32_t offset = 0;
		std::uint8_t column = 0;
		std::int32_t selectionStart = 0;
		std::int32_t selectionCurrent = 0;
	};

	std::vector<std::vector<std::uint8_t>> tabs;
	std::unordered_set<std::int32_t> usedClassIds;

	const auto addClassTab = [&](const RestoreClass& item) {
		EditorClassTab tab;
		tab.classId = item.id;
		tab.elemId = item.functionIds.empty() ? static_cast<std::int16_t>(-1) : 0;
		ByteWriter tabWriter;
		tabWriter.WriteU8(1);
		tabWriter.WriteI32(tab.classId);
		tabWriter.WriteI16(tab.elemId);
		tabWriter.WriteI32(tab.offset | static_cast<std::int32_t>(0x80000000u));
		tabWriter.WriteU8(tab.column);
		tabWriter.WriteI32(tab.selectionStart);
		tabWriter.WriteI32(tab.selectionCurrent);
		tabs.push_back(tabWriter.TakeBytes());
		usedClassIds.insert(item.id);
	};

	const auto addPureTableTab = [&](const std::uint8_t typeId, const bool enabled) {
		if (!enabled) {
			return;
		}
		ByteWriter tabWriter;
		tabWriter.WriteU8(typeId);
		tabWriter.WriteI32(static_cast<std::int32_t>(0x80000000u));
		tabWriter.WriteU8(0);
		tabWriter.WriteI32(0);
		tabWriter.WriteI32(0);
		tabs.push_back(tabWriter.TakeBytes());
	};

	if (currentBundle != nullptr && !currentBundle->sourceFiles.empty()) {
		for (const auto& sourceFile : currentBundle->sourceFiles) {
			const std::string normalizedSourceName = TypeResolver::NormalizeTypeName(sourceFile.logicalName);
			if (normalizedSourceName.empty()) {
				continue;
			}
			for (const auto& item : model.classes) {
				if (usedClassIds.contains(item.id) ||
					TypeResolver::NormalizeTypeName(item.name) != normalizedSourceName) {
					continue;
				}
				addClassTab(item);
				break;
			}
		}
	}

	if (tabs.empty()) {
		for (const auto& item : model.classes) {
			if (item.id == 0 || usedClassIds.contains(item.id)) {
				continue;
			}
			addClassTab(item);
			break;
		}
	}

	addPureTableTab(2, !model.structs.empty());
	addPureTableTab(3, !model.globals.empty());
	addPureTableTab(4, !model.dlls.empty());
	addPureTableTab(6, !model.constants.empty());

	// 只有窗口的模板也必须有可打开的编辑页，避免 IDE 将工程视为未就绪。
	if (tabs.empty() && !model.forms.empty()) {
		const auto& form = model.forms.front();
		ByteWriter tabWriter;
		tabWriter.WriteU8(5);
		tabWriter.WriteI32(form.id);
		tabWriter.WriteI32(form.elements.empty() ? 0 : form.elements.front().id);
		tabs.push_back(tabWriter.TakeBytes());
	}

	ByteWriter writer;
	if (tabs.empty()) {
		writer.WriteI32(-1);
		return writer.TakeBytes();
	}

	writer.WriteI32(static_cast<std::int32_t>(tabs.size() - 1));
	for (const auto& tab : tabs) {
		writer.WriteDynamicBytes(tab);
	}
	return writer.TakeBytes();
}

const RestoreDependencyInfo* FindOwningDependencyForTopLevelId(
	const std::vector<RestoreDependencyInfo>& dependencies,
	const std::int32_t itemId)
{
	const auto normalizeRangeType = [](const std::int32_t typeMask) {
		if (typeMask == epl_system_id::kTypeClass ||
			typeMask == epl_system_id::kTypeStaticClass ||
			typeMask == epl_system_id::kTypeFormClass) {
			return epl_system_id::kTypeClass;
		}
		return typeMask;
	};

	const std::int32_t itemType = normalizeRangeType(epl_system_id::GetType(itemId));
	const std::int32_t itemNum = itemId & epl_system_id::kMaskNum;
	for (const auto& dependency : dependencies) {
		if (dependency.isSupportLibrary) {
			continue;
		}
		for (const auto& range : dependency.definedIds) {
			if (range.count <= 0 ||
				normalizeRangeType(epl_system_id::GetType(range.start)) != itemType) {
				continue;
			}
			const std::int32_t startNum = range.start & epl_system_id::kMaskNum;
			const std::int32_t endNum = startNum + range.count - 1;
			if (itemNum >= startNum && itemNum <= endNum) {
				return &dependency;
			}
		}
	}
	return nullptr;
}

std::vector<RestoreClass> ReorderClassesForEmit(
	std::vector<RestoreClass> items,
	const std::vector<RestoreDependencyInfo>& dependencies,
	const ProjectBundle* currentBundle)
{
	(void)dependencies;
	std::vector<RestoreClass> ordered;
	ordered.reserve(items.size());
	std::vector<bool> used(items.size(), false);
	std::unordered_set<std::int32_t> localClassIds;
	std::vector<std::pair<std::int32_t, std::string>> localClassTargets;

	const auto appendIndex = [&](const size_t index) {
		if (index >= items.size() || used[index]) {
			return;
		}
		used[index] = true;
		ordered.push_back(std::move(items[index]));
	};

	const auto isLocalClass = [&](const RestoreClass& item) {
		if (item.name == "__HIDDEN_TEMP_MOD__") {
			return false;
		}
		return localClassIds.contains(item.id);
	};

	if (currentBundle != nullptr) {
		for (size_t index = 0; index < currentBundle->sourceFiles.size(); ++index) {
			const auto& sourceFile = currentBundle->sourceFiles[index];
			const std::int32_t classId =
				index < currentBundle->nativeSourceSnapshots.size()
					? currentBundle->nativeSourceSnapshots[index].classId
					: 0;
			if (classId != 0) {
				localClassIds.insert(classId);
			}
			localClassTargets.emplace_back(classId, TypeResolver::NormalizeTypeName(sourceFile.logicalName));
		}
	}

	for (const auto& [targetId, normalizedName] : localClassTargets) {
		for (size_t index = 0; index < items.size(); ++index) {
			if (used[index]) {
				continue;
			}
			if (targetId != 0) {
				if (items[index].id == targetId) {
					appendIndex(index);
					break;
				}
				continue;
			}
			if (normalizedName.empty()) {
				continue;
			}
			if (TypeResolver::NormalizeTypeName(items[index].name) == normalizedName) {
				appendIndex(index);
				break;
			}
		}
	}

	for (size_t index = 0; index < items.size(); ++index) {
		if (!used[index] && isLocalClass(items[index])) {
			appendIndex(index);
		}
	}

	for (size_t index = 0; index < items.size();) {
		if (used[index] || isLocalClass(items[index])) {
			++index;
			continue;
		}

		const bool startsWithHiddenTemp = items[index].name == "__HIDDEN_TEMP_MOD__";
		const size_t hiddenTempIndex = startsWithHiddenTemp ? index : static_cast<size_t>(-1);
		if (startsWithHiddenTemp) {
			++index;
		}

		std::vector<size_t> dependencyClassIndices;
		while (index < items.size() &&
			!used[index] &&
			!isLocalClass(items[index]) &&
			items[index].name != "__HIDDEN_TEMP_MOD__") {
			dependencyClassIndices.push_back(index);
			++index;
		}

		for (const auto classIndex : dependencyClassIndices) {
			appendIndex(classIndex);
		}
		if (hiddenTempIndex != static_cast<size_t>(-1)) {
			appendIndex(hiddenTempIndex);
		}
		if (dependencyClassIndices.empty() && hiddenTempIndex == static_cast<size_t>(-1)) {
			++index;
		}
	}

	for (size_t index = 0; index < items.size(); ++index) {
		if (!used[index]) {
			appendIndex(index);
		}
	}

	return ordered;
}

template <typename TItem>
std::vector<TItem> ReorderTopLevelItemsLocalFirst(
	std::vector<TItem> items,
	const std::vector<RestoreDependencyInfo>& dependencies)
{
	std::vector<TItem> ordered;
	ordered.reserve(items.size());
	std::vector<bool> used(items.size(), false);

	const auto appendIndex = [&](const size_t index) {
		if (index >= items.size() || used[index]) {
			return;
		}
		used[index] = true;
		ordered.push_back(std::move(items[index]));
	};

	for (size_t index = 0; index < items.size(); ++index) {
		if (FindOwningDependencyForTopLevelId(dependencies, items[index].id) == nullptr) {
			appendIndex(index);
		}
	}

	for (const auto& dependency : dependencies) {
		if (dependency.isSupportLibrary) {
			continue;
		}
		for (size_t index = 0; index < items.size(); ++index) {
			if (FindOwningDependencyForTopLevelId(dependencies, items[index].id) == &dependency) {
				appendIndex(index);
			}
		}
	}

	for (size_t index = 0; index < items.size(); ++index) {
		appendIndex(index);
	}

	return ordered;
}

// 模块导入按原生声明表的位置绑定，不能将仍存在的声明按本地/外部重新分组。
// 这里只保留身份顺序，声明内容及方法体仍来自本次语义重建；新增项稳定追加。
template <typename TItem>
void PreserveNativeDeclarationOrder(std::vector<TItem>& items, const std::vector<std::int32_t>& ids)
{
	std::unordered_map<std::int32_t, size_t> ranks;
	for (size_t index = 0; index < ids.size(); ++index) ranks.emplace(ids[index], index);
	const auto rank = [&](const TItem& item) {
		const auto it = ranks.find(item.id);
		return it == ranks.end() ? ids.size() : it->second;
	};
	std::stable_sort(items.begin(), items.end(), [&](const TItem& lhs, const TItem& rhs) {
		return rank(lhs) < rank(rhs);
	});
}

bool SerializeToModuleBytes(
	const RestoreDocumentModel& model,
	std::vector<std::uint8_t>& outBytes,
	std::string* outError,
	const ProjectBundle* currentBundle = nullptr,
	const ProjectBundle* originalBundle = nullptr,
	const std::vector<NativeSectionSnapshot>* originalSections = nullptr)
{
	if (outError != nullptr) {
		outError->clear();
	}

	RestoreDocumentModel emitModel = model;
	if (originalBundle != nullptr) {
		PreserveNativeDeclarationOrder(emitModel.classes, originalBundle->nativeClassOrder);
		PreserveNativeDeclarationOrder(emitModel.methods, originalBundle->nativeMethodOrder);
		PreserveNativeDeclarationOrder(emitModel.structs, originalBundle->nativeStructOrder);
		PreserveNativeDeclarationOrder(emitModel.dlls, originalBundle->nativeDllOrder);
	}
	else {
		emitModel.classes = ReorderClassesForEmit(std::move(emitModel.classes), emitModel.dependencies, currentBundle);
		emitModel.structs = ReorderTopLevelItemsLocalFirst(std::move(emitModel.structs), emitModel.dependencies);
		emitModel.dlls = ReorderTopLevelItemsLocalFirst(std::move(emitModel.dlls), emitModel.dependencies);
	}
	emitModel.globals = ReorderTopLevelItemsLocalFirst(std::move(emitModel.globals), emitModel.dependencies);

	std::string resourceError;
	const std::vector<std::uint8_t> resourceBytes = BuildResourceSection(emitModel, &resourceError);
	if (!resourceError.empty()) {
		if (outError != nullptr) {
			*outError = resourceError;
		}
		return false;
	}

	const std::vector<std::uint8_t> systemBytes = BuildSystemInfoSection(emitModel);
	const std::vector<std::uint8_t> projectConfigBytes = BuildProjectConfigSection(emitModel);
	const BundleNativeProgramHeaderSnapshot* nativeProgramHeader =
		currentBundle != nullptr && currentBundle->nativeProgramHeader.has_value()
		? &(*currentBundle->nativeProgramHeader)
		: nullptr;
	const std::vector<std::uint8_t> codeBytes = BuildCodeSection(emitModel, nativeProgramHeader);
	const auto* originalEventIndicesSection =
		originalSections != nullptr ? FindNativeSectionSnapshot(*originalSections, kSectionEventIndices) : nullptr;
	const std::vector<std::uint8_t> eventIndicesBytes =
		BuildEventIndicesSection(emitModel, currentBundle, originalEventIndicesSection);
	const auto* originalEditorInfoSection =
		originalSections != nullptr ? FindNativeSectionSnapshot(*originalSections, kSectionEditorInfo) : nullptr;
	const std::vector<std::uint8_t> editorInfoBytes = BuildMinimalEditorInfoSection(emitModel, currentBundle);
	const auto* originalEPackageInfoSection =
		originalSections != nullptr ? FindNativeSectionSnapshot(*originalSections, kSectionEPackageInfo) : nullptr;
	const std::vector<std::uint8_t> epackageInfoBytes =
		BuildEPackageInfoSection(emitModel, originalBundle, originalEPackageInfoSection);
	const std::vector<std::uint8_t> ecomBytes = BuildEcDependenciesSection(emitModel);
	const std::vector<std::uint8_t> initEcBytes = BuildInitEcSection();
	const std::vector<std::uint8_t> publicityBytes = BuildClassPublicitySection(emitModel);
	const std::vector<std::uint8_t> folderBytes = BuildFolderSection(emitModel);
	const std::vector<std::uint8_t> losableBytes = BuildLosableSection();

	const auto* originalSystemSection =
		originalSections != nullptr ? FindNativeSectionSnapshot(*originalSections, kSectionSystemInfo) : nullptr;
	const auto* originalProjectConfigSection =
		originalSections != nullptr ? FindNativeSectionSnapshot(*originalSections, kSectionProjectConfig) : nullptr;
	const auto* originalResourceSection =
		originalSections != nullptr ? FindNativeSectionSnapshot(*originalSections, kSectionResource) : nullptr;
	const auto* originalCodeSection =
		originalSections != nullptr ? FindNativeSectionSnapshot(*originalSections, kSectionCode) : nullptr;
	const auto* originalInitEcSection =
		originalSections != nullptr ? FindNativeSectionSnapshot(*originalSections, kSectionInitEc) : nullptr;
	const auto* originalEComSection =
		originalSections != nullptr ? FindNativeSectionSnapshot(*originalSections, kSectionEcDependencies) : nullptr;
	const auto* originalClassPublicitySection =
		originalSections != nullptr ? FindNativeSectionSnapshot(*originalSections, kSectionClassPublicity) : nullptr;
	const auto* originalFolderSection =
		originalSections != nullptr ? FindNativeSectionSnapshot(*originalSections, kSectionFolder) : nullptr;
	const auto* originalLosableSection =
		originalSections != nullptr ? FindNativeSectionSnapshot(*originalSections, kSectionLosable) : nullptr;
	const bool reuseProjectConfigSection =
		currentBundle != nullptr &&
		originalBundle != nullptr &&
		originalProjectConfigSection != nullptr &&
		AreProjectConfigEquivalent(*currentBundle, *originalBundle);
	const bool reuseResourceSection =
		currentBundle != nullptr &&
		originalBundle != nullptr &&
		originalResourceSection != nullptr &&
		AreResourceSectionsEquivalent(*currentBundle, *originalBundle);
	const bool reuseEComSection =
		currentBundle != nullptr &&
		originalBundle != nullptr &&
		originalEComSection != nullptr &&
		AreEComDependenciesEquivalent(*currentBundle, *originalBundle) &&
		CanReuseOriginalEComSection(*originalBundle);
	const bool reuseFolderSection =
		currentBundle != nullptr &&
		originalBundle != nullptr &&
		originalFolderSection != nullptr &&
		AreFolderSectionsEquivalent(*currentBundle, *originalBundle);

	std::unordered_map<std::uint32_t, SectionEmitInfo> sectionsToEmit;
	const auto addBuiltSection =
		[&sectionsToEmit](const std::uint32_t key,
			const char* defaultName,
			const std::int32_t defaultFlags,
			const NativeSectionSnapshot* originalSection,
			std::vector<std::uint8_t> data) {
			SectionEmitInfo info;
			info.key = key;
			info.name = originalSection != nullptr ? originalSection->name : std::string(defaultName);
			info.flags = originalSection != nullptr ? originalSection->flags : defaultFlags;
			info.data = std::move(data);
			sectionsToEmit.insert_or_assign(key, std::move(info));
		};
	const auto addRawSection = [&sectionsToEmit](const NativeSectionSnapshot& snapshot) {
		SectionEmitInfo info;
		info.key = snapshot.key;
		info.name = snapshot.name;
		info.flags = snapshot.flags;
		info.data = snapshot.data;
		sectionsToEmit.insert_or_assign(snapshot.key, std::move(info));
	};

	addBuiltSection(kSectionSystemInfo, "系统信息段", 0, originalSystemSection, systemBytes);

	if (reuseProjectConfigSection) {
		addRawSection(*originalProjectConfigSection);
	}
	else {
		addBuiltSection(kSectionProjectConfig, "用户信息段", 1, originalProjectConfigSection, projectConfigBytes);
	}

	if (reuseResourceSection) {
		addRawSection(*originalResourceSection);
	}
	else {
		addBuiltSection(kSectionResource, "程序资源段", 0, originalResourceSection, resourceBytes);
	}

	addBuiltSection(kSectionCode, "程序段", 0, originalCodeSection, codeBytes);

	if (originalInitEcSection != nullptr) {
		addRawSection(*originalInitEcSection);
	}
	else if (!ecomBytes.empty()) {
		addBuiltSection(kSectionInitEc, "初始模块段", 0, nullptr, initEcBytes);
	}

	if (!editorInfoBytes.empty()) {
		addBuiltSection(kSectionEditorInfo, "编辑信息段2", 1, originalEditorInfoSection, editorInfoBytes);
	}

	if (reuseResourceSection && originalEventIndicesSection != nullptr) {
		addRawSection(*originalEventIndicesSection);
	}
	else if (!eventIndicesBytes.empty()) {
		addBuiltSection(kSectionEventIndices, "辅助信息段1", 1, originalEventIndicesSection, eventIndicesBytes);
	}

	if (originalEPackageInfoSection != nullptr) {
		addBuiltSection(kSectionEPackageInfo, "易包信息段1", 1, originalEPackageInfoSection, epackageInfoBytes);
	}

	if (reuseEComSection) {
		addRawSection(*originalEComSection);
	}
	else if (!ecomBytes.empty()) {
		addBuiltSection(kSectionEcDependencies, "易模块记录段", 0, originalEComSection, ecomBytes);
	}

	if (!publicityBytes.empty()) {
		addBuiltSection(kSectionClassPublicity, "辅助信息段2", 1, originalClassPublicitySection, publicityBytes);
	}
	if (folderBytes.size() > sizeof(std::int32_t)) {
		if (reuseFolderSection) {
			addRawSection(*originalFolderSection);
		}
		else {
			addBuiltSection(kSectionFolder, "编辑过滤器信息段", 1, originalFolderSection, folderBytes);
		}
	}
	if (originalLosableSection != nullptr) {
		addRawSection(*originalLosableSection);
	}
	else {
		addBuiltSection(kSectionLosable, "可丢失程序段", 1, nullptr, losableBytes);
	}

	if (originalSections != nullptr) {
		for (const auto& snapshot : *originalSections) {
			if (snapshot.key == kSectionEndOfFile || sectionsToEmit.contains(snapshot.key)) {
				continue;
			}
			if (snapshot.key == kSectionInitEc ||
				snapshot.key == kSectionProjectConfigEx ||
				snapshot.key == kSectionConditionalCompilation ||
				!IsStandardSerializedSectionKey(snapshot.key)) {
				addRawSection(snapshot);
			}
		}
	}

	constexpr std::array<std::uint32_t, 14> kDefaultSectionOrder = {
		kSectionSystemInfo,
		kSectionProjectConfig,
		kSectionResource,
		kSectionCode,
		kSectionInitEc,
		kSectionEditorInfo,
		kSectionEventIndices,
		kSectionEPackageInfo,
		kSectionEcDependencies,
		kSectionClassPublicity,
		kSectionFolder,
		kSectionProjectConfigEx,
		kSectionConditionalCompilation,
		kSectionLosable,
	};

	std::vector<std::uint32_t> sectionOrder;
	std::unordered_set<std::uint32_t> orderedKeys;
	if (originalSections != nullptr && !originalSections->empty()) {
		for (const auto& snapshot : *originalSections) {
			if (!sectionsToEmit.contains(snapshot.key)) {
				continue;
			}
			if (orderedKeys.insert(snapshot.key).second) {
				sectionOrder.push_back(snapshot.key);
			}
		}

		const auto defaultIndexOf = [&kDefaultSectionOrder](const std::uint32_t key) -> size_t {
			for (size_t index = 0; index < kDefaultSectionOrder.size(); ++index) {
				if (kDefaultSectionOrder[index] == key) {
					return index;
				}
			}
			return static_cast<size_t>(-1);
		};

		for (const auto key : kDefaultSectionOrder) {
			if (!sectionsToEmit.contains(key) || orderedKeys.contains(key)) {
				continue;
			}

			size_t insertPos = sectionOrder.size();
			const size_t currentOrderIndex = defaultIndexOf(key);
			bool foundPosition = false;

			for (size_t probe = currentOrderIndex; probe > 0; --probe) {
				const auto previousKey = kDefaultSectionOrder[probe - 1];
				const auto it = std::find(sectionOrder.begin(), sectionOrder.end(), previousKey);
				if (it != sectionOrder.end()) {
					insertPos = static_cast<size_t>(std::distance(sectionOrder.begin(), it)) + 1;
					foundPosition = true;
					break;
				}
			}
			if (!foundPosition) {
				for (size_t probe = currentOrderIndex + 1; probe < kDefaultSectionOrder.size(); ++probe) {
					const auto nextKey = kDefaultSectionOrder[probe];
					const auto it = std::find(sectionOrder.begin(), sectionOrder.end(), nextKey);
					if (it != sectionOrder.end()) {
						insertPos = static_cast<size_t>(std::distance(sectionOrder.begin(), it));
						foundPosition = true;
						break;
					}
				}
			}

			sectionOrder.insert(sectionOrder.begin() + static_cast<std::ptrdiff_t>(insertPos), key);
			orderedKeys.insert(key);
		}
	}
	else {
		for (const auto key : kDefaultSectionOrder) {
			if (sectionsToEmit.contains(key)) {
				sectionOrder.push_back(key);
				orderedKeys.insert(key);
			}
		}
	}

	for (const auto& [key, _] : sectionsToEmit) {
		if (!orderedKeys.contains(key)) {
			sectionOrder.push_back(key);
		}
	}

	ByteWriter file;
	file.WriteU32(kMagicFileHeader1);
	file.WriteU32(kMagicFileHeader2);
	int sectionIndex = 1;
	for (const auto key : sectionOrder) {
		const auto it = sectionsToEmit.find(key);
		if (it == sectionsToEmit.end()) {
			continue;
		}
		WriteSection(file, it->second.key, it->second.name, it->second.flags, sectionIndex++, it->second.data);
	}
	WriteSection(file, kSectionEndOfFile, "", 0, sectionIndex++, {});
	outBytes = file.TakeBytes();
	return true;
}

}  // namespace

void MethodReferenceBinding::Warn(const std::string& name, std::string_view kind,
	const BindingCandidates::List& candidates) const
{
	const auto describe = [&](const BindingTarget& target) {
		std::string text;
		if (target.library >= 0) {
			const auto index = static_cast<size_t>(target.library);
			text = "支持库 " + (index < libraryNames.size() ? libraryNames[index] : std::to_string(index)) +
				(kind == "function" ? " 的命令 " : kind == "constant" ? " 的常量 " : " 的成员 ") + name;
		}
		else if (target.library == -3) text = "DLL 命令 " + name;
		else if (kind == "function") {
			text = "子程序 " + name;
			if (auto owner = owners.find(target.id); owner != owners.end()) text += "（" + owner->second + "）";
		}
		else if (kind == "variable") {
			const auto type = epl_system_id::GetType(target.id);
			text = (type == epl_system_id::kTypeLocal ? "局部变量或参数 " :
				type == epl_system_id::kTypeClassMember ? "程序集变量 " : "全局变量或窗口对象 ") + name;
		}
		else text = (kind == "member" ? "成员 " : "常量 ") + name;
		return text + " #" + std::to_string(target.id);
	};
	auto message = "ambiguous_symbol: " + m_source + ":" + std::to_string(m_firstLine + m_line) +
		" 子程序 " + m_method + "，名称 " + name + "，选中 " + describe(candidates.front()) + "，其它候选 ";
	for (size_t i = 1; i < candidates.size(); ++i) {
		if (i > 1) message += "、";
		message += describe(candidates[i]);
	}
	if (m_reported.insert(message).second) AddRuntimeWarning(LocalTextToUtf8(message));
}

bool Restorer::ParseText(const std::string& inputPath, Document& outDocument, std::string* outError) const
{
	if (outError != nullptr) {
		outError->clear();
	}

	std::vector<std::uint8_t> bytes;
	if (!ReadFileBytes(inputPath, bytes)) {
		if (outError != nullptr) {
			*outError = "read_input_failed";
		}
		return false;
	}

	const std::string text = RemoveUtf8Bom(std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
	const auto lines = SplitLines(text);
	if (lines.empty() || lines.front() != "e2txt Generated Dump") {
		if (outError != nullptr) {
			*outError = "dump_header_invalid";
		}
		return false;
	}

	Document document;
	document.outputPath = inputPath;
	size_t index = 1;
	for (; index < lines.size(); ++index) {
		const std::string& line = lines[index];
		if (line == "================================================================================") {
			break;
		}
		if (line.empty()) {
			continue;
		}

		std::string value;
		if (ParseHeaderValueLine(line, "source", value)) {
			document.sourcePath = value;
		}
		else if (ParseHeaderValueLine(line, "output", value)) {
			document.outputPath = value;
		}
		else if (ParseHeaderValueLine(line, "project", value)) {
			document.projectName = value;
		}
		else if (ParseHeaderValueLine(line, "version", value)) {
			document.versionText = value;
		}
	}

	std::vector<DumpBlock> blocks;
	if (!ParseDumpBlocks(lines, blocks, outError)) {
		return false;
	}

	for (const auto& block : blocks) {
		if (block.kind == DumpBlock::Kind::Dependencies) {
			for (const auto& line : block.lines) {
				const std::string trimmed = TrimAsciiCopy(line);
				if (StartsWith(trimmed, "ELib ")) {
					Dependency dependency;
					dependency.kind = DependencyKind::ELib;
					dependency.name = ExtractNamedSegment(trimmed, "name", std::make_optional(std::string("file")));
					dependency.fileName = ExtractNamedSegment(trimmed, "file", std::make_optional(std::string("guid")));
					dependency.guid = ExtractNamedSegment(trimmed, "guid", std::make_optional(std::string("version")));
					dependency.versionText = ExtractNamedSegment(trimmed, "version", std::nullopt);
					document.dependencies.push_back(std::move(dependency));
				}
				else if (StartsWith(trimmed, "ECom ")) {
					Dependency dependency;
					dependency.kind = DependencyKind::ECom;
					dependency.name = ExtractNamedSegment(trimmed, "name", std::make_optional(std::string("path")));
					dependency.path = ExtractNamedSegment(trimmed, "path", std::make_optional(std::string("re_export")));
					const std::string reExportText = ExtractNamedSegment(trimmed, "re_export", std::nullopt);
					dependency.reExport = reExportText == "true" || reExportText == "1";
					document.dependencies.push_back(std::move(dependency));
				}
			}
			continue;
		}

		if (block.kind == DumpBlock::Kind::Page) {
			Page page;
			page.typeName = block.pageType;
			page.name = block.name;
			page.lines = block.lines;
			document.pages.push_back(std::move(page));
			continue;
		}

		FormXml formXml;
		formXml.name = block.name;
		formXml.lines = block.lines;
		document.formXmls.push_back(std::move(formXml));
	}

	outDocument = std::move(document);
	return true;
}

bool Restorer::RestoreToBytes(const Document& document, std::vector<std::uint8_t>& outBytes, std::string* outError) const
{
	if (outError != nullptr) {
		outError->clear();
	}

	RestoreDocumentModel model;
	if (!BuildRestoreModel(document, nullptr, model, outError)) {
		return false;
	}
	return SerializeToModuleBytes(model, outBytes, outError);
}

bool Restorer::RestoreToFile(
	const std::string& inputPath,
	const std::string& outputPath,
	std::string* outSummary,
	std::string* outError) const
{
	if (outError != nullptr) {
		outError->clear();
	}
	if (outSummary != nullptr) {
		outSummary->clear();
	}

	Document document;
	if (!ParseText(inputPath, document, outError)) {
		return false;
	}

	std::vector<std::uint8_t> bytes;
	if (!RestoreToBytes(document, bytes, outError)) {
		return false;
	}

	std::ofstream out(Utf8PathToPath(outputPath), std::ios::binary);
	if (!out.is_open()) {
		if (outError != nullptr) {
			*outError = "open_output_failed";
		}
		return false;
	}
	out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
	if (!out.good()) {
		if (outError != nullptr) {
			*outError = "write_output_failed";
		}
		return false;
	}

	if (outSummary != nullptr) {
		*outSummary = "bytes=" + std::to_string(bytes.size()) + ", output=" + outputPath;
	}
	return true;
}

bool RestoreBundleToBytesInternal(
	const ProjectBundle& bundle,
	std::vector<std::uint8_t>& outBytes,
	std::string* outError,
	const bool preferNativeMethodSnapshots,
	const bool skipSourcePreflight)
{
	if (outError != nullptr) {
		outError->clear();
	}

	if (!preferNativeMethodSnapshots && CanReuseNativeBundleSnapshot(bundle)) {
		outBytes = bundle.nativeSourceBytes;
		return true;
	}

	// The .ec unpack bridge is an internal conversion step used to expose
	// module sources as a normal .e bundle. It must preserve source text and
	// native method snapshots even when the stricter edit-time preflight cannot
	// yet model every valid module construct. Normal pack and validate paths
	// still run preflight before rebuilding edited sources.
	if (!skipSourcePreflight) {
		const SourcePreflightReport preflightReport = ValidateProjectBundleSource(bundle, SourceValidationLevel::Editable);
		if (!preflightReport.IsValid()) {
			if (outError != nullptr) {
				*outError = "source_preflight_failed: " + FormatSourcePreflightReport(preflightReport);
			}
			return false;
		}
		for (const SourcePreflightDiagnostic& warning : preflightReport.warnings) {
			AddRuntimeWarning(
				"source_preflight_warning: file=" + warning.filePath +
				", line=" + std::to_string(warning.line) +
				", code=" + warning.code +
				", detail=" + warning.message);
		}
	}

	Document document;
	try {
		document = BuildDocumentFromBundle(bundle);
	}
	catch (const std::exception& ex) {
		if (outError != nullptr) {
			*outError = std::string("build_document_exception: ") + ex.what();
		}
		return false;
	}
	ProjectBundle originalBundle;
	ProjectBundle* originalBundlePtr = nullptr;
	if (!bundle.nativeSourceBytes.empty()) {
		std::string ignoredError;
		Generator generator;
		if (generator.GenerateBundleFromBytes(bundle.nativeSourceBytes, bundle.sourcePath, originalBundle, &ignoredError, &bundle)) {
			originalBundlePtr = &originalBundle;
		}
	}
	if (!preferNativeMethodSnapshots && originalBundlePtr != nullptr &&
		CanReuseNativeBytesForSemanticEquivalentSources(bundle, *originalBundlePtr, document)) {
		outBytes = bundle.nativeSourceBytes;
		return true;
	}
	// 声明身份和依赖导入表不是可执行代码。保留它们供类型、事件、引用对齐；
	// 是否允许方法体/语句字节复用由独立策略控制，源码改变后强制语义编码。
	ProjectBundle restoreBundle = bundle;
	const bool sourceTextMatchesNativeSnapshot =
		originalBundlePtr != nullptr &&
		ComputeBundleDigest(bundle) == ComputeBundleDigest(*originalBundlePtr);

	RestoreDocumentModel model;
	try {
		if (!BuildRestoreModel(
			document,
			&restoreBundle,
			model,
			outError,
			originalBundlePtr,
			sourceTextMatchesNativeSnapshot ? preferNativeMethodSnapshots : false,
			sourceTextMatchesNativeSnapshot)) {
			return false;
		}
	}
	catch (const std::exception& ex) {
		if (outError != nullptr) {
			*outError = std::string("build_restore_model_exception: ") + ex.what();
		}
		return false;
	}

	std::vector<NativeSectionSnapshot> originalSections;
	std::vector<NativeSectionSnapshot>* originalSectionsPtr = nullptr;
	if (!bundle.nativeSourceBytes.empty()) {
		std::string ignoredError;
		if (CaptureNativeSectionSnapshots(bundle.nativeSourceBytes, originalSections, &ignoredError)) {
			if (!sourceTextMatchesNativeSnapshot) {
				// 用户配置不含代码 ID；源码重建不能丢失 DLL 导出等项目选项。
				std::erase_if(originalSections, [](const auto& section) {
					// 可丢失段保存外部符号 ID→名称及编辑器状态，不含方法字节码。
					return section.key != kSectionProjectConfig && section.key != kSectionConditionalCompilation &&
						section.key != kSectionEPackageInfo && section.key != kSectionLosable;
				});
			}
			originalSectionsPtr = &originalSections;
		}
	}

	try {
		return SerializeToModuleBytes(
			model,
			outBytes,
			outError,
			&restoreBundle,
			originalBundlePtr,
			originalSectionsPtr);
	}
	catch (const std::exception& ex) {
		if (outError != nullptr) {
			*outError = std::string("serialize_exception: ") + ex.what();
		}
		return false;
	}
}

bool Restorer::RestoreBundleToBytes(const ProjectBundle& bundle, std::vector<std::uint8_t>& outBytes, std::string* outError) const
{
	return RestoreBundleToBytesInternal(bundle, outBytes, outError, false, false);
}

bool Restorer::RestoreBundleToBytesForEcBridge(const ProjectBundle& bundle, std::vector<std::uint8_t>& outBytes, std::string* outError) const
{
	return RestoreBundleToBytesInternal(bundle, outBytes, outError, true, false);
}

bool Restorer::RestoreBundleToBytesForEcUnpackBridge(const ProjectBundle& bundle, std::vector<std::uint8_t>& outBytes, std::string* outError) const
{
	return RestoreBundleToBytesInternal(bundle, outBytes, outError, true, true);
}

bool Restorer::RestoreBundleToFile(
	const ProjectBundle& bundle,
	const std::string& outputPath,
	std::string* outSummary,
	std::string* outError) const
{
	if (outError != nullptr) {
		outError->clear();
	}
	if (outSummary != nullptr) {
		outSummary->clear();
	}

	std::vector<std::uint8_t> bytes;
	if (!RestoreBundleToBytes(bundle, bytes, outError)) {
		return false;
	}

	std::ofstream out(Utf8PathToPath(outputPath), std::ios::binary);
	if (!out.is_open()) {
		if (outError != nullptr) {
			*outError = "open_output_failed";
		}
		return false;
	}
	out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
	if (!out.good()) {
		if (outError != nullptr) {
			*outError = "write_output_failed";
		}
		return false;
	}

	if (outSummary != nullptr) {
		*outSummary = "bytes=" + std::to_string(bytes.size()) + ", output=" + outputPath;
	}
	return true;
}

}  // namespace e2txt

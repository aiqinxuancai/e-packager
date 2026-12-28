#include "BuiltinTypeNames.h"
#include "ComWrapperLibrary.h"
#include "SupportLibraryPublicInfo.h"
#include "SupportLibraryRuntime.h"
#include "RuntimeLogger.h"
#include "SupportLibraryMetadataCodec.h"
#include "FormControlPropertyBridge.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <limits>
#include <mutex>
#include <optional>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

#include <lib2.h>

#include "PathHelper.h"
#include "ELanguageEnvironment.h"

namespace support_library_public_info {

namespace {

constexpr size_t kMaxSupportLibraryStringLength = 4096;
constexpr int kMaxSupportLibraryArrayCount = 16384;

bool IsValidUtf8(const std::string& text);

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

std::string ToLowerAsciiCopy(std::string text)
{
	std::transform(text.begin(), text.end(), text.begin(), [](const unsigned char ch) {
		return static_cast<char>(std::tolower(ch));
	});
	return text;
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

std::string LocalToUtf8Text(const std::string& text)
{
	return ConvertCodePage(text, CP_ACP, CP_UTF8, 0);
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

std::string PathToGenericUtf8(const std::filesystem::path& path)
{
	return WideToUtf8Text(path.generic_wstring());
}

std::string SanitizeFileName(std::string name)
{
	for (char& ch : name) {
		const unsigned char byte = static_cast<unsigned char>(ch);
		if (byte < 0x20 ||
			ch == '<' || ch == '>' || ch == ':' || ch == '"' ||
			ch == '/' || ch == '\\' || ch == '|' || ch == '?' || ch == '*') {
			ch = '_';
		}
	}

	while (!name.empty() && (name.back() == ' ' || name.back() == '.')) {
		name.pop_back();
	}
	while (!name.empty() && (name.front() == ' ' || name.front() == '.')) {
		name.erase(name.begin());
	}
	return name.empty() ? std::string("support_library") : name;
}

bool ResolveSupportLibraryPath(
	const std::filesystem::path& sourcePath,
	const std::string& libraryFileName,
	std::filesystem::path& outResolvedPath,
	const std::filesystem::path& preferredResolvedPath = {})
{
	outResolvedPath.clear();
	const auto candidates = e_language_environment::BuildSupportLibraryCandidates(
		sourcePath, std::filesystem::path(TrimAsciiCopy(libraryFileName)), {}, false, preferredResolvedPath);
	runtime_logger::LogLibrarySearch("public_info", LocalToUtf8Text(libraryFileName), sourcePath, candidates);
	for (const auto& candidate : candidates) {
		std::error_code ec;
		if (!std::filesystem::is_regular_file(candidate, ec)) {
			continue;
		}
		outResolvedPath = candidate;
		runtime_logger::Write(runtime_logger::Level::Info,
			"support_library_found: context=public_info, path=" + PathToUtf8(candidate));
		return true;
	}
	runtime_logger::Write(runtime_logger::Level::Warning,
		"support_library_not_found: context=public_info, name=" + LocalToUtf8Text(libraryFileName));
	return false;
}

bool IsReadablePageProtection(const DWORD protect)
{
	if ((protect & PAGE_GUARD) != 0 || (protect & PAGE_NOACCESS) != 0) {
		return false;
	}

	switch (protect & 0xFFu) {
	case PAGE_READONLY:
	case PAGE_READWRITE:
	case PAGE_WRITECOPY:
	case PAGE_EXECUTE_READ:
	case PAGE_EXECUTE_READWRITE:
	case PAGE_EXECUTE_WRITECOPY:
		return true;
	default:
		return false;
	}
}

bool IsReadableMemoryRange(const void* address, size_t size)
{
	if (address == nullptr) {
		return false;
	}
	if (size == 0) {
		return true;
	}

	const auto* current = static_cast<const std::uint8_t*>(address);
	size_t remaining = size;
	while (remaining > 0) {
		MEMORY_BASIC_INFORMATION mbi = {};
		if (VirtualQuery(current, &mbi, sizeof(mbi)) != sizeof(mbi)) {
			return false;
		}
		if (mbi.State != MEM_COMMIT || !IsReadablePageProtection(mbi.Protect)) {
			return false;
		}

		const auto* regionBase = static_cast<const std::uint8_t*>(mbi.BaseAddress);
		const size_t offset = static_cast<size_t>(current - regionBase);
		if (offset >= mbi.RegionSize) {
			return false;
		}

		const size_t available = mbi.RegionSize - offset;
		if (available >= remaining) {
			return true;
		}

		current += available;
		remaining -= available;
	}

	return true;
}

size_t GetSafeCStringLength(const char* text, const size_t maxLength)
{
	if (text == nullptr) {
		return 0;
	}

#if defined(_MSC_VER)
	size_t length = 0;
	__try {
		for (; length < maxLength; ++length) {
			if (text[length] == '\0') {
				break;
			}
		}
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {
		return static_cast<size_t>(-1);
	}
	return length;
#else
	size_t index = 0;
	for (; index < maxLength; ++index) {
		if (text[index] == '\0') {
			return index;
		}
	}
	return index;
#endif
}

bool IsValidUtf8(const std::string& text)
{
	for (std::size_t index = 0; index < text.size();) {
		const unsigned char lead = static_cast<unsigned char>(text[index]);
		if (lead < 0x80) {
			++index;
			continue;
		}
		std::size_t continuationCount = 0;
		std::uint32_t codePoint = 0;
		std::uint32_t minimum = 0;
		if (lead >= 0xC2 && lead <= 0xDF) {
			continuationCount = 1;
			codePoint = lead & 0x1Fu;
			minimum = 0x80;
		}
		else if (lead >= 0xE0 && lead <= 0xEF) {
			continuationCount = 2;
			codePoint = lead & 0x0Fu;
			minimum = 0x800;
		}
		else if (lead >= 0xF0 && lead <= 0xF4) {
			continuationCount = 3;
			codePoint = lead & 0x07u;
			minimum = 0x10000;
		}
		else {
			return false;
		}
		if (index + continuationCount >= text.size()) return false;
		for (std::size_t offset = 1; offset <= continuationCount; ++offset) {
			const unsigned char byte = static_cast<unsigned char>(text[index + offset]);
			if ((byte & 0xC0u) != 0x80u) return false;
			codePoint = (codePoint << 6) | (byte & 0x3Fu);
		}
		if (codePoint < minimum || codePoint > 0x10FFFFu ||
			(codePoint >= 0xD800u && codePoint <= 0xDFFFu)) return false;
		index += continuationCount + 1;
	}
	return true;
}

thread_local bool g_supportLibraryStringsAreUtf8 = false;

bool HasNonAsciiBytes(const std::string& text)
{
	return std::any_of(text.begin(), text.end(), [](const unsigned char value) {
		return value >= 0x80;
	});
}

bool IsUtf8MetadataField(const char* text)
{
	const size_t length = GetSafeCStringLength(text, kMaxSupportLibraryStringLength);
	if (length == static_cast<size_t>(-1) || length == 0) return false;
	const std::string raw(text, length);
	return HasNonAsciiBytes(raw) && IsValidUtf8(raw);
}

bool DetectUtf8MetadataStrings(const LIB_INFO* libInfo)
{
	if (libInfo == nullptr) return false;
	return IsUtf8MetadataField(libInfo->m_szName) ||
		IsUtf8MetadataField(libInfo->m_szExplain) ||
		IsUtf8MetadataField(libInfo->m_szAuthor);
}

std::string ReadAnsiText(const char* text)
{
	const size_t length = GetSafeCStringLength(text, kMaxSupportLibraryStringLength);
	if (length == static_cast<size_t>(-1)) {
		return std::string();
	}
	if (text == nullptr || length == 0) return std::string();
	const std::string raw(text, length);
	// Classic Win32 FNEs store GBK/CP_ACP strings. Newer builds can store UTF-8
	// on either architecture. The per-load flag is detected from several
	// identity fields, so an isolated valid-looking GBK field cannot switch the
	// whole library's decoding mode by accident.
#if defined(_WIN64) || defined(_M_X64)
	return IsValidUtf8(raw)
		? ConvertCodePage(raw, CP_UTF8, CP_ACP, MB_ERR_INVALID_CHARS)
		: raw;
#else
	if (g_supportLibraryStringsAreUtf8 && IsValidUtf8(raw)) {
		return ConvertCodePage(raw, CP_UTF8, CP_ACP, MB_ERR_INVALID_CHARS);
	}
	return raw;
#endif
}

INT_PTR CallNotifyLibrarySafely(const PFN_NOTIFY_LIB notifyProc, const INT message)
{
	if (!support_library_runtime::CanCallNotify(notifyProc)) return NR_ERR;
#if defined(_MSC_VER)
	__try {
		return notifyProc(message, 0, 0);
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {
		return NR_ERR;
	}
#else
	return notifyProc(message, 0, 0);
#endif
}

std::string DisplayNameOrPlaceholder(const std::string& name)
{
	return name.empty() ? std::string("<未命名>") : name;
}

std::string FormatNumberLiteral(double value)
{
	if (std::isfinite(value)) {
		const double rounded = std::round(value);
		if (std::fabs(value - rounded) < 1e-12 &&
			rounded >= static_cast<double>((std::numeric_limits<long long>::min)()) &&
			rounded <= static_cast<double>((std::numeric_limits<long long>::max)())) {
			return std::to_string(static_cast<long long>(rounded));
		}
	}

	std::ostringstream stream;
	stream << std::fixed << std::setprecision(15) << value;
	std::string text = stream.str();
	while (!text.empty() && text.back() == '0') {
		text.pop_back();
	}
	if (!text.empty() && text.back() == '.') {
		text.pop_back();
	}
	if (text == "-0") {
		text = "0";
	}
	return text.empty() ? "0" : text;
}

std::string FormatHexValue(const std::uint32_t value)
{
	std::ostringstream stream;
	stream << "0x" << std::hex << std::uppercase << value;
	return stream.str();
}

void AppendHexByte(std::string& out, const unsigned char value)
{
	static constexpr char kHexDigits[] = "0123456789ABCDEF";
	out += "\\x";
	out.push_back(kHexDigits[(value >> 4) & 0x0F]);
	out.push_back(kHexDigits[value & 0x0F]);
}

std::string BuildReadableTextLiteral(const std::string& text)
{
	std::string out;
	out.reserve(text.size() + 2);
	out.push_back('"');
	for (const unsigned char ch : text) {
		switch (ch) {
		case '\\': out += "\\\\"; break;
		case '"': out += "\\\""; break;
		case '\r': out += "\\r"; break;
		case '\n': out += "\\n"; break;
		case '\t': out += "\\t"; break;
		default:
			if (ch < 0x20) {
				AppendHexByte(out, ch);
			}
			else {
				out.push_back(static_cast<char>(ch));
			}
			break;
		}
	}
	out.push_back('"');
	return out;
}

std::string JoinTextParts(const std::vector<std::string>& parts, const std::string& separator)
{
	std::ostringstream stream;
	for (size_t i = 0; i < parts.size(); ++i) {
		if (i != 0) {
			stream << separator;
		}
		stream << parts[i];
	}
	return stream.str();
}

void AppendFlagLabel(std::vector<std::string>& labels, const bool condition, const char* label)
{
	if (condition) {
		labels.emplace_back(label);
	}
}

void AppendNamedField(std::vector<std::string>& fields, const char* name, const std::string& value)
{
	if (!value.empty()) {
		fields.emplace_back(std::string(name) + "=" + value);
	}
}

std::string JoinCommaFields(const std::vector<std::string>& fields)
{
	return JoinTextParts(fields, ", ");
}

bool HasReadableDataTypes(const LIB_INFO* libInfo)
{
	return libInfo != nullptr &&
		libInfo->m_nDataTypeCount > 0 &&
		libInfo->m_nDataTypeCount <= kMaxSupportLibraryArrayCount &&
		libInfo->m_pDataType != nullptr &&
		IsReadableMemoryRange(
			libInfo->m_pDataType,
			sizeof(LIB_DATA_TYPE_INFO) * static_cast<size_t>(libInfo->m_nDataTypeCount));
}

bool HasReadableCommands(const LIB_INFO* libInfo)
{
	return libInfo != nullptr &&
		libInfo->m_nCmdCount > 0 &&
		libInfo->m_nCmdCount <= kMaxSupportLibraryArrayCount &&
		libInfo->m_pBeginCmdInfo != nullptr &&
		IsReadableMemoryRange(
			libInfo->m_pBeginCmdInfo,
			sizeof(CMD_INFO) * static_cast<size_t>(libInfo->m_nCmdCount));
}

std::optional<std::string> ResolveLocalLibraryTypeName(const DATA_TYPE baseType, const LIB_INFO* libInfo)
{
	if (HIWORD(baseType) == 1) {
		const auto name = e2txt::GetBuiltinTypeName(baseType);
		return name.empty() ? std::nullopt : std::optional<std::string>(name);
	}
	if (HIWORD(baseType) != 0 || !HasReadableDataTypes(libInfo)) {
		return std::nullopt;
	}

	const int oneBasedTypeIndex = LOWORD(baseType);
	if (oneBasedTypeIndex <= 0 || oneBasedTypeIndex > libInfo->m_nDataTypeCount) {
		return std::nullopt;
	}

	const std::string typeName = ReadAnsiText(libInfo->m_pDataType[oneBasedTypeIndex - 1].m_szName);
	if (typeName.empty()) {
		return std::nullopt;
	}
	return typeName;
}

std::string DecodeSupportLibraryDataType(
	const int typeValue,
	const LIB_INFO* libInfo,
	const bool appendArrayFlag = true)
{
	const DATA_TYPE type = static_cast<DATA_TYPE>(typeValue);
	const DATA_TYPE baseType = static_cast<DATA_TYPE>(type & ~DT_IS_ARY);

	std::string text;
	switch (baseType) {
	case _SDT_NULL: text = "空类型"; break;
	case _SDT_ALL: text = "通用型"; break;
	case SDT_BYTE: text = "字节型"; break;
	case SDT_SHORT: text = "短整数型"; break;
	case SDT_INT: text = "整数型"; break;
	case SDT_INT64: text = "长整数型"; break;
	case SDT_FLOAT: text = "小数型"; break;
	case SDT_DOUBLE: text = "双精度小数型"; break;
	case SDT_BOOL: text = "逻辑型"; break;
	case SDT_DATE_TIME: text = "日期时间型"; break;
	case SDT_TEXT: text = "文本型"; break;
	case SDT_BIN: text = "字节集"; break;
	case SDT_SUB_PTR: text = "子程序指针"; break;
	case SDT_STATMENT: text = "子语句"; break;
	default:
	{
		if ((baseType & DTM_USER_DATA_TYPE_MASK) != 0) {
			text = "用户类型(" + FormatHexValue(static_cast<std::uint32_t>(baseType)) + ")";
		}
		else if (const auto localTypeName = ResolveLocalLibraryTypeName(baseType, libInfo)) {
			text = *localTypeName;
		}
		else {
			text = "库类型(" + FormatHexValue(static_cast<std::uint32_t>(baseType)) + ")";
		}
		break;
	}
	}

	if (appendArrayFlag && (type & DT_IS_ARY) != 0) {
		text += "[]";
	}
	return text;
}

std::string DecodeSupportLibraryConstType(const int typeValue)
{
	switch (static_cast<SHORT>(typeValue)) {
	case CT_NULL: return "空";
	case CT_NUM: return "数值";
	case CT_BOOL: return "逻辑";
	case CT_TEXT: return "文本";
	default:
		return "未知(" + std::to_string(typeValue) + ")";
	}
}

std::string DecodeSupportLibraryConstValue(const LIB_CONST_INFO& item)
{
	switch (item.m_shtType) {
	case CT_NULL:
		return "空";
	case CT_NUM:
		return FormatNumberLiteral(item.m_dbValue);
	case CT_BOOL:
		return item.m_dbValue != 0 ? "真" : "假";
	case CT_TEXT:
		return BuildReadableTextLiteral(ReadAnsiText(item.m_szText));
	default:
		return !ReadAnsiText(item.m_szText).empty()
			? BuildReadableTextLiteral(ReadAnsiText(item.m_szText))
			: FormatNumberLiteral(item.m_dbValue);
	}
}

bool IsNullDataType(const DATA_TYPE dataType)
{
	return static_cast<DATA_TYPE>(dataType & ~DT_IS_ARY) == _SDT_NULL;
}

std::optional<std::string> ReadMultiStringItem(const char* text, const int oneBasedIndex)
{
	if (text == nullptr || oneBasedIndex <= 0) {
		return std::nullopt;
	}

	const char* current = text;
	for (int index = 1; index <= oneBasedIndex; ++index) {
		if (!IsReadableMemoryRange(current, 1)) {
			return std::nullopt;
		}
		const size_t length = GetSafeCStringLength(current, kMaxSupportLibraryStringLength);
		if (length == static_cast<size_t>(-1) || length == 0) {
			return std::nullopt;
		}
		if (index == oneBasedIndex) {
			return ReadAnsiText(current);
		}
		current += length + 1;
	}

	return std::nullopt;
}

std::string NormalizeSupportLibraryCategoryName(std::string name)
{
	name = TrimAsciiCopy(std::move(name));
	if (name.size() > 4 &&
		std::all_of(name.begin(), name.begin() + 4, [](const unsigned char ch) { return std::isdigit(ch) != 0; })) {
		name.erase(0, 4);
	}
	return name;
}

std::string DecodeCommandCategory(const CMD_INFO& cmd, const LIB_INFO* libInfo)
{
	if (cmd.m_shtCategory < 0) {
		return "成员命令";
	}
	if (const auto categoryName = ReadMultiStringItem(
			libInfo == nullptr ? nullptr : libInfo->m_szzCategory,
			cmd.m_shtCategory)) {
		const std::string normalizedName = NormalizeSupportLibraryCategoryName(*categoryName);
		if (!normalizedName.empty()) {
			return normalizedName + "(" + std::to_string(cmd.m_shtCategory) + ")";
		}
	}
	return std::to_string(cmd.m_shtCategory);
}

std::vector<std::string> BuildCommandStateLabels(const WORD state)
{
	std::vector<std::string> labels;
	AppendFlagLabel(labels, (state & CT_IS_HIDED) != 0, "隐藏");
	AppendFlagLabel(labels, (state & CT_IS_ERROR) != 0, "不可用");
	AppendFlagLabel(labels, (state & CT_DISABLED_IN_RELEASE) != 0, "发布版禁用");
	AppendFlagLabel(labels, (state & CT_ALLOW_APPEND_NEW_ARG) != 0, "允许追加参数");
	AppendFlagLabel(labels, (state & CT_RETRUN_ARY_TYPE_DATA) != 0, "返回数组");
	AppendFlagLabel(labels, (state & CT_IS_OBJ_COPY_CMD) != 0, "对象复制");
	AppendFlagLabel(labels, (state & CT_IS_OBJ_FREE_CMD) != 0, "对象释放");
	AppendFlagLabel(labels, (state & CT_IS_OBJ_CONSTURCT_CMD) != 0, "对象构造");
	return labels;
}

std::vector<std::string> BuildArgumentStateLabels(const DWORD state)
{
	std::vector<std::string> labels;
	AppendFlagLabel(labels, (state & AS_DEFAULT_VALUE_IS_EMPTY) != 0, "默认空");
	AppendFlagLabel(labels, (state & AS_RECEIVE_VAR) != 0, "只接收变量");
	AppendFlagLabel(labels, (state & AS_RECEIVE_VAR_ARRAY) != 0, "只接收变量数组");
	AppendFlagLabel(labels, (state & AS_RECEIVE_VAR_OR_ARRAY) != 0, "接收变量或数组");
	AppendFlagLabel(labels, (state & AS_RECEIVE_ARRAY_DATA) != 0, "接收数组数据");
	AppendFlagLabel(labels, (state & AS_RECEIVE_ALL_TYPE_DATA) != 0, "接收任意类型");
	AppendFlagLabel(labels, (state & AS_RECEIVE_VAR_OR_OTHER) != 0, "接收变量或表达式");
	return labels;
}

std::vector<std::string> BuildDataTypeStateLabels(const DWORD state)
{
	std::vector<std::string> labels;
	AppendFlagLabel(labels, (state & LDT_IS_HIDED) != 0, "隐藏");
	AppendFlagLabel(labels, (state & LDT_IS_ERROR) != 0, "不可用");
	AppendFlagLabel(labels, (state & LDT_WIN_UNIT) != 0, "窗口组件");
	AppendFlagLabel(labels, (state & LDT_IS_CONTAINER) != 0, "容器");
	AppendFlagLabel(labels, (state & LDT_IS_TAB_UNIT) != 0, "Tab组件");
	AppendFlagLabel(labels, (state & LDT_IS_FUNCTION_PROVIDER) != 0, "功能提供者");
	AppendFlagLabel(labels, (state & LDT_CANNOT_GET_FOCUS) != 0, "不可获焦");
	AppendFlagLabel(labels, (state & LDT_DEFAULT_NO_TABSTOP) != 0, "默认跳过Tab停留");
	AppendFlagLabel(labels, (state & LDT_ENUM) != 0, "枚举");
	AppendFlagLabel(labels, (state & LDT_MSG_FILTER_CONTROL) != 0, "消息过滤组件");
	return labels;
}

std::vector<std::string> BuildPropertyStateLabels(const WORD state)
{
	std::vector<std::string> labels;
	AppendFlagLabel(labels, (state & UW_HAS_INDENT) != 0, "缩进");
	AppendFlagLabel(labels, (state & UW_GROUP_LINE) != 0, "分组线");
	AppendFlagLabel(labels, (state & UW_ONLY_READ) != 0, "只读");
	AppendFlagLabel(labels, (state & UW_CANNOT_INIT) != 0, "不可初始化");
	AppendFlagLabel(labels, (state & UW_IS_HIDED) != 0, "隐藏");
	return labels;
}

std::vector<std::string> BuildElementStateLabels(const DWORD state)
{
	std::vector<std::string> labels;
	AppendFlagLabel(labels, (state & LES_HIDED) != 0, "隐藏");
	return labels;
}

std::vector<std::string> BuildEventStateLabels(const DWORD state)
{
	std::vector<std::string> labels;
	AppendFlagLabel(labels, (state & EV_IS_HIDED) != 0, "隐藏");
	AppendFlagLabel(labels, (state & EV_IS_KEY_EVENT) != 0, "键盘事件");
	AppendFlagLabel(labels, (state & EV_IS_VER2) != 0, "新版事件");
	return labels;
}

std::vector<std::string> BuildEventArgumentStateLabels(const DWORD state)
{
	std::vector<std::string> labels;
	AppendFlagLabel(labels, (state & EAS_BY_REF) != 0, "传址");
	return labels;
}

std::string FormatMetadataBits(const std::uint32_t value)
{
	std::ostringstream text;
	text << "0x" << std::hex << std::uppercase << std::setw(8) << std::setfill('0') << value;
	return text.str();
}

std::string DecodeMetadataPlatforms(const std::uint32_t state, const unsigned shift)
{
	std::vector<std::string> platforms;
	AppendFlagLabel(platforms, (state & (0x80000000u >> shift)) != 0, "Windows");
	AppendFlagLabel(platforms, (state & (0x40000000u >> shift)) != 0, "Linux");
	AppendFlagLabel(platforms, (state & (0x20000000u >> shift)) != 0, "Unix");
	return platforms.empty() ? "未声明" : JoinTextParts(platforms, "|");
}

std::string DecodeUnitPropertyType(const SHORT type)
{
	switch (type) {
	case UD_PICK_SPEC_INT: return "整数型(限定选择)";
	case UD_INT: return "整数型";
	case UD_DOUBLE: return "双精度小数型";
	case UD_BOOL: return "逻辑型";
	case UD_DATE_TIME: return "日期时间型";
	case UD_TEXT: return "文本型";
	case UD_PICK_INT: return "整数型(选择)";
	case UD_PICK_TEXT: return "文本型(选择)";
	case UD_EDIT_PICK_TEXT: return "文本型(可编辑选择)";
	case UD_PIC: return "图片文件";
	case UD_ICON: return "图标文件";
	case UD_CURSOR: return "光标";
	case UD_MUSIC: return "音乐文件";
	case UD_FONT: return "字体";
	case UD_COLOR: return "颜色";
	case UD_COLOR_TRANS: return "透明颜色";
	case UD_FILE_NAME: return "文件名";
	case UD_COLOR_BACK: return "背景颜色";
	case UD_IMAGE_LIST: return "图片组";
	case UD_CUSTOMIZE: return "自定义";
	default: return "属性类型(" + std::to_string(type) + ")";
	}
}

std::string DecodeUnitPropertyDataType(const SHORT type)
{
	switch (type) {
	case UD_PICK_SPEC_INT:
	case UD_INT:
	case UD_PICK_INT:
	case UD_COLOR:
	case UD_COLOR_TRANS:
	case UD_COLOR_BACK:
		return "整数型";
	case UD_DOUBLE:
		return "双精度小数型";
	case UD_BOOL:
		return "逻辑型";
	case UD_DATE_TIME:
		return "日期时间型";
	case UD_TEXT:
	case UD_PICK_TEXT:
	case UD_EDIT_PICK_TEXT:
	case UD_FILE_NAME:
	// 核心库的文本、数据提供者、列、连接串和 SQL 编辑器仍返回文本。
	case 1018:
	case 1019:
	case 1020:
	case 1021:
	case 1022:
		return "文本型";
	case UD_PIC:
	case UD_ICON:
	case UD_CURSOR:
	case UD_MUSIC:
	case UD_IMAGE_LIST:
		return "字节集";
	case UD_FONT:
		return "字体";
	case UD_CUSTOMIZE:
		return "字节集";
	default:
		return "属性类型(" + std::to_string(type) + ")";
	}
}

std::vector<std::string> ReadNullSeparatedStringList(const char* text, const int maxItems)
{
	std::vector<std::string> items;
	if (text == nullptr || maxItems <= 0) {
		return items;
	}

	const char* current = text;
	for (int index = 0; index < maxItems; ++index) {
		const size_t length = GetSafeCStringLength(current, kMaxSupportLibraryStringLength);
		if (length == static_cast<size_t>(-1) || length == 0) {
			break;
		}
		items.push_back(ReadAnsiText(current));
		current += length + 1;
	}
	return items;
}

void AppendPropertyPickFields(std::vector<std::string>& fields, const UNIT_PROPERTY& property)
{
	if (property.m_szzPickStr == nullptr) return;
	const char* current = property.m_szzPickStr;
	if (property.m_shtType == UD_FILE_NAME) {
		// 文件对话框配置固定为四段，空标题或空后缀不代表配置结束。
		static constexpr const char* names[] = {"对话框标题", "文件过滤器", "默认后缀", "保存文件标志"};
		for (const char* name : names) {
			const size_t length = GetSafeCStringLength(current, kMaxSupportLibraryStringLength);
			if (length == static_cast<size_t>(-1)) {
				fields.emplace_back("文件配置=<无法完整读取>");
				return;
			}
			AppendNamedField(fields, name, BuildReadableTextLiteral(ReadAnsiText(current)));
			current += length + 1;
		}
		return;
	}
	std::vector<std::string> values;
	bool complete = false;
	for (int index = 0; index < kMaxSupportLibraryArrayCount; ++index) {
		const size_t length = GetSafeCStringLength(current, kMaxSupportLibraryStringLength);
		if (length == static_cast<size_t>(-1)) break;
		if (length == 0) { complete = true; break; }
		std::string value = ReadAnsiText(current);
		current += length + 1;
		if (property.m_shtType == UD_PICK_SPEC_INT) {
			const size_t labelLength = GetSafeCStringLength(current, kMaxSupportLibraryStringLength);
			if (labelLength == static_cast<size_t>(-1)) break;
			value += ":" + ReadAnsiText(current);
			current += labelLength + 1;
		}
		else if (property.m_shtType == UD_PICK_INT) {
			value = std::to_string(index) + ":" + value;
		}
		values.push_back(std::move(value));
	}
	AppendNamedField(fields, "可选值", JoinTextParts(values, "|"));
	if (!complete) fields.emplace_back("选项表=<无法完整读取或超过安全上限>");
}

std::string DecodeDataTypeKind(const LIB_DATA_TYPE_INFO& dataType)
{
	if ((dataType.m_dwState & LDT_ENUM) != 0) {
		return "枚举";
	}
	if ((dataType.m_dwState & LDT_WIN_UNIT) != 0) {
		return "窗口组件";
	}
	return "复合数据";
}

std::string DecodeDefaultValue(const DATA_TYPE dataType, const INT defaultValue)
{
	const DATA_TYPE baseType = static_cast<DATA_TYPE>(dataType & ~DT_IS_ARY);
	switch (baseType) {
	case SDT_BOOL:
		return defaultValue != 0 ? "真" : "假";
	case SDT_TEXT:
	{
		if (defaultValue == 0) {
			return BuildReadableTextLiteral(std::string());
		}
		const auto address = static_cast<std::uintptr_t>(static_cast<std::uint32_t>(defaultValue));
		const auto* text = reinterpret_cast<const char*>(address);
		return BuildReadableTextLiteral(ReadAnsiText(text));
	}
	case SDT_BYTE:
	case SDT_SHORT:
	case SDT_INT:
	case SDT_INT64:
	case SDT_FLOAT:
	case SDT_DOUBLE:
	case SDT_DATE_TIME:
		return std::to_string(defaultValue);
	default:
		return std::to_string(defaultValue);
	}
}

std::optional<std::string> DecodeArgumentDefaultValue(const ARG_INFO& arg)
{
	if ((arg.m_dwState & AS_HAS_DEFAULT_VALUE) == 0) {
		return std::nullopt;
	}
	if ((arg.m_dwState & AS_DEFAULT_VALUE_IS_EMPTY) != 0) {
		return std::string("<空>");
	}
	return DecodeDefaultValue(arg.m_dtType, arg.m_nDefault);
}

std::string DecodeCommandReturnType(const CMD_INFO& cmd, const LIB_INFO* libInfo)
{
	if (IsNullDataType(cmd.m_dtRetValType)) {
		return "无返回值";
	}
	std::string typeName = DecodeSupportLibraryDataType(cmd.m_dtRetValType, libInfo);
	if ((cmd.m_wState & CT_RETRUN_ARY_TYPE_DATA) != 0 &&
		typeName.find("[]") == std::string::npos) {
		typeName += "[]";
	}
	return typeName;
}

std::string DecodeEventReturnType(const EVENT_INFO2& eventInfo, const LIB_INFO* libInfo)
{
	if ((eventInfo.m_dwState & EV_IS_VER2) != 0) {
		if (IsNullDataType(eventInfo.m_dtRetDataType)) {
			return "无返回值";
		}
		return DecodeSupportLibraryDataType(eventInfo.m_dtRetDataType, libInfo);
	}
	if ((eventInfo.m_dwState & EV_RETURN_BOOL) != 0) {
		return "逻辑型";
	}
	if ((eventInfo.m_dwState & EV_RETURN_INT) != 0) {
		return "整数型";
	}
	return "无返回值";
}

// 有些库登记的命令数超过实际表长。先校验参数表，再访问命令名等指针。
bool IsValidCommandEntry(const CMD_INFO& command)
{
	return command.m_nArgCount >= 0 && command.m_nArgCount <= kMaxSupportLibraryArrayCount &&
		(command.m_nArgCount == 0 || (command.m_pBeginArgInfo != nullptr &&
			IsReadableMemoryRange(command.m_pBeginArgInfo, sizeof(ARG_INFO) * static_cast<size_t>(command.m_nArgCount))));
}

void AppendCommandDetails(
	std::vector<std::string>& lines,
	const CMD_INFO& cmd,
	const LIB_INFO* libInfo,
	const std::string& indent,
	const char* directive)
{
	const std::string cmdName = ReadAnsiText(cmd.m_szName);
	const std::string cmdExplain = ReadAnsiText(cmd.m_szExplain);
	const std::string cmdEnglishName = ReadAnsiText(cmd.m_szEgName);
	const auto stateLabels = BuildCommandStateLabels(cmd.m_wState);

	std::vector<std::string> headerFields;
	headerFields.emplace_back(indent + directive + " " + DisplayNameOrPlaceholder(cmdName));
	AppendNamedField(headerFields, "返回值", DecodeCommandReturnType(cmd, libInfo));
	headerFields.emplace_back("分类=" + DecodeCommandCategory(cmd, libInfo));
	headerFields.emplace_back("参数数=" + std::to_string(cmd.m_nArgCount));
	headerFields.emplace_back("命令索引=" + std::to_string(&cmd - libInfo->m_pBeginCmdInfo));
	AppendNamedField(headerFields, "英文名", cmdEnglishName);
	if (!stateLabels.empty()) {
		AppendNamedField(headerFields, "属性", JoinTextParts(stateLabels, "|"));
	}
	lines.push_back(JoinCommaFields(headerFields));

	if (!cmdExplain.empty()) {
		lines.push_back(indent + "  说明：" + cmdExplain);
	}

	for (int argIndex = 0; argIndex < cmd.m_nArgCount; ++argIndex) {
		const ARG_INFO& arg = cmd.m_pBeginArgInfo[argIndex];
		const std::string argName = ReadAnsiText(arg.m_szName);
		const std::string argExplain = ReadAnsiText(arg.m_szExplain);
		const auto argStateLabels = BuildArgumentStateLabels(arg.m_dwState);

		std::vector<std::string> argFields;
		argFields.emplace_back(indent + "  .参数 " + DisplayNameOrPlaceholder(argName));
		argFields.emplace_back(DecodeSupportLibraryDataType(arg.m_dtType, libInfo));
		if (const auto defaultValue = DecodeArgumentDefaultValue(arg)) {
			AppendNamedField(argFields, "默认值", *defaultValue);
		}
		if (!argStateLabels.empty()) {
			AppendNamedField(argFields, "属性", JoinTextParts(argStateLabels, "|"));
		}
		AppendNamedField(argFields, "说明", argExplain);
		lines.push_back(JoinCommaFields(argFields));
	}
}

void AppendPropertyMemberLine(
	std::vector<std::string>& lines,
	const UNIT_PROPERTY& property,
	const int propertyIndex,
	const std::string& indent)
{
	const std::string propertyName = ReadAnsiText(property.m_szName);
	const std::string propertyExplain = ReadAnsiText(property.m_szExplain);
	const std::string propertyEnglishName = ReadAnsiText(property.m_szEgName);
	const auto stateLabels = BuildPropertyStateLabels(property.m_wState);

	std::vector<std::string> fields;
	fields.emplace_back(indent + ".成员 " + DisplayNameOrPlaceholder(propertyName));
	const std::string dataTypeText = DecodeUnitPropertyDataType(property.m_shtType);
	const std::string editorTypeText = DecodeUnitPropertyType(property.m_shtType);
	fields.emplace_back(dataTypeText);
	AppendNamedField(fields, "英文名", propertyEnglishName);
	if (editorTypeText != dataTypeText) {
		AppendNamedField(fields, "属性类型", editorTypeText);
	}
	fields.emplace_back("属性索引=" + std::to_string(propertyIndex));
	fields.emplace_back("属性类型编号=" + std::to_string(property.m_shtType));
	AppendNamedField(fields, "状态标志", FormatMetadataBits(property.m_wState));
	AppendNamedField(fields, "支持平台", DecodeMetadataPlatforms(property.m_wState, 16));
	AppendPropertyPickFields(fields, property);
	if (!stateLabels.empty()) {
		AppendNamedField(fields, "属性", JoinTextParts(stateLabels, "|"));
	}
	AppendNamedField(fields, "说明", propertyExplain);
	lines.push_back(JoinCommaFields(fields));
}

void AppendElementMemberLine(
	std::vector<std::string>& lines,
	const LIB_DATA_TYPE_INFO& dataType,
	const LIB_DATA_TYPE_ELEMENT& element,
	const LIB_INFO* libInfo,
	const std::string& indent)
{
	const std::string memberName = ReadAnsiText(element.m_szName);
	const std::string memberExplain = ReadAnsiText(element.m_szExplain);
	const std::string memberEnglishName = ReadAnsiText(element.m_szEgName);
	const auto stateLabels = BuildElementStateLabels(element.m_dwState);
	const bool isEnum = (dataType.m_dwState & LDT_ENUM) != 0;

	std::vector<std::string> fields;
	fields.emplace_back(indent + ".成员 " + DisplayNameOrPlaceholder(memberName));
	fields.emplace_back(DecodeSupportLibraryDataType(element.m_dtType, libInfo));
	AppendNamedField(fields, "英文名", memberEnglishName);
	if (element.m_pArySpec != nullptr) {
		fields.emplace_back("数组");
	}
	if (isEnum) {
		AppendNamedField(fields, "值", std::to_string(element.m_nDefault));
	}
	else if ((element.m_dwState & LES_HAS_DEFAULT_VALUE) != 0) {
		AppendNamedField(fields, "默认值", DecodeDefaultValue(element.m_dtType, element.m_nDefault));
	}
	if (!stateLabels.empty()) {
		AppendNamedField(fields, "属性", JoinTextParts(stateLabels, "|"));
	}
	AppendNamedField(fields, "说明", memberExplain);
	lines.push_back(JoinCommaFields(fields));
}

void AppendEventDetails(
	std::vector<std::string>& lines,
	const EVENT_INFO2& eventInfo,
	const LIB_INFO* libInfo,
	const int eventIndex,
	const std::string& indent)
{
	const std::string eventName = ReadAnsiText(eventInfo.m_szName);
	const std::string eventExplain = ReadAnsiText(eventInfo.m_szExplain);
	const auto stateLabels = BuildEventStateLabels(eventInfo.m_dwState);

	std::vector<std::string> fields;
	fields.emplace_back(indent + ".事件 " + DisplayNameOrPlaceholder(eventName));
	AppendNamedField(fields, "返回值", DecodeEventReturnType(eventInfo, libInfo));
	fields.emplace_back("参数数=" + std::to_string(eventInfo.m_nArgCount));
	fields.emplace_back("事件索引=" + std::to_string(eventIndex));
	AppendNamedField(fields, "状态标志", FormatMetadataBits(eventInfo.m_dwState));
	AppendNamedField(fields, "支持平台", DecodeMetadataPlatforms(eventInfo.m_dwState, 1));
	fields.emplace_back((eventInfo.m_dwState & EV_IS_VER2) != 0 ? "接口版本=2" : "接口版本=1");
	if ((eventInfo.m_dwState & EV_IS_VER2) != 0)
		AppendNamedField(fields, "返回类型编号", FormatMetadataBits(eventInfo.m_dtRetDataType));
	if (!stateLabels.empty()) {
		AppendNamedField(fields, "属性", JoinTextParts(stateLabels, "|"));
	}
	lines.push_back(JoinCommaFields(fields));

	if (!eventExplain.empty()) {
		lines.push_back(indent + "  说明：" + eventExplain);
	}
	if (eventInfo.m_nArgCount == 0) {
		return;
	}
	if (eventInfo.m_pEventArgInfo == nullptr ||
		eventInfo.m_nArgCount < 0 || eventInfo.m_nArgCount > kMaxSupportLibraryArrayCount) {
		lines.push_back(indent + "  参数：<无法读取>");
		return;
	}

	const bool isVersion2 = (eventInfo.m_dwState & EV_IS_VER2) != 0;
	if (isVersion2) {
		if (!IsReadableMemoryRange(
				eventInfo.m_pEventArgInfo,
				sizeof(EVENT_ARG_INFO2) * static_cast<size_t>(eventInfo.m_nArgCount))) {
			lines.push_back(indent + "  参数：<无法读取>");
			return;
		}
		for (int argIndex = 0; argIndex < eventInfo.m_nArgCount; ++argIndex) {
			const EVENT_ARG_INFO2& arg = eventInfo.m_pEventArgInfo[argIndex];
			const auto argStateLabels = BuildEventArgumentStateLabels(arg.m_dwState);
			std::vector<std::string> argFields;
			argFields.emplace_back(indent + "  .参数 " + DisplayNameOrPlaceholder(ReadAnsiText(arg.m_szName)));
			argFields.emplace_back(DecodeSupportLibraryDataType(arg.m_dtDataType, libInfo));
			argFields.emplace_back("参数索引=" + std::to_string(argIndex));
			AppendNamedField(argFields, "类型编号", FormatMetadataBits(arg.m_dtDataType));
			AppendNamedField(argFields, "状态标志", FormatMetadataBits(arg.m_dwState));
			if (!argStateLabels.empty()) {
				AppendNamedField(argFields, "属性", JoinTextParts(argStateLabels, "|"));
			}
			AppendNamedField(argFields, "说明", ReadAnsiText(arg.m_szExplain));
			lines.push_back(JoinCommaFields(argFields));
		}
		return;
	}

	const auto* oldArgs = reinterpret_cast<const EVENT_ARG_INFO*>(eventInfo.m_pEventArgInfo);
	if (!IsReadableMemoryRange(
			oldArgs,
			sizeof(EVENT_ARG_INFO) * static_cast<size_t>(eventInfo.m_nArgCount))) {
		lines.push_back(indent + "  参数：<无法读取>");
		return;
	}
	for (int argIndex = 0; argIndex < eventInfo.m_nArgCount; ++argIndex) {
		const EVENT_ARG_INFO& arg = oldArgs[argIndex];
		std::vector<std::string> argFields;
		argFields.emplace_back(indent + "  .参数 " + DisplayNameOrPlaceholder(ReadAnsiText(arg.m_szName)));
		argFields.emplace_back((arg.m_dwState & EAS_IS_BOOL_ARG) != 0 ? "逻辑型" : "整数型");
		argFields.emplace_back("参数索引=" + std::to_string(argIndex));
		AppendNamedField(argFields, "状态标志", FormatMetadataBits(arg.m_dwState));
		AppendNamedField(argFields, "说明", ReadAnsiText(arg.m_szExplain));
		lines.push_back(JoinCommaFields(argFields));
	}
}

bool IsVersion2EventTable(const LIB_DATA_TYPE_INFO& dataType)
{
	if (dataType.m_nEventCount <= 0 ||
		dataType.m_nEventCount > kMaxSupportLibraryArrayCount ||
		dataType.m_pEventBegin == nullptr ||
		!IsReadableMemoryRange(dataType.m_pEventBegin, sizeof(EVENT_INFO))) {
		return false;
	}
	const auto* first = reinterpret_cast<const EVENT_INFO*>(dataType.m_pEventBegin);
	return (first->m_dwState & EV_IS_VER2) != 0;
}

bool IsReadableEventTable(const LIB_DATA_TYPE_INFO& dataType, const bool version2)
{
	if (dataType.m_nEventCount <= 0 ||
		dataType.m_nEventCount > kMaxSupportLibraryArrayCount ||
		dataType.m_pEventBegin == nullptr) {
		return false;
	}
	const size_t stride = version2 ? sizeof(EVENT_INFO2) : sizeof(EVENT_INFO);
	return IsReadableMemoryRange(
		dataType.m_pEventBegin,
		stride * static_cast<size_t>(dataType.m_nEventCount));
}

void AppendDataTypeDetails(
	std::vector<std::string>& lines,
	const LIB_DATA_TYPE_INFO& dataType,
	const LIB_INFO* libInfo,
	const bool isCom)
{
	const std::string typeName = ReadAnsiText(dataType.m_szName);
	const std::string typeExplain = ReadAnsiText(dataType.m_szExplain);
	const std::string typeEnglishName = ReadAnsiText(dataType.m_szEgName);
	const auto stateLabels = BuildDataTypeStateLabels(dataType.m_dwState);
	const bool usesProperties = support_library_runtime::UsesPropertyTable(dataType, isCom);

	std::vector<std::string> headerFields;
	headerFields.emplace_back(".数据类型 " + DisplayNameOrPlaceholder(typeName));
	AppendNamedField(headerFields, "类型", DecodeDataTypeKind(dataType));
	headerFields.emplace_back("类型索引=" + std::to_string(&dataType - libInfo->m_pDataType));
	AppendNamedField(headerFields, "状态标志", FormatMetadataBits(dataType.m_dwState));
	AppendNamedField(headerFields, "支持平台", DecodeMetadataPlatforms(dataType.m_dwState, 0));
	if (usesProperties) headerFields.emplace_back("属性数=" + std::to_string(dataType.m_nPropertyCount));
	headerFields.emplace_back("成员数=" + std::to_string(usesProperties ? dataType.m_nPropertyCount : dataType.m_nElementCount));
	headerFields.emplace_back("事件数=" + std::to_string(dataType.m_nEventCount));
	headerFields.emplace_back("成员命令数=" + std::to_string(dataType.m_nCmdCount));
	AppendNamedField(headerFields, "英文名", typeEnglishName);
	if (!stateLabels.empty()) {
		AppendNamedField(headerFields, "属性", JoinTextParts(stateLabels, "|"));
	}
	lines.push_back(JoinCommaFields(headerFields));

	if (!typeExplain.empty()) {
		lines.push_back("  说明：" + typeExplain);
	}

	if (usesProperties) {
		if (dataType.m_nPropertyCount > 0 &&
			dataType.m_nPropertyCount <= kMaxSupportLibraryArrayCount &&
			dataType.m_pPropertyBegin != nullptr &&
			IsReadableMemoryRange(
				dataType.m_pPropertyBegin,
				sizeof(UNIT_PROPERTY) * static_cast<size_t>(dataType.m_nPropertyCount))) {
			for (int propertyIndex = 0; propertyIndex < dataType.m_nPropertyCount; ++propertyIndex) {
				AppendPropertyMemberLine(lines, dataType.m_pPropertyBegin[propertyIndex], propertyIndex, "  ");
			}
		}
		else if (dataType.m_nPropertyCount != 0) {
			lines.push_back("  属性表：<无法读取>，声明数量=" + std::to_string(dataType.m_nPropertyCount));
		}
	}
	else if (dataType.m_nElementCount > 0 &&
		dataType.m_nElementCount <= kMaxSupportLibraryArrayCount &&
		dataType.m_pElementBegin != nullptr &&
		IsReadableMemoryRange(
			dataType.m_pElementBegin,
			sizeof(LIB_DATA_TYPE_ELEMENT) * static_cast<size_t>(dataType.m_nElementCount))) {
		for (int memberIndex = 0; memberIndex < dataType.m_nElementCount; ++memberIndex) {
			AppendElementMemberLine(lines, dataType, dataType.m_pElementBegin[memberIndex], libInfo, "  ");
		}
	}

	const bool eventTableVersion2 = IsVersion2EventTable(dataType);
	if (IsReadableEventTable(dataType, eventTableVersion2)) {
		const size_t eventStride = eventTableVersion2 ? sizeof(EVENT_INFO2) : sizeof(EVENT_INFO);
		for (int eventIndex = 0; eventIndex < dataType.m_nEventCount; ++eventIndex) {
			const auto* address = reinterpret_cast<const std::uint8_t*>(dataType.m_pEventBegin) +
				eventStride * static_cast<size_t>(eventIndex);
			// The old structure is a strict prefix of EVENT_INFO2.  The event
			// formatter only reads that common prefix when the table is legacy.
			AppendEventDetails(
				lines,
				*reinterpret_cast<const EVENT_INFO2*>(address),
				libInfo,
				eventIndex,
				"  ");
		}
	}

	else if (dataType.m_nEventCount != 0) {
		lines.push_back("  事件表：<无法读取>，声明数量=" + std::to_string(dataType.m_nEventCount));
	}

	if (dataType.m_nCmdCount > 0 &&
		dataType.m_nCmdCount <= kMaxSupportLibraryArrayCount &&
		dataType.m_pnCmdsIndex != nullptr &&
		IsReadableMemoryRange(
			dataType.m_pnCmdsIndex,
			sizeof(int) * static_cast<size_t>(dataType.m_nCmdCount)) &&
		libInfo->m_pBeginCmdInfo != nullptr &&
		IsReadableMemoryRange(
			libInfo->m_pBeginCmdInfo,
			sizeof(CMD_INFO) * static_cast<size_t>(libInfo->m_nCmdCount))) {
		for (int cmdIndex = 0; cmdIndex < dataType.m_nCmdCount; ++cmdIndex) {
			const int globalCmdIndex = dataType.m_pnCmdsIndex[cmdIndex];
			if (globalCmdIndex < 0 || globalCmdIndex >= libInfo->m_nCmdCount ||
				!IsValidCommandEntry(libInfo->m_pBeginCmdInfo[globalCmdIndex])) {
				continue;
			}
			AppendCommandDetails(lines, libInfo->m_pBeginCmdInfo[globalCmdIndex], libInfo, "  ", ".成员命令");
		}
	}
}

struct LoadedSupportLibraryDump {
	std::string headerUtf8;
	std::string fileName;
	std::string name;
	std::string guid;
	std::string author;
	std::string explain;
	int majorVersion = 0;
	int minorVersion = 0;
	int buildNumber = 0;
	int commandCount = 0;
	int dataTypeCount = 0;
	int constantCount = 0;
	std::vector<std::string> lines;
};

struct PendingSupportLibraryExport {
	size_t dependencyIndex = 0;
	std::filesystem::path resolvedPath;
	std::string resolvedKey;
	std::string fallbackName;
};

struct SupportLibraryTaskResult {
	bool loaded = false;
	LoadedSupportLibraryDump dump;
	std::string warning;
};

struct SupportLibraryAnnotationEntry {
	size_t dependencyIndex = 0;
	std::string resolvedKey;
	size_t pendingExportIndex = static_cast<size_t>(-1);
};

// 加载原生支持库并取得 GetNewInf 返回的 LIB_INFO；失败时返回空并写入错误文本。
const LIB_INFO* LoadNativeLibraryInfo(const std::filesystem::path& filePath, std::string& outError)
{
	// GetNewInf 和通知回调都是可执行代码，必须先解析导入并完成 DLL 初始化。
	// DONT_RESOLVE_DLL_REFERENCES 只适合检查映像，不能靠调用后的元数据猜测是否需要初始化。
	const HMODULE module = LoadLibraryExW(filePath.c_str(), nullptr, 0);
	if (module == nullptr) {
		const DWORD errorCode = GetLastError();
		outError = "LoadLibraryEx failed (Win32 error=" + std::to_string(errorCode) + ")";
		runtime_logger::Write(runtime_logger::Level::Warning,
			"support_library_native_load_failed: path=" + PathToUtf8(filePath) + ", " +
			runtime_logger::DescribeWin32Error(errorCode));
		SetLastError(errorCode);
		return nullptr;
	}
	// 保持已初始化支持库驻留：第三方库可能注册回调或启动线程，不能在读取元数据后卸载。
	const auto getInfoProc = reinterpret_cast<PFN_GET_LIB_INFO>(GetProcAddress(module, FUNCNAME_GET_LIB_INFO));
	if (getInfoProc == nullptr) {
		outError = "GetNewInf not found";
		runtime_logger::Write(runtime_logger::Level::Error,
			"support_library_metadata_failed: path=" + PathToUtf8(filePath) + ", reason=" + outError);
		return nullptr;
	}
	DWORD exceptionCode = 0;
	const LIB_INFO* libInfo = support_library_runtime::CallGetLibInfo(getInfoProc, &exceptionCode);
	if (libInfo == nullptr || !IsReadableMemoryRange(libInfo, sizeof(LIB_INFO))) {
		outError = "GetNewInf returned invalid LIB_INFO";
		if (exceptionCode != 0) {
			std::ostringstream details;
			details << "GetNewInf raised exception 0x" << std::hex << exceptionCode;
			outError = details.str();
		}
		runtime_logger::Write(runtime_logger::Level::Error,
			"support_library_metadata_failed: path=" + PathToUtf8(filePath) + ", reason=" + outError);
		return nullptr;
	}
	return libInfo;
}

bool TryLoadSupportLibraryDump(
	const std::filesystem::path& filePath,
	LoadedSupportLibraryDump& outDump,
	std::string& outError,
	LibraryMetadata* outMetadata = nullptr,
	bool includeDumpText = true)
{
	outDump = {};
	outError.clear();
	if (outMetadata != nullptr) {
		*outMetadata = {};
	}
	const bool previousStringEncoding = g_supportLibraryStringsAreUtf8;
	struct RestoreStringEncoding {
		bool previous;
		~RestoreStringEncoding() { g_supportLibraryStringsAreUtf8 = previous; }
	} restoreStringEncoding { previousStringEncoding };
	runtime_logger::Write(runtime_logger::Level::Info,
		"support_library_load_begin: path=" + PathToUtf8(filePath));

	// 包装会话需覆盖整个读取过程，返回前才通知运行库释放其生成的 LIB_INFO。
	com_wrapper_library::Session wrapperSession;
	const LIB_INFO* libInfo = nullptr;
	const bool isCom = com_wrapper_library::IsWrapperLibraryFile(filePath);
	if (isCom) {
		if (!wrapperSession.Load(filePath, outError)) {
			const DWORD errorCode = GetLastError();
			runtime_logger::Write(runtime_logger::Level::Warning,
				"support_library_wrapper_load_failed: path=" + PathToUtf8(filePath) + ", reason=" + outError);
			SetLastError(errorCode);
			return false;
		}
		libInfo = wrapperSession.Info();
	}
	else {
		libInfo = LoadNativeLibraryInfo(filePath, outError);
		if (libInfo == nullptr) return false;
	}
	g_supportLibraryStringsAreUtf8 = DetectUtf8MetadataStrings(libInfo);
	std::string commandTableError;
	if (libInfo->m_nCmdCount < 0 || libInfo->m_nCmdCount > kMaxSupportLibraryArrayCount) {
		commandTableError = "command_count_invalid";
	} else if (libInfo->m_nCmdCount > 0 && !IsReadableMemoryRange(libInfo->m_pBeginCmdInfo,
		sizeof(CMD_INFO) * static_cast<size_t>(libInfo->m_nCmdCount))) {
		commandTableError = "command_table_unreadable";
	}
	if (!commandTableError.empty()) {
		runtime_logger::Write(runtime_logger::Level::Error,
			"support_library_command_table_invalid: path=" + PathToUtf8(filePath) +
			", declared_commands=" + std::to_string(libInfo->m_nCmdCount) + ", reason=" + commandTableError);
	}

	outDump.fileName = PathToUtf8(filePath.filename());
	outDump.name = ReadAnsiText(libInfo->m_szName);
	outDump.guid = ReadAnsiText(libInfo->m_szGuid);
	outDump.author = ReadAnsiText(libInfo->m_szAuthor);
	outDump.explain = ReadAnsiText(libInfo->m_szExplain);
	outDump.majorVersion = libInfo->m_nMajorVersion;
	outDump.minorVersion = libInfo->m_nMinorVersion;
	outDump.buildNumber = libInfo->m_nBuildNumber;

	if (outMetadata != nullptr) {
		outMetadata->filePath = filePath;
		outMetadata->fileName = PathToUtf8(filePath.filename());
		outMetadata->name = outDump.name;
		outMetadata->guid = outDump.guid;
		outMetadata->state = libInfo->m_dwState;
		outMetadata->majorVersion = outDump.majorVersion;
		outMetadata->minorVersion = outDump.minorVersion;
		outMetadata->buildNumber = outDump.buildNumber;
		outMetadata->declaredCommandCount = libInfo->m_nCmdCount;
		outMetadata->commandTableError = commandTableError;
	}

	// 符号解析只需要结构化元数据，避免重复格式化随后被丢弃的完整说明文本。
	std::vector<std::string>& lines = outDump.lines;
	if (includeDumpText) {
		// 支持库文本采用本机编码，文件路径来自宽字符 API，分别转成 UTF-8 后拼接。
		std::ostringstream header;
		if (!outDump.name.empty()) header << "支持库名称：" << outDump.name << "\r\n";
		header << "版本：" << outDump.majorVersion << '.' << outDump.minorVersion << '.' << outDump.buildNumber << "\r\n";
		if (!outDump.author.empty()) header << "作者：" << outDump.author << "\r\n";
		header << "文件路径：";
		outDump.headerUtf8 = LocalToUtf8Text(header.str()) + PathToUtf8(filePath);
		if (!outDump.explain.empty()) {
			lines.push_back("说明：" + outDump.explain);
		}
	}

	if (libInfo->m_nCmdCount > 0 &&
		libInfo->m_nCmdCount <= kMaxSupportLibraryArrayCount &&
		libInfo->m_pBeginCmdInfo != nullptr &&
		IsReadableMemoryRange(
			libInfo->m_pBeginCmdInfo,
			sizeof(CMD_INFO) * static_cast<size_t>(libInfo->m_nCmdCount))) {
		for (int i = 0; i < libInfo->m_nCmdCount; ++i) {
			const auto& command = libInfo->m_pBeginCmdInfo[i];
			if (!IsValidCommandEntry(command)) continue;
			if (includeDumpText) {
				lines.push_back("");
				if (outDump.commandCount == 0) lines.push_back("[命令]");
				AppendCommandDetails(lines, command, libInfo, "", ".命令");
			}
			++outDump.commandCount;
		}

		if (outMetadata != nullptr) {
			const INT_PTR namesAddress = CallNotifyLibrarySafely(libInfo->m_pfnNotify, NL_GET_CMD_FUNC_NAMES);
			const auto* executeNames = namesAddress == 0 || namesAddress == NR_ERR
				? nullptr
				: reinterpret_cast<const char* const*>(static_cast<std::uintptr_t>(namesAddress));
			const bool namesReadable = executeNames != nullptr && IsReadableMemoryRange(
				executeNames,
				sizeof(const char*) * static_cast<size_t>(libInfo->m_nCmdCount));
			outMetadata->commands.reserve(static_cast<size_t>(libInfo->m_nCmdCount));
			for (int i = 0; i < libInfo->m_nCmdCount; ++i) {
				const CMD_INFO& source = libInfo->m_pBeginCmdInfo[i];
				CommandMetadata command;
				command.index = static_cast<size_t>(i);
				// 元数据按原始命令编号寻址，损坏条目保留空槽。
				if (!IsValidCommandEntry(source)) {
					outMetadata->commands.push_back(std::move(command));
					continue;
				}
				command.name = ReadAnsiText(source.m_szName);
				command.englishName = ReadAnsiText(source.m_szEgName);
				command.executeSymbol = namesReadable ? ReadAnsiText(executeNames[i]) : std::string();
				command.category = source.m_shtCategory;
				command.state = source.m_wState;
				command.returnType = source.m_dtRetValType;
				if (source.m_nArgCount > 0) {
					command.arguments.reserve(static_cast<size_t>(source.m_nArgCount));
					for (int argumentIndex = 0; argumentIndex < source.m_nArgCount; ++argumentIndex) {
						const ARG_INFO& argumentSource = source.m_pBeginArgInfo[argumentIndex];
						ArgumentMetadata argument;
						argument.name = ReadAnsiText(argumentSource.m_szName);
						argument.dataType = argumentSource.m_dtType;
						argument.state = argumentSource.m_dwState;
						argument.defaultValue = argumentSource.m_nDefault;
						command.arguments.push_back(std::move(argument));
					}
				}
				outMetadata->commands.push_back(std::move(command));
			}
		}
	}

	if (libInfo->m_nDataTypeCount > 0 &&
		libInfo->m_nDataTypeCount <= kMaxSupportLibraryArrayCount &&
		libInfo->m_pDataType != nullptr &&
		IsReadableMemoryRange(
			libInfo->m_pDataType,
			sizeof(LIB_DATA_TYPE_INFO) * static_cast<size_t>(libInfo->m_nDataTypeCount))) {
		outDump.dataTypeCount = libInfo->m_nDataTypeCount;
		if (includeDumpText) {
			lines.push_back("");
			lines.push_back("[数据类型]");
			for (int i = 0; i < libInfo->m_nDataTypeCount; ++i) {
				if (i != 0) {
					lines.push_back("");
				}
				AppendDataTypeDetails(lines, libInfo->m_pDataType[i], libInfo, isCom);
			}
		}

		if (outMetadata != nullptr) {
			outMetadata->dataTypes.reserve(static_cast<size_t>(libInfo->m_nDataTypeCount));
			for (int i = 0; i < libInfo->m_nDataTypeCount; ++i) {
				const LIB_DATA_TYPE_INFO& source = libInfo->m_pDataType[i];
				DataTypeMetadata dataType;
				dataType.index = static_cast<size_t>(i);
				dataType.name = ReadAnsiText(source.m_szName);
				dataType.englishName = ReadAnsiText(source.m_szEgName);
				dataType.state = source.m_dwState;
				if (source.m_nCmdCount > 0 && source.m_nCmdCount <= kMaxSupportLibraryArrayCount &&
					source.m_pnCmdsIndex != nullptr && IsReadableMemoryRange(
						source.m_pnCmdsIndex,
						sizeof(INT) * static_cast<size_t>(source.m_nCmdCount))) {
					for (int commandIndex = 0; commandIndex < source.m_nCmdCount; ++commandIndex) {
						const INT value = source.m_pnCmdsIndex[commandIndex];
						if (value >= 0 && static_cast<size_t>(value) < outMetadata->commands.size() &&
							IsValidCommandEntry(libInfo->m_pBeginCmdInfo[value])) {
							dataType.commandIndexes.push_back(static_cast<size_t>(value));
						}
					}
				}
				if (source.m_nElementCount > 0 && source.m_nElementCount <= kMaxSupportLibraryArrayCount &&
					source.m_pElementBegin != nullptr && IsReadableMemoryRange(
						source.m_pElementBegin,
						sizeof(LIB_DATA_TYPE_ELEMENT) * static_cast<size_t>(source.m_nElementCount))) {
					for (int elementIndex = 0; elementIndex < source.m_nElementCount; ++elementIndex) {
						const LIB_DATA_TYPE_ELEMENT& elementSource = source.m_pElementBegin[elementIndex];
						DataTypeElementMetadata element;
						element.name = ReadAnsiText(elementSource.m_szName);
						element.englishName = ReadAnsiText(elementSource.m_szEgName);
						element.dataType = elementSource.m_dtType;
						element.state = elementSource.m_dwState;
						element.defaultValue = elementSource.m_nDefault;
						element.isArray = elementSource.m_pArySpec != nullptr;
						dataType.elements.push_back(std::move(element));
					}
				}
				if (support_library_runtime::UsesPropertyTable(source, isCom) && source.m_nPropertyCount > 0 &&
					source.m_nPropertyCount <= kMaxSupportLibraryArrayCount && IsReadableMemoryRange(
						source.m_pPropertyBegin, sizeof(UNIT_PROPERTY) * source.m_nPropertyCount)) {
					for (int index = 0; index < source.m_nPropertyCount; ++index) {
						dataType.propertyNames.push_back(ReadAnsiText(source.m_pPropertyBegin[index].m_szName));
						dataType.propertyTypes.push_back(source.m_pPropertyBegin[index].m_shtType);
						dataType.propertyStates.push_back(source.m_pPropertyBegin[index].m_wState);
					}
				}
				// 普通 FNE 的窗口可省略公共属性；InitCtl 的事件类型则确实没有属性。
				if (!isCom && dataType.propertyNames.empty() && support_library_runtime::UsesPropertyTable(source) &&
					(source.m_dwState & LDT_WIN_UNIT) != 0) {
					static const UNIT_PROPERTY fixedProperties[] = { FIXED_WIN_UNIT_PROPERTY };
					for (const auto& property : fixedProperties) {
						dataType.propertyNames.push_back(ReadAnsiText(property.m_szName));
						dataType.propertyTypes.push_back(property.m_shtType);
						dataType.propertyStates.push_back(property.m_wState);
					}
				}
				const bool version2 = IsVersion2EventTable(source);
				if (IsReadableEventTable(source, version2)) {
					const size_t stride = version2 ? sizeof(EVENT_INFO2) : sizeof(EVENT_INFO);
					const auto* first = reinterpret_cast<const BYTE*>(source.m_pEventBegin);
					for (int index = 0; index < source.m_nEventCount; ++index) {
						const auto* event = reinterpret_cast<const EVENT_INFO*>(first + index * stride);
						dataType.eventNames.push_back(ReadAnsiText(event->m_szName));
						dataType.eventStates.push_back(event->m_dwState);
					}
				}
				outMetadata->dataTypes.push_back(std::move(dataType));
			}
		}
	}

	if (libInfo->m_nLibConstCount > 0 &&
		libInfo->m_nLibConstCount <= kMaxSupportLibraryArrayCount &&
		libInfo->m_pLibConst != nullptr &&
		IsReadableMemoryRange(
			libInfo->m_pLibConst,
			sizeof(LIB_CONST_INFO) * static_cast<size_t>(libInfo->m_nLibConstCount))) {
		outDump.constantCount = libInfo->m_nLibConstCount;
		if (includeDumpText) {
			lines.push_back("");
			lines.push_back("[常量]");
			for (int i = 0; i < libInfo->m_nLibConstCount; ++i) {
				const LIB_CONST_INFO& item = libInfo->m_pLibConst[i];
				const std::string name = ReadAnsiText(item.m_szName);
				const std::string explain = ReadAnsiText(item.m_szExplain);
				const std::string englishName = ReadAnsiText(item.m_szEgName);
				std::vector<std::string> fields;
				fields.emplace_back(".常量 " + DisplayNameOrPlaceholder(name));
				fields.emplace_back(DecodeSupportLibraryConstType(item.m_shtType));
				AppendNamedField(fields, "值", DecodeSupportLibraryConstValue(item));
				AppendNamedField(fields, "英文名", englishName);
				AppendNamedField(fields, "说明", explain);
				lines.push_back(JoinCommaFields(fields));
			}
		}

		if (outMetadata != nullptr) {
			outMetadata->constants.reserve(static_cast<size_t>(libInfo->m_nLibConstCount));
			for (int i = 0; i < libInfo->m_nLibConstCount; ++i) {
				const LIB_CONST_INFO& source = libInfo->m_pLibConst[i];
				ConstantMetadata constant;
				constant.index = static_cast<size_t>(i);
				constant.name = ReadAnsiText(source.m_szName);
				constant.englishName = ReadAnsiText(source.m_szEgName);
				constant.type = source.m_shtType;
				constant.numberValue = source.m_dbValue;
				constant.textValue = ReadAnsiText(source.m_szText);
				outMetadata->constants.push_back(std::move(constant));
			}
		}
	}

	if (outMetadata != nullptr) {
		const INT_PTR notifyNameAddress = CallNotifyLibrarySafely(libInfo->m_pfnNotify, NL_GET_NOTIFY_LIB_FUNC_NAME);
		if (notifyNameAddress != 0 && notifyNameAddress != NR_ERR) {
			outMetadata->notifySymbol = ReadAnsiText(reinterpret_cast<const char*>(
				static_cast<std::uintptr_t>(notifyNameAddress)));
		}
		const INT_PTR dependenciesAddress = CallNotifyLibrarySafely(libInfo->m_pfnNotify, NL_GET_DEPENDENT_LIBS);
		if (dependenciesAddress != 0 && dependenciesAddress != NR_ERR) {
			outMetadata->dependentLibraries = ReadNullSeparatedStringList(
				reinterpret_cast<const char*>(static_cast<std::uintptr_t>(dependenciesAddress)),
				kMaxSupportLibraryArrayCount);
		}
	}

	runtime_logger::Write(runtime_logger::Level::Info,
		"support_library_loaded: path=" + PathToUtf8(filePath) +
		", commands=" + std::to_string(outDump.commandCount) +
		", data_types=" + std::to_string(outDump.dataTypeCount) +
		", constants=" + std::to_string(outDump.constantCount));
	return true;
}

std::string BuildDumpTextUtf8(const LoadedSupportLibraryDump& dump)
{
	std::ostringstream body;
	for (const auto& line : dump.lines) body << "\r\n" << line;
	return dump.headerUtf8 + LocalToUtf8Text(body.str());
}

std::string ResolveDependencyLibraryName(const e2txt::Dependency& dependency)
{
	if (!TrimAsciiCopy(dependency.fileName).empty()) {
		return TrimAsciiCopy(dependency.fileName);
	}
	if (!TrimAsciiCopy(dependency.name).empty()) {
		return TrimAsciiCopy(dependency.name);
	}
	return std::string();
}

bool IsEquivalentDependency(const e2txt::Dependency& left, const e2txt::Dependency& right)
{
	if (left.kind != right.kind) {
		return false;
	}

	if (left.kind == e2txt::DependencyKind::ECom) {
		return ToLowerAsciiCopy(TrimAsciiCopy(left.path)) == ToLowerAsciiCopy(TrimAsciiCopy(right.path));
	}

	const std::string leftFile = ToLowerAsciiCopy(TrimAsciiCopy(left.fileName));
	const std::string rightFile = ToLowerAsciiCopy(TrimAsciiCopy(right.fileName));
	const std::string leftGuid = ToLowerAsciiCopy(TrimAsciiCopy(left.guid));
	const std::string rightGuid = ToLowerAsciiCopy(TrimAsciiCopy(right.guid));
	if (!leftGuid.empty() || !rightGuid.empty()) {
		return leftFile == rightFile && leftGuid == rightGuid;
	}
	return leftFile == rightFile;
}

}  // namespace

std::string GetPropertyDataTypeName(const std::int16_t propertyType)
{
	return DecodeUnitPropertyDataType(propertyType);
}

bool LoadSupportLibraryMetadata(
	const std::filesystem::path& inputPath,
	LibraryMetadata& outMetadata,
	std::string& outError)
{
	// 同一进程内缓存已失败的支持库路径，避免对损坏或不兼容 DLL 二次加载导致崩溃。
	static std::mutex failedCacheMutex;
	static std::unordered_map<std::string, std::string> failedMetadataCache;
	std::error_code normEc;
	const std::filesystem::path normalizedPath =
		std::filesystem::absolute(inputPath, normEc).lexically_normal();
	const std::string cacheKey = ToLowerAsciiCopy(PathToUtf8(normEc ? inputPath : normalizedPath));
	{
		std::lock_guard<std::mutex> lock(failedCacheMutex);
		if (const auto it = failedMetadataCache.find(cacheKey); it != failedMetadataCache.end()) {
			outMetadata = {};
			outError = it->second;
			return false;
		}
	}

	const auto recordFailure = [&](const std::string& reason) {
		std::lock_guard<std::mutex> lock(failedCacheMutex);
		failedMetadataCache.emplace(cacheKey, reason.empty() ? std::string("support_library_metadata_load_failed") : reason);
		return false;
	};

	LoadedSupportLibraryDump ignoredDump;
#ifdef _WIN64
	// COM 包装库始终由 x86 运行库读取，不能将包装文件当成 PE 探测。
	const bool isCom = com_wrapper_library::IsWrapperLibraryFile(inputPath);
	if (!isCom && TryLoadSupportLibraryDump(inputPath, ignoredDump, outError, &outMetadata, false)) return true;
	if (isCom || outError == "LoadLibraryEx failed (Win32 error=" + std::to_string(ERROR_BAD_EXE_FORMAT) + ")") {
		outMetadata = {};
		runtime_logger::Write(runtime_logger::Level::Info,
			"support_library_x86_worker_begin: path=" + PathToUtf8(inputPath));
		nlohmann::json response;
		if (!e2txt::InvokeFormControlWorker(
			{{"operation", "library_metadata"}, {"path", PathToUtf8(inputPath)}}, response, &outError)) {
			runtime_logger::Write(runtime_logger::Level::Error,
				"support_library_x86_worker_failed: path=" + PathToUtf8(inputPath) + ", reason=" + outError);
			return recordFailure(outError);
		}
		outMetadata = response.at("metadata").get<LibraryMetadata>();
		outMetadata.filePath = inputPath;
		outError.clear();
		runtime_logger::Write(runtime_logger::Level::Info,
			"support_library_x86_worker_loaded: path=" + PathToUtf8(inputPath));
		return true;
	}
	return recordFailure(outError);
#else
	if (TryLoadSupportLibraryDump(inputPath, ignoredDump, outError, &outMetadata, false)) return true;
	return recordFailure(outError);
#endif
}

bool ReadPublicInfoText(const std::filesystem::path& path, PublicInfoText& output, std::string& error)
{
	LoadedSupportLibraryDump dump;
#ifdef _WIN64
	const bool isCom = com_wrapper_library::IsWrapperLibraryFile(path);
	const bool loaded = !isCom && TryLoadSupportLibraryDump(path, dump, error);
	if (isCom || (!loaded && error == "LoadLibraryEx failed (Win32 error=" + std::to_string(ERROR_BAD_EXE_FORMAT) + ")")) {
		nlohmann::json response;
		if (!e2txt::InvokeFormControlWorker(
			{{"operation", "library_dump"}, {"path", PathToUtf8(path)}}, response, &error)) return false;
		output = response.at("output").get<PublicInfoText>();
		error.clear();
		return true;
	}
	if (!loaded) return false;
#else
	if (!TryLoadSupportLibraryDump(path, dump, error)) return false;
#endif
	output.text = BuildDumpTextUtf8(dump);
	output.summary = "name=" + (dump.name.empty() ? PathToUtf8(path.filename()) : LocalToUtf8Text(dump.name)) +
		", commands=" + std::to_string(dump.commandCount) +
		", data_types=" + std::to_string(dump.dataTypeCount) +
		", constants=" + std::to_string(dump.constantCount);
	return true;
}

bool DumpSupportLibraryPublicInfoToFile(
	const std::filesystem::path& inputPath,
	const std::filesystem::path& outputPath,
	std::string& outSummary,
	std::string& outError)
{
	outSummary.clear();
	outError.clear();

	if (inputPath.empty()) {
		outError = "empty_support_library_input";
		return false;
	}
	if (outputPath.empty()) {
		outError = "empty_support_library_output";
		return false;
	}

	std::error_code ec;
	std::filesystem::path effectiveInputPath = std::filesystem::absolute(inputPath, ec);
	if (ec) {
		effectiveInputPath = inputPath;
	}

	PublicInfoText output;
	if (!ReadPublicInfoText(effectiveInputPath, output, outError)) {
		outError = "support_library_load_failed: " + PathToUtf8(effectiveInputPath) + " => " + outError;
		return false;
	}

	if (!WriteUtf8TextFileBom(outputPath, output.text)) {
		outError = "write_support_library_dump_failed: " + PathToUtf8(outputPath);
		return false;
	}
	outSummary = output.summary + ", output=" + PathToUtf8(outputPath);
	return true;
}

ExportResult ExportDependencies(
	const std::filesystem::path& sourcePath,
	const std::filesystem::path& outputDir,
	const std::vector<e2txt::Dependency>& dependencies,
	const size_t workerCount)
{
	ExportResult result;
	std::unordered_map<std::string, size_t> pendingExportIndexByResolvedPath;
	std::vector<PendingSupportLibraryExport> pendingExports;
	std::vector<SupportLibraryAnnotationEntry> annotationEntries;

	bool warnedAboutX64 = false;
	for (size_t dependencyIndex = 0; dependencyIndex < dependencies.size(); ++dependencyIndex) {
		const auto& dependency = dependencies[dependencyIndex];
		if (dependency.kind != e2txt::DependencyKind::ELib) {
			continue;
		}

		const std::string libraryName = ResolveDependencyLibraryName(dependency);
		if (libraryName.empty()) {
			e2txt::AddRuntimeWarning(Utf8Literal(u8"支持库依赖缺少 fileName/name，已跳过导出。"));
			continue;
		}

		std::filesystem::path resolvedPath;
		if (!ResolveSupportLibraryPath(sourcePath, libraryName, resolvedPath, Utf8PathToPath(dependency.resolvedPath))) {
			e2txt::AddRuntimeWarning(
				Utf8Literal(u8"未找到支持库依赖：") + libraryName);
			continue;
		}

		std::error_code ec;
		std::filesystem::path resolvedAbsolutePath = std::filesystem::absolute(resolvedPath, ec);
		if (ec) {
			resolvedAbsolutePath = resolvedPath;
		}
		const std::string resolvedKey = PathToUtf8(resolvedAbsolutePath.lexically_normal());
		if (const auto pendingExportIt = pendingExportIndexByResolvedPath.find(resolvedKey);
			pendingExportIt != pendingExportIndexByResolvedPath.end()) {
			annotationEntries.push_back(SupportLibraryAnnotationEntry {
				.dependencyIndex = dependencyIndex,
				.resolvedKey = resolvedKey,
				.pendingExportIndex = pendingExportIt->second,
			});
			continue;
		}

#if !defined(_M_IX86)
		result.annotations.push_back(DependencyAnnotation {
			.dependencyIndex = dependencyIndex,
			.resolvedPath = resolvedKey,
		});
		if (!warnedAboutX64) {
			e2txt::AddRuntimeWarning(
				Utf8Literal(u8"当前为 x64 版本，已跳过 elib 公开信息导出；如需生成 elib/*.txt，请使用 Win32 版 e-packager。"));
			warnedAboutX64 = true;
		}
#else
		const size_t pendingExportIndex = pendingExports.size();
		pendingExportIndexByResolvedPath[resolvedKey] = pendingExportIndex;
		annotationEntries.push_back(SupportLibraryAnnotationEntry {
			.dependencyIndex = dependencyIndex,
			.resolvedKey = resolvedKey,
			.pendingExportIndex = pendingExportIndex,
		});
		pendingExports.push_back(PendingSupportLibraryExport {
			.dependencyIndex = dependencyIndex,
			.resolvedPath = resolvedPath,
			.resolvedKey = resolvedKey,
			.fallbackName = dependency.name,
		});
#endif
	}

#if defined(_M_IX86)
	std::vector<SupportLibraryTaskResult> taskResults(pendingExports.size());
	e2txt::RunFixedThreadTasks(
		pendingExports.size(),
		workerCount,
		[&](const size_t taskIndex) {
		const auto& task = pendingExports[taskIndex];
		LoadedSupportLibraryDump dump;
		std::string loadError;
		SupportLibraryTaskResult taskResult;
		if (!TryLoadSupportLibraryDump(task.resolvedPath, dump, loadError)) {
			taskResult.warning =
				Utf8Literal(u8"支持库公开信息导出失败：") + PathToUtf8(task.resolvedPath) +
				" => " + loadError;
			taskResults[taskIndex] = std::move(taskResult);
			return;
		}

		taskResult.loaded = true;
		taskResult.dump = std::move(dump);
		taskResults[taskIndex] = std::move(taskResult);
	});

	std::unordered_map<std::string, int> exportedFileNames;
	std::vector<std::filesystem::path> outputFilePaths(pendingExports.size());
	std::vector<std::string> localWorkspaces(pendingExports.size());
	for (size_t taskIndex = 0; taskIndex < pendingExports.size(); ++taskIndex) {
		const auto& task = pendingExports[taskIndex];
		const auto& taskResult = taskResults[taskIndex];
		if (!taskResult.warning.empty()) {
			e2txt::AddRuntimeWarning(taskResult.warning);
		}
		if (!taskResult.loaded) {
			continue;
		}

		const auto& dump = taskResult.dump;
		std::string baseFileName = dump.name.empty() ? task.fallbackName : dump.name;
		if (TrimAsciiCopy(baseFileName).empty()) {
			baseFileName = task.resolvedPath.stem().string();
		}
		baseFileName = SanitizeFileName(baseFileName);
		const std::string normalizedBaseFileName = ToLowerAsciiCopy(baseFileName);
		const int duplicateIndex = ++exportedFileNames[normalizedBaseFileName];
		const std::string actualFileName =
			duplicateIndex <= 1 ? baseFileName + ".txt" : baseFileName + "_" + std::to_string(duplicateIndex) + ".txt";

		outputFilePaths[taskIndex] = outputDir / "elib" / std::filesystem::path(actualFileName);
		localWorkspaces[taskIndex] = PathToGenericUtf8(outputFilePaths[taskIndex].lexically_relative(outputDir));
	}

	std::vector<std::string> writeWarnings(pendingExports.size());
	std::vector<char> writeSucceeded(pendingExports.size(), 0);
	e2txt::RunFixedThreadTasks(
		pendingExports.size(),
		workerCount,
		[&](const size_t taskIndex) {
		if (!taskResults[taskIndex].loaded || outputFilePaths[taskIndex].empty()) {
			return;
		}
		if (!WriteUtf8TextFileBom(outputFilePaths[taskIndex], BuildDumpTextUtf8(taskResults[taskIndex].dump))) {
			writeWarnings[taskIndex] =
				Utf8Literal(u8"写入支持库公开信息失败：") + PathToUtf8(outputFilePaths[taskIndex]);
			return;
		}
		writeSucceeded[taskIndex] = 1;
	});

	for (size_t taskIndex = 0; taskIndex < pendingExports.size(); ++taskIndex) {
		if (!writeWarnings[taskIndex].empty()) {
			e2txt::AddRuntimeWarning(writeWarnings[taskIndex]);
		}
		if (writeSucceeded[taskIndex] != 0) {
			++result.exportedCount;
		}
	}

	for (const auto& entry : annotationEntries) {
		DependencyAnnotation annotation {
			.dependencyIndex = entry.dependencyIndex,
			.resolvedPath = entry.resolvedKey,
		};
		if (entry.pendingExportIndex < writeSucceeded.size() && writeSucceeded[entry.pendingExportIndex] != 0) {
			annotation.localWorkspace = localWorkspaces[entry.pendingExportIndex];
		}
		result.annotations.push_back(DependencyAnnotation {
			.dependencyIndex = annotation.dependencyIndex,
			.resolvedPath = annotation.resolvedPath,
			.localWorkspace = annotation.localWorkspace,
		});
	}
#endif

	return result;
}

bool TryBuildDependencyFromInput(
	const std::filesystem::path& sourcePath,
	const std::string& inputText,
	BuildDependencyResult& outResult,
	std::string& outError)
{
	outResult = {};
	outError.clear();

	const std::string trimmedInput = TrimAsciiCopy(inputText);
	if (trimmedInput.empty()) {
		outError = "empty_support_library_input";
		return false;
	}

	std::filesystem::path resolvedPath;
	const std::filesystem::path directPath(trimmedInput);
	std::error_code ec;
	if ((directPath.is_absolute() || trimmedInput.find('\\') != std::string::npos || trimmedInput.find('/') != std::string::npos) &&
		std::filesystem::exists(directPath, ec)) {
		resolvedPath = std::filesystem::absolute(directPath, ec);
		if (ec) {
			resolvedPath = directPath;
		}
	}
	else if (!ResolveSupportLibraryPath(sourcePath, trimmedInput, resolvedPath)) {
		outError = "support_library_not_found: " + trimmedInput;
		return false;
	}

	// 只需名称、GUID 和版本。x64 通过已有的 Win32 元数据进程读取 32 位支持库。
	LibraryMetadata dump;
	if (!LoadSupportLibraryMetadata(resolvedPath, dump, outError)) {
		outError = "support_library_load_failed: " + PathToUtf8(resolvedPath) + " => " + outError;
		return false;
	}

	e2txt::Dependency dependency;
	dependency.kind = e2txt::DependencyKind::ELib;
	// IDE 记录原生支持库的无扩展名文件名，而 COM/OCX 包装库记录带扩展名的描述文件名。
	dependency.fileName = com_wrapper_library::IsWrapperLibraryFile(resolvedPath)
		? resolvedPath.filename().string()
		: resolvedPath.stem().string();
	dependency.guid = dump.guid;
	dependency.versionText = std::to_string(dump.majorVersion) + "." + std::to_string(dump.minorVersion);
	dependency.name = dump.name.empty() ? dependency.fileName : dump.name;

	outResult.dependency = std::move(dependency);
	outResult.resolvedPath = PathToUtf8(resolvedPath);
	return true;
}

}  // namespace support_library_public_info

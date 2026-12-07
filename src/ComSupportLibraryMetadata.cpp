#include "ComSupportLibraryMetadata.h"

#include <Windows.h>
#include <OleAuto.h>
#include <wrl/client.h>

#include <charconv>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string_view>
#include <unordered_map>

#include <lib2.h>

#include "PathHelper.h"

#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "advapi32.lib")

namespace support_library_public_info {
namespace {

using Microsoft::WRL::ComPtr;

constexpr int kMaxTableSize = 65535;
constexpr UINT kNpkCodePage = 936;
// iPlot 的原工程编号显示，每个非枚举类型的显式命令之后还有 9 个槽。
constexpr int kComCommandSlotsPerType = 9;

struct WrapperType {
	int kind = 0;
	GUID guid{};
	GUID defaultInterface{};
	std::string name;
	std::vector<MEMBERID> commands;
	std::vector<MEMBERID> properties;
	std::vector<MEMBERID> events;
};

struct WrapperFile {
	bool ocx = false;
	GUID guid{};
	std::string guidText;
	std::string name;
	std::string description;
	int major = 0;
	int minor = 0;
	LCID locale = 0;
	std::vector<WrapperType> types;
	std::unordered_map<std::string, std::string> translations;
};

std::string_view Trim(std::string_view text)
{
	const auto first = text.find_first_not_of(" \t\r\n");
	return first == text.npos ? std::string_view{} : text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

std::string_view Take(std::string_view& text, const char delimiter)
{
	const auto end = text.find(delimiter);
	const auto part = Trim(text.substr(0, end));
	text = end == text.npos ? std::string_view{} : Trim(text.substr(end + 1));
	return part;
}

template<class Int>
bool ParseInt(const std::string_view text, Int& result)
{
	if (text.empty()) return false;
	const auto parsed = std::from_chars(text.data(), text.data() + text.size(), result);
	return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
}

bool ParseGuid(const std::string_view text, GUID& guid)
{
	return text.size() == 38 && text.front() == '{' && text.back() == '}' &&
		SUCCEEDED(CLSIDFromString(std::wstring(text.begin(), text.end()).c_str(), &guid));
}

std::string ToLocal(const std::wstring_view text)
{
	if (text.empty()) return {};
	const int size = WideCharToMultiByte(kNpkCodePage, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
	if (size <= 0) return {};
	std::string result(static_cast<size_t>(size), '\0');
	if (!WideCharToMultiByte(kNpkCodePage, 0, text.data(), static_cast<int>(text.size()), result.data(), size, nullptr, nullptr)) return {};
	return result;
}

bool TakeIds(std::string_view& text, std::vector<MEMBERID>& ids)
{
	text = Trim(text);
	if (text.empty() || text.front() != '{') return false;
	text.remove_prefix(1);
	const auto end = text.find('}');
	if (end == text.npos) return false;
	auto list = Trim(text.substr(0, end));
	while (!list.empty()) {
		MEMBERID id = 0;
		if (!ParseInt(Take(list, ','), id) || ids.size() >= kMaxTableSize) return false;
		ids.push_back(id);
		list = Trim(list);
	}
	text = Trim(text.substr(end + 1));
	return true;
}

bool ParseWrapper(const std::filesystem::path& path, WrapperFile& wrapper, std::string& error)
{
	std::ifstream input(path, std::ios::binary | std::ios::ate);
	const auto size = input.tellg();
	if (size <= 0 || size > 8 * 1024 * 1024) {
		error = "NPK 文件无法读取或大小不受支持";
		return false;
	}
	std::string bytes(static_cast<size_t>(size), '\0');
	if (!input.seekg(0) || !input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) {
		error = "NPK 文件读取不完整";
		return false;
	}
	if (bytes.compare(0, 3, "\xEF\xBB\xBF") == 0) {
		const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data() + 3, static_cast<int>(bytes.size() - 3), nullptr, 0);
		if (count <= 0) { error = "NPK 的 UTF-8 文本无效"; return false; }
		std::wstring wide(static_cast<size_t>(count), L'\0');
		MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data() + 3, static_cast<int>(bytes.size() - 3), wide.data(), count);
		bytes = ToLocal(wide);
	}

	if (bytes.find('\0') != std::string::npos ||
		MultiByteToWideChar(kNpkCodePage, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0) <= 0) {
		error = "NPK 的 GBK 文本无效";
		return false;
	}
	bool inInterfaces = false;
	bool hasHeader = false;
	bool hasLanguage = false;
	std::string_view lines(bytes);
	while (!lines.empty()) {
		auto line = Take(lines, '\n');
		if (line.substr(0, 2) == "@@") {
			line.remove_prefix(2);
			const auto section = Take(line, '=');
			if (section == "Lang" || section == "语言") {
				unsigned int language = 0;
				if (hasLanguage || hasHeader || !ParseInt(line, language)) { error = "NPK 的语言指令无效"; return false; }
				hasLanguage = true;
			}
			inInterfaces = section == "Interface" || section == "接口";
			const bool ocx = section == "OCX" || section == "组件";
			if (!ocx && section != "TypeLib" && section != "类型库") continue;
			const auto guid = Take(line, ',');
			if (hasHeader || !ParseGuid(guid, wrapper.guid)) { error = "NPK 的库标识无效"; return false; }
			hasHeader = true;
			wrapper.ocx = ocx;
			wrapper.guidText = guid;
			if (!wrapper.ocx) {
				auto version = Take(line, ',');
				const auto major = Take(version, '.');
				if (!ParseInt(major, wrapper.major) || !ParseInt(version, wrapper.minor) ||
					wrapper.major < 0 || wrapper.major > 65535 || wrapper.minor < 0 || wrapper.minor > 65535 ||
					!ParseInt(Take(line, ','), wrapper.locale)) { error = "NPK 的类型库版本或 LCID 无效"; return false; }
			}
			wrapper.name = Trim(line);
		} else if (const auto marker = line.substr(0, 4); marker == "##0 " || marker == "##1 ") {
			inInterfaces = false;
			const bool hidden = line[2] == '0';
			line.remove_prefix(4);
			const auto key = Take(line, '=');
			if (!key.empty() && (hidden || !line.empty())) {
				wrapper.translations.insert_or_assign(std::string(key), hidden ? std::string{} : std::string(line));
			}
		} else if (inInterfaces && !line.empty()) {
			WrapperType type;
			if (!ParseInt(Take(line, ','), type.kind) || type.kind < 0 || type.kind > 2 ||
				!ParseGuid(Take(line, ','), type.guid)) { error = "NPK 的接口记录无效"; return false; }
			type.name = Take(line, ',');
			if (type.name.empty() || !TakeIds(line, type.commands) || line.empty() || line.front() != ',' ||
				!TakeIds(line = line.substr(1), type.properties) || line.empty() || line.front() != ',' ||
				!TakeIds(line = line.substr(1), type.events) || !line.empty() || wrapper.types.size() >= kMaxTableSize) {
				error = "NPK 的接口成员表无效：" + type.name;
				return false;
			}
			wrapper.types.push_back(std::move(type));
		} else if (hasHeader && wrapper.types.empty() && wrapper.description.empty() && !line.empty()) {
			wrapper.description = line;
		}
	}
	if (!hasLanguage || !hasHeader || wrapper.types.empty()) { error = "NPK 缺少语言、库标识或接口表"; return false; }
	return true;
}

std::wstring ReadRegistration(const std::wstring& key, const REGSAM view)
{
	DWORD size = 0;
	const DWORD flags = RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | view;
	if (RegGetValueW(HKEY_CLASSES_ROOT, key.c_str(), nullptr, flags, nullptr, nullptr, &size) != ERROR_SUCCESS ||
		size < sizeof(wchar_t) || size > 65536) return {};
	std::wstring value(size / sizeof(wchar_t), L'\0');
	if (RegGetValueW(HKEY_CLASSES_ROOT, key.c_str(), nullptr, flags, nullptr, value.data(), &size) != ERROR_SUCCESS) return {};
	value.resize(value.find(L'\0'));
	if (value.size() >= 2 && value.front() == L'"' && value.back() == L'"') value = value.substr(1, value.size() - 2);
	return value;
}

bool LoadRegisteredWrapperTypeLib(WrapperFile& wrapper, ComPtr<ITypeLib>& library, std::string& error)
{
	const std::wstring guid(wrapper.guidText.begin(), wrapper.guidText.end());
	HRESULT lastError = TYPE_E_LIBNOTREGISTERED;
	for (const auto view : { RRF_SUBKEY_WOW6432KEY, RRF_SUBKEY_WOW6464KEY }) {
		if (wrapper.ocx) {
			const auto key = L"CLSID\\" + guid;
			const auto file = ReadRegistration(key + L"\\InprocServer32", view);
			if (file.empty()) continue;
			lastError = LoadTypeLibEx(file.c_str(), REGKIND_NONE, library.ReleaseAndGetAddressOf());
			if (FAILED(lastError)) continue;
			TLIBATTR* attrs = nullptr;
			if (SUCCEEDED(library->GetLibAttr(&attrs))) {
				wrapper.major = attrs->wMajorVerNum;
				wrapper.minor = attrs->wMinorVerNum;
				library->ReleaseTLibAttr(attrs);
			}
			const auto version = ToLocal(ReadRegistration(key + L"\\Version", view));
			std::string_view remaining(version);
			const auto majorText = Take(remaining, '.');
			int major = 0, minor = 0;
			if (ParseInt(majorText, major) && ParseInt(remaining, minor)) { wrapper.major = major; wrapper.minor = minor; }
			return true;
		}
		std::wostringstream key;
		key << L"TypeLib\\" << guid << L'\\' << std::hex << wrapper.major << L'.' << wrapper.minor << L'\\' << wrapper.locale;
		for (const auto system : { L"\\win32", L"\\win64" }) {
			const auto file = ReadRegistration(key.str() + system, view);
			if (file.empty()) continue;
			lastError = LoadTypeLibEx(file.c_str(), REGKIND_NONE, library.ReleaseAndGetAddressOf());
			if (FAILED(lastError)) continue;
			TLIBATTR* attrs = nullptr;
			if (FAILED(library->GetLibAttr(&attrs))) continue;
			const bool matches = IsEqualGUID(attrs->guid, wrapper.guid) &&
				attrs->wMajorVerNum == wrapper.major && attrs->wMinorVerNum == wrapper.minor;
			library->ReleaseTLibAttr(attrs);
			if (matches) return true;
			lastError = TYPE_E_LIBNOTREGISTERED;
		}
	}
	std::ostringstream message;
	message << "无法读取 NPK 对应的已注册 COM 类型库 " << wrapper.guidText << " (HRESULT=0x"
		<< std::hex << static_cast<unsigned long>(lastError) << ')';
	error = message.str();
	return false;
}

std::string GetMemberName(ITypeInfo& info, const MEMBERID id)
{
	BSTR name = nullptr;
	if (FAILED(info.GetDocumentation(id, &name, nullptr, nullptr, nullptr))) return {};
	const auto result = name == nullptr ? std::string{} : ToLocal({ name, SysStringLen(name) });
	SysFreeString(name);
	return result;
}

std::string Translate(const WrapperFile& file, const std::string& key, const std::string& fallback)
{
	const auto found = file.translations.find(key);
	return found != file.translations.end() ? found->second : fallback;
}

ComPtr<ITypeInfo> FindWrapperTypeInfo(ITypeLib& library, const WrapperType& input)
{
	ComPtr<ITypeInfo> info;
	if (input.guid != GUID{}) {
		library.GetTypeInfoOfGuid(input.guid, &info);
		return info;
	}
	const auto count = library.GetTypeInfoCount();
	for (UINT i = 0; i < count; ++i) {
		BSTR name = nullptr;
		if (FAILED(library.GetDocumentation(i, &name, nullptr, nullptr, nullptr))) continue;
		const bool matches = name != nullptr && ToLocal({ name, SysStringLen(name) }) == input.name;
		SysFreeString(name);
		if (!matches) continue;
		library.GetTypeInfo(i, &info);
		return info;
	}
	return {};
}

ComPtr<ITypeInfo> GetClassInterface(ITypeInfo& info, const bool source)
{
	TYPEATTR* attrs = nullptr;
	if (FAILED(info.GetTypeAttr(&attrs))) return {};
	const int count = attrs->cImplTypes;
	info.ReleaseTypeAttr(attrs);
	ComPtr<ITypeInfo> first;
	for (int index = 0; index < count; ++index) {
		int flags = 0;
		HREFTYPE ref = 0;
		ComPtr<ITypeInfo> candidate;
		if (FAILED(info.GetImplTypeFlags(index, &flags)) || ((flags & IMPLTYPEFLAG_FSOURCE) != 0) != source ||
			FAILED(info.GetRefTypeOfImplType(index, &ref)) || FAILED(info.GetRefTypeInfo(ref, &candidate))) continue;
		if (flags & IMPLTYPEFLAG_FDEFAULT) return candidate;
		if (!first) first = std::move(candidate);
	}
	return first;
}

std::uint32_t MapType(ITypeInfo& owner, const TYPEDESC& type, const WrapperFile& wrapper, const int depth = 0)
{
	if (depth >= 8) return 0;
	switch (type.vt) {
	case VT_PTR: return type.lptdesc ? MapType(owner, *type.lptdesc, wrapper, depth + 1) : 0;
	case VT_I1: case VT_UI1: return SDT_BYTE;
	case VT_I2: case VT_UI2: return SDT_SHORT;
	case VT_I4: case VT_UI4: case VT_INT: case VT_UINT: return SDT_INT;
	case VT_I8: case VT_UI8: return SDT_INT64;
	case VT_R4: return SDT_FLOAT;
	case VT_R8: return SDT_DOUBLE;
	case VT_BOOL: return SDT_BOOL;
	case VT_DATE: return SDT_DATE_TIME;
	case VT_BSTR: return SDT_TEXT;
	case VT_USERDEFINED: {
		ComPtr<ITypeInfo> ref;
		TYPEATTR* attrs = nullptr;
		if (FAILED(owner.GetRefTypeInfo(type.hreftype, &ref)) || FAILED(ref->GetTypeAttr(&attrs))) return 0;
		std::uint32_t result = 0;
		const bool hasGuid = attrs->guid != GUID{};
		const auto typeName = hasGuid ? std::string{} : GetMemberName(*ref.Get(), MEMBERID_NIL);
		for (size_t i = 0; i < wrapper.types.size(); ++i) {
			if (IsEqualGUID(wrapper.types[i].guid, attrs->guid) && (hasGuid || wrapper.types[i].name == typeName)) {
				result = static_cast<std::uint32_t>(i + 1);
				break;
			}
		}
		if (result == 0 && hasGuid) {
			for (size_t i = 0; i < wrapper.types.size(); ++i) {
				if (!IsEqualGUID(wrapper.types[i].defaultInterface, attrs->guid)) continue;
				if (result != 0) { result = 0; break; }
				result = static_cast<std::uint32_t>(i + 1);
			}
		}
		if (result == 0 && attrs->typekind == TKIND_ALIAS) result = MapType(*ref.Get(), attrs->tdescAlias, wrapper, depth + 1);
		ref->ReleaseTypeAttr(attrs);
		return result;
	}
	default: return 0;
	}
}

struct DispatchMember {
	std::string name;
	std::uint32_t dataType = 0;
	std::vector<ArgumentMetadata> arguments;
};

struct DispatchMembers {
	std::unordered_map<MEMBERID, std::vector<DispatchMember>> methods;
	std::unordered_map<MEMBERID, DispatchMember> properties;
};

DispatchMembers ReadDispatchMembers(ITypeInfo& info, const WrapperFile& wrapper)
{
	DispatchMembers result;
	TYPEATTR* attrs = nullptr;
	if (FAILED(info.GetTypeAttr(&attrs))) return result;
	const int count = attrs->cFuncs;
	info.ReleaseTypeAttr(attrs);
	for (int i = 0; i < count; ++i) {
		FUNCDESC* func = nullptr;
		if (FAILED(info.GetFuncDesc(i, &func))) continue;
		const bool put = func->invkind == INVOKE_PROPERTYPUT || func->invkind == INVOKE_PROPERTYPUTREF;
		const bool method = func->invkind == INVOKE_FUNC || func->cParams > (put ? 1 : 0);
		DispatchMember member;
		member.name = GetMemberName(info, func->memid);
		member.dataType = put ? (func->cParams > 0 ? MapType(info, func->lprgelemdescParam[0].tdesc, wrapper) : 0)
			: MapType(info, func->elemdescFunc.tdesc, wrapper);
		if (method) {
			std::vector<BSTR> names(static_cast<size_t>(func->cParams) + 1, nullptr);
			UINT namedCount = 0;
			info.GetNames(func->memid, names.data(), static_cast<UINT>(names.size()), &namedCount);
			for (int n = 0; n < func->cParams; ++n) {
				const auto& param = func->lprgelemdescParam[n];
				const auto flags = param.paramdesc.wParamFlags;
				if (flags & PARAMFLAG_FRETVAL) { member.dataType = MapType(info, param.tdesc, wrapper); continue; }
				ArgumentMetadata arg;
				if (names[n + 1] != nullptr) arg.englishName = ToLocal({ names[n + 1], SysStringLen(names[n + 1]) });
				arg.name = arg.englishName;
				arg.dataType = MapType(info, param.tdesc, wrapper);
				if (flags & PARAMFLAG_FOPT) arg.state = AS_DEFAULT_VALUE_IS_EMPTY;
				member.arguments.push_back(std::move(arg));
			}
			for (const auto name : names) SysFreeString(name);
			if (put) member.dataType = 0;
			result.methods[func->memid].push_back(std::move(member));
		} else if (!put || result.properties.find(func->memid) == result.properties.end()) {
			result.properties.insert_or_assign(func->memid, std::move(member));
		}
		info.ReleaseFuncDesc(func);
	}
	return result;
}

void ReadEnumElements(ITypeInfo& info, const WrapperFile& wrapper, const WrapperType& input, DataTypeMetadata& type)
{
	TYPEATTR* attrs = nullptr;
	if (FAILED(info.GetTypeAttr(&attrs))) return;
	const int count = attrs->cVars;
	info.ReleaseTypeAttr(attrs);
	std::unordered_map<MEMBERID, DataTypeElementMetadata> values;
	for (int i = 0; i < count; ++i) {
		VARDESC* var = nullptr;
		if (FAILED(info.GetVarDesc(i, &var))) continue;
		if (var->varkind == VAR_CONST && var->lpvarValue != nullptr && var->lpvarValue->vt == VT_I4) {
			DataTypeElementMetadata element;
			element.englishName = GetMemberName(info, var->memid);
			element.name = Translate(wrapper, input.name + '.' + element.englishName, element.englishName);
			element.defaultValue = var->lpvarValue->lVal;
			element.dataType = SDT_INT;
			element.state = LES_HAS_DEFAULT_VALUE;
			values.emplace(var->memid, std::move(element));
		}
		info.ReleaseVarDesc(var);
	}
	for (const auto id : input.properties) {
		const auto found = values.find(id);
		type.elements.push_back(found == values.end() ? DataTypeElementMetadata{} : found->second);
	}
}

}  // namespace

bool IsComSupportLibrary(const std::filesystem::path& path)
{
	const auto extension = path.extension().native();
	return _wcsicmp(extension.c_str(), L".npk") == 0;
}

bool LoadComSupportLibraryMetadata(const std::filesystem::path& path, LibraryMetadata& outMetadata,
	std::string& outDescription, std::string& outError)
{
	outMetadata = {};
	outDescription.clear();
	outError.clear();
	WrapperFile wrapper;
	ComPtr<ITypeLib> library;
	if (!ParseWrapper(path, wrapper, outError) || !LoadRegisteredWrapperTypeLib(wrapper, library, outError)) return false;

	std::vector<ComPtr<ITypeInfo>> typeInfos(wrapper.types.size());
	std::vector<ComPtr<ITypeInfo>> dispatchInterfaces(wrapper.types.size());
	for (size_t i = 0; i < wrapper.types.size(); ++i) {
		auto& input = wrapper.types[i];
		auto& info = typeInfos[i];
		if (Translate(wrapper, input.name, input.name).empty()) continue;
		info = FindWrapperTypeInfo(*library.Get(), input);
		TYPEATTR* attrs = nullptr;
		if (!info || FAILED(info->GetTypeAttr(&attrs))) {
			outError = "NPK 的接口未在已注册类型库中找到：" + input.name;
			return false;
		}
		const bool isClass = attrs->typekind == TKIND_COCLASS;
		info->ReleaseTypeAttr(attrs);
		if (!isClass) continue;
		auto& dispatch = dispatchInterfaces[i];
		dispatch = GetClassInterface(*info.Get(), false);
		if (!dispatch || FAILED(dispatch->GetTypeAttr(&attrs))) {
			outError = "NPK 的 COM 类没有默认接口：" + input.name;
			return false;
		}
		input.defaultInterface = attrs->guid;
		dispatch->ReleaseTypeAttr(attrs);
	}

	LibraryMetadata result;
	result.filePath = path;
	result.fileName = PathToUtf8(path.filename());
	result.name = wrapper.name;
	const auto version = std::to_string(wrapper.major) + '.' + std::to_string(wrapper.minor);
	result.guid = wrapper.guidText + (wrapper.ocx ? "##0" : '#' + version + '#' + std::to_string(wrapper.locale));
	result.majorVersion = wrapper.major;
	result.minorVersion = wrapper.minor;
	for (const auto& input : wrapper.types) {
		DataTypeMetadata type;
		type.index = result.dataTypes.size();
		const auto slotCount = input.commands.size() + (input.kind == 2 ? 0 : kComCommandSlotsPerType);
		const auto firstCommand = result.commands.size();
		if (slotCount > kMaxTableSize - firstCommand) { outError = "NPK 的命令表过大"; return false; }
		result.commands.resize(firstCommand + slotCount);
		for (size_t i = 0; i < slotCount; ++i) {
			result.commands[firstCommand + i].index = firstCommand + i;
			result.commands[firstCommand + i].category = -1;
		}
		const auto& info = typeInfos[type.index];
		const auto& classDispatch = dispatchInterfaces[type.index];
		type.englishName = input.name;
		type.name = Translate(wrapper, input.name, input.name);
		if (!info) {
			result.dataTypes.push_back(std::move(type));
			continue;
		}
		if (input.kind == 2) {
			type.state = LDT_ENUM;
			ReadEnumElements(*info.Get(), wrapper, input, type);
		} else {
			if (input.kind == 1) type.state = LDT_WIN_UNIT;
			const auto members = ReadDispatchMembers(*(classDispatch ? classDispatch.Get() : info.Get()), wrapper);
			std::unordered_map<MEMBERID, size_t> occurrences;
			for (size_t i = 0; i < input.commands.size(); ++i) {
				const auto id = input.commands[i];
				const auto found = members.methods.find(id);
				const auto occurrence = occurrences[id]++;
				if (found == members.methods.end() || occurrence >= found->second.size()) continue;
				const auto& member = found->second[occurrence];
				auto& command = result.commands[firstCommand + i];
				command.englishName = member.name;
				command.name = Translate(wrapper, input.name + '.' + member.name, member.name);
				command.returnType = member.dataType;
				command.arguments = member.arguments;
				for (auto& arg : command.arguments) arg.name = Translate(wrapper, input.name + '.' + member.name + '.' + arg.englishName, arg.englishName);
				if (!command.name.empty()) type.commandIndexes.push_back(command.index);
			}
			for (const auto id : input.properties) {
				const auto found = members.properties.find(id);
				DataTypeElementMetadata element;
				if (found != members.properties.end()) {
					element.englishName = found->second.name;
					element.name = Translate(wrapper, input.name + '.' + element.englishName, element.englishName);
					element.dataType = found->second.dataType;
				}
				type.elements.push_back(std::move(element));
			}
			const auto events = input.events.empty() || !classDispatch ? ComPtr<ITypeInfo>{} : GetClassInterface(*info.Get(), true);
			for (const auto id : input.events) {
				const auto name = events ? GetMemberName(*events.Get(), id) : std::string{};
				type.eventNames.push_back(Translate(wrapper, input.name + '.' + name, name));
			}
		}
		result.dataTypes.push_back(std::move(type));
	}
	result.declaredCommandCount = static_cast<int>(result.commands.size());
	outDescription = std::move(wrapper.description);
	outMetadata = std::move(result);
	return true;
}

}  // namespace support_library_public_info

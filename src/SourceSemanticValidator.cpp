#include "SourceTextCodec.h"
#include "ConditionalDeclarations.h"
#include "SourceSemanticValidator.h"

#include "SourceExpressionParser.h"
#include "SourcePreflightValidator.h"
#include "PathHelper.h"
#include "SimpleXmlDocument.h"
#include "e2txt.h"

#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <sstream>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace e2txt {
namespace {

enum class ResolveState {
	Valid,
	Invalid,
	Unknown,
};

enum class TypeCategory {
	Unknown,
	Numeric,
	Text,
	Logical,
	ByteSet,
	DateTime,
	Generic,
	Object,
	Void,
};

struct TypeInfo {
	std::string name;
	bool array = false;
	// 数组参数可能只标记“数组”而没有导出维数，因此维数可未知。
	std::optional<std::size_t> arrayRank;
};

struct Symbol {
	TypeInfo type;
	bool lvalue = true;
};

struct Parameter {
	std::string name;
	TypeInfo type;
	bool optional = false;
	bool byReference = false;
	bool acceptsScalarOrArray = false;
};

struct Callable {
	std::string name;
	std::string ownerType;
	TypeInfo returnType;
	std::vector<Parameter> parameters;
	bool variadic = false;
	bool disabledInRelease = false;
	// 类中的方法，其它程序集不能直接用名称调用。
	bool classMember = false;
};

struct TypeSymbol {
	TypeInfo type;
	std::string baseType;
	bool enumeration = false;
	std::unordered_map<std::string, Symbol> members;
	std::unordered_map<std::string, std::vector<Callable>> methods;
};

struct MethodSymbol {
	Callable callable;
	std::unordered_map<std::string, Symbol> symbols;
	const BundleNativeMethodSnapshot* nativeIdentity = nullptr;
	std::size_t headerLine = 0;
	std::size_t firstBodyLine = 0;
	std::size_t lastBodyLine = 0;
};

struct ProgramSource {
	std::string path;
	std::vector<std::string> lines;
	std::string assemblyName;
	std::string baseType;
	bool hasFormBinding = false;
	bool formSymbolsComplete = false;
	std::string formBaseType;
	std::unordered_map<std::string, Symbol> classSymbols;
	// 窗口对象与声明变量分开保存，避免改变变量作用域的查找优先级。
	std::unordered_map<std::string, Symbol> formSymbols;
	std::vector<MethodSymbol> methods;
};

struct SemanticModel {
	std::unordered_map<std::int32_t, std::string> displayNames;
	std::unordered_map<std::string, Symbol> globals;
	std::unordered_map<std::string, Symbol> formObjects;
	std::unordered_map<std::string, TypeSymbol> types, staticAssemblies;
	std::unordered_map<std::string, std::vector<Callable>> functions;
	std::unordered_map<std::string, std::vector<Callable>> memberFunctions;
	std::unordered_map<std::string, TypeInfo> constants;
	std::unordered_set<std::string> resources;
	std::vector<ProgramSource> programs;
	bool externalMetadataComplete = true;
	// 取地址只依赖工程和模块的子程序，支持库文本缺失不影响这一判断。
	bool moduleMetadataComplete = true;
	// 缺少支持库文本时，工程中的同名变量或类方法不能说明调用的就是它。
	bool libraryMetadataComplete = true;
	bool anyExternalMetadata = false;
	bool ecBridge = false;
};

struct EvaluatedExpression {
	ResolveState state = ResolveState::Unknown;
	TypeInfo type;
	bool lvalue = false;
	std::string name;
	bool indexedResult = false;
};

struct FlowContext {
	enum class Kind {
	IfTrue,
	IfElse,
	While,
	DoWhile,
	Count,
	Variable,
	Switch,
	};
	Kind kind = Kind::IfTrue;
	TypeInfo switchType;
	bool conditionSwitch = false;
	std::size_t line = 0;
};

struct EvaluationContext {
	const SemanticModel& model;
	const ProgramSource& program;
	const MethodSymbol& method;
	std::vector<FlowContext>* flows = nullptr;
	const std::string& path;
	std::size_t line = 0;
};

struct ParsedDeclaration {
	std::vector<std::string> fields;
};

std::string Trim(std::string value)
{
	while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front())) != 0) value.erase(value.begin());
	while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back())) != 0) value.pop_back();
	return value;
}

bool StartsWith(const std::string& text, const std::string_view prefix)
{
	return text.size() >= prefix.size() && text.compare(0, prefix.size(), prefix) == 0;
}

bool MatchDirective(const std::string& line, const std::string_view name, std::string* outRest = nullptr)
{
	const std::string prefix = "." + std::string(name);
	if (!StartsWith(line, prefix) || (line.size() > prefix.size() && line[prefix.size()] != ' ' && line[prefix.size()] != '\t')) return false;
	if (outRest != nullptr) *outRest = Trim(line.substr(prefix.size()));
	return true;
}

std::vector<std::string> SplitLines(const std::string& text)
{
	std::vector<std::string> lines;
	std::size_t begin = 0;
	for (std::size_t i = 0; i < text.size(); ++i) {
		if (text[i] != '\r' && text[i] != '\n') continue;
		lines.push_back(text.substr(begin, i - begin));
		if (text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n') ++i;
		begin = i + 1;
	}
	lines.push_back(text.substr(begin));
	return lines;
}

ParsedDeclaration SplitFields(const std::string& rest)
{
	ParsedDeclaration result;
	std::string field;
	bool quoted = false;
	for (std::size_t index = 0; index < rest.size();) {
		const char ch = rest[index];
		if (ch == '"') {
			if (quoted) quoted = false;
			else if (Trim(field).empty()) quoted = true;
		}
		if (ch == ',' && !quoted) {
			result.fields.push_back(Trim(field));
			field.clear();
			++index;
		}
		else {
			const char* begin = rest.c_str();
			const char* current = begin + index;
			const char* next = CharNextExA(CP_ACP, current, 0);
			const std::size_t nextIndex = next == nullptr || next <= current ? index + 1 : (std::min)(rest.size(), static_cast<std::size_t>(next - begin));
			field.append(rest, index, nextIndex - index);
			index = nextIndex;
		}
	}
	if (!rest.empty()) result.fields.push_back(Trim(field));
	return result;
}

std::string Field(const ParsedDeclaration& declaration, const std::size_t index)
{
	return index < declaration.fields.size() ? declaration.fields[index] : std::string();
}

bool Contains(const std::string& text, const std::string_view value)
{
	return text.find(value) != std::string::npos;
}

std::optional<std::size_t> ParseArrayRank(const ParsedDeclaration& declaration)
{
	std::string dimensions = Trim(Field(declaration, 3));
	if (dimensions.empty()) return std::nullopt;
	if (dimensions.size() < 2 || dimensions.front() != '"' || dimensions.back() != '"') return std::nullopt;
	dimensions = dimensions.substr(1, dimensions.size() - 2);
	if (dimensions.empty()) return std::nullopt;
	std::size_t rank = 1;
	std::size_t begin = 0;
	for (;;) {
		const std::size_t comma = dimensions.find(',', begin);
		const std::string part = Trim(dimensions.substr(begin, comma == std::string::npos ? std::string::npos : comma - begin));
		// A zero dimension denotes a dynamically resized array. Its rank is
		// intentionally unknown until a RedefineArray operation supplies it.
		if (part == "0") return std::nullopt;
		if (comma == std::string::npos) break;
		++rank;
		begin = comma + 1;
	}
	return rank;
}

TypeInfo ParseType(
	std::string typeName,
	const bool arrayHint = false,
	std::optional<std::size_t> arrayRank = std::nullopt)
{
	typeName = Trim(std::move(typeName));
	bool array = arrayHint;
	if (typeName.size() >= 2 && typeName.compare(typeName.size() - 2, 2, "[]") == 0) {
		typeName.erase(typeName.size() - 2);
		array = true;
		if (!arrayRank.has_value()) arrayRank = 1;
	}
	if (!array) arrayRank.reset();
	return TypeInfo { .name = Trim(std::move(typeName)), .array = array, .arrayRank = arrayRank };
}

// 易语言变量、参数和成员声明可以省略类型，此时默认为整数型。
// 返回值声明不经过此函数：空返回值仍表示无返回值。
TypeInfo ParseDeclaredType(
	std::string typeName,
	const bool arrayHint = false,
	std::optional<std::size_t> arrayRank = std::nullopt)
{
	if (Trim(typeName).empty()) typeName = "整数型";
	return ParseType(std::move(typeName), arrayHint, arrayRank);
}

TypeCategory Category(const TypeInfo& type)
{
	if (type.name.empty()) return TypeCategory::Unknown;
	if (type.array) return TypeCategory::Object;
	if (type.name == "通用型" || type.name == "变体型" || type.name == "子语句") return TypeCategory::Generic;
	if (type.name == "无返回值") return TypeCategory::Void;
	if (type.name == "文本型") return TypeCategory::Text;
	if (type.name == "逻辑型") return TypeCategory::Logical;
	if (type.name == "字节集") return TypeCategory::ByteSet;
	if (type.name == "日期时间型") return TypeCategory::DateTime;
	static const std::unordered_set<std::string> numeric = {
		"字节型", "短整数型", "整数型", "长整数型", "小数型", "双精度小数型",
	};
	if (numeric.contains(type.name)) return TypeCategory::Numeric;
	return TypeCategory::Object;
}

bool IsKnownBuiltinType(const std::string& name)
{
	static const std::unordered_set<std::string> names = {
		"字节型", "短整数型", "整数型", "长整数型", "小数型", "双精度小数型",
		"逻辑型", "文本型", "字节集", "日期时间型", "变体型", "变体类型", "通用型",
		"子程序指针", "条件语句型", "子语句", "无返回值",
	};
	return names.contains(name);
}

bool IsNumeric(const TypeInfo& type) { return Category(type) == TypeCategory::Numeric; }
bool IsLogical(const TypeInfo& type) { return Category(type) == TypeCategory::Logical; }
bool IsGeneric(const TypeInfo& type) { return type.name == "通用型" || type.name == "变体型" || type.name == "子语句"; }

bool Compatible(const TypeInfo& target, const TypeInfo& source, const SemanticModel* model = nullptr)
{
	if (target.name.empty() || source.name.empty()) return false;
	if (IsGeneric(target)) return true;
	if (IsGeneric(source)) return !source.array || target.array;
	if (target.array != source.array) return false;
	if (target.array && source.array && target.arrayRank.has_value() && source.arrayRank.has_value() &&
		*target.arrayRank != *source.arrayRank) return false;
	if (!target.array && model != nullptr) {
		const auto targetType = model->types.find(target.name);
		const auto sourceType = model->types.find(source.name);
		const bool targetEnum = targetType != model->types.end() && targetType->second.enumeration;
		const bool sourceEnum = sourceType != model->types.end() && sourceType->second.enumeration;
		if ((targetEnum && IsNumeric(source)) || (sourceEnum && IsNumeric(target))) return true;
	}
	// 同维类数组也允许由派生类传给基类参数。
	if (model != nullptr) {
		const auto targetType = model->types.find(target.name);
		const auto sourceType = model->types.find(source.name);
		if (targetType != model->types.end() && sourceType != model->types.end() &&
			targetType->second.type.name == sourceType->second.type.name) return true;
		std::unordered_set<std::string> visited;
		for (std::string name = source.name; !name.empty() && visited.insert(name).second;) {
			if (name == target.name) return true;
			const auto found = model->types.find(name);
			if (found == model->types.end()) break;
			name = found->second.baseType;
		}
	}
	if (IsNumeric(target) && IsNumeric(source)) return true;
	if ((IsNumeric(target) && IsLogical(source)) || (IsLogical(target) && IsNumeric(source))) return true;
	return target.name == source.name;
}

std::string LocalTextToUtf8(const std::string& text)
{
	if (text.empty()) return {};
	const int wideLength = MultiByteToWideChar(CP_ACP, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
	if (wideLength <= 0) return text;
	std::wstring wide(static_cast<std::size_t>(wideLength), L'\0');
	if (MultiByteToWideChar(CP_ACP, 0, text.data(), static_cast<int>(text.size()), wide.data(), wideLength) <= 0) return text;
	return WideToUtf8Text(wide);
}

void AddSemanticError(
	SourcePreflightReport& report,
	const std::string& path,
	const std::size_t line,
	const std::string& code,
	const std::string& message)
{
	const std::string utf8Path = LocalTextToUtf8(path);
	if (std::any_of(
			report.errors.begin(),
			report.errors.end(),
			[&](const SourcePreflightDiagnostic& diagnostic) {
				return diagnostic.filePath == utf8Path && diagnostic.line == line &&
					diagnostic.code == code && diagnostic.message == message;
			})) {
		return;
	}
	report.errors.push_back(SourcePreflightDiagnostic {
		.filePath = utf8Path,
		.line = line,
		.code = code,
		.message = message,
		.blocksEditableRebuild = false,
	});
}

std::string StripComment(const std::string& line)
{
	const auto trimmed = Trim(line);
	// 原生停用流程的表达式允许引用已删除声明，不参与活动代码的类型校验。
	if (trimmed.starts_with(".' ") || trimmed.starts_with(".判断开始断 (")) return {};
	bool text = false;
	for (std::size_t i = 0; i < line.size();) {
		if (!text && line.compare(i, std::string("“").size(), "“") == 0) { text = true; i += std::string("“").size(); continue; }
		if (text && line.compare(i, std::string("”").size(), "”") == 0) { text = false; i += std::string("”").size(); continue; }
		if (!text && line[i] == '\'') return line.substr(0, i);
		const char* begin = line.c_str();
		const char* current = begin + i;
		const char* next = CharNextExA(CP_ACP, current, 0);
		i = next == nullptr || next <= current ? i + 1 : (std::min)(line.size(), static_cast<std::size_t>(next - begin));
	}
	return line;
}

bool IsEscapedBodyLine(const std::string& line)
{
	const std::string trimmed = Trim(line);
	return trimmed.starts_with("#e2txt_body_line#") ||
		trimmed.starts_with("' #e2txt_body_line#");
}

bool ReadUtf8FileAsLocal(const std::filesystem::path& path, std::string& outText)
{
	std::ifstream input(path, std::ios::binary);
	if (!input) return false;
	std::string utf8((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
	if (utf8.size() >= 3 && static_cast<unsigned char>(utf8[0]) == 0xEF && static_cast<unsigned char>(utf8[1]) == 0xBB && static_cast<unsigned char>(utf8[2]) == 0xBF) utf8.erase(0, 3);
	if (utf8.empty()) { outText.clear(); return true; }
	const int wideLength = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
	if (wideLength <= 0) return false;
	std::wstring wide(static_cast<std::size_t>(wideLength), L'\0');
	if (MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(), wideLength) <= 0) return false;
	const int localLength = WideCharToMultiByte(CP_ACP, 0, wide.data(), wideLength, nullptr, 0, "?", nullptr);
	if (localLength <= 0) return false;
	outText.resize(static_cast<std::size_t>(localLength));
	WideCharToMultiByte(CP_ACP, 0, wide.data(), wideLength, outText.data(), localLength, "?", nullptr);
	return true;
}

bool IsArrayField(const ParsedDeclaration& declaration)
{
	if (!Field(declaration, 3).empty()) return true;
	return Contains(Field(declaration, 2), "数组");
}

bool IsParameterArrayField(const ParsedDeclaration& declaration)
{
	return Contains(Field(declaration, 2), "数组");
}

bool IsOptionalField(const ParsedDeclaration& declaration)
{
	return Contains(Field(declaration, 2), "可空") || Contains(Field(declaration, 2), "默认空") || Contains(Field(declaration, 3), "可空");
}

bool IsByReferenceField(const ParsedDeclaration& declaration)
{
	return Contains(Field(declaration, 2), "只接收变量");
}

bool HasElibAttribute(const std::string& attributes, const std::string_view expected)
{
	std::size_t begin = 0;
	for (;;) {
		const std::size_t separator = attributes.find('|', begin);
		if (Trim(attributes.substr(begin, separator == std::string::npos ? std::string::npos : separator - begin)) == expected) {
			return true;
		}
		if (separator == std::string::npos) return false;
		begin = separator + 1;
	}
}

bool ElibParameterRequiresArray(const std::string& attributes)
{
	return HasElibAttribute(attributes, "数组") ||
		HasElibAttribute(attributes, "接收数组数据") ||
		HasElibAttribute(attributes, "只接收变量数组");
}

bool ElibParameterRequiresVariable(const std::string& attributes)
{
	return HasElibAttribute(attributes, "只接收变量") ||
		HasElibAttribute(attributes, "只接收变量数组") ||
		HasElibAttribute(attributes, "接收变量或数组");
}

std::string DirectiveToken(const std::string& line)
{
	if (line.empty() || line.front() != '.') return {};
	std::size_t end = 1;
	while (end < line.size() && line[end] != ' ' && line[end] != '\t' && line[end] != '(') ++end;
	return line.substr(0, end);
}

std::string CallNameFromNode(const SourceExpressionNode& node)
{
	if (node.kind == SourceExpressionKind::Name) return node.text;
	if (node.kind == SourceExpressionKind::Member) return node.text;
	return {};
}

void CollectGlobalPage(const std::string& text, SemanticModel& model, const bool publicOnly = false)
{
	for (const std::string& original : SplitLines(text)) {
		const std::string line = Trim(StripComment(original));
		std::string rest;
		if (!MatchDirective(line, "全局变量", &rest)) continue;
		const ParsedDeclaration declaration = SplitFields(rest);
		const std::string name = Field(declaration, 0);
		if (name.empty() || (publicOnly && Field(declaration, 2) != "公开")) continue;
		const TypeInfo type = ParseDeclaredType(Field(declaration, 1), IsArrayField(declaration), ParseArrayRank(declaration));
		model.globals.emplace(name, Symbol { .type = type });
	}
}

void CollectStructPage(const std::string& text, SemanticModel& model)
{
	TypeSymbol* current = nullptr;
	for (const std::string& original : SplitLines(text)) {
		const std::string line = Trim(StripComment(original));
		std::string rest;
		if (MatchDirective(line, "数据类型", &rest)) {
			const ParsedDeclaration declaration = SplitFields(rest);
			const std::string name = Field(declaration, 0);
			if (name.empty()) { current = nullptr; continue; }
			TypeSymbol& type = model.types[name];
			type.type = TypeInfo { .name = name };
			current = &type;
			continue;
		}
		if (current != nullptr && MatchDirective(line, "成员", &rest)) {
			const ParsedDeclaration declaration = SplitFields(rest);
			const std::string name = Field(declaration, 0);
			if (name.empty()) continue;
			const TypeInfo type = ParseDeclaredType(Field(declaration, 1), IsArrayField(declaration), ParseArrayRank(declaration));
			current->members.emplace(name, Symbol { .type = type });
		}
	}
}

void CollectDllPage(const std::string& text, SemanticModel& model)
{
	Callable* current = nullptr;
	for (const std::string& original : SplitLines(text)) {
		const std::string line = Trim(StripComment(original));
		std::string rest;
		if (MatchDirective(line, "DLL命令", &rest)) {
			const ParsedDeclaration declaration = SplitFields(rest);
			const std::string name = Field(declaration, 0);
			if (name.empty()) { current = nullptr; continue; }
			Callable callable;
			callable.name = name;
			callable.returnType = ParseType(Field(declaration, 1));
			model.functions[name].push_back(std::move(callable));
			current = &model.functions[name].back();
			continue;
		}
		if (!line.empty() && !MatchDirective(line, "参数")) current = nullptr;
		if (current != nullptr && MatchDirective(line, "参数", &rest)) {
			const ParsedDeclaration declaration = SplitFields(rest);
			Parameter parameter;
			parameter.name = Field(declaration, 0);
			parameter.type = ParseDeclaredType(Field(declaration, 1), IsParameterArrayField(declaration));
			// DLL 的“传址”描述 ABI 传参方式，易语言允许常量、空指针和
			// 可计算表达式作为实参，不能据此施加项目子程序式的左值限制。
			current->parameters.push_back(std::move(parameter));
		}
	}
}

TypeInfo InferConstantType(const std::string& value)
{
	std::string text = Trim(value);
	if (text.empty()) return {};
	if (text.size() >= 2 && text.front() == '"' && text.back() == '"') text = text.substr(1, text.size() - 2);
	if (StartsWith(text, "“") && text.size() >= std::string("“”").size() && text.compare(text.size() - std::string("”").size(), std::string("”").size(), "”") == 0) return TypeInfo { .name = "文本型" };
	if (text == "真" || text == "假") return TypeInfo { .name = "逻辑型" };
	if (text.front() == '[' && text.back() == ']') return TypeInfo { .name = "日期时间型" };
	if (text.front() == '{') return TypeInfo { .name = "字节集" };
	char* end = nullptr;
	(void)std::strtod(text.c_str(), &end);
	if (end != text.c_str() && end != nullptr && *end == '\0') return TypeInfo { .name = "整数型" };
	return {};
}

TypeInfo ParsePublishedConstantType(const std::string& publishedType)
{
	if (publishedType == "文本") return TypeInfo { .name = "文本型" };
	if (publishedType == "逻辑") return TypeInfo { .name = "逻辑型" };
	if (publishedType == "日期时间") return TypeInfo { .name = "日期时间型" };
	if (publishedType == "字节集" || publishedType == "图片" || publishedType == "声音") return TypeInfo { .name = "字节集" };
	if (publishedType == "数值") return TypeInfo { .name = "整数型" };
	return ParseType(publishedType);
}

void CollectConstantPage(const std::string& text, SemanticModel& model)
{
	for (const std::string& original : SplitLines(text)) {
		const std::string line = Trim(StripComment(original));
		std::string rest;
		if (!MatchDirective(line, "常量", &rest)) continue;
		const ParsedDeclaration declaration = SplitFields(rest);
		const std::string name = Field(declaration, 0);
		if (!name.empty()) model.constants["#" + name] = InferConstantType(Field(declaration, 1));
	}
}

void CollectProgramSource(const BundleSourceFile& file, SemanticModel& model,
	const BundleNativeSourceFileSnapshot* nativeIdentity = nullptr)
{
	ProgramSource program;
	program.path = file.relativePath.empty() ? file.logicalName : file.relativePath;
	program.lines = SplitLines(file.content);
	source_text::NormalizeFlowForValidation(program.lines);
	MethodSymbol* current = nullptr;
	for (std::size_t index = 0; index < program.lines.size(); ++index) {
		const std::size_t lineNumber = index + 1;
		const std::string line = Trim(StripComment(program.lines[index]));
		std::string rest;
		if (MatchDirective(line, "程序集", &rest)) {
			const ParsedDeclaration declaration = SplitFields(rest);
			program.assemblyName = Field(declaration, 0);
			program.baseType = Field(declaration, 1);
			continue;
		}
		if (MatchDirective(line, "程序集变量", &rest)) {
			const ParsedDeclaration declaration = SplitFields(rest);
			const std::string name = Field(declaration, 0);
			if (!name.empty()) {
				program.classSymbols.emplace(name, Symbol { .type = ParseDeclaredType(Field(declaration, 1), IsArrayField(declaration), ParseArrayRank(declaration)) });
			}
			continue;
		}
		if (MatchDirective(line, "子程序", &rest)) {
			if (current != nullptr) current->lastBodyLine = index;
			program.methods.push_back(MethodSymbol {});
			current = &program.methods.back();
			const ParsedDeclaration declaration = SplitFields(rest);
			current->headerLine = lineNumber;
			current->firstBodyLine = lineNumber + 1;
			current->callable.name = Field(declaration, 0);
			current->callable.returnType = ParseType(Field(declaration, 1));
			if (nativeIdentity != nullptr) {
				for (const auto& nativeMethod : nativeIdentity->methods) {
					if (nativeMethod.name != current->callable.name) continue;
					if (current->nativeIdentity != nullptr) {
						current->nativeIdentity = nullptr;
						break;
					}
					current->nativeIdentity = &nativeMethod;
				}
			}
			continue;
		}
		if (current == nullptr) continue;
		if (MatchDirective(line, "参数", &rest)) {
			const ParsedDeclaration declaration = SplitFields(rest);
			Parameter parameter;
			parameter.name = Field(declaration, 0);
			parameter.type = ParseDeclaredType(Field(declaration, 1), IsParameterArrayField(declaration));
			parameter.optional = IsOptionalField(declaration);
			parameter.byReference = IsByReferenceField(declaration);
			current->callable.parameters.push_back(parameter);
			if (!parameter.name.empty()) current->symbols.emplace(parameter.name, Symbol { .type = parameter.type });
			continue;
		}
		if (MatchDirective(line, "局部变量", &rest)) {
			const ParsedDeclaration declaration = SplitFields(rest);
			const std::string name = Field(declaration, 0);
			if (!name.empty()) {
				const TypeInfo type = ParseDeclaredType(Field(declaration, 1), IsArrayField(declaration), ParseArrayRank(declaration));
				current->symbols.emplace(name, Symbol { .type = type });
			}
			continue;
		}
	}
	if (current != nullptr) current->lastBodyLine = program.lines.size();
	// 普通程序集也可以作为静态调用的限定名，成员仍只属于类。
	if (!program.assemblyName.empty()) {
		auto& owners = program.baseType.empty() ? model.staticAssemblies : model.types;
		TypeSymbol& classType = owners[program.assemblyName];
		classType.type = TypeInfo { .name = program.assemblyName };
		classType.baseType = program.baseType;
		if (!program.baseType.empty())
			for (const auto& [name, symbol] : program.classSymbols) classType.members.emplace(name, symbol);
		for (const MethodSymbol& method : program.methods) {
			if (method.callable.name.empty()) continue;
			auto& member = classType.methods[method.callable.name].emplace_back(method.callable);
			member.ownerType = program.assemblyName;
		}
	}
	for (MethodSymbol& method : program.methods) {
		if (method.callable.name.empty()) continue;
		model.functions[method.callable.name].emplace_back(method.callable).classMember = !program.baseType.empty();
	}
	model.programs.push_back(std::move(program));
}

std::string XmlAttribute(const SimpleXmlNode& node, const std::string& name)
{
	if (const auto it = node.attributes.find(name); it != node.attributes.end()) return it->second;
	return {};
}

bool IsFormMetadataNode(const std::string& name)
{
	return name.find('.') != std::string::npos;
}

void CollectFormControlSymbols(
	const SimpleXmlNode& node,
	ProgramSource& program,
	const std::string& path,
	SourcePreflightReport& report)
{
	for (const SimpleXmlNode& child : node.children) {
		if (!IsFormMetadataNode(child.name)) {
			const std::string name = XmlAttribute(child, "名称");
			if (!name.empty()) {
				const auto [it, inserted] = program.formSymbols.emplace(name, Symbol { .type = TypeInfo { .name = child.name } });
				if (!inserted) {
					AddSemanticError(report, path, 1, "form_symbol_duplicate", "form controls must not use the same name");
				}
			}
		}
		// 只有子夹和菜单元数据容器包含控件；属性、事件定义里的名称不是控件符号。
		if (!IsFormMetadataNode(child.name) || child.name.ends_with(".子夹") || child.name.ends_with(".菜单"))
			CollectFormControlSymbols(child, program, path, report);
	}
}

void ValidateFormEventHandlers(
	const SimpleXmlNode& node,
	const ProgramSource& program,
	const std::string& path,
	SourcePreflightReport& report)
{
	for (const SimpleXmlNode& child : node.children) {
		if (child.name.size() >= std::string(".事件").size() &&
			child.name.compare(child.name.size() - std::string(".事件").size(), std::string(".事件").size(), ".事件") == 0) {
			const std::string handler = XmlAttribute(child, "处理器");
			if (!handler.empty()) {
				const std::size_t separator = handler.rfind("::");
				const std::string methodName = Trim(separator == std::string::npos ? handler : handler.substr(separator + 2));
				const bool found = std::any_of(
					program.methods.begin(),
					program.methods.end(),
					[&](const MethodSymbol& method) { return method.callable.name == methodName; });
				if (!found) AddSemanticError(report, path, 1, "form_event_handler_not_found", "form event handler is not declared in the bound window assembly");
			}
		}
		ValidateFormEventHandlers(child, program, path, report);
	}
}

void CollectFormSymbols(
	const ProjectBundle& bundle,
	SemanticModel& model,
	SourcePreflightReport& report)
{
	// 即使没有窗口程序集绑定，所有 XML 仍必须能被回包阶段解析。
	for (const BundleFormFile& form : bundle.formFiles) {
		SimpleXmlNode root;
		SimpleXmlParseError parseError;
		const std::string path = form.relativePath.empty() ? form.logicalName : form.relativePath;
		if (!ParseSimpleXmlDocument(form.xmlText, root, &parseError)) {
			AddSemanticError(report, path, parseError.lineIndex + 1, parseError.code, "form XML cannot be parsed");
		}
		else if (root.name != "窗口") {
			AddSemanticError(report, path, 1, "form_root_invalid", "form XML root element must be 窗口");
		}
		else {
			// 无事件程序集的窗口也可以被载入并通过窗口名访问控件。
			const auto name = XmlAttribute(root, "名称");
			const auto typeName = "窗口::" + name;
			ProgramSource controls;
			CollectFormControlSymbols(root, controls, path, report);
			auto& type = model.types[typeName];
			type.type.name = typeName;
			type.baseType = "窗口";
			type.members = std::move(controls.formSymbols);
			model.formObjects.insert_or_assign(name, Symbol{ .type = TypeInfo{ .name = typeName } });
		}
	}
	for (ProgramSource& program : model.programs) {
		const auto bindingIt = std::find_if(
			bundle.windowBindings.begin(),
			bundle.windowBindings.end(),
			[&](const WindowBinding& binding) { return binding.className == program.assemblyName; });
		if (bindingIt == bundle.windowBindings.end()) continue;
		program.hasFormBinding = true;

		const auto formIt = std::find_if(
			bundle.formFiles.begin(),
			bundle.formFiles.end(),
			[&](const BundleFormFile& form) { return form.logicalName == bindingIt->formName; });
		if (formIt == bundle.formFiles.end()) {
			AddSemanticError(report, program.path, 1, "window_form_not_found", "window assembly binding refers to a form XML file that is not present");
			continue;
		}

		SimpleXmlNode root;
		SimpleXmlParseError parseError;
		const std::string path = formIt->relativePath.empty() ? formIt->logicalName : formIt->relativePath;
		if (!ParseSimpleXmlDocument(formIt->xmlText, root, &parseError)) {
			AddSemanticError(report, path, parseError.lineIndex + 1, parseError.code, "form XML cannot be parsed");
			continue;
		}
		if (root.name != "窗口") {
			AddSemanticError(report, path, 1, "form_root_invalid", "form XML root element must be 窗口");
			continue;
		}
		const std::string formName = XmlAttribute(root, "名称");
		if (!formName.empty() && formName != bindingIt->formName) {
			AddSemanticError(report, path, 1, "form_name_binding_mismatch", "form XML 名称 does not match its window binding");
			continue;
		}

		program.formBaseType = root.name;
		model.formObjects.insert_or_assign(formName, Symbol { .type = TypeInfo { .name = program.assemblyName } });
		CollectFormControlSymbols(root, program, path, report);
		ValidateFormEventHandlers(root, program, path, report);
		program.formSymbolsComplete = true;
		TypeSymbol& classType = model.types[program.assemblyName];
		classType.baseType = root.name;
		// 窗口程序集的源码可省略基类，其方法也能通过窗口对象调用。
		if (program.baseType.empty())
			for (const auto& method : program.methods)
				classType.methods[method.callable.name].push_back(method.callable);
		for (const auto& [name, symbol] : program.classSymbols) classType.members.emplace(name, symbol);
		for (const auto& [name, symbol] : program.formSymbols) classType.members.emplace(name, symbol);
	}
}

std::string GetValueField(const ParsedDeclaration& declaration, const std::string_view key)
{
	for (const std::string& field : declaration.fields) {
		const std::string prefix = std::string(key) + "=";
		if (StartsWith(field, prefix)) return field.substr(prefix.size());
	}
	return {};
}

void ParseElibText(const std::string& text, SemanticModel& model)
{
	Callable* current = nullptr;
	std::string currentType;
	for (const std::string& original : SplitLines(text)) {
		const std::string line = Trim(StripComment(original));
		std::string rest;
		if (MatchDirective(line, "数据类型", &rest)) {
			const ParsedDeclaration declaration = SplitFields(rest);
			const std::string name = Field(declaration, 0);
			if (!name.empty()) {
				currentType = name;
				TypeSymbol& type = model.types[name];
				type.type = TypeInfo { .name = name };
				type.enumeration = GetValueField(declaration, "类型") == "枚举";
			}
			continue;
		}
		if (!currentType.empty() && MatchDirective(line, "成员", &rest)) {
			const ParsedDeclaration declaration = SplitFields(rest);
			const std::string name = Field(declaration, 0);
			if (!name.empty()) {
				model.types[currentType].members[name] = Symbol {
					.type = model.types[currentType].enumeration ? TypeInfo { .name = "整数型" } : ParseDeclaredType(Field(declaration, 1),
						std::any_of(declaration.fields.begin() + 2, declaration.fields.end(), [](const auto& field) { return Trim(field) == "数组"; })),
					.lvalue = !Contains(GetValueField(declaration, "属性"), "只读"),
				};
			}
			continue;
		}
		if (MatchDirective(line, "常量", &rest)) {
			const ParsedDeclaration declaration = SplitFields(rest);
			const std::string name = Field(declaration, 0);
			if (!name.empty()) model.constants["#" + name] = ParsePublishedConstantType(Field(declaration, 1));
			continue;
		}
		if (MatchDirective(line, "命令", &rest) || MatchDirective(line, "成员命令", &rest)) {
			const ParsedDeclaration declaration = SplitFields(rest);
			const std::string name = Field(declaration, 0);
			const bool explicitMemberCommand = StartsWith(line, ".成员命令");
			const bool sharedMemberCommand = !explicitMemberCommand && Contains(GetValueField(declaration, "分类"), "成员命令");
			if (name == "<未命名>" || name.empty()) { current = nullptr; continue; }
			Callable callable;
			callable.name = name;
			callable.ownerType = explicitMemberCommand ? currentType : std::string();
			callable.returnType = ParseType(GetValueField(declaration, "返回值"));
			const auto flags = GetValueField(declaration, "属性");
			callable.variadic = HasElibAttribute(flags, "允许追加参数");
			callable.disabledInRelease = HasElibAttribute(flags, "发布版禁用");
			if (sharedMemberCommand) {
				model.memberFunctions[name].push_back(std::move(callable));
				current = &model.memberFunctions[name].back();
			}
			else if (callable.ownerType.empty()) {
				model.functions[name].push_back(std::move(callable));
				current = &model.functions[name].back();
			}
			else {
				model.types[callable.ownerType].methods[name].push_back(std::move(callable));
				current = &model.types[currentType].methods[name].back();
			}
			model.anyExternalMetadata = true;
			continue;
		}
		if (current != nullptr && MatchDirective(line, "参数", &rest)) {
			const ParsedDeclaration declaration = SplitFields(rest);
			const std::string attributes = GetValueField(declaration, "属性");
			Parameter parameter;
			parameter.name = Field(declaration, 0);
			parameter.type = ParseDeclaredType(Field(declaration, 1), ElibParameterRequiresArray(attributes));
			parameter.optional = Contains(attributes, "默认空") || Contains(attributes, "可空") || !GetValueField(declaration, "默认值").empty();
			parameter.byReference = ElibParameterRequiresVariable(attributes);
			parameter.acceptsScalarOrArray = HasElibAttribute(attributes, "接收任意类型") ||
				HasElibAttribute(attributes, "接收变量或数组");
			current->parameters.push_back(std::move(parameter));
			continue;
		}
	}
}

void ParseEcomHeader(const std::string& text, SemanticModel& model)
{
	CollectGlobalPage(text, model, true);
	CollectDllPage(text, model);
	CollectStructPage(text, model);
	const auto lines = SplitLines(text);
	// 原生头文件可能省略私有基类的 <对象>，先收集继承关系，再区分普通程序集。
	std::unordered_set<std::string> baseTypes;
	for (const auto& original : lines) {
		std::string rest;
		if (MatchDirective(Trim(StripComment(original)), "程序集", &rest))
			baseTypes.insert(Field(SplitFields(rest), 1));
	}
	std::string currentType;
	Callable* current = nullptr;
	for (const std::string& original : lines) {
		const std::string line = Trim(StripComment(original));
		std::string rest;
		if (MatchDirective(line, "程序集", &rest)) {
			const ParsedDeclaration declaration = SplitFields(rest);
			// 文本模块的普通程序集没有类标记。原生公开类即使省略 <对象> 仍有公开字段。
			currentType = Field(declaration, 0);
			if (Field(declaration, 1).empty() && Field(declaration, 2).empty() && !baseTypes.contains(currentType))
				currentType.clear();
			if (!currentType.empty()) {
				model.types[currentType].type = TypeInfo { .name = currentType };
				model.types[currentType].baseType = Field(declaration, 1);
			}
			current = nullptr;
			continue;
		}
		if (MatchDirective(line, "DLL命令", &rest)) {
			current = nullptr;
			continue;
		}
		if (MatchDirective(line, "常量", &rest)) {
			const ParsedDeclaration declaration = SplitFields(rest);
			const std::string name = Field(declaration, 0);
			if (!name.empty()) model.constants["#" + name] = InferConstantType(Field(declaration, 1));
			continue;
		}
		if (MatchDirective(line, "子程序", &rest)) {
			const ParsedDeclaration declaration = SplitFields(rest);
			const std::string name = Field(declaration, 0);
			if (name.empty()) { current = nullptr; continue; }
			Callable callable;
			callable.name = name;
			callable.ownerType = currentType;
			callable.returnType = ParseType(Field(declaration, 1));
			if (currentType.empty()) {
				model.functions[name].push_back(std::move(callable));
				current = &model.functions[name].back();
			}
			else {
				model.types[currentType].methods[name].push_back(std::move(callable));
				current = &model.types[currentType].methods[name].back();
			}
			model.anyExternalMetadata = true;
			continue;
		}
		if (!currentType.empty() && MatchDirective(line, "成员", &rest)) {
			const ParsedDeclaration declaration = SplitFields(rest);
			const std::string name = Field(declaration, 0);
			if (!name.empty()) {
				model.types[currentType].members[name] = Symbol {
					.type = ParseDeclaredType(Field(declaration, 1)),
					.lvalue = !Contains(GetValueField(declaration, "属性"), "只读"),
				};
			}
			continue;
		}
		if (current != nullptr && MatchDirective(line, "参数", &rest)) {
			const ParsedDeclaration declaration = SplitFields(rest);
			Parameter parameter;
			parameter.name = Field(declaration, 0);
			parameter.type = ParseDeclaredType(Field(declaration, 1), IsParameterArrayField(declaration));
			parameter.optional = IsOptionalField(declaration);
			parameter.byReference = IsByReferenceField(declaration);
			current->parameters.push_back(std::move(parameter));
		}
	}
}

void AddBuiltinCallables(SemanticModel& model)
{
	const auto add = [&](const char* name, const char* returnType, const char* parameterType, bool optional = false) {
		Callable callable;
		callable.name = name;
		callable.returnType = ParseType(returnType);
		if (parameterType != nullptr) callable.parameters.push_back(Parameter { .type = ParseType(parameterType), .optional = optional });
		model.functions[name].push_back(std::move(callable));
	};
	add("到文本", "文本型", "通用型");
	add("到整数", "整数型", "通用型");
	add("到数值", "小数型", "通用型");
	add("到小数", "小数型", "通用型");
	add("到字节", "字节型", "通用型");
	add("到字节集", "字节集", "通用型");
	add("到时间", "日期时间型", "文本型");
	add("取反", "逻辑型", "逻辑型");
}

void CollectDependencies(const ProjectBundle& bundle, SemanticModel& model)
{
	std::unordered_map<std::string, std::string> structAliases;
	for (const Dependency& dependency : bundle.dependencies) {
		if (dependency.localWorkspace.empty()) {
			model.externalMetadataComplete = false;
			if (dependency.kind == DependencyKind::ECom) {
				std::string header;
				if (ReadDependencyPublicHeader(bundle.sourcePath, dependency, header, structAliases)) ParseEcomHeader(header, model);
				else model.moduleMetadataComplete = false;
			}
			else model.libraryMetadataComplete = false;
			continue;
		}
		const std::filesystem::path workspace = Utf8PathToPath(dependency.localWorkspace);
		std::error_code ec;
		if (dependency.kind == DependencyKind::ELib) {
			std::string text;
			if (!std::filesystem::is_regular_file(workspace, ec) || !ReadUtf8FileAsLocal(workspace, text)) {
				model.externalMetadataComplete = false;
				model.libraryMetadataComplete = false;
				continue;
			}
			// 支持库名称空间独立于用户类；同名类型通过“库名::类型”显式引用。
			SemanticModel libraryModel;
			ParseElibText(text, libraryModel);
			for (auto& [name, type] : libraryModel.types) {
				const auto methods = type.methods;
				for (const auto& [methodName, calls] : methods)
					type.methods.emplace(dependency.fileName + "::" + methodName, calls);
				model.types.insert_or_assign(dependency.fileName + "::" + name, type);
				model.types.try_emplace(name, type);
			}
			for (auto& [name, calls] : libraryModel.functions) {
				model.functions[dependency.fileName + "::" + name] = calls;
				model.functions[name].insert(model.functions[name].end(), calls.begin(), calls.end());
			}
			for (auto& [name, calls] : libraryModel.memberFunctions) {
				// 库限定的唯一成员命令可对应无显式接收者的原生调用。
				if (calls.size() == 1) model.functions.try_emplace(dependency.fileName + "::" + name, calls);
				model.memberFunctions[dependency.fileName + "::" + name] = calls;
				model.memberFunctions[name].insert(model.memberFunctions[name].end(), calls.begin(), calls.end());
			}
			for (auto& [name, type] : libraryModel.constants) model.constants.try_emplace(name, type);
			model.anyExternalMetadata |= libraryModel.anyExternalMetadata;
		}
		else {
			std::filesystem::path header = workspace / "header" / "header.txt";
			std::string text;
			if (!std::filesystem::is_regular_file(header, ec) || !ReadUtf8FileAsLocal(header, text)) {
				model.externalMetadataComplete = false;
				if (!ReadDependencyPublicHeader(bundle.sourcePath, dependency, text, structAliases)) {
					model.moduleMetadataComplete = false;
					continue;
				}
			}
			else {
				std::string resources;
				if (ReadDependencyPublicHeader(bundle.sourcePath, dependency, resources, structAliases, true)) text += resources;
			}
			ParseEcomHeader(text, model);
		}
	}
	for (const auto& [original, display] : structAliases) {
		if (const auto it = model.types.find(display); it != model.types.end())
			model.types.try_emplace(original, it->second);
	}
}

const Symbol* FindSymbol(const std::string& name, const EvaluationContext& context)
{
	if (const auto it = context.method.symbols.find(name); it != context.method.symbols.end()) return &it->second;
	if (const auto it = context.program.classSymbols.find(name); it != context.program.classSymbols.end()) return &it->second;
	if (const auto it = context.model.globals.find(name); it != context.model.globals.end()) return &it->second;
	// 与原生回包一致：局部变量、程序集变量、全局变量优先于窗口对象。
	if (const auto it = context.program.formSymbols.find(name); it != context.program.formSymbols.end()) return &it->second;
	if (const auto it = context.model.formObjects.find(name); it != context.model.formObjects.end()) return &it->second;
	return nullptr;
}

const BundleNativeReference* FindNativeReference(
	const EvaluationContext& context, const std::string& name, const std::string_view kind)
{
	if (context.method.nativeIdentity == nullptr) return nullptr;
	const auto& references = context.method.nativeIdentity->identityReferences;
	const auto found = std::find_if(references.begin(), references.end(), [&](const auto& reference) {
		return reference.kind == kind && reference.name == name;
	});
	return found == references.end() ? nullptr : &*found;
}

// 失效编号仍可编码，但 IDE 读取时按显示名称重新查找当前声明。
std::string NativeDisplayName(const EvaluationContext& context, const BundleNativeReference& reference)
{
	const auto found = context.model.displayNames.find(reference.id);
	return found == context.model.displayNames.end() ? std::string{} : found->second;
}

const MethodSymbol* FindCurrentMethod(const std::string& name, const SemanticModel& model, const ProgramSource& program)
{
	for (const MethodSymbol& method : program.methods) if (method.callable.name == name) return &method;
	(void)model;
	return nullptr;
}

TypeCategory EffectiveCategory(const TypeInfo& type) { return Category(type); }

EvaluatedExpression EvaluateExpression(
	const SourceExpressionNode& node,
	const EvaluationContext& context,
	SourcePreflightReport& report);

const TypeSymbol* FindMemberOwner(const std::string& typeName, const std::string& memberName,
	const SemanticModel& model, const bool method)
{
	std::unordered_set<std::string> visited;
	std::string current = typeName;
	while (!current.empty() && visited.insert(current).second) {
		const auto it = model.types.find(current);
		if (it == model.types.end()) return nullptr;
		if (method ? it->second.methods.contains(memberName) : it->second.members.contains(memberName)) {
			return &it->second;
		}
		current = it->second.baseType;
	}
	return nullptr;
}

std::vector<const Callable*> FindCallableCandidates(
	const std::string& name,
	const EvaluationContext& context,
	const std::string& ownerType, bool staticAssembly = false)
{
	std::vector<const Callable*> result;
	if (staticAssembly) {
		const auto& methods = context.model.staticAssemblies.at(ownerType).methods;
		if (const auto it = methods.find(name); it != methods.end())
			for (const auto& callable : it->second) result.push_back(&callable);
		return result;
	}
	if (!ownerType.empty()) {
		if (const auto* owner = FindMemberOwner(ownerType, name, context.model, true)) {
			for (const Callable& callable : owner->methods.at(name)) result.push_back(&callable);
		}
		if (const auto sharedIt = context.model.memberFunctions.find(name); sharedIt != context.model.memberFunctions.end()) {
			for (const Callable& callable : sharedIt->second) result.push_back(&callable);
		}
		return result;
	}
	if (const auto* owner = FindMemberOwner(context.program.assemblyName, name, context.model, true)) {
		for (const Callable& callable : owner->methods.at(name)) result.push_back(&callable);
	}
	if (const auto it = context.model.functions.find(name); it != context.model.functions.end()) {
		for (const Callable& callable : it->second) result.push_back(&callable);
	}
	return result;
}

bool IsMissing(const SourceExpressionNode& node) { return node.kind == SourceExpressionKind::Missing; }

bool IsLvalueNode(const SourceExpressionNode& node)
{
	return node.kind == SourceExpressionKind::Name || node.kind == SourceExpressionKind::Index || node.kind == SourceExpressionKind::Member;
}

std::optional<std::int64_t> EvaluateStaticInteger(const SourceExpressionNode& node)
{
	if (node.kind == SourceExpressionKind::Group && node.children.size() == 1) {
		return EvaluateStaticInteger(*node.children.front());
	}
	if (node.kind == SourceExpressionKind::Unary && node.children.size() == 1 &&
		(node.text == "+" || node.text == "＋" || node.text == "-" || node.text == "－")) {
		const auto value = EvaluateStaticInteger(*node.children.front());
		if (!value.has_value()) return std::nullopt;
		if (node.text == "+" || node.text == "＋") return value;
		if (*value == (std::numeric_limits<std::int64_t>::min)()) return std::nullopt;
		return -*value;
	}
	if (node.kind != SourceExpressionKind::NumberLiteral || node.text.empty() || node.text.find('.') != std::string::npos) {
		return std::nullopt;
	}
	std::int64_t value = 0;
	const char* begin = node.text.data();
	const char* end = begin + node.text.size();
	const auto result = std::from_chars(begin, end, value);
	if (result.ec != std::errc() || result.ptr != end) return std::nullopt;
	return value;
}

bool IsStaticDecimalLiteral(const SourceExpressionNode& node)
{
	if (node.kind == SourceExpressionKind::Group && node.children.size() == 1) {
		return IsStaticDecimalLiteral(*node.children.front());
	}
	if (node.kind == SourceExpressionKind::Unary && node.children.size() == 1 &&
		(node.text == "+" || node.text == "＋" || node.text == "-" || node.text == "－")) {
		return IsStaticDecimalLiteral(*node.children.front());
	}
	return node.kind == SourceExpressionKind::NumberLiteral && node.text.find('.') != std::string::npos;
}

bool MatchCallable(
	const Callable& callable,
	const SourceExpressionNode& call,
	const EvaluationContext& context,
	SourcePreflightReport& report,
	bool& outUnknown)
{
	outUnknown = false;
	const std::size_t actualCount = call.children.size() - 1;
	if (!callable.variadic && actualCount > callable.parameters.size()) return false;
	for (std::size_t index = 0; index < callable.parameters.size(); ++index) {
		const Parameter& parameter = callable.parameters[index];
		if (index >= actualCount) {
			if (!parameter.optional) return false;
			continue;
		}
		const SourceExpressionNode& argument = *call.children[index + 1];
		if (IsMissing(argument)) {
			if (!parameter.optional && !callable.variadic) return false;
			continue;
		}
		const EvaluatedExpression value = EvaluateExpression(argument, context, report);
		if (value.state == ResolveState::Invalid) return false;
		if (value.state == ResolveState::Unknown) outUnknown = true;
		if (value.state != ResolveState::Valid) continue;
		// 数值常量列表在没有上下文时显示为字节集，传数组参数时应按元素类型检查。
		auto actualType = value.type;
		if ((parameter.type.array || parameter.acceptsScalarOrArray) &&
			argument.kind == SourceExpressionKind::ByteSetLiteral && Category(actualType) == TypeCategory::ByteSet &&
			(parameter.type.array || parameter.type.name != "字节集")) {
			const bool numeric = IsNumeric(TypeInfo{ .name = parameter.type.name });
			actualType = TypeInfo{ .name = numeric ? parameter.type.name : "字节型", .array = true, .arrayRank = 1 };
		}
		auto expectedType = parameter.type;
		if (parameter.acceptsScalarOrArray) expectedType.array = actualType.array;
		if (expectedType.array && !actualType.array) return false;
		if (!Compatible(expectedType, actualType, &context.model)) {
			// 易语言命令参数允许把可转换的标量自动转为文本；严格类型错误仍由赋值和逻辑/数组参数检查拦截。
			const bool implicitTextConversion = Category(expectedType) == TypeCategory::Text && !actualType.array && Category(actualType) != TypeCategory::Void;
			if (!implicitTextConversion) return false;
		}
		if (parameter.byReference && !value.lvalue) return false;
	}
	for (std::size_t index = callable.parameters.size(); index < actualCount; ++index) {
		const EvaluatedExpression value = EvaluateExpression(*call.children[index + 1], context, report);
		if (value.state == ResolveState::Invalid) return false;
		if (value.state == ResolveState::Unknown) outUnknown = true;
	}
	return true;
}

EvaluatedExpression EvaluateCall(
	const SourceExpressionNode& node,
	const EvaluationContext& context,
	SourcePreflightReport& report)
{
	if (node.children.empty()) return { ResolveState::Invalid, {}, false, {} };
	const SourceExpressionNode& callee = *node.children.front();
	std::string name;
	std::string ownerType;
	bool staticAssembly = false;
	std::string receiverName;
	if (callee.kind == SourceExpressionKind::Name) {
		name = callee.text;
	}
	else if (callee.kind == SourceExpressionKind::Member && !callee.children.empty()) {
		name = callee.text;
		// 类名.静态方法() 的左侧是类型名而不是运行时对象。
		// 先按类型名查找，避免把类名当作未声明变量。
		if (callee.children.front()->kind == SourceExpressionKind::Name &&
			FindSymbol(callee.children.front()->text, context) == nullptr &&
			(context.model.types.contains(callee.children.front()->text) ||
			 context.model.staticAssemblies.contains(callee.children.front()->text))) {
			ownerType = callee.children.front()->text;
			staticAssembly = context.model.staticAssemblies.contains(ownerType);
			receiverName = ownerType;
		}
		else {
			const EvaluatedExpression receiver = EvaluateExpression(*callee.children.front(), context, report);
			if (receiver.state == ResolveState::Invalid) return receiver;
			if (receiver.state == ResolveState::Unknown) return { ResolveState::Unknown, {}, false, name };
			ownerType = receiver.type.name;
			receiverName = receiver.name;
		}
	}
	else {
		return { ResolveState::Invalid, {}, false, {} };
	}
	auto candidates = FindCallableCandidates(name, context, ownerType, staticAssembly);
	if (!context.model.libraryMetadataComplete && ownerType.empty() &&
		std::all_of(candidates.begin(), candidates.end(), [](const auto* item) { return item->classMember; }))
		candidates.clear();
	if (candidates.empty()) {
		// 复用编码器已恢复的原生方法身份。参数仍按当前源码独立验证。
		if (const auto* ref = FindNativeReference(context, name, "function")) {
			const auto display = NativeDisplayName(context, *ref);
			if (ref->library < 0 && !display.empty() &&
				FindCallableCandidates(display, context, ownerType, staticAssembly).empty()) {
				AddSemanticError(report, context.path, context.line, ownerType.empty() ? "call_not_found" : "member_not_found",
					"command is not declared: " + LocalTextToUtf8(display));
			}
			bool validArguments = true;
			for (size_t index = 1; index < node.children.size(); ++index) {
				if (EvaluateExpression(*node.children[index], context, report).state == ResolveState::Invalid)
					validArguments = false;
			}
			return { validArguments ? ResolveState::Unknown : ResolveState::Invalid, {}, false, name };
		}
		if (ownerType.empty() && context.model.libraryMetadataComplete && FindSymbol(name, context) != nullptr) {
			AddSemanticError(report, context.path, context.line, "call_target_not_callable", "a variable cannot be called as a subprogram");
			return { ResolveState::Invalid, {}, false, name };
		}
		if (staticAssembly || (!ownerType.empty() && context.model.types.contains(ownerType))) {
			if (!staticAssembly && context.model.types.at(ownerType).baseType == "窗口" && !context.model.types.contains("窗口"))
				return { ResolveState::Unknown, {}, false, name };
			AddSemanticError(report, context.path, context.line, "member_not_found",
				"the object type has no member command with this name: member=" + LocalTextToUtf8(name) +
				", owner_type=" + LocalTextToUtf8(ownerType) + ", receiver=" + LocalTextToUtf8(receiverName));
			return { ResolveState::Invalid, {}, false, name };
		}
		if (ownerType.empty() && context.model.externalMetadataComplete) {
			AddSemanticError(report, context.path, context.line, "call_not_found", "subprogram or command is not declared in the project or dependency metadata");
			return { ResolveState::Invalid, {}, false, name };
		}
		return { ResolveState::Unknown, {}, false, name };
	}
	// 发布版禁用的命令不会求值。编译器仍检查参数中的名称，但不检查
	// 已省略的运算和嵌套调用的类型、参数个数。存在普通同名重载时照常匹配。
	if (std::all_of(candidates.begin(), candidates.end(), [](const auto* item) { return item->disabledInRelease; })) {
		SourcePreflightReport arguments;
		for (size_t index = 1; index < node.children.size(); ++index)
			(void)EvaluateExpression(*node.children[index], context, arguments);
		for (auto& error : arguments.errors) {
			if (error.code.ends_with("_not_found") || error.code == "call_target_not_callable")
				report.errors.push_back(std::move(error));
		}
		return { ResolveState::Unknown, {}, false, name };
	}
	bool anyUnknown = false;
	const Callable* matched = nullptr;
	std::size_t matchedDistance = (std::numeric_limits<std::size_t>::max)();
	for (const Callable* candidate : candidates) {
		bool unknown = false;
		if (MatchCallable(*candidate, node, context, report, unknown)) {
			const std::size_t actualCount = node.children.size() - 1;
			const std::size_t distance = candidate->variadic
				? 0
				: candidate->parameters.size() >= actualCount
				? candidate->parameters.size() - actualCount
				: actualCount - candidate->parameters.size();
			// 先用接收者自己能够匹配的签名，找不到时才用共享成员表。
			const bool sameScope = matched && matched->ownerType.empty() == candidate->ownerType.empty();
			if (!matched || (!candidate->ownerType.empty() && matched->ownerType.empty()) ||
				(sameScope && distance < matchedDistance)) {
				matched = candidate;
				matchedDistance = distance;
				anyUnknown = unknown;
			}
		}
	}
	if (matched == nullptr) {
		// A module may intentionally omit support-library headers. In that case
		// a known local overload is not enough to prove that the call is invalid;
		// leave the result unknown until authoritative metadata is available.
		if (!context.model.externalMetadataComplete) {
			return { ResolveState::Unknown, {}, false, name };
		}
		std::ostringstream detail;
		detail << "subprogram call has " << (node.children.size() - 1)
			<< " argument(s), but none of " << candidates.size()
			<< " known signature(s) accepts their count, type, array shape, and reference attributes";
		AddSemanticError(report, context.path, context.line, "call_signature_mismatch", detail.str());
		return { ResolveState::Invalid, {}, false, name };
	}
	const bool unknownResult = matched->returnType.name.empty() || matched->returnType.name == "通用型" || matched->returnType.name == "子语句";
	return { anyUnknown || unknownResult ? ResolveState::Unknown : ResolveState::Valid, matched->returnType, false, name };
}

EvaluatedExpression EvaluateExpression(
	const SourceExpressionNode& node,
	const EvaluationContext& context,
	SourcePreflightReport& report)
{
	switch (node.kind) {
	case SourceExpressionKind::Missing:
		return { ResolveState::Valid, {}, false, {} };
	case SourceExpressionKind::NumberLiteral:
		return { ResolveState::Valid, TypeInfo { .name = "整数型" }, false, {} };
	case SourceExpressionKind::TextLiteral:
		return { ResolveState::Valid, TypeInfo { .name = "文本型" }, false, {} };
	case SourceExpressionKind::LogicalLiteral:
		return { ResolveState::Valid, TypeInfo { .name = "逻辑型" }, false, {} };
	case SourceExpressionKind::DateTimeLiteral: {
		double value = 0;
		if (!ParseSourceDateLiteral(node.text, value)) {
			AddSemanticError(report, context.path, context.line, "invalid_date_literal", "invalid calendar date or time");
			return { ResolveState::Invalid, {}, false, node.text };
		}
		return { ResolveState::Valid, TypeInfo { .name = "日期时间型" }, false, {} };
	}
	case SourceExpressionKind::ByteSetLiteral: {
		ResolveState state = ResolveState::Valid;
		TypeInfo elementType { .name = "通用型" };
		bool hasKnownElement = false;
		bool byteSetLiteral = true;
		for (const auto& child : node.children) {
			const EvaluatedExpression item = EvaluateExpression(*child, context, report);
			if (item.state == ResolveState::Invalid) return item;
			if (item.state == ResolveState::Unknown) {
				state = ResolveState::Unknown;
				continue;
			}
			if (item.type.array) {
				AddSemanticError(report, context.path, context.line, "array_literal_nested", "array literal items cannot themselves be arrays");
				return { ResolveState::Invalid, {}, false, {} };
			}
			if (!IsNumeric(item.type)) {
				byteSetLiteral = false;
			}
			if (!hasKnownElement) {
				elementType = item.type;
				hasKnownElement = true;
			}
			else if (!Compatible(elementType, item.type, &context.model) && !Compatible(item.type, elementType, &context.model)) {
				state = ResolveState::Unknown;
			}
		}
		if (byteSetLiteral) {
			return { state, TypeInfo { .name = "字节集" }, false, {} };
		}
		if (!hasKnownElement) {
			return { ResolveState::Unknown, TypeInfo { .name = "通用型", .array = true, .arrayRank = 1 }, false, {} };
		}
		elementType.array = true;
		elementType.arrayRank = 1;
		return { state, elementType, false, {} };
	}
	case SourceExpressionKind::Name: {
		if (node.text == "真" || node.text == "假") return { ResolveState::Valid, TypeInfo { .name = "逻辑型" }, false, node.text };
		if (!node.text.empty() && node.text.front() == '#') {
			if (const auto it = context.model.constants.find(node.text); it != context.model.constants.end() && !it->second.name.empty()) return { ResolveState::Valid, it->second, false, node.text };
			if (const auto* ref = FindNativeReference(context, node.text.substr(1), "constant")) {
				const auto display = NativeDisplayName(context, *ref);
				if (!display.empty() && !context.model.constants.contains("#" + display) && !context.model.resources.contains(display))
					AddSemanticError(report, context.path, context.line, "constant_not_found",
						"constant is not declared: " + LocalTextToUtf8(display));
				return { ResolveState::Unknown, {}, false, node.text };
			}
			if (context.model.resources.contains(node.text.substr(1))) return { ResolveState::Valid, TypeInfo { .name = "字节集" }, false, node.text };
			if (context.model.externalMetadataComplete) {
				AddSemanticError(report, context.path, context.line, "constant_not_found", "constant or resource is not declared in the project or dependency metadata");
				return { ResolveState::Invalid, {}, false, node.text };
			}
			return { ResolveState::Unknown, {}, false, node.text };
		}
		if (const Symbol* symbol = FindSymbol(node.text, context)) return { ResolveState::Valid, symbol->type, symbol->lvalue, node.text };
		if (const auto* ref = FindNativeReference(context, node.text, "variable")) {
			const auto display = NativeDisplayName(context, *ref);
			if (!display.empty() && !FindSymbol(display, context) &&
				!FindMemberOwner(context.program.formBaseType, display, context.model, false))
				AddSemanticError(report, context.path, context.line, "symbol_not_found",
					"variable is not declared: " + LocalTextToUtf8(display));
			return { ResolveState::Unknown, {}, true, node.text };
		}
		if (context.program.hasFormBinding) {
			if (!context.program.formBaseType.empty()) {
				if (const auto typeIt = context.model.types.find(context.program.formBaseType); typeIt != context.model.types.end()) {
					if (const auto memberIt = typeIt->second.members.find(node.text); memberIt != typeIt->second.members.end()) {
						return { ResolveState::Valid, memberIt->second.type, memberIt->second.lvalue, node.text };
					}
				}
			}
			// 窗口自身属性依赖窗口支持库。只有控件 XML 和全部依赖元数据都完整时，未知名称才可确定为错误。
			if (!context.program.formSymbolsComplete || !context.model.externalMetadataComplete) {
				return { ResolveState::Unknown, {}, true, node.text };
			}
		}
		AddSemanticError(report, context.path, context.line, "symbol_not_found", "variable or constant is not declared in the project scope");
		return { ResolveState::Invalid, {}, false, node.text };
	}
	case SourceExpressionKind::Group:
		return node.children.empty() ? EvaluatedExpression { ResolveState::Invalid, {}, false, {} } : EvaluateExpression(*node.children.front(), context, report);
	case SourceExpressionKind::Call:
		return EvaluateCall(node, context, report);
	case SourceExpressionKind::AddressOf: {
		if (node.children.size() != 1 || node.children.front()->kind != SourceExpressionKind::Name) {
			AddSemanticError(report, context.path, context.line, "address_of_target_invalid", "address-of requires a subprogram name");
			return { ResolveState::Invalid, {}, false, {} };
		}
		const std::string& name = node.children.front()->text;
		if (FindCallableCandidates(name, context, {}).empty()) {
			if (const auto* ref = FindNativeReference(context, name, "function"); ref && ref->library == -2) {
				const auto display = NativeDisplayName(context, *ref);
				if (!display.empty() && !FindCallableCandidates(display, context, {}).empty())
					return { ResolveState::Valid, TypeInfo { .name = "子程序指针" }, false, display };
			}
			if (context.model.moduleMetadataComplete) {
				AddSemanticError(report, context.path, context.line, "address_of_target_not_found", "address-of target subprogram is not declared");
				return { ResolveState::Invalid, {}, false, name };
			}
			return { ResolveState::Unknown, TypeInfo { .name = "子程序指针" }, false, name };
		}
		return { ResolveState::Valid, TypeInfo { .name = "子程序指针" }, false, name };
	}
	case SourceExpressionKind::Index: {
		if (node.children.empty()) return { ResolveState::Invalid, {}, false, {} };
		EvaluatedExpression base = EvaluateExpression(*node.children.front(), context, report);
		if (base.state == ResolveState::Invalid) return base;
		// E-language permits chained byte-set/array indexing in generated code.
		// Once one index has already been applied, the element type is not
		// reliable enough for a second index to be rejected as a scalar access.
		if (base.indexedResult && base.state == ResolveState::Valid) {
			for (std::size_t i = 1; i < node.children.size(); ++i) {
				const EvaluatedExpression index = EvaluateExpression(*node.children[i], context, report);
				if (index.state == ResolveState::Invalid) return index;
			}
			return { ResolveState::Unknown, {}, base.lvalue, base.name, true };
		}
		ResolveState state = base.state;
		const bool byteSetIndex = base.state == ResolveState::Valid && !base.type.array && Category(base.type) == TypeCategory::ByteSet;
		if (base.state == ResolveState::Valid && !base.type.array && !byteSetIndex) {
			if (context.model.types.contains(base.type.name)) {
				return { ResolveState::Unknown, {}, base.lvalue, base.name };
			}
			if (Category(base.type) == TypeCategory::Object || Category(base.type) == TypeCategory::Unknown) {
				return { ResolveState::Unknown, {}, base.lvalue, base.name };
			}
			AddSemanticError(report, context.path, context.line, "index_target_not_array", "only an array value can be indexed");
			return { ResolveState::Invalid, {}, false, {} };
		}
		const std::size_t suppliedRank = node.children.size() - 1;
		if (byteSetIndex && suppliedRank != 1) {
			AddSemanticError(report, context.path, context.line, "array_index_rank_mismatch", "byte-set access requires exactly one index");
			return { ResolveState::Invalid, {}, false, {} };
		}
		if (base.state == ResolveState::Valid && base.type.arrayRank.has_value() &&
			suppliedRank > *base.type.arrayRank) {
			AddSemanticError(report, context.path, context.line, "array_index_rank_mismatch", "array access provides more indexes than the declared array rank");
			return { ResolveState::Invalid, {}, false, {} };
		}
		for (std::size_t i = 1; i < node.children.size(); ++i) {
			const EvaluatedExpression index = EvaluateExpression(*node.children[i], context, report);
			if (index.state == ResolveState::Invalid) return index;
			if (index.state == ResolveState::Unknown) state = ResolveState::Unknown;
			if (index.state == ResolveState::Valid && IsGeneric(index.type)) state = ResolveState::Unknown;
			else if (index.state == ResolveState::Valid && !IsNumeric(index.type) && Category(index.type) != TypeCategory::ByteSet) {
				AddSemanticError(report, context.path, context.line, "array_index_type_mismatch", "array indexes must be numeric expressions");
				return { ResolveState::Invalid, {}, false, {} };
			}
		}
		TypeInfo type = base.type;
		if (byteSetIndex) {
			type = TypeInfo { .name = "字节型" };
			return { state, type, base.lvalue, base.name, true };
		}
		// 易语言允许用单个线性下标访问多维数组，结果仍为元素。
		{
			type.array = false;
			type.arrayRank.reset();
			if (!base.type.arrayRank.has_value() && base.state == ResolveState::Valid) state = ResolveState::Unknown;
		}
		return { state, type, base.lvalue, base.name, true };
	}
	case SourceExpressionKind::Member: {
		if (node.children.empty()) return { ResolveState::Invalid, {}, false, {} };
		if (node.children.front()->kind == SourceExpressionKind::Name &&
			!node.children.front()->text.empty() && node.children.front()->text.front() == '#') {
			const std::string typeName = node.children.front()->text.substr(1);
			if (const auto typeIt = context.model.types.find(typeName); typeIt != context.model.types.end()) {
				if (const auto memberIt = typeIt->second.members.find(node.text); memberIt != typeIt->second.members.end()) return { ResolveState::Valid, memberIt->second.type, false, node.text };
				AddSemanticError(report, context.path, context.line, "member_not_found",
					"the published enum or data type has no member with this name: member=" + LocalTextToUtf8(node.text) +
					", owner_type=" + LocalTextToUtf8(typeName) + ", receiver=" + LocalTextToUtf8(node.children.front()->text));
				return { ResolveState::Invalid, {}, false, node.text };
			}
		}
		const EvaluatedExpression base = EvaluateExpression(*node.children.front(), context, report);
		if (base.state != ResolveState::Valid) return base;
		const auto typeIt = context.model.types.find(base.type.name);
		if (typeIt == context.model.types.end()) return { ResolveState::Unknown, {}, false, node.text };
		if (const auto* owner = FindMemberOwner(base.type.name, node.text, context.model, false)) {
			const auto& member = owner->members.at(node.text);
			return { ResolveState::Valid, member.type, member.lvalue, node.text };
		}
		if (FindMemberOwner(base.type.name, node.text, context.model, true)) return { ResolveState::Valid, TypeInfo {}, false, node.text };
		if (typeIt->second.baseType == "窗口" && !context.model.types.contains("窗口"))
			return { ResolveState::Unknown, {}, base.lvalue, node.text };
		if (const auto* ref = FindNativeReference(context, node.text, "member")) {
			const auto display = NativeDisplayName(context, *ref);
			if (ref->library < 0 && !display.empty() &&
				!FindMemberOwner(base.type.name, display, context.model, false))
				AddSemanticError(report, context.path, context.line, "member_not_found",
					"member is not declared: " + LocalTextToUtf8(display));
			return { ResolveState::Unknown, {}, base.lvalue, node.text };
		}
		AddSemanticError(report, context.path, context.line, "member_not_found",
			"the object type has no member with this name: member=" + LocalTextToUtf8(node.text) +
			", owner_type=" + LocalTextToUtf8(base.type.name) + ", receiver=" + LocalTextToUtf8(base.name));
		return { ResolveState::Invalid, {}, false, node.text };
	}
	case SourceExpressionKind::Unary: {
		if (node.children.empty()) return { ResolveState::Invalid, {}, false, {} };
		const EvaluatedExpression value = EvaluateExpression(*node.children.front(), context, report);
		if (value.state != ResolveState::Valid || IsGeneric(value.type)) return value.state == ResolveState::Valid ? EvaluatedExpression { ResolveState::Unknown, {}, value.lvalue, value.name } : value;
		if (node.text == "!" && !IsLogical(value.type)) {
			AddSemanticError(report, context.path, context.line, "unary_logical_type_mismatch", "logical negation requires a logical expression");
			return { ResolveState::Invalid, {}, false, {} };
		}
		if (node.text != "!" && !IsNumeric(value.type)) {
			AddSemanticError(report, context.path, context.line, "unary_numeric_type_mismatch", "unary plus or minus requires a numeric expression");
			return { ResolveState::Invalid, {}, false, {} };
		}
		return value;
	}
	case SourceExpressionKind::Binary: {
		if (node.children.size() != 2) return { ResolveState::Invalid, {}, false, {} };
		const EvaluatedExpression left = EvaluateExpression(*node.children[0], context, report);
		const EvaluatedExpression right = EvaluateExpression(*node.children[1], context, report);
		if (left.state == ResolveState::Invalid || right.state == ResolveState::Invalid) return { ResolveState::Invalid, {}, false, {} };
		if (left.state == ResolveState::Unknown || right.state == ResolveState::Unknown) return { ResolveState::Unknown, {}, false, {} };
		if (IsGeneric(left.type) || IsGeneric(right.type)) return { ResolveState::Unknown, {}, false, {} };
		const std::string& op = node.text;
		if (op == "且" || op == "或" || op == "&" || op == "|" || op == "&&" || op == "||") {
			if (!IsLogical(left.type) || !IsLogical(right.type)) {
				AddSemanticError(report, context.path, context.line, "logical_operator_type_mismatch", "且/或 operands must be logical values");
				return { ResolveState::Invalid, {}, false, {} };
			}
			return { ResolveState::Valid, TypeInfo { .name = "逻辑型" }, false, {} };
		}
		if (op == "＝" || op == "=" || op == "==" || op == "≠" || op == "!=" || op == "<>" || op == "?=" ||
			op == "＜" || op == "<" || op == "＞" || op == ">" || op == "≤" || op == "<=" || op == "≥" || op == ">=") {
			if (!Compatible(left.type, right.type, &context.model)) {
				AddSemanticError(report, context.path, context.line, "comparison_type_mismatch", "comparison operands have definitely incompatible types");
				return { ResolveState::Invalid, {}, false, {} };
			}
			return { ResolveState::Valid, TypeInfo { .name = "逻辑型" }, false, {} };
		}
		if (op == "＋" || op == "+") {
			if ((IsNumeric(left.type) && IsNumeric(right.type)) ||
				(Category(left.type) == TypeCategory::Text && Category(right.type) == TypeCategory::Text) ||
				(Category(left.type) == TypeCategory::ByteSet && Category(right.type) == TypeCategory::ByteSet)) {
				return { ResolveState::Valid, IsNumeric(left.type) ? TypeInfo { .name = "小数型" } : left.type, false, {} };
			}
			AddSemanticError(report, context.path, context.line, "addition_type_mismatch", "addition operands must both be numeric, text, or byte-set values");
			return { ResolveState::Invalid, {}, false, {} };
		}
		if (!IsNumeric(left.type) || !IsNumeric(right.type)) {
			AddSemanticError(report, context.path, context.line, "arithmetic_type_mismatch", "arithmetic operands must be numeric values");
			return { ResolveState::Invalid, {}, false, {} };
		}
		return { ResolveState::Valid, TypeInfo { .name = "小数型" }, false, {} };
	}
	}
	return { ResolveState::Unknown, {}, false, {} };
}

const MethodSymbol* FindMethodForLine(const ProgramSource& program, const std::size_t line)
{
	for (const MethodSymbol& method : program.methods) {
		if (line >= method.headerLine && line <= method.lastBodyLine) return &method;
	}
	return nullptr;
}

bool ParseDirectiveArguments(const std::string& rest, std::vector<std::string>& arguments, bool& hasParentheses)
{
	hasParentheses = false;
	const std::size_t open = rest.find('(');
	if (open == std::string::npos) {
		return Trim(rest).empty();
	}
	if (rest.empty() || rest.back() != ')') return false;
	hasParentheses = true;
	return SplitSourceCallArguments(rest.substr(open + 1, rest.size() - open - 2), arguments);
}

void ValidateCallStatement(
	const std::string& code,
	const EvaluationContext& context,
	SourcePreflightReport& report)
{
	const SourceExpressionParseResult parsed = ParseSourceExpression(code);
	if (!parsed.IsValid()) {
		AddSemanticError(report, context.path, context.line, "expression_syntax_invalid", "expression cannot be parsed; " + parsed.error);
		return;
	}
	if (parsed.root->kind != SourceExpressionKind::Call) {
		// .ec 的内部桥接器会把原生递增/递减操作导出成裸算术表达式，
		// 例如“计数 ＋ 1”。它不是普通 E 源码的调用语句，但回封时
		// 可由原生方法快照保留，不能作为确定性语法错误。
		if (context.model.ecBridge &&
			parsed.root->kind == SourceExpressionKind::Binary &&
			(parsed.root->text == "＋" || parsed.root->text == "－" ||
				parsed.root->text == "+" || parsed.root->text == "-") &&
			parsed.root->children.size() == 2 &&
			IsLvalueNode(*parsed.root->children.front()) &&
			parsed.root->children.back()->kind == SourceExpressionKind::NumberLiteral) {
			return;
		}
		AddSemanticError(report, context.path, context.line, "statement_not_callable", "an executable statement must be a subprogram or command call");
		return;
	}
	const std::string callName = parsed.root->children.empty() ? std::string() : CallNameFromNode(*parsed.root->children.front());
	if (callName == "返回") {
		const std::size_t argumentCount = parsed.root->children.size() - 1;
		if (argumentCount > 1) {
			AddSemanticError(report, context.path, context.line, "return_argument_count_invalid", "return accepts at most one value");
			return;
		}
		if (argumentCount == 0 || IsMissing(*parsed.root->children[1])) return;
		const EvaluatedExpression value = EvaluateExpression(*parsed.root->children[1], context, report);
		const TypeInfo& returnType = context.method.callable.returnType;
		if (returnType.name.empty() || Category(returnType) == TypeCategory::Void) {
			// 易语言的“返回”命令允许携带值；无返回类型的调用方不会取得该值。
			return;
		}
		if (value.state == ResolveState::Valid && !Compatible(returnType, value.type, &context.model)) {
			AddSemanticError(report, context.path, context.line, "return_type_mismatch", "returned expression is definitely incompatible with the subprogram return type");
		}
		return;
	}
	if (callName == "跳出循环" || callName == "到循环尾") {
		if (parsed.root->children.size() != 1) AddSemanticError(report, context.path, context.line, "loop_transfer_argument_invalid", "loop transfer command does not accept arguments");
		const bool insideLoop = context.flows != nullptr && std::any_of(
			context.flows->begin(),
			context.flows->end(),
			[](const FlowContext& flow) {
				return flow.kind == FlowContext::Kind::While || flow.kind == FlowContext::Kind::DoWhile ||
					flow.kind == FlowContext::Kind::Count || flow.kind == FlowContext::Kind::Variable;
			});
		if (!insideLoop) AddSemanticError(report, context.path, context.line, "loop_transfer_outside_loop", "loop transfer command is only valid inside a loop");
		return;
	}
	(void)EvaluateExpression(*parsed.root, context, report);
}

bool ValidateByteSetAssignmentLiteral(
	const SourceExpressionNode& literal,
	const EvaluationContext& context,
	SourcePreflightReport& report)
{
	for (const auto& child : literal.children) {
		const EvaluatedExpression item = EvaluateExpression(*child, context, report);
		if (item.state == ResolveState::Invalid) return false;
		if (item.state == ResolveState::Valid && !IsNumeric(item.type)) {
			AddSemanticError(report, context.path, context.line, "byte_set_item_type_mismatch", "a byte-set assignment literal can contain only numeric values");
			return false;
		}
		if (IsStaticDecimalLiteral(*child)) {
			AddSemanticError(report, context.path, context.line, "byte_set_item_integer_required", "byte-set literal numeric constants must be integers");
			return false;
		}
		if (const auto staticValue = EvaluateStaticInteger(*child); staticValue.has_value() &&
			(*staticValue < 0 || *staticValue > 255)) {
			AddSemanticError(report, context.path, context.line, "byte_set_item_range_invalid", "byte-set literal integer items must be in the range 0..255");
			return false;
		}
	}
	return true;
}

void ValidateAssignmentStatement(
	const std::string& code,
	const EvaluationContext& context,
	SourcePreflightReport& report)
{
	std::size_t assignmentPosition = 0;
	std::size_t assignmentLength = 0;
	if (!FindSourceTopLevelAssignment(code, assignmentPosition, assignmentLength)) {
		ValidateCallStatement(code, context, report);
		return;
	}
	const std::string leftText = Trim(code.substr(0, assignmentPosition));
	const std::string rightText = Trim(code.substr(assignmentPosition + assignmentLength));
	if (leftText.empty() || rightText.empty()) {
		AddSemanticError(report, context.path, context.line, "assignment_expression_missing", "assignment requires a non-empty target and value");
		return;
	}
	const SourceExpressionParseResult left = ParseSourceExpression(leftText);
	const SourceExpressionParseResult right = ParseSourceExpression(rightText);
	if (!left.IsValid() || !right.IsValid()) {
		AddSemanticError(report, context.path, context.line, "expression_syntax_invalid", "assignment target or value cannot be parsed");
		return;
	}
	if (!IsLvalueNode(*left.root)) {
		AddSemanticError(report, context.path, context.line, "assignment_target_invalid", "assignment target must be a variable, array element, or object member");
		return;
	}
	const EvaluatedExpression target = EvaluateExpression(*left.root, context, report);
	const EvaluatedExpression value = EvaluateExpression(*right.root, context, report);
	if (target.state == ResolveState::Invalid || value.state == ResolveState::Invalid) return;
	if (target.state == ResolveState::Valid && !target.lvalue) {
		AddSemanticError(report, context.path, context.line, "assignment_target_read_only", "assignment target is a constant, enum value, method, or other read-only expression");
		return;
	}
	if (target.state == ResolveState::Valid && !target.type.array &&
		Category(target.type) == TypeCategory::ByteSet &&
		right.root->kind == SourceExpressionKind::ByteSetLiteral) {
		(void)ValidateByteSetAssignmentLiteral(*right.root, context, report);
		return;
	}
	if (target.state == ResolveState::Valid && value.state == ResolveState::Valid && !Compatible(target.type, value.type, &context.model) &&
		!(target.type.array && right.root->kind == SourceExpressionKind::ByteSetLiteral)) {
		AddSemanticError(report, context.path, context.line, "assignment_type_mismatch", "assignment source and target types are definitely incompatible: target=" + LocalTextToUtf8(target.type.name) + ", source=" + LocalTextToUtf8(value.type.name));
	}
}

void ValidateFlowStatement(
	const std::string& code,
	const EvaluationContext& context,
	SourcePreflightReport& report)
{
	const std::string token = DirectiveToken(code);
	std::string rest = Trim(code.substr(token.size()));
	std::vector<std::string> arguments;
	bool hasParentheses = false;
	if (!ParseDirectiveArguments(rest, arguments, hasParentheses)) {
		AddSemanticError(report, context.path, context.line, "flow_expression_syntax_invalid", "flow directive arguments are malformed");
		return;
	}
	static const std::unordered_set<std::string> noArgumentDirectives = {
		".否则", ".如果真结束", ".如果结束", ".判断循环尾", ".循环判断首",
		".计次循环尾", ".变量循环尾", ".默认", ".判断结束",
	};
	if (noArgumentDirectives.contains(token) && !arguments.empty()) {
		AddSemanticError(report, context.path, context.line, "flow_argument_count_invalid", "this flow directive does not accept arguments");
	}
	const auto evaluateArgument = [&](const std::size_t index) -> EvaluatedExpression {
		if (index >= arguments.size() || arguments[index].empty()) return { ResolveState::Valid, {}, false, {} };
		const SourceExpressionParseResult parsed = ParseSourceExpression(arguments[index]);
		if (!parsed.IsValid()) {
			AddSemanticError(report, context.path, context.line, "expression_syntax_invalid", "flow condition or selector cannot be parsed");
			return { ResolveState::Invalid, {}, false, {} };
		}
		return EvaluateExpression(*parsed.root, context, report);
	};
	const auto requireLogical = [&](const std::size_t index) {
		const EvaluatedExpression value = evaluateArgument(index);
		if (value.state == ResolveState::Valid && !IsLogical(value.type) && !IsNumeric(value.type)) AddSemanticError(report, context.path, context.line, "flow_condition_type_mismatch", "flow condition must be a logical expression");
	};
	const auto requireNumeric = [&](const std::size_t index) {
		const EvaluatedExpression value = evaluateArgument(index);
		if (value.state == ResolveState::Valid && !IsNumeric(value.type)) AddSemanticError(report, context.path, context.line, "flow_numeric_type_mismatch", "loop count and bounds must be numeric expressions");
	};
	if (token == ".如果真" || token == ".如果" || token == ".判断循环首") {
		if (arguments.size() != 1 || arguments[0].empty()) AddSemanticError(report, context.path, context.line, "flow_argument_count_invalid", "this flow directive requires one condition argument");
		else requireLogical(0);
	}
	else if (token == ".循环判断尾") {
		if (arguments.size() != 1 || arguments[0].empty()) AddSemanticError(report, context.path, context.line, "flow_argument_count_invalid", "loop condition requires one argument");
		else requireLogical(0);
	}
	else if (token == ".计次循环首") {
		if ((arguments.size() != 1 && arguments.size() != 2) || arguments[0].empty()) AddSemanticError(report, context.path, context.line, "flow_argument_count_invalid", "count loop requires a count and optionally a receiving variable");
		else if (arguments.size() == 1 || arguments[1].empty()) requireNumeric(0);
		else {
			requireNumeric(0);
			const SourceExpressionParseResult parsed = ParseSourceExpression(arguments[1]);
			if (parsed.IsValid()) {
				const EvaluatedExpression value = EvaluateExpression(*parsed.root, context, report);
				if (value.state == ResolveState::Valid && (!value.lvalue || !IsNumeric(value.type) || value.type.array)) AddSemanticError(report, context.path, context.line, "flow_counter_variable_invalid", "count loop receiver must be a scalar numeric variable");
			}
		}
	}
	else if (token == ".变量循环首") {
		if ((arguments.size() != 3 && arguments.size() != 4) || arguments[0].empty() || arguments[1].empty() || arguments[2].empty()) AddSemanticError(report, context.path, context.line, "flow_argument_count_invalid", "variable loop requires start, end, step, and optionally a receiving variable");
		else if (arguments.size() == 3 || arguments[3].empty()) {
			requireNumeric(0); requireNumeric(1); requireNumeric(2);
		}
		else {
			requireNumeric(0); requireNumeric(1); requireNumeric(2);
			const SourceExpressionParseResult parsed = ParseSourceExpression(arguments[3]);
			if (parsed.IsValid()) {
				const EvaluatedExpression value = EvaluateExpression(*parsed.root, context, report);
				if (value.state == ResolveState::Valid && (!value.lvalue || !IsNumeric(value.type) || value.type.array)) AddSemanticError(report, context.path, context.line, "flow_counter_variable_invalid", "variable loop receiver must be a scalar numeric variable");
			}
		}
	}
	else if (token == ".判断开始") {
		if (arguments.size() != 1 || arguments[0].empty()) {
			AddSemanticError(report, context.path, context.line, "flow_argument_count_invalid", "switch start requires one logical condition");
		}
		else {
			requireLogical(0);
		}
		return;
	}
	else if (token == ".判断") {
		if (arguments.size() != 1 || arguments[0].empty()) {
			AddSemanticError(report, context.path, context.line, "flow_argument_count_invalid", "switch case requires one expression");
			return;
		}
		if (context.flows != nullptr && !context.flows->empty() && context.flows->back().kind == FlowContext::Kind::Switch) {
			const EvaluatedExpression value = evaluateArgument(0);
			if (!context.flows->back().conditionSwitch && value.state == ResolveState::Valid && !Compatible(context.flows->back().switchType, value.type, &context.model)) AddSemanticError(report, context.path, context.line, "switch_case_type_mismatch", "switch case expression is incompatible with the selector type");
			if (context.flows->back().conditionSwitch && value.state == ResolveState::Valid && !IsLogical(value.type)) AddSemanticError(report, context.path, context.line, "switch_condition_type_mismatch", "condition-style switch cases must be logical expressions");
		}
	}
	(void)hasParentheses;
}

void ValidateMethodBody(
	const ProgramSource& program,
	const MethodSymbol& method,
	SemanticModel& model,
	SourcePreflightReport& report)
{
	std::vector<FlowContext> flows;
	size_t commentedCountLoopStarts = 0;
	for (std::size_t index = method.firstBodyLine; index <= method.lastBodyLine && index <= program.lines.size(); ++index) {
		if (model.ecBridge && IsEscapedBodyLine(program.lines[index - 1])) continue;
		std::string rawLine = Trim(program.lines[index - 1]);
		const bool disabled = rawLine.starts_with(".' ") || rawLine.starts_with(".判断开始断 (");
		if (rawLine.starts_with(".' ")) {
			if (!source_text::IsMaskedFlowBody(rawLine.substr(3))) continue;
			rawLine = "." + rawLine.substr(3);
		}
		else if (rawLine.starts_with(".判断开始断 ("))
			rawLine = ".判断开始 (" + rawLine.substr(std::string_view(".判断开始断 (").size());
		if (model.ecBridge && rawLine.starts_with("' .计次循环首")) {
			++commentedCountLoopStarts;
			continue;
		}
		const std::string code = NormalizeSourceParentheses(Trim(StripComment(rawLine)));
		if (code.empty() || StartsWith(code, "'") || code == ".版本 2") continue;
		EvaluationContext context { .model = model, .program = program, .method = method, .flows = &flows, .path = program.path, .line = index };
		if (code.front() == '.') {
			const std::string token = DirectiveToken(code);
			if (token == ".如果真" || token == ".如果") {
				if (!disabled) ValidateFlowStatement(code, context, report);
				flows.push_back(FlowContext { .kind = token == ".如果真" ? FlowContext::Kind::IfTrue : FlowContext::Kind::IfElse, .line = index });
			}
			else if (token == ".判断循环首") { if (!disabled) ValidateFlowStatement(code, context, report); flows.push_back({ .kind = FlowContext::Kind::While, .line = index }); }
			else if (token == ".循环判断首") { if (!disabled) ValidateFlowStatement(code, context, report); flows.push_back({ .kind = FlowContext::Kind::DoWhile, .line = index }); }
			else if (token == ".计次循环首") { if (!disabled) ValidateFlowStatement(code, context, report); flows.push_back({ .kind = FlowContext::Kind::Count, .line = index }); }
			else if (token == ".变量循环首") { if (!disabled) ValidateFlowStatement(code, context, report); flows.push_back({ .kind = FlowContext::Kind::Variable, .line = index }); }
			else if (token == ".判断开始") {
				if (!disabled) ValidateFlowStatement(code, context, report);
				flows.push_back({ .kind = FlowContext::Kind::Switch, .conditionSwitch = true, .line = index });
			}
			else if (token == ".如果真结束") { if (flows.empty() || flows.back().kind != FlowContext::Kind::IfTrue) AddSemanticError(report, program.path, index, "flow_end_unexpected", "if-true end does not match the open flow block"); else flows.pop_back(); }
			else if (token == ".如果结束") { if (flows.empty() || flows.back().kind != FlowContext::Kind::IfElse) AddSemanticError(report, program.path, index, "flow_end_unexpected", "if end does not match the open flow block"); else flows.pop_back(); }
			else if (token == ".否则") { if (flows.empty() || flows.back().kind != FlowContext::Kind::IfElse) AddSemanticError(report, program.path, index, "else_unexpected", "else is outside an if block"); }
			else if (token == ".判断循环尾" || token == ".循环判断尾" || token == ".计次循环尾" || token == ".变量循环尾") {
				const FlowContext::Kind expected = token == ".判断循环尾" ? FlowContext::Kind::While : token == ".循环判断尾" ? FlowContext::Kind::DoWhile : token == ".计次循环尾" ? FlowContext::Kind::Count : FlowContext::Kind::Variable;
				if (model.ecBridge && token == ".计次循环尾" &&
					(flows.empty() || flows.back().kind != FlowContext::Kind::Count) &&
					commentedCountLoopStarts != 0) {
					--commentedCountLoopStarts;
					continue;
				}
				if (!disabled && token == ".循环判断尾") ValidateFlowStatement(code, context, report);
				if (flows.empty() || flows.back().kind != expected) AddSemanticError(report, program.path, index, "flow_end_unexpected", "loop end does not match the open flow block"); else flows.pop_back();
			}
			else if (token == ".判断") { if (!disabled) ValidateFlowStatement(code, context, report); }
			else if (token == ".默认" || token == ".判断结束") { if (token == ".判断结束") { if (flows.empty() || flows.back().kind != FlowContext::Kind::Switch) AddSemanticError(report, program.path, index, "switch_end_unexpected", "switch end does not match the open switch"); else flows.pop_back(); } }
			else if (token == ".支持库") { /* page-level declaration already handled */ }
			else { /* declaration directives are handled by the structural preflight */ }
			continue;
		}
		ValidateAssignmentStatement(code, context, report);
	}
	for (const FlowContext& flow : flows) AddSemanticError(report, program.path, flow.line, "flow_end_missing", "flow block is not closed before the subprogram ends");
}

void ValidateDeclaredTypes(const SemanticModel& model, SourcePreflightReport& report)
{
	for (const auto& [name, symbol] : model.globals) {
		if (!symbol.type.name.empty() && !IsKnownBuiltinType(symbol.type.name) && !model.types.contains(symbol.type.name) && model.externalMetadataComplete) AddSemanticError(report, "src/.全局变量.txt", 1, "type_not_found", "global variable type is not declared: " + LocalTextToUtf8(symbol.type.name));
	}
	for (const ProgramSource& program : model.programs) {
		for (const auto& [name, symbol] : program.classSymbols) {
			if (!symbol.type.name.empty() && !IsKnownBuiltinType(symbol.type.name) && !model.types.contains(symbol.type.name) && model.externalMetadataComplete) AddSemanticError(report, program.path, 1, "type_not_found", "assembly variable type is not declared: " + LocalTextToUtf8(symbol.type.name));
		}

		for (const auto& [name, symbol] : program.formSymbols) {
			if (!symbol.type.name.empty() && !IsKnownBuiltinType(symbol.type.name) && !model.types.contains(symbol.type.name) && model.externalMetadataComplete) AddSemanticError(report, program.path, 1, "type_not_found", "form object type is not declared: " + LocalTextToUtf8(symbol.type.name));
		}
		for (const MethodSymbol& method : program.methods) {
			if (!method.callable.returnType.name.empty() && !IsKnownBuiltinType(method.callable.returnType.name) && !model.types.contains(method.callable.returnType.name) && model.externalMetadataComplete) AddSemanticError(report, program.path, method.headerLine, "type_not_found", "subprogram return type is not declared: " + LocalTextToUtf8(method.callable.returnType.name));
			for (const auto& [name, symbol] : method.symbols) if (!symbol.type.name.empty() && !IsKnownBuiltinType(symbol.type.name) && !model.types.contains(symbol.type.name) && model.externalMetadataComplete) AddSemanticError(report, program.path, method.headerLine, "type_not_found", "local or parameter type is not declared: " + LocalTextToUtf8(symbol.type.name));
		}
	}
}

void ValidateCrossPageNames(const ProjectBundle& bundle, SourcePreflightReport& report)
{
	ConditionalDeclarationNames constantNames;
	const std::vector<std::string> constantLines = SplitLines(bundle.constantText);
	for (std::size_t index = 0; index < constantLines.size(); ++index) {
		const std::string line = Trim(StripComment(constantLines[index]));
		std::string rest;
		if (!MatchDirective(line, "常量", &rest)) continue;
		const std::string name = Field(SplitFields(rest), 0);
		if (!name.empty()) constantNames.Insert(name, DeclarationComment(SplitFields(rest).fields, 3));
	}
	for (const BundleBinaryResource& resource : bundle.resources) {
		if (resource.logicalName.empty()) continue;
		if (!constantNames.Insert(resource.logicalName, resource.comment)) AddSemanticError(report, resource.relativePath, 1, "constant_resource_name_conflict", "constant and binary resource names share the same #name namespace");
	}
}

}  // namespace

void ValidateProjectBundleSemantics(const ProjectBundle& bundle, SourcePreflightReport& report)
{
	SemanticModel model;
	for (const auto& page : bundle.nativeSourceSnapshots) {
		if (std::any_of(page.methods.begin(), page.methods.end(), [](const auto& method) {
				return !method.identityReferences.empty();
			})) {
			model.displayNames = ReadNativeDisplayNames(bundle.nativeSourceBytes, bundle.sourcePath);
			break;
		}
	}
	std::unordered_set<std::string> nativeEquivalentSourcePaths;
	// update 保留原生编号但会清空摘要。声明或资源已经改变时，即使页面文本
	// 没改也要重新检查其引用，不能再以旧快照为依据忽略缺失的名称。
	if (bundle.sourceFileKind == SourceFileKind::EC ||
		(!bundle.nativeSourceBytes.empty() && !bundle.nativeBundleDigest.empty())) {
		model.externalMetadataComplete = false;
		model.ecBridge = bundle.sourceFileKind == SourceFileKind::EC;
		const size_t sourceLimit = (std::min)(bundle.sourceFiles.size(), bundle.nativeSourceSnapshots.size());
		for (size_t index = 0; index < sourceLimit; ++index) {
			const BundleSourceFile& file = bundle.sourceFiles[index];
			const BundleNativeSourceFileSnapshot& snapshot = bundle.nativeSourceSnapshots[index];
			if (!snapshot.contentDigest.empty() && snapshot.contentDigest == ComputeTextDigest(file.content)) {
				const std::string path = file.relativePath.empty() ? file.logicalName : file.relativePath;
				nativeEquivalentSourcePaths.insert(LocalTextToUtf8(path));
			}
		}
	}
	for (const BundleBinaryResource& resource : bundle.resources) model.resources.insert(resource.logicalName);
	CollectGlobalPage(bundle.globalText, model);
	CollectStructPage(bundle.dataTypeText, model);
	CollectDllPage(bundle.dllDeclareText, model);
	CollectConstantPage(bundle.constantText, model);
	for (size_t index = 0; index < bundle.sourceFiles.size(); ++index) {
		CollectProgramSource(bundle.sourceFiles[index], model,
			index < bundle.nativeSourceSnapshots.size() ? &bundle.nativeSourceSnapshots[index] : nullptr);
	}
	CollectFormSymbols(bundle, model, report);
	AddBuiltinCallables(model);
	CollectDependencies(bundle, model);
	ValidateCrossPageNames(bundle, report);
	ValidateDeclaredTypes(model, report);
	for (const ProgramSource& program : model.programs) {
		for (const MethodSymbol& method : program.methods) ValidateMethodBody(program, method, model, report);
	}
	// 旧工程可能保留 IDE 不编译的历史函数。保留声明未变的已有标量下标语句，
	// 仍按文本语义重新编码，并明确警告；新写入或改动过的代码继续严格检查。
	if (!bundle.nativeSourceBytes.empty() && std::any_of(report.errors.begin(), report.errors.end(),
		[](const auto& item) { return item.code == "index_target_not_array"; })) {
		ProjectBundle original;
		Generator generator;
		if (generator.GenerateBundleFromBytes(bundle.nativeSourceBytes, bundle.sourcePath, original, nullptr, &bundle)) {
			const auto executableText = [](const std::string& text) {
				std::string result;
				for (const auto& line : SplitLines(text)) {
					const auto code = Trim(StripComment(line));
					if (!code.empty()) result += code + "\n";
				}
				return result;
			};
			SemanticModel originalModel;
			for (const auto& file : original.sourceFiles) CollectProgramSource(file, originalModel);
			const auto sameSymbols = [](const auto& left, const auto& right) {
				if (left.size() != right.size()) return false;
				for (const auto& [name, symbol] : left) {
					const auto found = right.find(name);
					if (found == right.end() || symbol.type.name != found->second.type.name ||
						symbol.type.array != found->second.type.array || symbol.type.arrayRank != found->second.type.arrayRank) return false;
				}
				return true;
			};
			const auto existingStatement = [&](const SourcePreflightDiagnostic& diagnostic) {
				if (executableText(bundle.globalText) != executableText(original.globalText) ||
					executableText(bundle.dataTypeText) != executableText(original.dataTypeText)) return false;
				for (const auto& program : model.programs) {
					if (LocalTextToUtf8(program.path) != diagnostic.filePath || diagnostic.line > program.lines.size()) continue;
					for (const auto& oldProgram : originalModel.programs) {
						if (oldProgram.path != program.path || !sameSymbols(program.classSymbols, oldProgram.classSymbols)) continue;
						for (const auto& method : program.methods) {
							if (diagnostic.line < method.firstBodyLine || diagnostic.line > method.lastBodyLine) continue;
							for (const auto& oldMethod : oldProgram.methods) {
								if (oldMethod.callable.name != method.callable.name || !sameSymbols(method.symbols, oldMethod.symbols)) continue;
								const auto code = Trim(StripComment(program.lines[diagnostic.line - 1]));
								for (size_t line = oldMethod.firstBodyLine; line <= oldMethod.lastBodyLine; ++line)
									if (Trim(StripComment(oldProgram.lines[line - 1])) == code) return true;
							}
						}
					}
				}
				return false;
			};
			std::erase_if(report.errors, [&](const auto& item) {
				if (item.code != "index_target_not_array" || !existingStatement(item)) return false;
				auto warning = item;
				warning.code = "native_legacy_scalar_index";
				warning.message = "unchanged native source indexes a scalar; preserved for IDE compiler validation";
				report.warnings.push_back(std::move(warning));
				return true;
			});
		}
	}
	if (!model.externalMetadataComplete) {
		// 保留语法和结构错误，丢弃必须依赖完整原生元数据才能确定的诊断。
		static const std::unordered_set<std::string> uncertainCodes = {
			"address_of_target_not_found", "addition_type_mismatch", "arithmetic_type_mismatch",
			"array_index_rank_mismatch", "array_index_type_mismatch", "assignment_type_mismatch",
			"call_not_found", "call_signature_mismatch", "comparison_type_mismatch",
			"constant_not_found", "flow_condition_type_mismatch", "flow_counter_variable_invalid",
			"flow_numeric_type_mismatch", "form_event_handler_not_found", "index_target_not_array",
			"logical_operator_type_mismatch", "member_not_found", "return_type_mismatch",
			"symbol_not_found", "switch_case_type_mismatch",
			"switch_condition_type_mismatch", "type_not_found", "unary_logical_type_mismatch",
			"unary_numeric_type_mismatch",
		};
		report.errors.erase(
			std::remove_if(
				report.errors.begin(),
				report.errors.end(),
				[&](const SourcePreflightDiagnostic& diagnostic) {
					return uncertainCodes.contains(diagnostic.code) &&
						(bundle.sourceFileKind == SourceFileKind::EC || nativeEquivalentSourcePaths.contains(diagnostic.filePath));
				}),
			report.errors.end());
	}
}

}  // namespace e2txt

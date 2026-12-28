#pragma once

#include "FormControlPropertyCodec.h"
#include "../thirdparty/json.hpp"

namespace e2txt {

// 属性接口只能在支持库匹配的进程位数中调用；桥接仅传递值，不传递指针。
bool InvokeFormControlWorker(const nlohmann::json& request, nlohmann::json& response, std::string* error);
// 查找当前程序配套的 Win32 属性工作进程路径；x64 未找到时返回空路径。
std::filesystem::path FindFormControlPropertyWorkerExecutable();
// 内部 Win32 属性工作进程入口。
int RunFormControlWorker(const std::filesystem::path& request, const std::filesystem::path& response);
// 内部常驻 Win32 管道工作进程；一次主命令复用进程，父进程退出时终止。
int RunFormControlServer(const std::filesystem::path& pipeName, std::uint32_t parentPid);
// 主命令结束时停止工作进程并释放本次命令的响应缓存。
void ShutdownFormControlWorker() noexcept;

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(FormControlSupportLibrary, fileName, resolvedPath)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(FormControlEventParameter, name, type, byReference)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(FormControlEventDefinition, index, name, returnType, parameters)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(FormControlPropertyDefinition, name, englishName, xmlName, dataType, state, metadataIndex, callbackIndex)
// CBOR 字节串避免把大块属性数据展开成逐字节的 JSON 节点。
inline std::vector<std::uint8_t> ReadFormControlBytes(const nlohmann::json& value)
{
    if (value.is_binary()) return value.get_binary();
    return value.get<std::vector<std::uint8_t>>();
}

inline void to_json(nlohmann::json& json, const FormControlPropertyValue& value)
{
    json = {{"definition", value.definition}, {"kind", value.kind}, {"integerValue", value.integerValue},
        {"doubleValue", value.doubleValue}, {"booleanValue", value.booleanValue}, {"textValue", value.textValue},
        {"binaryValue", nlohmann::json::binary(value.binaryValue)}};
}

inline void from_json(const nlohmann::json& json, FormControlPropertyValue& value)
{
    json.at("definition").get_to(value.definition);
    json.at("kind").get_to(value.kind);
    json.at("integerValue").get_to(value.integerValue);
    json.at("doubleValue").get_to(value.doubleValue);
    json.at("booleanValue").get_to(value.booleanValue);
    json.at("textValue").get_to(value.textValue);
    value.binaryValue = ReadFormControlBytes(json.at("binaryValue"));
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(FormControlPropertyCollection, definition, kind, textValues, integerValues)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(FormControlPropertyXmlNode, name, attributes, children)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(FormControlPropertySemanticData, collections, structured)

} // namespace e2txt

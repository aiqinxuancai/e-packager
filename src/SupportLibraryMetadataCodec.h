#pragma once

#include "SupportLibraryPublicInfo.h"
#include "../thirdparty/json.hpp"

// 工作进程仅传输复制后的元数据值；路径由调用方恢复，不跨进程传指针。
// CBOR 保留当前 ANSI 代码页字符串的原始字节，避免重复转码。
namespace support_library_public_info {
// x86 工作进程只返回导出内容，文件由调用进程写入。
struct PublicInfoText {
    std::string text;
    std::string summary;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(PublicInfoText, text, summary)
bool ReadPublicInfoText(const std::filesystem::path& path, PublicInfoText& output, std::string& error);

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(ArgumentMetadata, name, englishName, dataType, state, defaultValue)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(CommandMetadata, index, name, englishName, executeSymbol, category, state, returnType, arguments)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(DataTypeElementMetadata, name, englishName, dataType, state, defaultValue, isArray)
// 旧工作进程未发送属性和事件状态，缺失时保留空表。
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(DataTypeMetadata, index, name, englishName, state, commandIndexes, elements, propertyNames, propertyTypes, propertyStates, eventNames, eventStates)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(ConstantMetadata, index, name, englishName, type, numberValue, textValue)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(LibraryMetadata, fileName, name, guid, state, majorVersion, minorVersion, buildNumber, declaredCommandCount, commandTableError, notifySymbol, dependentLibraries, commands, dataTypes, constants)
}

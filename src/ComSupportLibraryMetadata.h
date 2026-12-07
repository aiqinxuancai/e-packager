#pragma once

#include "SupportLibraryPublicInfo.h"

namespace support_library_public_info {

// 判断是否为易语言 COM 包装支持库。
bool IsComSupportLibrary(const std::filesystem::path& path);

// 从 NPK 描述和已注册的 COM 类型库读取稳定的易语言接口编号，不创建控件实例。
bool LoadComSupportLibraryMetadata(
	const std::filesystem::path& path,
	LibraryMetadata& outMetadata,
	std::string& outDescription,
	std::string& outError);

}  // namespace support_library_public_info

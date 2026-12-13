#pragma once

#include <filesystem>
#include <mutex>
#include <string>

#include "SupportLibraryRuntime.h"

namespace support_library_public_info {

// 判断是否为易语言 COM 包装支持库。
bool IsComSupportLibrary(const std::filesystem::path& path);

// InitCtl 返回的表及其回调仅在对应运行库和 cookie 存活期间有效。
class ComSupportLibrary {
public:
	ComSupportLibrary() = default;
	ComSupportLibrary(const ComSupportLibrary&) = delete;
	ComSupportLibrary& operator=(const ComSupportLibrary&) = delete;
	~ComSupportLibrary();

	const LIB_INFO* Load(const std::filesystem::path& path, std::string& error);

private:
	std::unique_lock<std::mutex> lock_;
	bool oleInitialized_ = false;
	HMODULE module_ = nullptr;
	PLIB_INFO info_ = nullptr;
	void* cookie_ = nullptr;
};

}  // namespace support_library_public_info

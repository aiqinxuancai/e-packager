#pragma once

#include <Windows.h>
#include <lib2.h>

#include <filesystem>
#include <mutex>
#include <string>

// 易语言 COM/OCX 包装支持库（.npk/.opk）加载。
// IDE 不直接解析包装描述文件，而是调用 lib\com.run 或 lib\ocx.run 的 InitCtl 生成 LIB_INFO；
// 这里复用同一运行库，使命令、类型、属性和事件的编号与 IDE 完全一致。
namespace com_wrapper_library {

// 判断扩展名是否为 .npk（COM 包装）或 .opk（OCX 包装）。
bool IsWrapperLibraryFile(const std::filesystem::path& path);

// 一次包装库加载会话：持有运行库生成的 LIB_INFO，析构时按 IDE 的方式通知运行库释放。
// 运行库未声明线程安全，会话存续期间独占全局锁。
class Session {
public:
	Session() = default;
	~Session();
	Session(const Session&) = delete;
	Session& operator=(const Session&) = delete;

	// 加载包装描述文件；当前架构无法加载运行库时返回与原生支持库相同的 LoadLibraryEx 错误文本。
	bool Load(const std::filesystem::path& wrapperPath, std::string& outError);
	// 运行库生成的 LIB_INFO，未加载成功时为空。
	const LIB_INFO* Info() const { return m_info; }

private:
	// 释放运行库数据、COM 环境与全局锁。
	void Release() noexcept;

	std::unique_lock<std::mutex> m_lock;
	HMODULE m_module = nullptr;
	const LIB_INFO* m_info = nullptr;
	DWORD_PTR m_cookie = 0;
	bool m_comInitialized = false;
};

}  // namespace com_wrapper_library

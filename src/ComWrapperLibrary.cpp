#include "ComWrapperLibrary.h"

#include "ELanguageEnvironment.h"
#include "PathHelper.h"
#include "RuntimeLogger.h"

#include "SupportLibraryRuntime.h"
#include <Ole2.h>
#pragma comment(lib, "ole32.lib")

#include <algorithm>
#include <array>
#include <cwctype>
#include <format>

namespace com_wrapper_library {
namespace {

// com.run / ocx.run 的导出函数：成功返回 NULL，失败返回运行库内部的 ANSI 错误文本。
using PFN_INIT_CTL = const char*(WINAPI*)(const char* wrapperPath, LIB_INFO** outInfo, DWORD_PTR* outCookie);

std::mutex& RuntimeMutex()
{
	static std::mutex mutex;
	return mutex;
}

std::wstring LowerExtension(const std::filesystem::path& path)
{
	auto extension = path.extension().wstring();
	std::transform(extension.begin(), extension.end(), extension.begin(), towlower);
	return extension;
}

const wchar_t* RuntimeFileName(const std::filesystem::path& wrapperPath)
{
	return LowerExtension(wrapperPath) == L".opk" ? L"ocx.run" : L"com.run";
}

bool WideToAnsi(const std::wstring& text, std::string& out)
{
	if (text.empty()) return false;
	BOOL usedDefault = FALSE;
	const int size = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, text.c_str(), static_cast<int>(text.size()),
		nullptr, 0, nullptr, &usedDefault);
	if (size <= 0 || usedDefault) return false;
	out.assign(static_cast<size_t>(size), '\0');
	return WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, text.c_str(), static_cast<int>(text.size()),
		out.data(), size, nullptr, &usedDefault) == size && !usedDefault;
}

// InitCtl 只接受 ANSI 路径；长路径无法无损表示时改用短路径。
bool ToAnsiPath(const std::filesystem::path& path, std::string& out)
{
	if (WideToAnsi(path.wstring(), out)) return true;
	const DWORD length = GetShortPathNameW(path.c_str(), nullptr, 0);
	if (length == 0) return false;
	std::wstring shortPath(length, L'\0');
	const DWORD written = GetShortPathNameW(path.c_str(), shortPath.data(), length);
	if (written == 0 || written >= length) return false;
	shortPath.resize(written);
	return WideToAnsi(shortPath, out);
}

// 运行库是第三方代码，访问其返回的指针与回调时隔离结构化异常。
const char* CallInitCtl(const PFN_INIT_CTL initCtl, const char* path, LIB_INFO** outInfo, DWORD_PTR* outCookie,
	DWORD& outExceptionCode)
{
	outExceptionCode = 0;
	__try {
		return initCtl(path, outInfo, outCookie);
	}
	__except (outExceptionCode = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
		return nullptr;
	}
}

bool HasLibraryFormat(const LIB_INFO* info)
{
	__try {
		return info != nullptr && info->m_dwLibFormatVer == LIB_FORMAT_VER && info->m_pfnNotify != nullptr;
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {
		return false;
	}
}

void NotifyFreeLibData(const LIB_INFO* info, const DWORD_PTR cookie) noexcept
{
	__try {
		if (support_library_runtime::CanCallNotify(info->m_pfnNotify)) {
			info->m_pfnNotify(NL_FREE_LIB_DATA, cookie, 0);
		}
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {
	}
}

size_t CopyRuntimeText(const char* text, char* buffer, const size_t capacity)
{
	size_t length = 0;
	__try {
		while (length + 1 < capacity && text[length] != '\0') {
			buffer[length] = text[length];
			++length;
		}
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {
	}
	return length;
}

std::string RuntimeTextToUtf8(const char* text)
{
	std::array<char, 1024> buffer {};
	const size_t length = CopyRuntimeText(text, buffer.data(), buffer.size());
	if (length == 0) return {};
	const int wideLength = MultiByteToWideChar(CP_ACP, 0, buffer.data(), static_cast<int>(length), nullptr, 0);
	if (wideLength <= 0) return {};
	std::wstring wide(static_cast<size_t>(wideLength), L'\0');
	MultiByteToWideChar(CP_ACP, 0, buffer.data(), static_cast<int>(length), wide.data(), wideLength);
	return WideToUtf8Text(wide);
}

}  // namespace

bool IsWrapperLibraryFile(const std::filesystem::path& path)
{
	const auto extension = LowerExtension(path);
	return extension == L".npk" || extension == L".opk";
}

Session::~Session()
{
	Release();
}

void Session::Release() noexcept
{
	// 与 IDE 一致，只有运行库返回了非零 cookie 才通知释放。
	if (m_info != nullptr && m_cookie != 0) NotifyFreeLibData(m_info, m_cookie);
	m_info = nullptr;
	m_cookie = 0;
	if (m_module) {
		FreeLibrary(m_module);
		m_module = nullptr;
	}
	if (m_comInitialized) {
		OleUninitialize();
		m_comInitialized = false;
	}
	if (m_lock.owns_lock()) m_lock.unlock();
}

bool Session::Load(const std::filesystem::path& wrapperPath, std::string& outError)
{
	Release();
	outError.clear();
	m_lock = std::unique_lock(RuntimeMutex());
	const auto fail = [&](std::string error) {
		outError = std::move(error);
		Release();
		return false;
	};

	// 包装文件仅提供描述数据，运行库始终取自选定的易语言安装。
	const auto installation = e_language_environment::GetInstallationDirectory();
	if (installation.empty()) return fail("com_wrapper_runtime_not_found: specify --e-dir");
	const auto runtimePath = installation / L"lib" / RuntimeFileName(wrapperPath);
	std::error_code ec;
	const auto absolute = std::filesystem::absolute(wrapperPath, ec);
	if (ec || !std::filesystem::is_regular_file(absolute, ec))
		return fail("com_wrapper_not_found: " + PathToUtf8(wrapperPath));
	std::string ansiPath;
	if (!ToAnsiPath(absolute, ansiPath)) return fail("com_wrapper_path_not_ansi_compatible");
	const auto hr = OleInitialize(nullptr);
	m_comInitialized = SUCCEEDED(hr);
	if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) return fail("OleInitialize failed: " + std::to_string(hr));
	m_module = LoadLibraryExW(runtimePath.c_str(), nullptr,
		LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (m_module == nullptr) {
		const DWORD errorCode = GetLastError();
		runtime_logger::Write(runtime_logger::Level::Warning,
			"com_wrapper_runtime_load_failed: runtime=" + PathToUtf8(runtimePath) + ", " +
			runtime_logger::DescribeWin32Error(errorCode));
		fail("LoadLibraryEx failed (Win32 error=" + std::to_string(errorCode) + ")");
		SetLastError(errorCode);
		return false;
	}
	const auto initCtl = reinterpret_cast<PFN_INIT_CTL>(GetProcAddress(m_module, "InitCtl"));
	if (initCtl == nullptr) {
		return fail("com_wrapper_init_not_found: runtime=" + PathToUtf8(runtimePath));
	}
	LIB_INFO* info = nullptr;
	DWORD_PTR cookie = 0;
	DWORD exceptionCode = 0;
	const char* failure = CallInitCtl(initCtl, ansiPath.c_str(), &info, &cookie, exceptionCode);
	if (exceptionCode != 0) {
		return fail(std::format("com_wrapper_init_exception: 0x{:08X}", exceptionCode));
	}
	// 运行库失败时也可能已分配数据，与 IDE 一样凭 cookie 通知释放。
	const bool formatValid = HasLibraryFormat(info);
	if (formatValid) {
		m_info = info;
		m_cookie = cookie;
	}
	if (failure != nullptr) {
		return fail("com_wrapper_init_failed: " + RuntimeTextToUtf8(failure));
	}
	if (!formatValid) {
		return fail("com_wrapper_lib_info_invalid");
	}
	runtime_logger::Write(runtime_logger::Level::Info,
		"com_wrapper_library_loaded: path=" + PathToUtf8(wrapperPath) + ", runtime=" + PathToUtf8(runtimePath));
	return true;
}

}  // namespace com_wrapper_library

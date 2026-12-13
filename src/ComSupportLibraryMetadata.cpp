#include "ComSupportLibraryMetadata.h"

#include <Ole2.h>
#include <sstream>

#include "ELanguageEnvironment.h"
#include "PathHelper.h"

#pragma comment(lib, "ole32.lib")

namespace support_library_public_info {
namespace {

const wchar_t* RuntimeName(const std::filesystem::path& path)
{
	const auto extension = path.extension().native();
	if (_wcsicmp(extension.c_str(), L".npk") == 0) return L"com.run";
	if (_wcsicmp(extension.c_str(), L".opk") == 0) return L"ocx.run";
	return nullptr;
}

using InitCtlProc = LPCSTR (WINAPI*)(LPCSTR, PLIB_INFO*, void**);

DWORD CallInitCtl(InitCtlProc init, LPCSTR path, PLIB_INFO* info, void** cookie, char (&message)[1024])
{
	__try {
		if (const auto* reason = init(path, info, cookie)) {
			strncpy_s(message, reason, _TRUNCATE);
			if (!message[0]) return ERROR_INVALID_DATA;
		}
		return 0;
	} __except (EXCEPTION_EXECUTE_HANDLER) {
		return GetExceptionCode();
	}
}

void ReleaseCtl(PLIB_INFO info, void* cookie)
{
	__try {
		if (support_library_runtime::CanCallNotify(info->m_pfnNotify)) {
			info->m_pfnNotify(NL_FREE_LIB_DATA, reinterpret_cast<DWORD_PTR>(cookie), 0);
		}
	} __except (EXCEPTION_EXECUTE_HANDLER) {
	}
}

}  // namespace

bool IsComSupportLibrary(const std::filesystem::path& path)
{
	return RuntimeName(path) != nullptr;
}

ComSupportLibrary::~ComSupportLibrary()
{
	if (info_ && cookie_) ReleaseCtl(info_, cookie_);
	if (module_) FreeLibrary(module_);
	if (oleInitialized_) OleUninitialize();
}

const LIB_INFO* ComSupportLibrary::Load(const std::filesystem::path& path, std::string& error)
{
	const auto* runtime = RuntimeName(path);
	const auto installation = e_language_environment::GetInstallationDirectory();
	if (!runtime || installation.empty()) {
		error = "COM runtime unavailable: specify --e-dir <E installation>";
		return nullptr;
	}
	// 只从选定的易语言安装加载代码，不在工程或包装文件旁搜索 DLL。
	const auto runtimePath = installation / L"lib" / runtime;
	std::error_code ec;
	const auto absolute = std::filesystem::absolute(path, ec);
	if (ec || !std::filesystem::is_regular_file(absolute, ec)) {
		error = "COM wrapper not found: " + PathToUtf8(path);
		return nullptr;
	}
	std::string ansiPath;
	try {
		ansiPath = absolute.string();
		if (std::filesystem::path(ansiPath) != absolute) ansiPath.clear();
	} catch (const std::system_error&) {
		ansiPath.clear();
	}
	if (ansiPath.empty()) {
		error = "InitCtl path not representable in ANSI: " + PathToUtf8(absolute);
		return nullptr;
	}

	// 运行库在进程内共享已初始化的控件列表；并发导出时不能交错修改。
	static std::mutex runtimeMutex;
	lock_ = std::unique_lock(runtimeMutex);
	const HRESULT hr = OleInitialize(nullptr);
	oleInitialized_ = SUCCEEDED(hr);
	if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) {
		error = "OleInitialize failed: " + std::to_string(hr);
		return nullptr;
	}
	module_ = LoadLibraryExW(runtimePath.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (!module_) {
		const DWORD code = GetLastError();
		error = "LoadLibraryEx failed (Win32 error=" + std::to_string(code) + "): " + PathToUtf8(runtimePath);
		return nullptr;
	}
	const auto init = reinterpret_cast<InitCtlProc>(GetProcAddress(module_, "InitCtl"));
	if (!init) {
		error = "InitCtl not found: " + PathToUtf8(runtimePath);
		return nullptr;
	}
	char message[1024] = {};
	const DWORD exception = CallInitCtl(init, ansiPath.c_str(), &info_, &cookie_, message);
	if (exception || message[0] || !info_) {
		std::ostringstream detail;
		detail << "InitCtl failed: " << PathToUtf8(runtimePath);
		if (exception) detail << ", exception=0x" << std::hex << exception;
		else if (message[0]) detail << ", " << message;
		else detail << ", missing LIB_INFO";
		error = detail.str();
		return nullptr;
	}
	return info_;
}

}  // namespace support_library_public_info

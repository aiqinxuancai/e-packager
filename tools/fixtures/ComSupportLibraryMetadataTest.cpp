// Win32 对照测试：直接调用安装目录的 InitCtl，逐项比较工作进程实际交付给解包器的表。
// cl /std:c++20 /EHsc /utf-8 tools\fixtures\ComSupportLibraryMetadataTest.cpp ole32.lib
#include <Windows.h>
#include <ole2.h>
#include <process.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include "../../thirdparty/json.hpp"
#include "../../elib/lib2.h"

namespace fs = std::filesystem;
using nlohmann::json;

static void Check(bool valid, const std::string& field, int index = -1)
{
	if (!valid) throw std::runtime_error(field + ": " + std::to_string(index));
}

static std::string Utf8(const fs::path& path)
{
	const auto bytes = path.u8string();
	return {bytes.begin(), bytes.end()};
}

static json ReadMetadata(const fs::path& worker, const fs::path& installation, const fs::path& wrapper)
{
	const auto base = std::to_string(GetCurrentProcessId());
	const auto input = "com-request-" + base + ".cbor";
	const auto output = "com-response-" + base + ".cbor";
	Check(!fs::exists(input) && !fs::exists(output), "worker files already exist");
	struct Cleanup {
		fs::path in, out;
		~Cleanup() { std::error_code ec; fs::remove(in, ec); fs::remove(out, ec); }
	} cleanup{input, output};
	const auto request = json::to_cbor(json{{"operation", "library_metadata"},
		{"path", Utf8(wrapper)}, {"e_directory", Utf8(installation)}});
	std::ofstream(input, std::ios::binary).write(reinterpret_cast<const char*>(request.data()), request.size());
	Check(_wspawnl(_P_WAIT, worker.c_str(), L"worker", L"--form-control-worker",
		cleanup.in.c_str(), cleanup.out.c_str(), nullptr) == 0, "worker failed");
	std::ifstream stream(output, std::ios::binary);
	const auto response = json::from_cbor(stream);
	Check(response.at("ok").get<bool>(), response.value("error", "worker error"));
	return response.at("metadata");
}

static void Compare(const LIB_INFO& info, const json& metadata)
{
	const auto& commands = metadata.at("commands");
	const auto& types = metadata.at("dataTypes");
	Check(metadata.at("declaredCommandCount") == info.m_nCmdCount && commands.size() == size_t(info.m_nCmdCount), "command count");
	Check(types.size() == size_t(info.m_nDataTypeCount), "type count");
	const auto text = [](LPCSTR value) { return value ? value : ""; };
	int builtins = 0, properties = 0, events = 0;
	for (int i = 0; i < info.m_nCmdCount; ++i) {
		const auto& cmd = info.m_pBeginCmdInfo[i];
		const auto& actual = commands.at(i);
		Check(actual.at("index") == i && actual.at("name") == text(cmd.m_szName) &&
			actual.at("englishName") == text(cmd.m_szEgName) && actual.at("state") == cmd.m_wState &&
			actual.at("returnType") == static_cast<unsigned>(cmd.m_dtRetValType) &&
			actual.at("arguments").size() == size_t(cmd.m_nArgCount), "command", i);
		for (int j = 0; j < cmd.m_nArgCount; ++j) {
			const auto& arg = cmd.m_pBeginArgInfo[j];
			const auto& copied = actual.at("arguments").at(j);
			Check(copied.at("name") == text(arg.m_szName) && copied.at("state") == arg.m_dwState &&
				copied.at("dataType") == static_cast<unsigned>(arg.m_dtType), "argument of command " + std::to_string(i), j);
		}
	}
	for (int i = 0; i < info.m_nDataTypeCount; ++i) {
		const auto& type = info.m_pDataType[i];
		const auto& actual = types.at(i);
		Check(actual.at("index") == i && actual.at("name") == text(type.m_szName) &&
			actual.at("state") == type.m_dwState, "type", i);
		Check(actual.at("commandIndexes").size() == size_t(type.m_nCmdCount), "method count", i);
		for (int j = 0; j < type.m_nCmdCount; ++j) {
			const int index = type.m_pnCmdsIndex[j];
			Check(actual.at("commandIndexes").at(j) == index, "method index", i);
			static constexpr const char* names[] = {"CopyObject", "ClearObject", "CreateObject", "adviseEvent",
				"GetObjectContext", "IsObjectEmpty", "QuerySpecInterface", "ConstructObject", "Reserved1"};
			if (j < 9 && commands.at(index).at("englishName") == names[j]) ++builtins;
		}
		Check(actual.at("propertyNames").size() == size_t(type.m_nPropertyCount), "property count", i);
		for (int j = 0; j < type.m_nPropertyCount; ++j) {
			const auto& prop = type.m_pPropertyBegin[j];
			Check(actual.at("propertyNames").at(j) == text(prop.m_szName) &&
				actual.at("propertyTypes").at(j) == prop.m_shtType && actual.at("propertyStates").at(j) == prop.m_wState,
				"property of type " + std::to_string(i), j);
			++properties;
		}
		Check(actual.at("eventNames").size() == size_t(type.m_nEventCount), "event count", i);
		for (int j = 0; j < type.m_nEventCount; ++j) {
			const auto* table = reinterpret_cast<const EVENT_INFO*>(type.m_pEventBegin);
			const auto& event = (table->m_dwState & EV_IS_VER2)
				? *reinterpret_cast<const EVENT_INFO*>(&reinterpret_cast<const EVENT_INFO2*>(table)[j]) : table[j];
			Check(actual.at("eventNames").at(j) == text(event.m_szName) && actual.at("eventStates").at(j) == event.m_dwState,
				"event of type " + std::to_string(i), j);
			++events;
		}
	}
	std::cout << "types=" << types.size() << " commands=" << commands.size() << " builtins=" << builtins
		<< " properties=" << properties << " events=" << events << '\n';
}

int wmain(int argc, wchar_t** argv)
{
	try {
		Check(sizeof(void*) == 4, "Build the reference reader for Win32");
		Check(argc >= 4, "usage: test <Win32 packager> <E directory> <wrapper.npk|wrapper.opk> ...");
		const auto installation = fs::absolute(argv[2]);
		Check(SUCCEEDED(OleInitialize(nullptr)), "OleInitialize");
		for (int i = 3; i < argc; ++i) {
			const auto path = fs::absolute(argv[i]);
			const auto metadata = ReadMetadata(fs::absolute(argv[1]), installation, path);
			const auto* name = _wcsicmp(path.extension().c_str(), L".opk") == 0 ? L"ocx.run" : L"com.run";
			const auto module = LoadLibraryW((installation / L"lib" / name).c_str());
			Check(module != nullptr, "runtime missing");
			using Init = LPCSTR (WINAPI*)(LPCSTR, PLIB_INFO*, void**);
			const auto init = reinterpret_cast<Init>(GetProcAddress(module, "InitCtl"));
			Check(init != nullptr, "InitCtl missing");
			PLIB_INFO info = nullptr;
			void* cookie = nullptr;
			Check(!init(path.string().c_str(), &info, &cookie) && info, "reference InitCtl failed");
			std::cout << path.filename().string() << ": ";
			Compare(*info, metadata);
			// 对照端仅读取原表，不调用旧运行库动态构造的通知入口。
			FreeLibrary(module);
		}
		OleUninitialize();
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}

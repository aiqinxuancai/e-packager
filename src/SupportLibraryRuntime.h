#pragma once

#include <Windows.h>
#include <lib2.h>

namespace support_library_runtime {

// COM 对象可能同时具有内部存储成员和公开属性；普通 FNE 仍按 SDK 的互斥规则判断。
inline bool UsesPropertyTable(const LIB_DATA_TYPE_INFO& dataType, bool isCom = false)
{
    return (dataType.m_dwState & LDT_ENUM) == 0 &&
        ((dataType.m_dwState & LDT_WIN_UNIT) != 0 ||
         ((isCom || (dataType.m_nElementCount == 0 && dataType.m_pElementBegin == nullptr)) &&
          dataType.m_nPropertyCount > 0 && dataType.m_pPropertyBegin != nullptr));
}

// 旧版 com.run 可能在普通读写堆上生成通知入口，此时仅复制静态表，不调用该入口。
inline bool CanCallNotify(PFN_NOTIFY_LIB notify)
{
    MEMORY_BASIC_INFORMATION page{};
    constexpr DWORD executable = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return notify && VirtualQuery(reinterpret_cast<const void*>(notify), &page, sizeof(page)) == sizeof(page) &&
        page.State == MEM_COMMIT && !(page.Protect & PAGE_GUARD) && (page.Protect & executable) != 0;
}

// 统一调用支持库元数据入口，隔离异常并兼容旧式内存 PE 加载器。
const LIB_INFO* CallGetLibInfo(PFN_GET_LIB_INFO procedure, DWORD* exceptionCode = nullptr);

}  // namespace support_library_runtime

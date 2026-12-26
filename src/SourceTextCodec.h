#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace e2txt::source_text {

// 显式停用行的流程关键字；其余内容属于停用表达式，不是普通注释。
inline bool IsMaskedFlowBody(std::string_view body)
{
    for (const std::string_view name : {"如果", "如果真", "如果结束", "如果真结束", "否则",
        "判断开始", "判断", "默认", "判断结束", "判断循环首", "判断循环尾",
        "循环判断首", "循环判断尾", "计次循环首", "计次循环尾", "变量循环首", "变量循环尾"})
        if (body == name || (body.starts_with(name) && body.size() > name.size() && body[name.size()] == ' ')) return true;
    return false;
}

// 判断空流程、循环尾和分支是否属于指定流程开头。
bool IsMaskedFlowBoundary(std::string_view opener, std::string_view next);

// 将有实际结构的旧式停用标记投影给两个源码检查器，保留原始行号及注释。
void NormalizeFlowForValidation(std::vector<std::string>& lines);

// 内部文本字面量编码集中维护；目录原生文本不把此前缀当成用户转义指令。
std::string EncodeLiteral(const std::string& text, bool longText = false);
std::string DecodePayload(const std::string& text);

// 只转换可执行语句中的文本，声明备注与注释保持原文。
// 不能无歧义表示的原生值明确返回 false，调用方保留该页的旧格式标记。
bool RenderIdeProgram(const std::string& canonical, std::string& displayed);

struct ParsedProgramText {
    std::string canonical;
    // 内部物理行到目录原始物理行的一对一来源；多行字面量属于其起始行。
    std::vector<std::size_t> sourceLines;
};

// 目录原生文本转为内部可解析文本；不规范化字面量内部的 CR/LF/制表符。
ParsedProgramText ParseIdeProgram(const std::string& displayed);

} // namespace e2txt::source_text

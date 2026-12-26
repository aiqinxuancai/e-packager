#pragma once

#include "e2txt.h"
#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace e2txt {

// 名称表保留全部可见候选，默认选择仍由原有的作用域及参数规则决定。
struct BindingTarget {
	std::int16_t library = -2;
	std::int32_t id = 0;
	std::int32_t type = 0;
	bool added = false;

	bool Same(const BindingTarget& other) const { return library == other.library && id == other.id; }
};

class BindingCandidates {
public:
	using List = std::vector<BindingTarget>;

	void Add(const std::string& name, BindingTarget target)
	{
		if (name.empty()) return;
		auto& list = m_names[name];
		if (std::none_of(list.begin(), list.end(), [&](const auto& old) { return old.Same(target); }))
			list.push_back(target);
	}

	const List* Find(const std::string& name) const
	{
		const auto found = m_names.find(name);
		return found == m_names.end() ? nullptr : &found->second;
	}

private:
	std::unordered_map<std::string, List> m_names;
};

// 同一方法中相同名字可指向不同声明。按语句位置匹配，绝不按查表次数消耗引用，
// 因为类型推断、重载探测和最终写入都可能多次查询同一表达式。
class MethodReferenceBinding {
public:
	void Reset(const BundleNativeMethodSnapshot* original, const std::vector<std::string>& before,
		const std::vector<std::string>& after, const std::vector<std::int16_t>& libraries,
		const std::unordered_map<std::int32_t, std::int32_t>& windowIds)
	{
		m_references.clear();
		m_reported.clear();
		m_lines.clear();
		m_inserted.clear();
		if (!original || original->bindings.empty()) return;
		for (const auto& ref : original->bindings) {
			auto library = ref.library;
			if (library >= 0) {
				if (static_cast<size_t>(library) >= libraries.size() || libraries[library] < 0) continue;
				library = libraries[library];
			}
			const auto remapped = windowIds.find(ref.id);
			const auto id = library == -2 && remapped != windowIds.end() ? remapped->second : ref.id;
			m_references[ref.name].push_back({ref.kind, ref.line, {library, id}});
		}
		// 只比较实际语句，避免新插入的空行、注释导致后续同名引用错位。
		const auto positions = [](const std::vector<std::string>& lines) {
			std::unordered_map<std::string, std::vector<size_t>> result;
			for (size_t i = 0; i < lines.size(); ++i) {
				const auto begin = lines[i].find_first_not_of(" \t");
				if (begin == std::string::npos || lines[i][begin] == '\'') continue;
				result[lines[i].substr(begin)].push_back(i);
			}
			return result;
		};
		const auto left = positions(before), right = positions(after);
		size_t matched = 0;
		for (const auto& [code, indices] : right) {
			auto old = left.find(code);
			if (old == left.end() || old->second.size() > indices.size()) continue;
			// 同一条语句被复制时，按出现次序保留原有引用，多出的副本按新增语句处理。
			for (size_t i = 0; i < old->second.size(); ++i) m_lines.emplace(indices[i], old->second[i]);
			for (size_t i = old->second.size(); i < indices.size(); ++i) m_inserted.insert(indices[i]);
			++matched;
		}
		if (matched == left.size())
			for (const auto& [code, indices] : right)
				if (!left.contains(code)) m_inserted.insert(indices.begin(), indices.end());
	}

	void SetLocation(const std::string& source, const std::string& method, size_t firstLine)
	{
		m_source = source;
		m_method = method;
		m_firstLine = firstLine;
	}

	// 诊断只在无法消歧时生成，所属程序集和支持库名由当前工程提供。
	std::unordered_map<std::int32_t, std::string> owners;
	std::vector<std::string> libraryNames;
	const BindingCandidates* projectReferences = nullptr;

	void At(size_t line) const { m_line = line; }

	BindingTarget Choose(const std::string& name, std::string_view kind, BindingTarget selected,
		const BindingCandidates::List* declarations, const BindingCandidates::List* external = nullptr) const
	{
		const auto references = m_references.find(name);
		const auto unique = [&](const BindingCandidates::List* list) {
			return !list || (list->size() == 1 && list->front().Same(selected));
		};
		if (unique(declarations) && unique(external)) return selected;
		BindingCandidates::List candidates{selected};
		for (const auto* list : {declarations, external}) {
			if (!list) continue;
			for (const auto& target : *list) {
				if (target.Same(selected)) candidates.front().added = target.added;
				else candidates.push_back(target);
			}
		}
		if (candidates.size() < 2 || candidates.front().added) return selected;
		// 工程和模块的普通子程序、常量由编译器按名称重绑，同类编号差异不改变结果。
		const auto equivalent = [&](const BindingTarget& a, const BindingTarget& b) {
			return a.Same(b) || ((kind == "function" || kind == "constant") && a.library == -2 && b.library == -2);
		};
		const auto line = m_lines.find(m_line);
		const BindingTarget* match = nullptr;
		bool exact = false, ambiguous = false, hasAlternative = false;
		if (references != m_references.end()) for (const auto& ref : references->second) {
			if (ref.kind != kind) continue;
			const auto found = std::find_if(candidates.begin(), candidates.end(),
				[&](const auto& c) { return c.Same(ref.target); });
			if (found == candidates.end()) continue;
			if (!equivalent(*found, selected)) hasAlternative = true;
			const bool here = line != m_lines.end() && ref.line == line->second;
			if (exact && !here) continue;
			if (!exact && here) { exact = true; match = nullptr; ambiguous = false; }
			if (match && !equivalent(*match, *found)) ambiguous = true;
			match = &*found;
		}
		// 其它子程序曾使用非默认候选时，只提示新调用，绝不据此猜测其目标。
		if (!match && projectReferences) {
			if (const auto* history = projectReferences->Find(name))
				for (const auto& target : candidates)
					if (!equivalent(target, selected) && std::any_of(history->begin(), history->end(),
						[&](const auto& old) { return old.Same(target); })) hasAlternative = true;
		}
		if (!hasAlternative) return selected;
		if (!m_inserted.contains(m_line) && match && !ambiguous)
			return equivalent(*match, selected) ? selected : *match;
		Warn(name, kind, candidates);
		return selected;
	}

private:
	void Warn(const std::string& name, std::string_view kind, const BindingCandidates::List& candidates) const;
	std::string m_source, m_method;
	size_t m_firstLine = 0;
	struct Reference {
		std::string kind;
		size_t line;
		BindingTarget target;
	};
	std::unordered_map<std::string, std::vector<Reference>> m_references;
	std::unordered_map<size_t, size_t> m_lines;
	std::unordered_set<size_t> m_inserted;
	mutable size_t m_line = 0;
	mutable std::unordered_set<std::string> m_reported;
};

} // namespace e2txt

"""验证可编辑回包的符号绑定、模块解析、注释和停用流程、显示名检查及 UTF-8 诊断。"""
import argparse
import base64
import json
from pathlib import Path
import shutil
import struct
import subprocess

from TestMethodBlankLines import write
from TestNativeIdentityRoundtrip import replace_expression
from TestNativeReferenceRoundtrip import Indexer


SOURCE = '.版本 2\n\n.程序集 程序集1\n\n'
START = SOURCE + '.子程序 _启动子程序, 整数型\n\n'
PAGE = 'src/程序集1.txt'
FLOWS = (
    ('.如果真 (真)', '.如果真结束'),
    ('.如果 (真)', '.否则', '.如果结束'),
    ('.判断循环首 (假)', '.判断循环尾 ()'),
    ('.循环判断首 ()', '.循环判断尾 (假)'),
    ('.计次循环首 (1, i)', '.计次循环尾 ()'),
    ('.变量循环首 (1, 2, 1, i)', '.变量循环尾 ()'),
    ('.判断开始 (真)', '.判断 (假)', '.默认', '.判断结束'),
)


def load(path):
    return json.loads(path.read_text(encoding='utf-8-sig'))


def flow_program():
    lines = [START + '返回 (0)', '']
    for index, markers in enumerate(FLOWS):
        lines += [f'.子程序 平铺{index}', '.局部变量 i, 整数型', '']
        # 引号开头的同缩进整段是原生普通注释，不能吞掉其中空行或激活其中任何代码。
        for marker in markers[:-1]:
            lines += ["' " + marker, '', "' 输出调试文本 (i)", '', "' 普通文本"]
        lines += ["' " + markers[-1], '']
        lines += [f'.子程序 真流程{index}', '.局部变量 i, 整数型', '']
        for marker in markers[:-1]:
            if marker.startswith('.判断开始 '):
                marker = marker.replace('.判断开始 ', '.判断开始断 ', 1)
            elif '(' in marker:
                marker = ".' " + marker[1:]
            lines += [marker, '', "    ' 普通文本", '',
                      '    .如果真 (假)', '', "        ' .如果真结束", '', '    .如果真结束', '']
        end = markers[-1]
        if '(' in end:
            end = ".' " + end[1:]
        lines += [end, '']
    return '\n'.join(lines)


def check_native_parse_failures(run, root, seed):
    # 同步移动原生方法的行、块和引用偏移，模拟首条语句前残留的旧数据。
    fields = ('lineOffset', 'blockOffset', 'methodReference', 'variableReference',
              'constantReference', 'expressionData')

    def native(method):
        return [base64.b64decode(method[key]) for key in fields]

    def record(parts):
        return b''.join(struct.pack('<I', len(value)) + value for value in parts)

    def shift(parts, prefix):
        shifted = []
        for index, value in enumerate(parts[:-1]):
            data = bytearray(value)
            for pos in range(0, len(data), 9 if index == 1 else 4):
                for offset in ((pos + 1, pos + 5) if index == 1 else (pos,)):
                    old = struct.unpack_from('<i', data, offset)[0]
                    struct.pack_into('<i', data, offset, old + len(prefix))
            shifted.append(bytes(data))
        return shifted + [prefix + parts[-1]]

    source = root / 'prefix-source'
    run('unpack', seed, source, '--main-only')
    write(source / PAGE, START + '返回 (普通 ())\n\n.子程序 普通, 整数型\n\n返回 (判断方法 ())\n'
          '\n.子程序 判断方法, 整数型\n\n.判断开始 (真)\n    返回 (109)\n.默认\n    返回 (0)\n.判断结束\n')
    plain = root / 'prefix.e'
    run('pack', source, plain)
    original = root / 'prefix'
    run('unpack', plain, original, '--main-only')
    text = (original / PAGE).read_text(encoding='utf-8-sig')
    data = plain.read_bytes()
    methods = {name: native(method_snapshot(original, name)) for name in ('普通', '判断方法')}
    assert methods['判断方法'][-1][:2] == b'\x6d\x6e' and methods['判断方法'][0][:4] == struct.pack('<i', 1)
    for parts in methods.values():
        data = replace_expression(data, record(parts), record(shift(parts, b'\x00\x54\x00')))
    prefixed = root / 'prefix-junk.e'
    prefixed.write_bytes(data)
    decoded = root / 'prefix-junk'
    assert 'native_parse_failed' not in run('unpack', prefixed, decoded, '--main-only')
    assert (decoded / PAGE).read_text(encoding='utf-8-sig') == text
    write(decoded / PAGE, text.replace('返回 (普通 ())', "' 修改入口\n返回 (普通 ())"))
    target = root / 'prefix-cleaned.e'
    run('pack', decoded, target)
    cleaned = root / 'prefix-cleaned'
    run('unpack', target, cleaned, '--main-only')
    for name, parts in methods.items():
        assert native(method_snapshot(cleaned, name)) == parts, name

    # 旧版目录保留了从头解析失败的注释，新版不能将它误写回原本可恢复的方法。
    old_marker = "' native_parse_failed: function_body_trailing_bytes@0x1:next=0x54"
    assert '返回 (判断方法 ())' in text
    write(decoded / PAGE, text.replace('返回 (判断方法 ())', old_marker))
    error = run('pack', decoded, root / 'old-marker.e', expected=1)
    assert 'native_parse_failed' in error and '普通' in error, error

    # 残留后仍没有可解析的语句。原样回包保留字节，编辑其他方法也不得静默覆盖。
    broken = root / '无法解析.e'
    parts = methods['普通']
    invalid = shift(parts, b'\x54')
    invalid[-1] = b'\x54\x54'
    broken.write_bytes(replace_expression(plain.read_bytes(), record(parts), record(invalid)))
    folder = root / 'broken-body'
    output = run('unpack', broken, folder, '--main-only')
    assert output.count('native_parse_failed:') == 1 and '无法解析.e' in output and '普通' in output, output
    page = folder / PAGE
    damaged = page.read_text(encoding='utf-8-sig')
    marker = next(line for line in damaged.splitlines() if line.startswith("' native_parse_failed: "))
    assert marker.split(': ', 1)[1] in output, output
    same = root / 'broken-same.e'
    run('pack', folder, same)
    assert same.read_bytes() == broken.read_bytes()
    changed = damaged.replace('返回 (普通 ())', "' 只改入口\n返回 (普通 ())")
    write(page, changed)
    line = changed.splitlines().index(marker) + 1
    rejected = root / 'broken-rejected.e'
    output = run('pack', folder, rejected, expected=1)
    assert all(s in output for s in ('native_parse_failed', '程序集1.txt', '普通', f'line={line},',
                                     '删除这行注释', '改写成新代码')), output
    assert not rejected.exists()
    # 只改方法名也需要保护，错误位置使用编辑后的名称。
    write(page, changed.replace('普通', '改名后'))
    output = run('pack', folder, rejected, expected=1)
    assert 'native_parse_failed' in output and '改名后' in output and not rejected.exists()
    for tag, replacement in (('discard', ''), ('rewrite', '返回 (109)')):
        write(page, changed.replace(marker, replacement))
        path = root / (tag + '.e')
        assert 'native_parse_failed' not in run('pack', folder, path)
        view = root / tag
        assert 'native_parse_failed' not in run('unpack', path, view, '--main-only')
        body = (view / PAGE).read_text(encoding='utf-8-sig').split('.子程序 普通,', 1)[1].split('.子程序 判断方法', 1)[0]
        assert ('返回 (109)' in body) == bool(replacement), body

    # 正常方法中的同名普通注释不代表曾经解析失败。
    write(original / PAGE, text + '\n' + marker + '\n')
    run('pack', original, root / 'ordinary-marker.e')


def check_flows(run, root, seed):
    work = root / 'flows'
    run('unpack', seed, work, '--main-only')
    write(work / PAGE, flow_program())
    packed = root / 'flows.e'
    run('pack', work, packed)
    decoded = root / 'flows-decoded'
    run('unpack', packed, decoded, '--main-only')
    canonical = (decoded / PAGE).read_text(encoding='utf-8-sig')
    native = load(decoded / 'project/.native_source_map.json')[0]['methods']
    for method in native:
        index = Indexer(base64.b64decode(method['expressionData']))
        index.run()
        if method['name'].startswith('平铺'):
            assert not index.blocks and all(call['lib'] == -1 for call in index.calls), method['name']
            section = canonical.split(f".子程序 {method['name']}\n", 1)[1].split('.子程序 ', 1)[0]
            assert "' 输出调试文本 (i)\n\n' 普通文本" in section
        elif method['name'].startswith('真流程'):
            assert len(index.blocks) > 1 and index.calls[0]['flags'] & 0x20, method['name']
            assert "        ' .如果真结束\n\n    .如果真结束" in canonical
    write(decoded / PAGE, canonical + "\n' 第二次语义重建\n")
    run('pack', decoded, root / 'flows-second.e')

    for name, body, blocks in (
        ('single', "' .如果真 (真)\n返回 (0)\n' .如果真结束\n", 0),
        ('between', "' .如果真 (真)\n\n' .如果真结束\n", 0),
        ('empty', "' 普通注释\n\n' .如果真 (真)\n\n.如果真结束\n", 1),
        ('indented', "' .如果真 (真)\n    返回 (1)\n.如果真结束\n", 1),
    ):
        write(work / PAGE, START + body)
        run('pack', work, root / (name + '.e'))
        case = root / name
        run('unpack', root / (name + '.e'), case, '--main-only')
        index = method_index(case)
        assert len(index.blocks) == blocks, name
        if blocks:
            assert any(c['method'] == 1 and c['flags'] & 0x20 for c in index.calls)
        else:
            assert body.strip() in (case / PAGE).read_text(encoding='utf-8-sig')

    # 旧格式页允许循环的首尾都带引号。新格式中的两条同缩进注释保持原文。
    legacy = root / 'legacy'
    shutil.copytree(work, legacy)
    meta = legacy / 'project/_meta.json'
    doc = load(meta)
    doc['sourceFiles'][0]['literalFormat'] = 'legacy'
    write(meta, json.dumps(doc, ensure_ascii=False))
    for source, expected in ((work, 0), (legacy, 1)):
        write(source / PAGE, START + "' .判断循环首 (假)\n\n' .判断循环尾 ()\n")
        output = root / f'loop-{expected}.e'
        run('pack', source, output)
        view = root / f'loop-{expected}'
        run('unpack', output, view, '--main-only')
        assert len(method_index(view).blocks) == expected

    # 全部带引号的旧式标记必须有配套结束行，不能把两条普通注释变成未闭合的流程。
    for tag, body, blocks in (
        ('open-switch', "' .判断开始 (真)\n' .默认\n返回 (0)\n", 0),
        ('open-if', "' .如果 (真)\n' .否则\n返回 (0)\n", 0),
        ('incomplete-if', "' .如果 (真)\n' .如果结束\n返回 (0)\n", 0),
        ('closed-if', "' .如果 (真)\n' .否则\n' .如果结束\n返回 (0)\n", 1),
        ('closed-switch', "' .判断开始 (真)\n' .默认\n' .判断结束\n返回 (0)\n", 1),
    ):
        write(legacy / PAGE, START + body)
        run('pack', legacy, root / (tag + '.e'))
        run('unpack', root / (tag + '.e'), root / tag, '--main-only')
        assert len(method_index(root / tag).blocks) == blocks, tag

    # 停用的条件不参与语义检查，流程结构和未停用的语句仍然检查。
    disabled = (".' 如果真 (未声明的变量)\n.如果真结束\n"
                ".判断开始断 (无效条件 ())\n.' 判断 (未声明的变量)\n.默认\n.判断结束\n"
                ".' 计次循环首 (无效名称)\n.' 计次循环尾 ()\n返回 (0)\n")
    write(work / PAGE, START + disabled)
    output = run('validate', work, '--level', 'semantic')
    assert 'not_found' not in output and 'flow_argument_count_invalid' not in output, output
    write(work / PAGE, START + disabled.replace(".' 如果真", '.如果真'))
    assert 'symbol_not_found' in run('validate', work, '--level', 'semantic', expected=1)
    write(work / PAGE, START + disabled.replace('.如果真结束\n', ''))
    assert 'source_preflight_failed' in run('pack', work, root / 'disabled-broken.e', expected=1)
    write(work / PAGE, START.rstrip('\n') + '\n.局部变量 n, 整数型\n\nn ＋ 2\n返回 (n)\n')
    assert 'statement_not_callable' in run('validate', work, '--level', 'semantic', expected=1)
    output = run('pack', work, root / 'arithmetic.e')
    assert 'statement_not_callable' in output and 'source_preserved_unexamined' not in output, output

    # 旧式屏蔽行没有显式前缀，由回包语法解析器报错。四个中文字段必须能严格解码。
    write(work / PAGE, START + "' .如果真 (真)\n    返回 (1)\n返回 (0)\n")
    error = run('pack', work, root / 'invalid.e', expected=1)
    for value in ('source_syntax_error:', 'file=src/程序集1.txt', 'page_type=程序集',
                  'page_name=程序集1', 'method=_启动子程序', 'if_true_end_invalid'):
        assert value in error, error
    for name, body in (
        ('crossed', '.如果真 (真)\n    .计次循环首 (1, )\n.如果真结束\n.计次循环尾 ()\n'),
        ('declaration', '.局部变量 , 整数型\n'),
    ):
        write(work / PAGE, START.rstrip('\n') + '\n' + body + '返回 (0)\n')
        assert 'source_preflight_failed' in run('pack', work, root / (name + '.e'), expected=1)


def check_module(run, root, seed):
    work = root / 'module'
    run('unpack', seed, work, '--main-only')
    write(work / PAGE, START + '返回 (0)\n\n.子程序 已发布方法, 整数型, 公开\n'
          '.局部变量 内部状态, 私有结构\n\n返回 (已发布变量)\n')
    write(work / 'src/私有类.txt', '.版本 2\n\n.程序集 私有类, <对象>\n.程序集变量 状态, 整数型\n')
    write(work / 'src/.数据类型.txt', '.版本 2\n\n.数据类型 私有结构\n    .成员 私有成员, 私有类\n')
    write(work / 'src/.全局变量.txt', '.版本 2\n\n.全局变量 已发布变量, 整数型, 公开\n')
    meta = work / 'project/_meta.json'
    module_info = load(meta)
    module_info['projectSubsystem'] = 'unknown'
    module_info['projectNameStored'] = True
    module_info['systemInfo']['compileType'] = 1000
    write(meta, json.dumps(module_info, ensure_ascii=False))
    module_manifest = work / 'project/.module.json'
    manifest = load(module_manifest)
    manifest['projectName'] = '回归模块'
    write(module_manifest, json.dumps(manifest, ensure_ascii=False))
    module = root / 'fixture.ec'
    # 易模块与模块工程共用原生声明读取器，使用可编辑模块工程测试导入，无需启动 IDE。
    run('pack', work, module)
    consumer = root / 'consumer'
    run('unpack', seed, consumer, '--main-only')
    metadata = consumer / 'project/.module.json'
    doc = load(metadata)
    doc['dependencies'].append(dict(kind='ecom', name='回归模块', path=str(module)))
    write(metadata, json.dumps(doc, ensure_ascii=False))
    checked = START + '返回 (已发布变量)\n'
    write(consumer / PAGE, checked)
    project = root / 'consumer.e'
    output = run('pack', consumer, project)
    assert 'symbol_not_found' not in output, output
    reopened = root / 'consumer-decoded'
    run('unpack', project, reopened, '--main-only')
    assert not (reopened / 'src/私有类.txt').exists()
    assert '私有结构' not in (reopened / 'src/.数据类型.txt').read_text(encoding='utf-8-sig')
    assert '返回 (已发布变量)' in (reopened / PAGE).read_text(encoding='utf-8-sig')
    run('pack', reopened, root / 'consumer-second.e')
    assert project.read_bytes() == (root / 'consumer-second.e').read_bytes()
    write(consumer / PAGE, checked.replace('已发布变量', '没有声明的变量'))
    assert 'symbol_not_found' in run('validate', consumer, '--level', 'semantic', expected=1)
    write(consumer / PAGE, START.replace('整数型\n\n', '整数型\n.局部变量 越界变量, 私有类\n\n') + '返回 (0)\n')
    assert 'type_id_resolution_failed' in run('pack', consumer, root / 'private-type.e', expected=1)


def check_members(run, root, repo):
    work = root / 'window'
    run('unpack', repo / 'eproj/e-window-exe-new-proj.e', work, '--main-only')
    meta = work / 'project/_meta.json'
    metadata = load(meta)
    window = metadata['formFiles'][0]['logicalName']
    class_name = '窗口程序集_' + window
    metadata['windowBindings'] = [{'className': class_name, 'formName': window}]
    write(meta, json.dumps(metadata, ensure_ascii=False))
    relative_path = Path('src') / (class_name + '.txt')
    path = work / relative_path
    source = f'.版本 2\n.程序集 {class_name}\n.子程序 验证成员, 整数型\n\n返回 ({window}.取窗口句柄 ())\n'
    write(path, source)
    packed = root / 'window.e'
    run('pack', work, packed)
    work = root / 'window-decoded'
    run('unpack', packed, work, '--main-only')
    path = work / relative_path
    edited = path.read_text(encoding='utf-8-sig') + "\n' 强制语义重建\n"
    write(path, edited)
    assert 'member_not_found' not in run('pack', work, root / 'window-edited.e')
    # 缺少窗口基类元数据时按未知处理。自定义类有完整声明，成员拼错仍必须报错。
    write(work / 'src/自建类.txt', '.版本 2\n.程序集 自建类, <对象>\n.子程序 正确方法, 整数型, 公开\n返回 (1)\n')
    write(path, edited + '\n.子程序 错误用例\n.局部变量 对象变量, 自建类\n\n对象变量.不存在的方法 ()\n')
    assert 'member_not_found' in run('validate', work, '--level', 'semantic', expected=1)


def method_snapshot(work, name='_启动子程序'):
    return next(m for p in load(work / 'project/.native_source_map.json') for m in p['methods']
                if m['name'] == name)


def method_index(work):
    index = Indexer(base64.b64decode(method_snapshot(work)['expressionData']))
    index.run()
    return index


def check_binding(run, root, seed):
    work = root / 'binding'
    run('unpack', seed, work, '--no-tool-output')
    # 原生调用分属 DLL 和工程，解包后的两个引用都只有名称。
    write(work / 'src/.DLL声明.txt', '.版本 2\n.DLL命令 同名, 整数型, "fixture.dll", "Value"\n'
          '    .参数 数值, 整数型\n')
    write(work / PAGE, START + '同名 (1)\n同名 (2)\n返回 (0)\n')
    dll = root / 'only-dll.e'
    assert 'ambiguous_symbol:' not in run('pack', work, dll)
    dll_view = root / 'only-dll'
    run('unpack', dll, dll_view, '--main-only')
    old = method_index(dll_view).calls[0]
    assert old['lib'] == -3
    page = dll_view / PAGE
    write(page, page.read_text(encoding='utf-8-sig') +
          '\n.子程序 同名, 整数型\n.参数 数值, 整数型\n\n返回 (数值)\n')
    both = root / 'both.e'
    run('pack', dll_view, both)
    view = root / 'both'
    run('unpack', both, view, '--main-only')
    targets = method_index(view).calls
    assert [c['lib'] for c in targets[:2]] == [-2, -2]
    expression = base64.b64decode(method_snapshot(view)['expressionData'])
    patched = bytearray(expression)
    struct.pack_into('<ih', patched, targets[0]['offset'] + 1, old['method'], -3)
    mixed = root / 'mixed.e'
    mixed.write_bytes(replace_expression(both.read_bytes(), expression, bytes(patched)))
    edited = root / 'mixed'
    run('unpack', mixed, edited, '--main-only')
    page = edited / PAGE
    source = page.read_text(encoding='utf-8-sig')
    write(page, source.replace('同名 (1)', "' 插入注释\n同名 (1)"))
    output = run('pack', edited, root / 'bound.e')
    assert 'ambiguous_symbol:' not in output, output
    bound = root / 'bound'
    run('unpack', root / 'bound.e', bound, '--main-only')
    assert [(c['lib'], c['method']) for c in method_index(bound).calls if c['lib'] in (-2, -3)] == [
        (-3, old['method']), (-2, targets[1]['method'])]
    # 只出现过默认目标时，新增调用无须提示。
    write(view / PAGE, source.replace('返回 (0)', '同名 (3)\n返回 (0)'))
    assert 'ambiguous_symbol:' not in run('pack', view, root / 'default.e')
    write(page, source.replace('返回 (0)', '同名 (3)\n返回 (0)'))
    output = run('pack', edited, root / 'ambiguous.e')
    assert output.count('ambiguous_symbol:') == 1 and '名称 同名' in output, output
    line = page.read_text(encoding='utf-8-sig').splitlines().index('同名 (3)') + 1
    assert f'程序集1.txt:{line} ' in output, output
    assert '子程序 同名（程序集1）' in output and 'DLL 命令 同名' in output, output
    assert '程序集1.txt:' in output and '子程序 _启动子程序' in output, output
    write(page, source.replace('返回 (0)', '同名 (1)\n返回 (0)'))
    output = run('pack', edited, root / 'copied.e')
    assert output.count('ambiguous_symbol:') == 1, output
    copied = root / 'copied'
    run('unpack', root / 'copied.e', copied, '--main-only')
    assert [c['lib'] for c in method_index(copied).calls[:3]] == [-3, -2, -2]

    # update 只清除摘要，不能丢掉区分同名 DLL 和子程序所需的原始引用。
    payload = root / 'payload.bin'
    payload.write_bytes(bytes(range(30)))
    previous = [(edited / 'project' / n).read_bytes() for n in ('.native_source.bin', '.native_source_map.json')]
    run('update', edited, '--add-image', f'图片={payload}', '--add-audio', f'声音={payload}')
    assert not load(edited / 'project/_meta.json')['nativeBundleDigest']
    assert previous == [(edited / 'project' / n).read_bytes() for n in ('.native_source.bin', '.native_source_map.json')]
    run('pack', edited, root / 'with-resources.e')
    resources = root / 'with-resources'
    run('unpack', root / 'with-resources.e', resources, '--main-only')
    assert [c['lib'] for c in method_index(resources).calls[:3]] == [-3, -2, -2]
    for kind in ('image', 'audio'):
        item, = load(resources / kind / 'list.json')['items']
        assert (resources / item['relativePath']).read_bytes() == payload.read_bytes()
    run('update', edited, '--remove-image', '图片', '--remove-audio', '声音')
    run('pack', edited, root / 'without-resources.e')
    assert (root / 'without-resources.e').read_bytes() == (root / 'copied.e').read_bytes()


def check_data_bindings(run, root, seed):
    work = root / 'data'
    run('unpack', seed, work, '--no-tool-output')
    write(work / 'src/.全局变量.txt', '.版本 2\n.全局变量 数值, 整数型\n')
    write(work / 'src/.数据类型.txt', '.版本 2\n.数据类型 记录\n    .成员 保留, 整数型\n    .成员 保留, 整数型\n')
    write(work / PAGE, SOURCE + '.子程序 _启动子程序, 整数型\n.局部变量 数值, 整数型\n'
          '.局部变量 一项, 记录\n\n一项.保留 ＝ 数值\n返回 (0)\n')
    src = root / 'data.e'
    output = run('pack', work, src)
    assert 'ambiguous_symbol:' not in output, output
    view = root / 'data-view'
    run('unpack', src, view, '--main-only')
    symbols = load(view / 'project/.native_symbol_map.json')
    first, second = symbols['structs'][0]['memberIds']
    global_id = symbols['globals'][0]['id']
    snapshot = method_snapshot(view)
    local_id = snapshot['localIds'][0]
    expr = base64.b64decode(snapshot['expressionData'])
    def word(value):
        return struct.pack('<i', value)
    assert expr.count(word(second)) == 1 and expr.count(word(local_id)) == 1
    patched = expr.replace(word(second), word(first)).replace(word(local_id), word(global_id))
    origin = root / 'data-origin.e'
    origin.write_bytes(replace_expression(src.read_bytes(), expr, patched))
    edited = root / 'data-edited'
    run('unpack', origin, edited, '--main-only')
    page = edited / PAGE
    write(page, page.read_text(encoding='utf-8-sig').replace('返回 (0)', "返回 (1)\n' 修改方法体"))
    packed = root / 'data-packed.e'
    output = run('pack', edited, packed)
    assert 'ambiguous_symbol:' not in output, output
    decoded = root / 'data-decoded'
    run('unpack', packed, decoded, '--main-only')
    actual = base64.b64decode(method_snapshot(decoded)['expressionData'])
    assert actual.count(word(first)) == 1 and actual.count(word(global_id)) == 1
    assert word(second) not in actual and word(local_id) not in actual
    assert '返回 (1)' in (decoded / PAGE).read_text(encoding='utf-8-sig')


def check_display_names(run, root, seed):
    work = root / 'display'
    run('unpack', seed, work, '--main-only')
    write(work / PAGE, START.replace('整数型\n\n', '整数型\n.局部变量 临时值, 整数型\n\n') +
          '返回 (临时值)\n')
    src = root / 'display.e'
    run('pack', work, src)
    view = root / 'display-view'
    run('unpack', src, view, '--main-only')
    snapshot = method_snapshot(view)
    expr = base64.b64decode(snapshot['expressionData'])
    missing = 0x0501ff21
    patched = expr.replace(struct.pack('<i', snapshot['localIds'][0]), struct.pack('<i', missing))
    data = replace_expression(src.read_bytes(), expr, patched)
    # 可丢失程序段保存已移除编号的 IDE 显示名。
    offset = 8
    while struct.unpack_from('<I', data, offset + 8)[0] != 0x05007319:
        offset += 100 + struct.unpack_from('<I', data, offset + 56)[0]
    size = struct.unpack_from('<I', data, offset + 56)[0]
    previous = data[offset + 100:offset + 100 + size]
    pos = 4 + struct.unpack_from('<I', previous)[0]
    assert previous[pos:pos + 8] == bytes(8)
    payload = struct.pack('<iii', missing, 0, 0) + '失效标识'.encode('gbk') + b'\0'
    replacement = previous[:pos] + struct.pack('<ii', 1, len(payload)) + payload + previous[pos + 8:]
    stale = root / 'stale.e'
    stale.write_bytes(replace_expression(data, previous, replacement))
    folder = root / 'stale'
    run('unpack', stale, folder, '--main-only')
    page = folder / PAGE
    text = page.read_text(encoding='utf-8-sig')
    assert '失效标识' in text
    write(page, text + "\n' 重新解析\n")
    output = run('pack', folder, root / 'missing.e')
    assert 'symbol_not_found' in output and '失效标识' in output, output
    write(folder / 'src/.全局变量.txt', '.版本 2\n.全局变量 失效标识, 整数型\n')
    assert 'symbol_not_found' not in run('pack', folder, root / 'redeclared.e')
    write(page, text.replace('返回 (失效标识)', '返回 (0)') + '\n.子程序 另一方法, 整数型\n\n返回 (失效标识)\n')
    output = run('pack', folder, root / 'unmatched.e', expected=1)
    assert 'unmatched_native_identity:_启动子程序' in output, output


def check_module_bindings(run, root, seed):
    # 两个模块只有名字和值不同，公开名称相同。第二次再加入乙，原引用必须仍属于甲。
    modules = []
    for i, name in enumerate(('模块甲', '模块乙'), 1):
        folder = root / name
        shutil.copytree(root / 'module', folder)
        metadata = folder / 'project/.module.json'
        doc = load(metadata)
        doc['projectName'] = name
        write(metadata, json.dumps(doc, ensure_ascii=False))
        write(folder / PAGE, START + f'返回 (0)\n\n.子程序 标识, 整数型, 公开\n\n返回 ({i})\n')
        write(folder / 'src/.常量.txt', f'.版本 2\n.常量 版本值, {i}, 公开\n')
        write(folder / 'src/.数据类型.txt', '.版本 2\n.数据类型 共享结构, 公开\n    .成员 字段, 整数型\n')
        module = root / (name + '.ec')
        run('pack', folder, module)
        modules.append(dict(kind='ecom', name=name, path=str(module)))

    def attach(folder, module):
        path = folder / 'project/.module.json'
        data = load(path)
        data['dependencies'].append(module)
        write(path, json.dumps(data, ensure_ascii=False))

    work = root / 'one-module'
    run('unpack', seed, work, '--main-only')
    attach(work, modules[0])
    write(work / PAGE, START.rstrip('\n') + '\n.局部变量 实例, 共享结构\n\n返回 (标识 () ＋ 已发布变量 ＋ #版本值)\n')
    first = root / 'one-module.e'
    assert 'ambiguous_symbol:' not in run('pack', work, first)
    original = root / 'one-decoded'
    run('unpack', first, original, '--main-only')
    before = base64.b64decode(method_snapshot(original)['expressionData'])
    dependency = load(original / 'project/.module.json')['dependencies'][-1]
    ids = {r['start'] >> 24: r['start'] for r in dependency['definedIds']}
    for kind in (4, 5, 0x18):
        assert struct.pack('<i', ids[kind]) in before, (kind, ids, before)
    attach(original, modules[1])
    write(original / PAGE, (original / PAGE).read_text(encoding='utf-8-sig') + "\n' 加入乙\n")
    second = root / 'two-modules.e'
    output = run('pack', original, second)
    assert 'ambiguous_symbol:' not in output, output
    decoded = root / 'two-decoded'
    run('unpack', second, decoded, '--main-only')
    after = base64.b64decode(method_snapshot(decoded)['expressionData'])
    assert after.startswith(before), (before, after)
    imports = [item for item in load(decoded / 'project/.module.json')['dependencies'] if item['kind'] == 'ecom']
    assert len(imports) == 2
    def all_ids(item):
        return {r['start'] + n for r in item['definedIds'] for n in range(r['count'])}
    left, right = map(all_ids, imports)
    assert left.isdisjoint(right) and set(ids.values()) <= left, imports
    for kind in (4, 5, 0x18):
        assert any(value >> 24 == kind for value in right)
    page = decoded / PAGE
    write(page, page.read_text(encoding='utf-8-sig').replace('返回 (', '标识 ()\n返回 (', 1))
    output = run('pack', decoded, root / 'two-modules-added.e')
    assert 'ambiguous_symbol:' not in output, output
    extra = root / 'two-modules-added'
    run('unpack', root / 'two-modules-added.e', extra, '--main-only')
    assert [c['method'] for c in method_index(extra).calls if c['lib'] == -2] == [ids[4], ids[4]]

    # 两个模块都提供同名调用，工程新增同名 DLL 后应当优先使用自己的 DLL。
    write(decoded / 'src/.DLL声明.txt', '.版本 2\n.DLL命令 标识, 整数型, "fixture.dll", "Value"\n')
    output = run('pack', decoded, root / 'own-dll.e')
    assert 'ambiguous_symbol:' not in output, output
    run('unpack', root / 'own-dll.e', root / 'own-dll', '--main-only')
    assert [c['lib'] for c in method_index(root / 'own-dll').calls if c['lib'] < -1] == [-3, -3]


def check_module_call_priority(run, root, seed):
    # 同类声明才比较模块顺序。即使 DLL 在前或来自同一个模块，也要选模块子程序。
    modules = {}
    for tag in ('both', 'sub', 'dll'):
        folder = root / ('provider-' + tag)
        shutil.copytree(root / 'module', folder)
        metadata = folder / 'project/.module.json'
        doc = load(metadata)
        doc['projectName'] = tag
        write(metadata, json.dumps(doc, ensure_ascii=False))
        name = '独有方法' if tag == 'dll' else '重名命令'
        write(folder / PAGE, START + f'返回 (0)\n\n.子程序 {name}, 整数型, 公开\n'
              '.参数 数值, 整数型\n\n返回 (7700 ＋ 数值)\n')
        if tag != 'sub':
            write(folder / 'src/.DLL声明.txt', '.版本 2\n.DLL命令 重名命令, 整数型, "fixture.dll", "Value", 公开\n'
                  '    .参数 数值, 整数型\n')
        artifact = folder.with_suffix('.ec')
        run('pack', folder, artifact)
        modules[tag] = dict(kind='ecom', name=tag, path=str(artifact))

    for order in (('both',), ('dll', 'sub'), ('sub', 'dll')):
        folder = root / ('priority-' + '-'.join(order))
        run('unpack', seed, folder, '--main-only')
        path = folder / 'project/.module.json'
        doc = load(path)
        doc['dependencies'].extend(modules[tag] for tag in order)
        write(path, json.dumps(doc, ensure_ascii=False))
        write(folder / PAGE, START + '返回 (重名命令 (5))\n')
        target = folder.with_suffix('.e')
        output = run('pack', folder, target)
        assert 'ambiguous_symbol' not in output and 'source_preserved_unexamined' not in output, output
        decoded = folder / 'decoded'
        run('unpack', target, decoded, '--main-only')
        imports = [d for d in load(decoded / 'project/.module.json')['dependencies'] if d['kind'] == 'ecom']
        dlls = [r['start'] for d in imports for r in d['definedIds'] if r['start'] >> 24 == 0x0a]
        assert len(dlls) == 1, imports
        calls = [c for c in method_index(decoded).calls if c['lib'] in (-2, -3)]
        assert len(calls) == 1 and calls[0]['lib'] == -2, (order, calls)
        provider = imports[0 if len(order) == 1 else order.index('sub')]
        assert any(r['start'] <= calls[0]['method'] < r['start'] + r['count'] for r in provider['definedIds'])

        if order == ('both',):
            # 已有 DLL 引用按编号恢复，不允许新的默认顺序抢走原目标。
            expression = base64.b64decode(method_snapshot(decoded)['expressionData'])
            changed = bytearray(expression)
            struct.pack_into('<ih', changed, calls[0]['offset'] + 1, dlls[0], -3)
            prior = root / 'prior-dll.e'
            prior.write_bytes(replace_expression(target.read_bytes(), expression, changed))
            edit = root / 'prior-dll'
            run('unpack', prior, edit, '--main-only')
            write(edit / PAGE, (edit / PAGE).read_text(encoding='utf-8-sig') + "\n' 保持原目标\n")
            run('pack', edit, root / 'prior-edited.e')
            run('unpack', root / 'prior-edited.e', root / 'prior-edited', '--main-only')
            assert [(c['lib'], c['method']) for c in method_index(root / 'prior-edited').calls
                    if c['lib'] in (-2, -3)] == [(-3, dlls[0])]


def check_unnamed_declarations(run, root, seed):
    # 从自建工程删掉真实名称。原生方法名带长度，局部变量块含一条以 NUL 分隔的记录。
    work = root / 'named'
    run('unpack', seed, work, '--main-only')
    write(work / PAGE, START.rstrip('\n') + '\n.局部变量 空行占位\n\n空行占位 ＝ 3\n返回 (空方法占位 ())\n'
          '\n.子程序 空方法占位, 整数型\n\n返回 (5)\n')
    named = root / 'named.e'
    run('pack', work, named)
    data = named.read_bytes()
    name = '空方法占位'.encode('gbk')
    data = replace_expression(data, struct.pack('<I', len(name)) + name, bytes(4))
    name = '空行占位'.encode('gbk')
    start = data.index(name) - 23
    size, local_id, offset, length = struct.unpack_from('<IIII', data, start)
    assert offset == 0 and size == length + 12 and length == len(name) + 9
    blank = struct.pack('<IIII', 21, local_id, 0, 9) + bytes(9)
    source = root / 'unnamed.e'
    source.write_bytes(replace_expression(data, data[start:start + 4 + size], blank))
    view = root / 'unnamed'
    run('unpack', source, view, '--main-only')
    methods = load(view / 'project/.native_source_map.json')[0]['methods']
    sub_id = next(m['id'] for m in methods if m['name'] != '_启动子程序')
    local, sub = f'匿名局部变量_{local_id}', f'匿名子程序_{sub_id}'
    page = view / PAGE
    text = page.read_text(encoding='utf-8-sig')
    assert text.count(local) == text.count(sub) == 2, text
    write(page, text + "\n' 修改\n")
    rebuilt = root / 'unnamed-edited.e'
    output = run('pack', view, rebuilt)
    assert 'source_preserved_unexamined' not in output, output
    assert blank in rebuilt.read_bytes() and sub.encode('gbk') not in rebuilt.read_bytes()
    decoded = root / 'unnamed-edited'
    run('unpack', rebuilt, decoded, '--main-only')
    method = method_snapshot(decoded)
    assert method['localIds'] == [local_id] and struct.pack('<I', local_id) in base64.b64decode(method['expressionData'])
    assert any(c['lib'] == -2 and c['method'] == sub_id for c in method_index(decoded).calls)
    assert method_snapshot(decoded, sub)['id'] == sub_id

    # 改名或新建的声明不受占位名规则影响。
    renamed = text.replace(local, '正式变量').replace(sub, '正式方法') + '\n.子程序 匿名子程序_123\n.局部变量 匿名局部变量_456\n'
    write(page, renamed)
    target = root / 'renamed-declarations.e'
    run('pack', view, target)
    for name in ('正式变量', '正式方法', '匿名子程序_123', '匿名局部变量_456'):
        assert name.encode('gbk') in target.read_bytes()

    # 未检查文本只能按名称解析。变量在本方法引用，方法由后面的调用者引用。
    write(page, text.replace('返回 (', f'不存在的命令 ({local})\n返回 (', 1) +
          f'\n.子程序 后续调用者\n\n不存在的命令 ({sub} ())\n')
    kept = root / 'unnamed-raw.e'
    output = run('pack', view, kept)
    assert output.count('source_preserved_unexamined') == 2, output
    assert all(kept.read_bytes().count(n.encode('gbk')) == 2 for n in (local, sub))
    # 原件里真正叫占位名的声明即便不再被未检查语句引用，也必须保留。
    restored = root / 'named-like-placeholder'
    run('unpack', kept, restored, '--main-only')
    write(restored / PAGE, text)
    again = root / 'named-like-placeholder.e'
    run('pack', restored, again)
    assert all(again.read_bytes().count(n.encode('gbk')) == 1 for n in (local, sub))


def check_search(run, root, seed):
    ide = root / 'ide'
    home = root / 'home'
    for directory in (ide / 'lib', ide / 'static_lib', ide / 'ecom', home / '模块'):
        directory.mkdir(parents=True)
    filename = 'fixture.ec'
    module = root / filename
    # 另一份内容不同的模块，只有 IDE 的 ecom 包含首选声明。
    other = root / 'module'
    write(other / PAGE, START + '返回 (0)\n\n.子程序 另一接口, 整数型, 公开\n\n返回 (1)\n')
    run('pack', other, home / filename)
    shutil.copy2(home / filename, ide / filename)
    chosen = ide / 'ecom' / filename
    shutil.copy2(module, chosen)
    original = (root / 'consumer.e').read_bytes()
    recorded = str(module).encode('gbk')
    for label, path in [('dollar', '$' + filename), ('stale', str(home / 'absent' / filename))]:
        value = path.encode('gbk')
        target = home / (label + '.e')
        target.write_bytes(replace_expression(original, struct.pack('<I', len(recorded)) + recorded,
                                               struct.pack('<I', len(value)) + value))
        for stage in (('ecom', 'project', 'extra') if label == 'dollar' else ('project', 'extra')):
            if stage == 'project':
                chosen.unlink()
            if stage == 'extra':
                (home / filename).rename(home / '模块' / filename)
            expected = {'ecom': chosen, 'project': home / filename, 'extra': home / '模块' / filename}[stage]
            folder = root / (label + '-' + stage)
            run('unpack', target, folder, '--no-tool-output', installation=ide)
            dep = next(x for x in load(folder / 'project/.module.json')['dependencies'] if x['kind'] == 'ecom')
            assert Path(dep['resolvedPath']) == expected, dep
            header = next((folder / 'ecom').rglob('header.txt')).read_text(encoding='utf-8-sig')
            assert ('已发布方法' if stage == 'ecom' else '另一接口') in header
            if stage == 'ecom':
                # 旧目录按错误的顺序把安装根目录中的旧副本写进 resolvedPath。
                metadata = folder / 'project/.module.json'
                data = load(metadata)
                next(x for x in data['dependencies'] if x['kind'] == 'ecom')['resolvedPath'] = str(ide / filename)
                write(metadata, json.dumps(data, ensure_ascii=False))
                run('pack', folder, root / 'cached-same.e', installation=ide)
                assert (root / 'cached-same.e').read_bytes() == target.read_bytes()
            page = folder / PAGE
            write(page, page.read_text(encoding='utf-8-sig') + "\n' 重新解析\n")
            out = folder.with_suffix('.e')
            run('pack', folder, out, installation=ide)
            persisted = str(expected) if stage == 'extra' else path
            assert persisted.encode('gbk') in out.read_bytes()
        (home / '模块' / filename).rename(home / filename)
        shutil.copy2(module, chosen)

    for name, selected in (('direct', module), ('visible', chosen)):
        folder = root / ('attach-' + name)
        run('unpack', seed, folder, '--main-only', installation=ide)
        run('update', folder, '--add-ecom', selected, installation=ide)
        dep = next(x for x in load(folder / 'project/.module.json')['dependencies'] if x['kind'] == 'ecom')
        assert dep['path'] == ('$' + filename if selected == chosen else str(selected)), dep
        assert 'dependency_module_not_found' not in run('pack', folder, root / (name + '.e'), installation=ide)


def check_module_resources(run, root, seed):
    # 公开图片、声音与普通常量的引用方式一致，私有资源不属于外部接口。
    module = root / 'public-resources'
    shutil.copytree(root / 'module', module)
    payload = root / 'fixture.dat'
    payload.write_bytes(b'public-resource')
    run('update', module, '--add-image', f'公开图片={payload}', '--add-image', f'私有图片={payload}',
        '--add-audio', f'公开声音={payload}')
    for kind in ('image', 'audio'):
        path = module / kind / 'list.json'
        data = load(path)
        for entry in data['items']:
            entry['isPublic'] = entry['logicalName'].startswith('公开')
        write(path, json.dumps(data, ensure_ascii=False))
    artifact = root / 'public-resources.ec'
    run('pack', module, artifact)
    consumer = root / 'resource-user'
    run('unpack', seed, consumer, '--no-tool-output')
    run('update', consumer, '--add-ecom', artifact)
    body = START.rstrip('\n') + '\n.局部变量 数据, 字节集\n\n数据 ＝ #公开图片\n数据 ＝ #公开声音\n返回 (0)\n'
    write(consumer / PAGE, body)
    output = run('pack', consumer, root / 'resource-user.e')
    assert 'constant_not_found' not in output and 'source_preserved_unexamined' not in output, output
    write(consumer / PAGE, body.replace('公开图片', '私有图片'))
    output = run('pack', consumer, root / 'resource-private.e')
    assert 'source_preserved_unexamined' in output, output


def check_method_types(run, root, seed):
    work = root / 'receivers'
    run('unpack', seed, work, '--main-only')
    for n, char in enumerate('甲乙', 1):
        write(work / f'src/类{char}.txt', f'.版本 2\n.程序集 类{char}, <对象>\n'
              f'.子程序 读取, 整数型, 公开\n\n返回 ({n})\n')
    write(work / PAGE, START.rstrip('\n') + '\n.局部变量 x, 类甲\n\n返回 (x.读取 ())\n')
    run('pack', work, root / 'class-a.e')
    view = root / 'class-a'
    run('unpack', root / 'class-a.e', view, '--main-only')
    ids = [m['id'] for p in load(view / 'project/.native_source_map.json') for m in p['methods'] if m['name'] == '读取']
    original = next(c['method'] for c in method_index(view).calls if c['lib'] == -2)
    assert len(ids) == 2 and original in ids
    page = view / PAGE
    write(page, page.read_text(encoding='utf-8-sig').replace('x, 类甲', 'x, 类乙'))
    output = run('pack', view, root / 'class-b.e')
    assert 'ambiguous_symbol' not in output, output
    run('unpack', root / 'class-b.e', root / 'class-b', '--main-only')
    assert [c['method'] for c in method_index(root / 'class-b').calls if c['lib'] == -2] == [i for i in ids if i != original]


def check_duplicate_call(run, root, seed):
    work = root / 'qualified'
    run('unpack', seed, work, '--no-tool-output')
    write(work / 'src/同名类.txt', '.版本 2\n.程序集 同名类, <对象>\n'
          '.子程序 取运行目录, 文本型, 公开\n\n返回 (krnln::取运行目录 ())\n')
    write(work / PAGE, START + '返回 (0)\n')
    run('pack', work, root / 'qualified.e')
    view = root / 'qualified-view'
    run('unpack', root / 'qualified.e', view, '--main-only')
    page = view / 'src/同名类.txt'
    text = page.read_text(encoding='utf-8-sig')
    assert '返回 (取运行目录 ())' in text
    write(page, text + '\n返回 (取运行目录 ())\n')
    output = run('pack', view, root / 'duplicate.e', expected=1)
    assert 'unmatched_call_binding:取运行目录:' in output and '同名类.txt' in output, output
    write(page, text + '\n返回 (krnln::取运行目录 ())\n')
    assert 'ambiguous_symbol' not in run('pack', view, root / 'explicit.e')


def check_library_ids(run, root, seed):
    # 用两条不依赖本机安装的库描述和超出表长的命令号，构造真实的失效引用。
    work = root / 'libraries'
    run('unpack', seed, work, '--main-only')
    module = work / 'project/.module.json'
    meta = load(module)
    for idx, name in enumerate(('MockA', 'MockB'), 1):
        meta['dependencies'].append(dict(kind='elib', name=name, fileName=name, path='',
                                         guid=f'{idx:032x}', versionText='1.0'))
    write(module, json.dumps(meta, ensure_ascii=False))
    write(work / PAGE, START + '取运行目录 ()\n返回 (0)\n')
    base = root / 'libraries.e'
    run('pack', work, base)
    view = root / 'lib-view'
    run('unpack', base, view, '--main-only')
    call = method_index(view).calls[0]
    assert call['lib'] == 0 and call['method'] == 65
    original = base64.b64decode(method_snapshot(view)['expressionData'])
    expression = bytearray(original)
    struct.pack_into('<ih', expression, call['offset'] + 1, 123456, 2)
    broken = root / 'broken-library.e'
    broken.write_bytes(replace_expression(base.read_bytes(), original, bytes(expression)))
    edited = root / 'lib-edit'
    run('unpack', broken, edited, '--main-only')
    assert any(r['library'] == 2 for r in method_snapshot(edited)['identityReferences'])
    page = edited / PAGE
    write(page, page.read_text(encoding='utf-8-sig') + "\n' 修改\n")
    manual = root / 'lib-manual'
    shutil.copytree(edited, manual)
    path = manual / 'project/.module.json'
    meta = load(path)
    meta['dependencies'] = [dep for dep in meta['dependencies'] if dep.get('fileName') != 'MockA']
    write(path, json.dumps(meta, ensure_ascii=False))
    run('pack', manual, root / 'manual.e')
    run('update', edited, '--remove-elib', 'MockA')
    output = run('pack', edited, root / 'moved.e')
    assert 'native_reference_library_not_found' not in output, output
    assert (root / 'moved.e').read_bytes() == (root / 'manual.e').read_bytes()
    run('unpack', root / 'moved.e', root / 'moved', '--main-only')
    assert any(c['lib'] == 1 and c['method'] == 123456 for c in method_index(root / 'moved').calls)
    run('update', edited, '--remove-elib', 'MockB')
    output = run('pack', edited, root / 'removed.e')
    assert 'native_reference_library_not_found' in output and 'source_preserved_unexamined' in output, output


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--bin-root', type=Path)
    parser.add_argument('--e-dir', type=Path)
    parser.add_argument('--architectures', nargs='+', choices=('Win32', 'x64'), default=('Win32', 'x64'))
    args = parser.parse_args()
    repo = Path(__file__).resolve().parents[1]
    seed = repo / 'eproj/e-console-exe-new-proj.e'
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    for arch in args.architectures:
        exe = (args.bin_root or repo / 'bin') / arch / 'Release/e-packager.exe'
        root = out / arch
        root.mkdir()
        evidence = []

        def run(*parts, expected=0, installation=None):
            command = [str(exe.resolve()), *map(str, parts)]
            if installation or args.e_dir:
                command[1:1] = ['--e-dir', str((installation or args.e_dir).resolve())]
            result = subprocess.run(command, cwd=root, capture_output=True, timeout=90,
                                    creationflags=subprocess.CREATE_NO_WINDOW)
            # 分别严格解码，不能让一个流末尾的截断多字节序列被另一个流补全。
            result.stdout.decode('utf-8')
            result.stderr.decode('utf-8')
            raw = result.stdout + result.stderr
            evidence.append(dict(command=command, exit=result.returncode, output=raw.decode('utf-8', 'replace')))
            write(root / 'results.json', json.dumps(evidence, ensure_ascii=False, indent=2))
            assert result.returncode == expected, evidence[-1]
            return raw.decode('utf-8-sig')

        check_native_parse_failures(run, root, seed)
        check_flows(run, root, seed)
        check_module(run, root, seed)
        check_module_resources(run, root, seed)
        check_members(run, root, repo)
        check_binding(run, root, seed)
        check_method_types(run, root, seed)
        check_duplicate_call(run, root, seed)
        check_data_bindings(run, root, seed)
        check_display_names(run, root, seed)
        check_module_bindings(run, root, seed)
        check_module_call_priority(run, root, seed)
        check_unnamed_declarations(run, root, seed)
        check_search(run, root, seed)
        check_library_ids(run, root, seed)
        print(arch, 'PASS', flush=True)


if __name__ == '__main__':
    main()

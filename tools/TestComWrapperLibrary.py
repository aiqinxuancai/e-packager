"""核验 COM 包装支持库（.npk）经 lib\\com.run 生成的接口表与双架构语义回包。

依赖本机已注册 Windows Media Player 组件，并且易语言安装目录的 lib 中包含 wmp9.npk 与 com.run。
可选传入 AutoLinkerTest 与 IDE 主程序，用真实 IDE 无头编译回包产物。
"""
import argparse
import json
from pathlib import Path
import re
import shutil
import subprocess

BUILTIN_COMMANDS = ['复制', '清除', '创建', '挂接事件', '获取', '是否为空', '取接口', '构造', '保留']
WINDOW_PROPERTIES = ['左边', '顶边', '宽度', '高度', '标记', '可视', '禁止', '鼠标指针', '_r1', '_r2', '_r3', '_r4', '_r5']
SOURCE = '''.版本 2

.程序集 窗口程序集_启动窗口

.子程序 __启动窗口_创建完毕
.局部变量 列表, 播放列表
.局部变量 控制, 播放器控制
.局部变量 媒体, 播放器媒体

列表.置项目信息 (“标题”, “测试”)
列表.插入项目 (0, 媒体)
列表.追加 (媒体)
列表.移动 (0, 1)
输出调试文本 (列表.取项目信息 (“标题”))
输出调试文本 (列表.取属性名 (0))
媒体 ＝ 列表.取媒体 (0)
控制.播放项目 (媒体)
控制.暂停 ()
输出调试文本 (控制.是否为空 ())
'''


def run(args, log, expect_success=True):
    result = subprocess.run([str(a) for a in args], capture_output=True)
    log.write_bytes(result.stdout + result.stderr)
    if expect_success:
        assert result.returncode == 0, log
    return result


def validate_dump(text):
    """包装库的对象类型先有 9 个内置命令；OCX 窗口组件以固定属性开头且没有内置命令。"""
    blocks = re.split(r'(?m)^\.数据类型 ', text)[1:]
    objects = windows = 0
    for block in blocks:
        header = block.splitlines()[0]
        commands = re.findall(r'^  \.成员命令 (.*?), ', block, re.M)
        properties = re.findall(r'^  \.成员 (.*?), .*属性索引=', block, re.M)
        # 运行库追加的“XXX事件”类型同样标记为窗口组件，但只承载事件，没有属性表。
        if '类型=窗口组件' in header and properties:
            assert properties[:len(WINDOW_PROPERTIES)] == WINDOW_PROPERTIES, header
            assert properties[-1] == '全部属性', header
            assert not set(BUILTIN_COMMANDS) & set(commands[:len(BUILTIN_COMMANDS)]), header
            windows += 1
        elif '类型=复合数据' in header and commands:
            assert commands[:len(BUILTIN_COMMANDS)] == BUILTIN_COMMANDS, header
            objects += 1
    assert objects > 0 and windows > 0
    return dict(types=len(blocks), object_types=objects, window_units=windows)


def code_without_library_lines(path):
    lines = path.read_text(encoding='utf-8-sig').replace('\r\n', '\n').split('\n')
    return '\n'.join(line for line in lines if not line.startswith('.支持库 ')).strip()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--e-dir', required=True, help='包含 lib\\wmp9.npk 与 lib\\com.run 的易语言安装目录')
    parser.add_argument('--output', required=True, help='必须为不存在的新目录')
    parser.add_argument('--autolinker-test', help='可选：AutoLinkerTest.exe，用于真实 IDE 无头编译')
    parser.add_argument('--ide', help='可选：易语言 IDE 主程序')
    args = parser.parse_args()
    repo = Path(__file__).resolve().parent.parent
    tools = {arch: repo / f'bin/{arch}/Release/e-packager.exe' for arch in ('Win32', 'x64')}
    e_dir = Path(args.e_dir).resolve()
    output = Path(args.output).resolve()
    output.mkdir(parents=True, exist_ok=False)
    report = {}

    # 1. Win32 直接导出接口表；x64 无法加载 x86 运行库，返回与原生 FNE 相同的错误。
    dump = output / 'wmp9.txt'
    run([tools['Win32'], 'decrypt-fne', e_dir / 'lib/wmp9.npk', dump, '--e-dir', e_dir], output / 'dump.Win32.log')
    report['dump'] = validate_dump(dump.read_text(encoding='utf-8-sig').replace('\r\n', '\n'))
    result = run([tools['x64'], 'decrypt-fne', e_dir / 'lib/wmp9.npk', output / 'wmp9.x64.txt', '--e-dir', e_dir],
                 output / 'dump.x64.log', expect_success=False)
    assert b'LoadLibraryEx failed (Win32 error=193)' in result.stdout + result.stderr

    # 2. 新增包装库依赖：IDE 记录带扩展名的描述文件名。
    workspace = output / 'workspace'
    shutil.copy2(repo / 'eproj/e-window-exe-new-proj.e', output / 'original.e')
    run([tools['Win32'], 'unpack', output / 'original.e', workspace, '--e-dir', e_dir], output / 'unpack.log')
    run([tools['Win32'], 'update', workspace, '--add-elib', 'wmp9.npk', '--e-dir', e_dir], output / 'update.log')
    module = json.loads((workspace / 'project/.module.json').read_text(encoding='utf-8-sig'))
    dependency = next(d for d in module['dependencies'] if d['fileName'].lower() == 'wmp9.npk')
    assert dependency['guid'].endswith('##0') and dependency['localWorkspace'].startswith('elib/'), dependency
    source = workspace / 'src/窗口程序集_启动窗口.txt'
    source.write_bytes(b'\xef\xbb\xbf' + SOURCE.replace('\n', '\r\n').encode('utf-8'))

    # 3. 双架构语义回包必须一致，且重新拆包后成员命令名称完整还原。
    packed = {}
    for arch, tool in tools.items():
        packed[arch] = output / f'packed.{arch}.e'
        log = output / f'pack.{arch}.log'
        run([tool, 'pack', workspace, packed[arch], '--e-dir', e_dir], log)
        assert b'source_preserved_unexamined' not in log.read_bytes(), log
        reunpacked = output / f'reunpack.{arch}'
        run([tool, 'unpack', packed[arch], reunpacked, '--e-dir', e_dir], output / f'reunpack.{arch}.log')
        assert code_without_library_lines(reunpacked / 'src/窗口程序集_启动窗口.txt') == SOURCE.strip(), arch
    assert packed['Win32'].read_bytes() == packed['x64'].read_bytes()
    report['roundtrip'] = 'Win32/x64 identical'

    # 4. 可选：交给真实 IDE 编译，命令编号或参数数错误会导致编译失败。
    if args.autolinker_test and args.ide:
        build = output / 'build'
        build.mkdir()
        result_file = build / 'result.json'
        run([args.autolinker_test, 'headless-compile', args.ide, packed['Win32'], build / 'npktest.exe',
             '--target', 'auto', '--result', result_file, '--timeout', '180'], output / 'compile.log')
        assert json.loads(result_file.read_text(encoding='utf-8-sig')).get('ok') is True, result_file
        report['ide_compile'] = 'ok'

    (output / 'report.json').write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding='utf-8')
    print(json.dumps(report, ensure_ascii=False))


if __name__ == '__main__':
    main()

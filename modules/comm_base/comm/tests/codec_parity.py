#!/usr/bin/env python3
"""codec 跨语言对拍: test_codec --dump 与 lumin_codec.py --dump 逐行比对。

对拍是硬验收(Spec §9 评审门):同一输入在 C++/Python 两侧的定点编码、
symbol 校验、signal_id hex 往返必须逐字符一致,任何一行差异都意味着
跨语言契约破裂 —— 差异时打印首个不同行并以非零码退出。

用法:codec_parity.py [test_codec 路径] [lumin_codec.py 路径]
路径缺省按本文件位置推导(tests/../build/tests/ 与 tests/../codec/);
ctest 注册时显式传参,避免依赖构建目录布局。仅标准库。
"""

import subprocess
import sys
from pathlib import Path


def _run_dump(cmd):
    """跑一次 --dump,失败(非零退出)时把 stderr 抛给上层作测试失败。"""
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.returncode != 0:
        raise RuntimeError(
            f"对拍子进程失败({' '.join(str(c) for c in cmd)}, exit={proc.returncode}):\n{proc.stderr}"
        )
    return proc.stdout


def main(argv):
    here = Path(__file__).resolve().parent
    # 缺省路径:脚本在 modules/comm_base/comm/tests/,构建产物在其旁的 build/tests/
    cpp_bin = Path(argv[0]) if len(argv) > 0 else here.parent / "build" / "tests" / "test_codec"
    py_codec = Path(argv[1]) if len(argv) > 1 else here.parent / "codec" / "lumin_codec.py"

    cpp_lines = _run_dump([str(cpp_bin), "--dump"]).splitlines()
    py_lines = _run_dump([sys.executable, str(py_codec), "--dump"]).splitlines()

    if cpp_lines == py_lines:
        print(f"codec parity OK: {len(cpp_lines)} 行逐字符一致")
        return 0

    # 差异定位:逐行找首个不同点,连同两侧上下文打印,方便定位是哪侧样例漂移
    print(f"codec parity FAILED: C++ {len(cpp_lines)} 行 / Python {len(py_lines)} 行")
    width = max(len(cpp_lines), len(py_lines))
    for i in range(width):
        c = cpp_lines[i] if i < len(cpp_lines) else "<缺失>"
        p = py_lines[i] if i < len(py_lines) else "<缺失>"
        if c != p:
            print(f"首个差异在第 {i + 1} 行:")
            print(f"  C++   : {c}")
            print(f"  Python: {p}")
            break
    return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

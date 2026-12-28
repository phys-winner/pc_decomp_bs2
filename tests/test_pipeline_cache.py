"""Compile actual production cache functions with bounded host mocks, then run them."""
import hashlib
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
from tempfile import TemporaryDirectory


def extract(text, signature):
    """Extract a definition, including a parameter list spanning multiple lines."""
    start = text.index(signature)
    opening = text.index('{', start)
    assert ';' not in text[start:opening], 'expected a definition'
    depth = 1
    end = opening + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


def test_pipeline_cache():
    root = Path(__file__).resolve().parents[1]
    source = (root / 'android/render10/r10_vulkan.c').read_text(encoding='utf-8')
    helpers = (root / 'android/render10/r10_panvk_options.h').read_text(encoding='utf-8')
    functions = '\n\n'.join([
        extract(source, 'static int pipeline_cache_size_valid('),
        extract(source, 'static void load_pipeline_cache(void)\n'),
        extract(source, 'static void save_pipeline_cache(void)\n'),
    ])
    helper_functions = '\n\n'.join(
        extract(helpers, 'static inline int ' + name + '(')
        for name in ('r10_pipeline_cache_header_matches', 'r10_pipeline_cache_path')
    )
    fixture = (root / 'tests/pipeline_cache_host.c').read_text(encoding='utf-8')
    prefix, cases = fixture.split('/* Logical lengths', 1)
    generated = prefix + helper_functions + '\n' + functions + '\n/* Logical lengths' + cases

    # No artifacts or directory creation on import; all generated files are temporary.
    scratch = root / 'work'
    scratch.mkdir(exist_ok=True)
    with TemporaryDirectory(prefix='pipeline-cache-', dir=scratch) as temporary:
        out = Path(temporary)
        host = out / 'host.c'
        host.write_text(generated, encoding='utf-8', newline='\n')
        if os.name == 'nt':
            vcvars = (Path(os.environ.get('ProgramFiles(x86)', 'C:/Program Files (x86)')) /
                      'Microsoft Visual Studio/2022/BuildTools/VC/Auxiliary/Build/vcvars64.bat')
            assert vcvars.is_file(), 'MSVC BuildTools vcvars64.bat required'
            executable = out / 'host.exe'
            batch = ('@echo off\ncall "' + str(vcvars) + '" >nul\n'
                     'if errorlevel 1 exit /b 1\n'
                     'cl /nologo /W4 /WX /wd4459 /D_CRT_SECURE_NO_WARNINGS "' + str(host) +
                     '" /Fe:"' + str(executable) + '" /Fo:"' + str(out / 'host.obj') +
                     '" /link /INCREMENTAL:NO\n')
            build_script = out / 'build.cmd'
            build_script.write_text(batch, encoding='utf-8', newline='\n')
            compiler = ['cmd.exe', '/d', '/c', str(build_script)]
            # build_lock's stale-process check uses Windows tasklist. Use it on Windows.
            command = [sys.executable, '-I', str(root / 'tools/build_lock.py'),
                       'run', '--name', 'pipeline-cache-test', '--', *compiler]
            print('compiler: MSVC cl (vcvars64), /W4 /WX')
        else:
            executable = out / 'host'
            compiler = [*shlex.split(os.environ.get('CC', 'cc')), '-std=c99',
                        '-Wall', '-Wextra', '-Werror', str(host), '-o', str(executable)]
            command = compiler
            print('compiler: ' + shlex.join(compiler[:1]) + ', C99 -Wall -Wextra -Werror')
        build = subprocess.run(command, cwd=out, capture_output=True, timeout=180)
        assert build.returncode == 0, (build.stdout + build.stderr).decode('utf-8', errors='replace')[-6000:]
        result = subprocess.run([str(executable)], cwd=out, capture_output=True, timeout=15)
        output = (result.stdout + result.stderr).decode('utf-8', errors='replace')
        assert result.returncode == 0, output[-6000:]
        assert re.search(r'PASS \d+ cases;', output), output[-6000:]
        print('extracted SHA256=' + hashlib.sha256(functions.encode('utf-8')).hexdigest())
        print(output, end='')


if __name__ == '__main__':
    test_pipeline_cache()

"""What patches 0002 and 0003 touch, and that the code does not compile without them."""
import difflib
import os
import pathlib
import re
import shlex
import shutil
import subprocess

import pytest

PATCHED = pathlib.Path(os.environ['PATCHED'])
UNMODIFIED = pathlib.Path(os.environ['UNMODIFIED'])
PATCHES = pathlib.Path(os.environ['PATCHES'])
SOMANET_BUILD = pathlib.Path(os.environ['BUILD']).parent / 'somanet'
SAFETY_FILES = ('src/safety_supervisor_node.cpp', 'src/command_arbitrator_node.cpp', 'src/main.cpp')


TRANSITIONS = {'configure': 'INACTIVE', 'activate': 'ACTIVE', 'deactivate': 'INACTIVE', 'cleanup': 'UNCONFIGURED'}


def old_checks(file):
    """Return the numbers of the lines of main() that compare a state with a callback result."""
    lines = (UNMODIFIED / file).read_text().splitlines()
    main = next(number for number, line in enumerate(lines, 1) if line.startswith('int main('))
    return {number for number, line in enumerate(lines, 1)
            if number > main and re.search(r'if \(.* != [\w:]*CallbackReturn::SUCCESS\) \{$', line)}


@pytest.mark.parametrize('file', SAFETY_FILES)
def test_0002_changes_four_checks_in_main_and_nothing_else(file):
    """Take the old and the new checks out: what is left must be the same text."""
    before, after = ((root / file).read_text() for root in (UNMODIFIED, PATCHED))
    head = before.index('int main(')
    assert before[:head] == after[:head]
    for name, state in TRANSITIONS.items():
        old = (rf'^ *(?:auto {name}_result = \w+->{name}\(\);\n *if \({name}_result|if \(\w+->{name}\(\))'
               r' != [\w:]*CallbackReturn::SUCCESS\) \{$')
        new = (rf'^( *)auto {name}_result = ([\w:]*CallbackReturn)::ERROR;\n'
               rf'\1if \(\w+->{name}\({name}_result\)\.id\(\) != '
               rf'lifecycle_msgs::msg::State::PRIMARY_STATE_{state} \|\|\n'
               rf'\1  {name}_result != \2::SUCCESS\)\n\1\{{$')
        before, removed = re.subn(old, f'CHECK {name}', before, flags=re.M)
        after, added = re.subn(new, f'CHECK {name}', after, flags=re.M)
        assert (removed, added) == (1, 1), name
    assert before == after


def test_0003_adds_one_member_that_is_only_shown():
    file = 'include/certified_params_validator.hpp'
    diff = [line for line in difflib.ndiff((UNMODIFIED / file).read_text().splitlines(),
                                           (PATCHED / file).read_text().splitlines()) if line[0] in '+-']
    assert diff == ['+         std::string hash_algorithm{"SHA-256"};  // Shown in /diagnostics only']
    uses = [(path.name, line.strip()) for path in sorted(PATCHED.rglob('*.[ch]pp'))
            for line in path.read_text().splitlines() if 'hash_algorithm' in line]
    assert uses == [('certified_params_validator.hpp', diff[0][1:].strip()),
                    ('safety_supervisor_node.cpp', 'kv.key = "cert_hash_algorithm";'),
                    ('safety_supervisor_node.cpp', 'kv.value = cert_info.hash_algorithm;')]


def test_no_other_source_of_the_safety_chain_changed():
    different = {str(path.relative_to(UNMODIFIED)) for path in UNMODIFIED.rglob('*')
                 if path.is_file() and path.read_bytes() != (PATCHED / path.relative_to(UNMODIFIED)).read_bytes()}
    assert different == {
        *SAFETY_FILES, 'include/certified_params_validator.hpp', 'src/object_segmentation_node.cpp',
        'CMakeLists.txt', 'package.xml', 'test/test_cli_options.cpp', 'test/test_somanet_lifecycle_node.cpp'}
    assert not [path for path in PATCHED.rglob('*') if not (UNMODIFIED / path.relative_to(PATCHED)).exists()]


def errors(source, target, file):
    """Compile one file of `source` with the flags of the real build. Return the lines with errors."""
    flags = (SOMANET_BUILD / f'CMakeFiles/{target}.dir/flags.make').read_text()
    options = [option for name in ('DEFINES', 'INCLUDES', 'FLAGS')
               for option in shlex.split(re.search(rf'^CXX_{name} = ?(.*)$', flags, re.M)[1])]
    options = [option.replace(str(PATCHED.resolve()), str(source)) for option in options]
    assert f'-I{source}/include' in options
    compiler = re.search(r'^CMAKE_CXX_COMPILER:\w+=(.*)$', (SOMANET_BUILD / 'CMakeCache.txt').read_text(), re.M)[1]
    result = subprocess.run([compiler, *options, '-fsyntax-only', '-fmax-errors=0', str(source / file)],
                            capture_output=True, text=True, env={**os.environ, 'LC_ALL': 'C'})
    lines = {int(number) for number in re.findall(
        rf'^{re.escape(str(source / file))}:(\d+):\d+: error:', result.stderr, re.M)}
    assert bool(lines) == bool(result.returncode), result.stderr[-3000:]
    return lines


def copy_with(patches, tmp_path):
    source = tmp_path / 'somanet'
    shutil.copytree(UNMODIFIED, source)
    for number in patches:
        patch, = PATCHES.glob(f'{number}-*.patch')
        subprocess.run(['patch', '-p1', '--fuzz=0', '-i', patch], cwd=source, check=True, capture_output=True)
    return source


@pytest.mark.parametrize('target, file, patches', [
    ('safety_supervisor_node', SAFETY_FILES[0], ['0003']),
    ('command_arbitrator_node', SAFETY_FILES[1], []),
    ('main', SAFETY_FILES[2], [])])
def test_without_0002_exactly_its_lines_do_not_compile(tmp_path, target, file, patches):
    assert errors(copy_with(patches, tmp_path), target, file) == old_checks(file)
    assert len(old_checks(file)) == 4


def test_without_0003_exactly_one_line_does_not_compile(tmp_path):
    source = copy_with(['0002'], tmp_path)
    number, = (number for number, line in enumerate((source / SAFETY_FILES[0]).read_text().splitlines(), 1)
               if 'cert_info.hash_algorithm' in line)
    assert errors(source, 'safety_supervisor_node', SAFETY_FILES[0]) == {number}


def test_with_both_the_supervisor_compiles(tmp_path):
    assert errors(copy_with(['0002', '0003'], tmp_path), 'safety_supervisor_node', SAFETY_FILES[0]) == set()

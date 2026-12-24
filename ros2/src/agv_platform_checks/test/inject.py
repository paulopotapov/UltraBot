"""Writes copies of the three executables that fail on request, to compare two versions of patch 0002.

    inject.py UNMODIFIED PATCH OUTPUT

Only the build directory gets them. The changes are the same for both versions: a transition named
in FAULT fails as KIND says, main() goes on to its end at once instead of waiting for a signal, and
the driver gets the mock drive of agv-platform.
"""
import pathlib
import re
import shutil
import subprocess
import sys

FAULT = '''
  if (const char * fault = std::getenv("FAULT"); fault && std::string(fault) == "%s") {
    const std::string kind = std::getenv("KIND");
    if (kind == "FAILURE") {return CallbackReturn::FAILURE;}
    if (kind == "ERROR") {return CallbackReturn::ERROR;}
    throw std::runtime_error("injected");
  }
'''


def replace(text, pattern, new):
    text, count = re.subn(pattern, new, text)
    assert count == 1, pattern
    return text


def main():
    unmodified, patch, output = map(pathlib.Path, sys.argv[1:])
    shutil.rmtree(output, ignore_errors=True)
    shutil.copytree(unmodified / 'src', output / 'src')
    subprocess.run(['patch', '-p1', '--fuzz=0', '-s', '-i', patch.resolve()], cwd=output, check=True)
    for name in ('safety_supervisor_node', 'command_arbitrator_node', 'somanet_lifecycle_node', 'main'):
        file = output / f'src/{name}.cpp'
        text = '#include <cstdlib>\n#include <stdexcept>\n#include <string>\n' + file.read_text()
        if name != 'main':
            for transition in ('configure', 'activate', 'deactivate', 'cleanup'):
                text = replace(text, rf'::on_{transition}\(\s*const rclcpp_lifecycle::State ?&\s*(state)?\)\s*\{{',
                               lambda found: found[0] + FAULT % transition)
        if name != 'somanet_lifecycle_node':
            text = replace(text, r'executor\.spin\(\);', '')
        if name == 'main':
            text = replace(text, r'std::make_shared<EthercatDriver>', 'std::make_shared<MockDriver>')
            text = replace(text, r'#include "ethercat_driver\.hpp"', '#include "mock_driver.hpp"')
        file.write_text(text)


main()

#!/bin/bash
# cppcheck and clang-tidy for the agent and the supervisor (not for the tests).
# usage: lint.sh BUILD_DIR   (an existing build, for its compile commands)
set -u
build=$(cd "${1:?usage: lint.sh BUILD_DIR}" && pwd) || exit 1
here=$(cd "$(dirname "$0")" && pwd)
mapfile -t files < <(find "$here/src" "$here/../process-supervisor/src" -name '*.cpp' ! -name '._*' | sort)
failed=0
cppcheck --std=c++20 --language=c++ --enable=warning,performance,portability --inline-suppr \
  --suppress=missingIncludeSystem --error-exitcode=1 --quiet -j 2 \
  -I "$here/src" -I "$here/../process-supervisor/include" "${files[@]}" || failed=1
printf '%s\n' "${files[@]}" | xargs -P 2 -n 1 clang-tidy -p "$build" --quiet 2> /dev/null || failed=1
[ $failed = 0 ] && echo "lint: ${#files[@]} files are clean"
exit $failed

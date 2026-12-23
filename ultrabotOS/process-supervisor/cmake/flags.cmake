# Shared compile settings: C++20, warnings as errors, optional sanitizers.
option(UBOS_BUILD_TESTS "Build the test programs" ON)
set(UBOS_SANITIZE "" CACHE STRING "Value for -fsanitize=, e.g. address,undefined or thread")

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

add_library(ubos_flags INTERFACE)
target_compile_features(ubos_flags INTERFACE cxx_std_20)
target_compile_options(ubos_flags INTERFACE
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wnon-virtual-dtor
  -Wold-style-cast -Woverloaded-virtual -Werror
  # Designated initializers leave the remaining members at their defaults.
  -Wno-missing-field-initializers
  -fstack-protector-strong)
if(UBOS_SANITIZE)
  target_compile_options(ubos_flags INTERFACE -fsanitize=${UBOS_SANITIZE} -fno-omit-frame-pointer
    -fno-sanitize-recover=all)
  target_link_options(ubos_flags INTERFACE -fsanitize=${UBOS_SANITIZE})
else()
  target_compile_definitions(ubos_flags INTERFACE $<$<CONFIG:Release,RelWithDebInfo>:_FORTIFY_SOURCE=3>)
endif()
target_link_options(ubos_flags INTERFACE -Wl,-z,relro,-z,now)

# GCC 13's ThreadSanitizer cannot start with the 32 bit ASLR entropy of recent
# kernels, so the TSan test programs run with address randomization off.
function(ubos_test_program target)
  if(UBOS_SANITIZE MATCHES "thread")
    set_target_properties(${target} PROPERTIES CROSSCOMPILING_EMULATOR "/usr/bin/setarch;-R")
  endif()
endfunction()

# SOEM adds -Werror itself; errors on warnings of newer compilers are not useful in a pinned dependency.
add_compile_options(-Wno-error)
set(BUILD_TESTS OFF)

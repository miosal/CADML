# Per-library unit tests live next to their library at
# src/<lib>/tests/ and are registered from those CMakeLists. This
# directory only holds tests whose scope is the whole project: the
# example-corpus tolerance tests in examples/, and the test that compiles
# every whole file printed in the documentation.

add_subdirectory(examples)

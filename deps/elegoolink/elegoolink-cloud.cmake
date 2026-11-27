# PATCH_COMMAND of dep_elegoolink, run in its source folder: defines ENABLE_CLOUD_FEATURES for the
# library's own sources when the option is on. Idempotent, since a re-run must not add it twice.
set(_file "${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt")
file(READ "${_file}" _text)
set(_line "if(ENABLE_CLOUD_FEATURES)\n    target_compile_definitions(elegoolink PUBLIC ENABLE_CLOUD_FEATURES)\nendif()\n")
string(FIND "${_text}" "target_compile_definitions(elegoolink PUBLIC ENABLE_CLOUD_FEATURES)" _found)
if (_found EQUAL -1)
    file(APPEND "${_file}" "\n# Added by AISlicer (deps/elegoolink/elegoolink-cloud.cmake)\n${_line}")
endif ()

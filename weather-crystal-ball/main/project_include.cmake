# Project-level CMake include (ESP-IDF reads main/project_include.cmake early
# during configure).
#
# joltwallet/littlefs creates build/littlefs_py_venv and runs
# `pip install -r image-building-requirements.txt` (littlefs-python==0.15.0)
# at build time. pip gives the venv's own pip.conf precedence over the user's
# global config, so seed the venv with the official PyPI index; this keeps the
# build working when the machine-wide pip mirror is unreachable or returns 403
# for the wheel (e.g. USTC mirror). python -m venv preserves this file.

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    set(_littlefs_venv "${CMAKE_BINARY_DIR}/littlefs_py_venv")
    file(MAKE_DIRECTORY "${_littlefs_venv}")
    file(WRITE "${_littlefs_venv}/pip.conf"
        "[global]\n"
        "index-url = https://pypi.org/simple\n"
        "timeout = 60\n"
        "retries = 3\n")
endif()

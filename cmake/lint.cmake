# Checks the push server's sources against docs/CodingStandards.md.
#
# Usage, from the repository root:
#   cmake -P cmake/lint.cmake                 run every step and fail on any finding
#   cmake -DFIX=ON -P cmake/lint.cmake        reformat files with clang-format first
#   cmake -DSTEPS=text;format -P cmake/lint.cmake
#                                             run only some steps (text, format, tidy)
#
# Steps:
#   text    rules no clang tool covers: copyright header, #pragma once, file names, plain enum,
#           postfix ++/--, /// comments, em-dashes and emojis
#   format  clang-format (.clang-format)
#   tidy    clang-tidy (.clang-tidy), using build/compile_commands.json when it exists

cmake_minimum_required(VERSION 3.21)

get_filename_component(ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

if(NOT DEFINED STEPS)
    set(STEPS text format tidy)
endif()
if(NOT DEFINED BUILD_DIR)
    set(BUILD_DIR "${ROOT}/build")
endif()

set(MIN_LLVM_VERSION 20)
set(FAILURES 0)

# Bytes that CMake lists treat specially are swapped for control characters while lines are
# processed, then swapped back for output.
string(ASCII 1 SEMI_MARK)
string(ASCII 2 OPEN_MARK)
string(ASCII 3 CLOSE_MARK)

# UTF-8 byte sequences that must not appear anywhere: U+2014 em-dash, and the 4-byte emoji
# planes (U+1F000 to U+1FFFF).
string(ASCII 226 128 148 EM_DASH)
string(ASCII 240 159 EMOJI_PREFIX)

function(report file lineNumber message)
    file(RELATIVE_PATH rel "${ROOT}" "${file}")
    if(lineNumber)
        message("${rel}:${lineNumber}: ${message}")
    else()
        message("${rel}: ${message}")
    endif()
    math(EXPR count "${FAILURES} + 1")
    set(FAILURES ${count} PARENT_SCOPE)
endfunction()

function(find_llvm_tool outVar name error)
    find_program(tool NAMES ${name} NO_CACHE)
    if(NOT tool)
        if(error)
            message(FATAL_ERROR "${name} was not found on PATH. Install LLVM ${MIN_LLVM_VERSION} or newer.")
        else()
            return()
        endif()
    endif()

    execute_process(COMMAND "${tool}" --version OUTPUT_VARIABLE versionText)
    string(REGEX MATCH "version ([0-9]+)" ignored "${versionText}")
    if(CMAKE_MATCH_1 LESS MIN_LLVM_VERSION)
        message(FATAL_ERROR "${name} ${CMAKE_MATCH_1} is too old; version ${MIN_LLVM_VERSION} or newer is required.")
    endif()
    set(${outVar} "${tool}" PARENT_SCOPE)
endfunction()

# Tracked and new (not ignored) files, so a file is checked before it is added.
execute_process(
    COMMAND git ls-files --cached --others --exclude-standard
    WORKING_DIRECTORY "${ROOT}"
    OUTPUT_VARIABLE fileList
    RESULT_VARIABLE gitResult)
if(NOT gitResult EQUAL 0)
    message(FATAL_ERROR "git ls-files failed; run this from inside the repository.")
endif()
string(REGEX REPLACE "\r?\n" ";" fileList "${fileList}")

set(ALL_FILES)
set(CPP_FILES)
set(TIDY_FILES)
foreach(relPath IN LISTS fileList)
    if(relPath STREQUAL "" OR NOT EXISTS "${ROOT}/${relPath}")
        continue()
    endif()
    list(APPEND ALL_FILES "${ROOT}/${relPath}")
    if(relPath MATCHES "\\.(cpp|hpp)$")
        list(APPEND CPP_FILES "${ROOT}/${relPath}")
    endif()
    if(relPath MATCHES "\\.cpp$")
        list(APPEND TIDY_FILES "${ROOT}/${relPath}")
    endif()
endforeach()

# ---------------------------------------------------------------------------------------------
# text
# ---------------------------------------------------------------------------------------------
if("text" IN_LIST STEPS)
    message(STATUS "lint: text checks")

    set(binaryExtensions "\\.(png|jpe?g|gif|ico|pdf|zip|7z|gz|exe|dll|lib)$")

    foreach(file IN LISTS ALL_FILES)
        if(file MATCHES "${binaryExtensions}")
            continue()
        endif()

        file(READ "${file}" content)
        string(FIND "${content}" "${EM_DASH}" position)
        if(NOT position EQUAL -1)
            report("${file}" "" "contains an em-dash; use a comma, colon or parentheses (CLAUDE.md)")
        endif()
        string(FIND "${content}" "${EMOJI_PREFIX}" position)
        if(NOT position EQUAL -1)
            report("${file}" "" "contains an emoji (CLAUDE.md)")
        endif()
    endforeach()

    foreach(relPath IN LISTS fileList)
        # 1.1 and 4.7: lowercase file names; C++ uses .hpp and .cpp (.hxx and .cxx are generated).
        if(relPath MATCHES "\\.(h|hh|hxx|c|cc|cxx|cpp|hpp|ipp|inl)$")
            get_filename_component(name "${relPath}" NAME)
            string(TOLOWER "${name}" lowerName)
            if(NOT name STREQUAL lowerName)
                report("${ROOT}/${relPath}" "" "file names are lowercase (section 1.1)")
            endif()
            if(relPath MATCHES "\\.(h|hh|c|cc|ipp|inl)$")
                report("${ROOT}/${relPath}" "" "use .hpp for headers and .cpp for sources (section 4.7)")
            endif()
        endif()
    endforeach()

    set(headerRegex "^// Copyright \\(c\\) [0-9][0-9][0-9][0-9] [^\r\n]+\r?\n// This code is licensed under the GNU Affero General Public License v3\\.0, with additional terms in NOTICE\\.\r?\n// SPDX-License-Identifier: AGPL-3\\.0-only\r?\n\r?\n[^\r\n]")

    foreach(file IN LISTS CPP_FILES)
        file(READ "${file}" content)

        # 4.8: copyright header, then exactly one blank line.
        if(NOT content MATCHES "${headerRegex}")
            report("${file}" 1 "missing or malformed copyright header, or not followed by exactly one blank line (section 4.8)")
        endif()

        # 4.7: headers use #pragma once, straight after the copyright header.
        if(file MATCHES "\\.hpp$" AND NOT content MATCHES "SPDX-License-Identifier: AGPL-3\\.0-only\r?\n\r?\n#pragma once\r?\n")
            report("${file}" 5 "headers start with #pragma once after the copyright header (section 4.7)")
        endif()

        string(REPLACE ";" "${SEMI_MARK}" content "${content}")
        string(REPLACE "[" "${OPEN_MARK}" content "${content}")
        string(REPLACE "]" "${CLOSE_MARK}" content "${content}")
        string(REGEX REPLACE "\r?\n" ";" lines "${content}")

        set(lineNumber 0)
        set(inBlockComment FALSE)
        foreach(line IN LISTS lines)
            math(EXPR lineNumber "${lineNumber} + 1")

            # Code is the line without // comments, string literals and block comments; good
            # enough for the patterns below, which are rare inside literals.
            set(code "${line}")
            if(inBlockComment)
                if(code MATCHES "\\*/")
                    string(REGEX REPLACE "^.*\\*/" "" code "${code}")
                    set(inBlockComment FALSE)
                else()
                    continue()
                endif()
            endif()
            string(REGEX REPLACE "\"([^\"\\\\]|\\\\.)*\"" "\"\"" code "${code}")
            string(REGEX REPLACE "/\\*.*\\*/" "" code "${code}")
            if(code MATCHES "/\\*")
                string(REGEX REPLACE "/\\*.*$" "" code "${code}")
                set(inBlockComment TRUE)
            endif()

            # 8: documentation comments use /** */, never ///.
            if(code MATCHES "///")
                report("${file}" ${lineNumber} "use /** */ for documentation comments, not /// (section 8)")
            endif()
            string(REGEX REPLACE "//.*$" "" code "${code}")

            # 2.4: enum class, never plain enum.
            if(code MATCHES "(^|[^A-Za-z0-9_])enum[ \t]+" AND NOT code MATCHES "(^|[^A-Za-z0-9_])enum[ \t]+(class|struct)[^A-Za-z0-9_]")
                report("${file}" ${lineNumber} "use enum class, not plain enum (section 2.4)")
            endif()

            # 2.6: prefix ++/-- only.
            if(code MATCHES "[A-Za-z0-9_)${CLOSE_MARK}](\\+\\+|--)")
                report("${file}" ${lineNumber} "use prefix ++/--, never postfix (section 2.6)")
            endif()
        endforeach()
    endforeach()
endif()

# ---------------------------------------------------------------------------------------------
# format
# ---------------------------------------------------------------------------------------------
if("format" IN_LIST STEPS AND CPP_FILES)
    find_llvm_tool(CLANG_FORMAT clang-format-21 false)
    if(NOT CLANG_FORMAT)
        find_llvm_tool(CLANG_FORMAT clang-format true)
    endif()

    if(FIX)
        message(STATUS "lint: clang-format (fixing)")
        execute_process(COMMAND "${CLANG_FORMAT}" -i ${CPP_FILES} WORKING_DIRECTORY "${ROOT}")
    else()
        message(STATUS "lint: clang-format")
        execute_process(
            COMMAND "${CLANG_FORMAT}" --dry-run --Werror ${CPP_FILES}
            WORKING_DIRECTORY "${ROOT}"
            RESULT_VARIABLE result)
        if(NOT result EQUAL 0)
            message("clang-format: files are not formatted; run: cmake -DFIX=ON -DSTEPS=format -P cmake/lint.cmake")
            math(EXPR FAILURES "${FAILURES} + 1")
        endif()
    endif()
endif()

# ---------------------------------------------------------------------------------------------
# tidy
# ---------------------------------------------------------------------------------------------
if("tidy" IN_LIST STEPS AND TIDY_FILES)
    find_llvm_tool(CLANG_TIDY clang-tidy-21 false)
    if(NOT CLANG_TIDY)
        find_llvm_tool(CLANG_TIDY clang-tidy true)
    endif()

    # Makefile and Ninja builds write a compilation database (CMAKE_EXPORT_COMPILE_COMMANDS);
    # the Visual Studio generator does not, so fall back to the include directories and
    # definitions CMakeLists.txt writes to lint-flags.cmake. Without them the third-party
    # headers are not found and every finding after the first error is noise.
    if(EXISTS "${BUILD_DIR}/compile_commands.json")
        message(STATUS "lint: clang-tidy (using ${BUILD_DIR}/compile_commands.json)")
        set(tidyArgs -p "${BUILD_DIR}")
    elseif(EXISTS "${BUILD_DIR}/lint-flags.cmake")
        message(STATUS "lint: clang-tidy (using ${BUILD_DIR}/lint-flags.cmake)")
        include("${BUILD_DIR}/lint-flags.cmake")
        set(tidyArgs -- -std=c++23 "-I${ROOT}/src")
        list(REMOVE_DUPLICATES LINT_INCLUDE_DIRS)
        list(REMOVE_DUPLICATES LINT_DEFINITIONS)
        list(REMOVE_ITEM LINT_INCLUDE_DIRS "")
        list(REMOVE_ITEM LINT_DEFINITIONS "")
        foreach(dir IN LISTS LINT_INCLUDE_DIRS)
            # src/ is already -I; everything else is third-party.
            cmake_path(ABSOLUTE_PATH dir NORMALIZE OUTPUT_VARIABLE normalDir)
            cmake_path(ABSOLUTE_PATH ROOT NORMALIZE OUTPUT_VARIABLE normalRoot)
            if(NOT normalDir STREQUAL "${normalRoot}/src")
                list(APPEND tidyArgs "-isystem${dir}")
            endif()
        endforeach()
        foreach(definition IN LISTS LINT_DEFINITIONS)
            list(APPEND tidyArgs "-D${definition}")
        endforeach()
    else()
        message(STATUS "lint: clang-tidy (no compilation database, using default flags; configure the build first)")
        set(tidyArgs -- -std=c++23 "-I${ROOT}/src")
    endif()

    foreach(file IN LISTS TIDY_FILES)
        #Enable for diagnostics
        #message("${CLANG_TIDY} --quiet ${file} ${tidyArgs}")
        execute_process(
            COMMAND "${CLANG_TIDY}" --quiet "${file}" ${tidyArgs}
            WORKING_DIRECTORY "${ROOT}"
            RESULT_VARIABLE result)
        if(NOT result EQUAL 0)
            math(EXPR FAILURES "${FAILURES} + 1")
        endif()
    endforeach()
endif()

if(FAILURES GREATER 0)
    message(FATAL_ERROR "lint: ${FAILURES} problem(s) found.")
endif()
message(STATUS "lint: no problems found.")

cmake_minimum_required(VERSION 3.16)
project(k_quirc_test C)
enable_testing()

set(K_QUIRC_SRC_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../src)
set(K_QUIRC_INC_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../include)
set(SAMPLES_DIR ${CMAKE_CURRENT_SOURCE_DIR}/pgm_samples)
set(CONVERGENCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/convergence/vectors)
set(INVERTED_DIR ${CMAKE_CURRENT_SOURCE_DIR}/inverted/vectors)
set(CLEAN_V6_VECTOR ${CONVERGENCE_DIR}/cv_v06_ppm08_sig000_ev00_ink00_gr00_tilt00.png)
set(CLEAN_V1_INVERTED_VECTOR ${INVERTED_DIR}/inv_v01_ppm10_sig000_ev00_gr00_tilt00_bg000_lv000-255.png)

# Ignoring a K_QUIRC_WARN_UNUSED_RESULT return is a build error, not a warning.
# Must precede the add_library()/add_executable() calls to apply to them.
add_compile_options(-Werror=unused-result)

# Sanitized build of the whole harness. Configure a second build directory
# with -DK_QUIRC_SANITIZE=ON rather than switching this one: the validation
# suite runs the plain binary, which is an order of magnitude faster.
# float-cast-overflow is named on its own: GCC leaves it out of "undefined",
# and it is the check that catches a degenerate perspective fit being
# converted to pixel coordinates.
option(K_QUIRC_SANITIZE "Build the test binaries with ASan and UBSan" OFF)
if(K_QUIRC_SANITIZE)
    add_compile_options(-fsanitize=address,undefined,float-cast-overflow
                        -fno-omit-frame-pointer -fno-sanitize-recover=all -g)
    add_link_options(-fsanitize=address,undefined,float-cast-overflow)
endif()

set(K_QUIRC_CORE_SRCS
    ${K_QUIRC_SRC_DIR}/k_quirc.c
    ${K_QUIRC_SRC_DIR}/k_quirc_version.c
    ${K_QUIRC_SRC_DIR}/k_quirc_identify.c
    ${K_QUIRC_SRC_DIR}/k_quirc_decode.c
)

# Shared default-configuration library (built once, linked by standard tests).
add_library(k_quirc_core STATIC ${K_QUIRC_CORE_SRCS})
target_include_directories(k_quirc_core PUBLIC ${K_QUIRC_INC_DIR} ${K_QUIRC_SRC_DIR})
target_compile_definitions(k_quirc_core PUBLIC
    K_QUIRC_ADAPTIVE_THRESHOLD
    K_QUIRC_BILINEAR_THRESHOLD
)
target_compile_options(k_quirc_core PRIVATE -Wall -Wextra -O2)
target_link_libraries(k_quirc_core PUBLIC m)

# Shared PNG/PGM grayscale image loader (single STB_IMAGE_IMPLEMENTATION).
add_library(k_quirc_test_image STATIC test_image.c)
target_include_directories(k_quirc_test_image PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(k_quirc_test_image PRIVATE -Wall -Wextra -Wno-unused-function -O2)

function(k_quirc_add_std_test target src)
    add_executable(${target} ${src})
    target_link_libraries(${target} PRIVATE k_quirc_core k_quirc_test_image)
    target_compile_options(${target} PRIVATE -Wall -Wextra -O2)
endfunction()

function(k_quirc_add_custom_test target)
    add_executable(${target} ${ARGN})
    target_include_directories(${target} PRIVATE ${K_QUIRC_INC_DIR} ${K_QUIRC_SRC_DIR})
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wno-unused-function -O2)
    target_link_libraries(${target} PRIVATE m k_quirc_test_image)
endfunction()

# Interactive image harness (also used by test/validation/run_validation.py).
k_quirc_add_std_test(k_quirc_test test_decode.c)
target_compile_definitions(k_quirc_test PRIVATE SAMPLES_DIR="${SAMPLES_DIR}")

# Standard-configuration regression tests.
k_quirc_add_std_test(k_quirc_api_test test_api.c)
add_test(NAME api COMMAND k_quirc_api_test)

k_quirc_add_std_test(k_quirc_bimodal_test test_bimodal.c)
target_compile_definitions(k_quirc_bimodal_test PRIVATE BIMODAL_VECTOR="${CLEAN_V6_VECTOR}")
add_test(NAME bimodal COMMAND k_quirc_bimodal_test)

k_quirc_add_std_test(k_quirc_falloff_test test_falloff.c)
target_compile_definitions(k_quirc_falloff_test PRIVATE FALLOFF_VECTORS_DIR="${CONVERGENCE_DIR}")
add_test(NAME falloff COMMAND k_quirc_falloff_test)

k_quirc_add_std_test(k_quirc_finder_noise_test test_finder_noise.c)
target_compile_definitions(k_quirc_finder_noise_test PRIVATE NOISE_VECTOR="${CLEAN_V6_VECTOR}")
add_test(NAME finder_noise COMMAND k_quirc_finder_noise_test)

k_quirc_add_std_test(k_quirc_squeeze_test test_squeeze.c)
target_compile_definitions(k_quirc_squeeze_test PRIVATE SQUEEZE_VECTOR="${CLEAN_V6_VECTOR}")
add_test(NAME squeeze COMMAND k_quirc_squeeze_test)

k_quirc_add_std_test(k_quirc_bleed_test test_bleed.c)
target_compile_definitions(k_quirc_bleed_test PRIVATE BLEED_VECTORS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/bleed/vectors")
add_test(NAME bleed COMMAND k_quirc_bleed_test)

k_quirc_add_std_test(k_quirc_convergence_test test_convergence.c)
target_compile_definitions(k_quirc_convergence_test PRIVATE CONVERGENCE_VECTORS_DIR="${CONVERGENCE_DIR}")
add_test(NAME convergence COMMAND k_quirc_convergence_test --min-lock 10 --min-yield 100)

k_quirc_add_std_test(k_quirc_multi_qr_test test_multi_qr.c)
target_compile_definitions(k_quirc_multi_qr_test PRIVATE TILE_VECTOR="${CLEAN_V1_INVERTED_VECTOR}")
add_test(NAME multi_qr COMMAND k_quirc_multi_qr_test)

# Pure version-table invariants (no image or feature macros needed).
add_executable(k_quirc_version_db_test
    test_version_db.c
    ${K_QUIRC_SRC_DIR}/k_quirc_version.c
)
target_include_directories(k_quirc_version_db_test PRIVATE ${K_QUIRC_INC_DIR} ${K_QUIRC_SRC_DIR})
target_compile_options(k_quirc_version_db_test PRIVATE -Wall -Wextra -O2)
add_test(NAME version_db COMMAND k_quirc_version_db_test)

# White-box decoder tests (#include k_quirc_decode.c to reach static helpers).
foreach(pair IN ITEMS "decode_payload:test_decode_payload.c" "ecc:test_ecc.c")
    string(REPLACE ":" ";" parts "${pair}")
    list(GET parts 0 test_name)
    list(GET parts 1 src_file)
    set(target k_quirc_${test_name}_test)
    k_quirc_add_custom_test(${target}
        ${src_file}
        ${K_QUIRC_SRC_DIR}/k_quirc.c
        ${K_QUIRC_SRC_DIR}/k_quirc_version.c
        ${K_QUIRC_SRC_DIR}/k_quirc_identify.c
    )
    target_compile_definitions(${target} PRIVATE
        K_QUIRC_ADAPTIVE_THRESHOLD
        K_QUIRC_BILINEAR_THRESHOLD
    )
    add_test(NAME ${test_name} COMMAND ${target})
endforeach()

# White-box capacity/ROI tests for both 8-bit shared and 16-bit separate labels
# (#include k_quirc.c to instrument allocations and frees).
foreach(regions IN ITEMS 254 1024)
    set(target k_quirc_resize_${regions}_test)
    k_quirc_add_custom_test(${target}
        test_resize.c
        ${K_QUIRC_SRC_DIR}/k_quirc_version.c
        ${K_QUIRC_SRC_DIR}/k_quirc_identify.c
        ${K_QUIRC_SRC_DIR}/k_quirc_decode.c
    )
    target_compile_definitions(${target} PRIVATE
        QUIRC_MAX_REGIONS=${regions}
        K_QUIRC_ADAPTIVE_THRESHOLD
        K_QUIRC_BILINEAR_THRESHOLD
        RESIZE_VECTOR="${CLEAN_V6_VECTOR}"
    )
    add_test(NAME ${target} COMMAND ${target})
endforeach()

# Light-on-dark codes (K_QUIRC_INVERTED_RETRY) for both label widths.
foreach(regions IN ITEMS 254 1024)
    set(target k_quirc_inverted_${regions}_test)
    k_quirc_add_custom_test(${target}
        test_inverted.c
        ${K_QUIRC_CORE_SRCS}
    )
    target_compile_definitions(${target} PRIVATE
        QUIRC_MAX_REGIONS=${regions}
        K_QUIRC_ADAPTIVE_THRESHOLD
        K_QUIRC_BILINEAR_THRESHOLD
        K_QUIRC_INVERTED_RETRY
        INVERTED_VECTORS_DIR="${INVERTED_DIR}"
        NORMAL_VECTOR="${CLEAN_V6_VECTOR}"
    )
    add_test(NAME ${target} COMMAND ${target})
endforeach()

# White-box identification tests (#include k_quirc_identify.c).
k_quirc_add_custom_test(k_quirc_alignment_search_test
    test_alignment_search.c
    ${K_QUIRC_SRC_DIR}/k_quirc.c
    ${K_QUIRC_SRC_DIR}/k_quirc_version.c
    ${K_QUIRC_SRC_DIR}/k_quirc_decode.c
)
target_compile_definitions(k_quirc_alignment_search_test PRIVATE
    K_QUIRC_ADAPTIVE_THRESHOLD
    K_QUIRC_BILINEAR_THRESHOLD
)
add_test(NAME alignment_search COMMAND k_quirc_alignment_search_test)

k_quirc_add_custom_test(k_quirc_threshold_grid_test
    test_threshold_grid.c
    ${K_QUIRC_SRC_DIR}/k_quirc.c
    ${K_QUIRC_SRC_DIR}/k_quirc_version.c
    ${K_QUIRC_SRC_DIR}/k_quirc_decode.c
)
target_compile_definitions(k_quirc_threshold_grid_test PRIVATE
    K_QUIRC_ADAPTIVE_THRESHOLD
    K_QUIRC_BILINEAR_THRESHOLD
    K_QUIRC_THRESHOLD_GRID=1
)
add_test(NAME threshold_grid COMMAND k_quirc_threshold_grid_test)

k_quirc_add_custom_test(k_quirc_flood_fill_test
    test_flood_fill.c
    ${K_QUIRC_SRC_DIR}/k_quirc.c
    ${K_QUIRC_SRC_DIR}/k_quirc_version.c
    ${K_QUIRC_SRC_DIR}/k_quirc_decode.c
)
target_compile_definitions(k_quirc_flood_fill_test PRIVATE
    K_QUIRC_ADAPTIVE_THRESHOLD
    K_QUIRC_BILINEAR_THRESHOLD
    QUIRC_FLOOD_FILL_STACK=16
)
add_test(NAME flood_fill COMMAND k_quirc_flood_fill_test)

# Alternate compile-time flags: global Otsu, fixed offset, no inverted retry,
# and K_QUIRC_DEBUG enabled.
k_quirc_add_custom_test(k_quirc_build_configs_test
    test_build_configs.c
    ${K_QUIRC_CORE_SRCS}
)
target_compile_definitions(k_quirc_build_configs_test PRIVATE
    K_QUIRC_DEBUG
    NORMAL_VECTOR="${CLEAN_V6_VECTOR}"
    INVERTED_VECTOR="${CLEAN_V1_INVERTED_VECTOR}"
)
add_test(NAME build_configs COMMAND k_quirc_build_configs_test)

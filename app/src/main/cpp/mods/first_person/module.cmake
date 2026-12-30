set(MOD_TARGET ${CURRENT_MOD_NAME})

set(MODULE_SOURCES
    ${MOD_DIR}/main.cpp
    ${MOD_DIR}/fp_assets.cpp
    ${MOD_DIR}/fp_renderer.cpp
    ${MOD_DIR}/fp_shader.cpp
)

add_library(${MOD_TARGET} SHARED ${MODULE_SOURCES})

target_include_directories(${MOD_TARGET}
    PRIVATE
        ${MOD_DIR}
        ${SOURCE_DIR}
)

if(MSVC)
    target_compile_options(${MOD_TARGET} PRIVATE /W4 /EHsc)
endif()

if(WIN32)
    target_compile_definitions(${MOD_TARGET} PRIVATE MODULE_EXPORT=__declspec(dllexport))
endif()

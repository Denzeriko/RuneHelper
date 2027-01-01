set(RUNEHELPER_RESOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/RuneHelper/resources")

set(RUNEHELPER_TEXT_MODEL_LANGUAGES ru de fr es pt ko ja th)

set(RUNEHELPER_EMBEDDED_FILES
    "${RUNEHELPER_RESOURCE_DIR}/text_model.bin"
    "${RUNEHELPER_RESOURCE_DIR}/combinations.json"
    "${RUNEHELPER_RESOURCE_DIR}/exalted_orb.png"
    "${RUNEHELPER_RESOURCE_DIR}/divine_orb.png"
)

foreach(language IN LISTS RUNEHELPER_TEXT_MODEL_LANGUAGES)
    list(APPEND RUNEHELPER_EMBEDDED_FILES "${RUNEHELPER_RESOURCE_DIR}/text_model_${language}.bin")
endforeach()

set(RUNEHELPER_EMBED_DIR "${CMAKE_CURRENT_BINARY_DIR}/embedded")
file(MAKE_DIRECTORY "${RUNEHELPER_EMBED_DIR}")

set(RUNEHELPER_EMBED_EXTERNS "")
set(RUNEHELPER_EMBED_ENTRIES "")

set(RUNEHELPER_EMBED_TARGET ${CMAKE_CXX_COMPILER_LINKER_ARCHITECTURE_FLAGS})
if(NOT RUNEHELPER_EMBED_TARGET)
    file(GENERATE OUTPUT "${RUNEHELPER_EMBED_DIR}/Target.cpp" CONTENT "\n")
    add_library(runehelper_embed_target OBJECT "${RUNEHELPER_EMBED_DIR}/Target.cpp")
    target_compile_options(runehelper_embed_target PRIVATE -fno-lto)
    set(RUNEHELPER_EMBED_TARGET "$<TARGET_OBJECTS:runehelper_embed_target>")
    set(RUNEHELPER_EMBED_DEPENDENCY runehelper_embed_target)
endif()

foreach(resource ${RUNEHELPER_EMBEDDED_FILES})
    get_filename_component(resource_name "${resource}" NAME)
    get_filename_component(resource_dir "${resource}" DIRECTORY)
    string(MAKE_C_IDENTIFIER "${resource_name}" resource_symbol)

    set(resource_object "${RUNEHELPER_EMBED_DIR}/${resource_name}.o")

    add_custom_command(
        OUTPUT "${resource_object}"
        COMMAND "${CMAKE_LINKER}" -r ${RUNEHELPER_EMBED_TARGET} -b binary -o "${resource_object}" "${resource_name}"
        WORKING_DIRECTORY "${resource_dir}"
        DEPENDS "${resource}" ${RUNEHELPER_EMBED_DEPENDENCY}
        VERBATIM
    )

    set_source_files_properties("${resource_object}" PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
    list(APPEND RUNEHELPER_EMBEDDED_SOURCES "${resource_object}")
    list(APPEND RUNEHELPER_EMBEDDED_OBJECTS "${resource_object}")

    string(APPEND RUNEHELPER_EMBED_EXTERNS
        "extern const unsigned char _binary_${resource_symbol}_start[];\n"
        "extern const unsigned char _binary_${resource_symbol}_end[];\n"
    )

    string(APPEND RUNEHELPER_EMBED_ENTRIES
        "        {\"${resource_name}\", _binary_${resource_symbol}_start, _binary_${resource_symbol}_end},\n"
    )
endforeach()

file(WRITE "${RUNEHELPER_EMBED_DIR}/EmbeddedResources.cpp"
"#include \"platform/linux/EmbeddedResources.h\"

extern \"C\"
{
${RUNEHELPER_EMBED_EXTERNS}}

const std::vector<EmbeddedResource>& GetEmbeddedResources()
{
    static const std::vector<EmbeddedResource> resources = {
${RUNEHELPER_EMBED_ENTRIES}    };

    return resources;
}
")

list(APPEND RUNEHELPER_EMBEDDED_SOURCES "${RUNEHELPER_EMBED_DIR}/EmbeddedResources.cpp")

list(APPEND RUNEHELPER_GENERATED_SOURCES ${RUNEHELPER_EMBEDDED_SOURCES})

add_custom_target(runehelper_embedded_resources DEPENDS ${RUNEHELPER_EMBEDDED_OBJECTS})

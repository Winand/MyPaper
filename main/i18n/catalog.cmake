# Generate a flash-resident translation table. No runtime filesystem dependency.
set(ru_table "${CMAKE_CURRENT_BINARY_DIR}/locale_ru.inc")
set(locale_generator "${CMAKE_CURRENT_LIST_DIR}/../../tools/generate_i18n.py")
add_custom_command(OUTPUT "${ru_table}"
    COMMAND "${PYTHON}" "${locale_generator}" "${CMAKE_CURRENT_LIST_DIR}/ru.json" "${ru_table}"
    DEPENDS "${locale_generator}" "${CMAKE_CURRENT_LIST_DIR}/ru.json"
            "${CMAKE_CURRENT_LIST_DIR}/../ui/UiLocale.h" "${CMAKE_CURRENT_LIST_DIR}/../ui/UiLocale.cpp"
    VERBATIM)
target_sources(${COMPONENT_LIB} PRIVATE "${ru_table}")
target_include_directories(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

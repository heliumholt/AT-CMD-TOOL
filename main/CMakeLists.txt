idf_component_register(
    SRCS "app_main.c"
    INCLUDE_DIRS "."
    REQUIRES display
)

set_source_files_properties(app_main.c PROPERTIES COMPILE_OPTIONS "-Os")

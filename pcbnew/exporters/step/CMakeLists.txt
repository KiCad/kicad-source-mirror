# Models for the simple solids a board file can describe in place of a model of its own. The
# importers that meet those bodies link this rather than the geometry kernel itself.

add_library( step_shape_models STATIC
    step_shape_models.cpp
    )

target_link_libraries( step_shape_models
    PUBLIC
        kicommon
    PRIVATE
        ${OCC_LIBRARIES} )

target_include_directories( step_shape_models
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR} )

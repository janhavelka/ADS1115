set(common "../../../common")
idf_component_register(
  SRCS "main.cpp" "${common}/Ads1115Console.cpp" "${common}/testkit/testkit_console.cpp"
  INCLUDE_DIRS "." "${common}"
)
target_compile_features(${COMPONENT_LIB} PRIVATE cxx_std_17)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra)

# The console tells the commit (K04). This runs in every build, because a commit changes no source file.
add_custom_target(git_info
  COMMAND ${CMAKE_COMMAND} -D OUT=${CMAKE_CURRENT_BINARY_DIR}/git_info.h -P ${CMAKE_CURRENT_SOURCE_DIR}/git_info.cmake
  BYPRODUCTS ${CMAKE_CURRENT_BINARY_DIR}/git_info.h
)
add_dependencies(${COMPONENT_LIB} git_info)
target_include_directories(${COMPONENT_LIB} PRIVATE ${CMAKE_CURRENT_BINARY_DIR})

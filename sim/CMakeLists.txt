project(Pegasus)

add_library(pegasussim
    PegasusSim.cpp
)

add_dependencies(pegasussim AutogenArchFiles)
target_link_libraries(pegasussim
    pegasuscore
    pegasusinsts
    pegasussys
    softfloat
    ${SPARTA_LIBS}
    mavis
)

if (NOT PEGASUS_DISABLE_STANDALONE)
  # Pegasus simulator
  add_executable(pegasus pegasus.cpp)
  target_link_libraries(pegasus pegasussim)
  install(TARGETS pegasus DESTINATION bin)
endif()

file (CREATE_LINK ${SIM_BASE}/arch       ${CMAKE_CURRENT_BINARY_DIR}/arch SYMBOLIC)
file (CREATE_LINK ${SIM_BASE}/mavis/json ${CMAKE_CURRENT_BINARY_DIR}/mavis_json SYMBOLIC)
file (CREATE_LINK ${SIM_BASE}/workloads  ${CMAKE_CURRENT_BINARY_DIR}/workloads SYMBOLIC)

install(FILES ${PROJECT_BINARY_DIR}/libpegasussim.a DESTINATION lib)

execute_process (
  COMMAND
     ${PROJECT_BINARY_DIR}/pegasus --write-final-config pegasus_base_config.yaml --no-run
  WORKING_DIRECTORY
     ${PROJECT_BINARY_DIR}
)
install(FILES ${PROJECT_BINARY_DIR}/pegasus_base_config.yaml DESTINATION bin)

file(GLOB _daemon_sources CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/source/*.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/source/*.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/source/*.s"
  "${CMAKE_CURRENT_SOURCE_DIR}/include/*.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/include/*.hpp"
)

add_executable(daemon ${_daemon_sources})
onion_configure_executable(daemon C_STANDARD 11 CXX_STANDARD 20)
target_include_directories(daemon PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
add_dependencies(daemon onion_version)

# OnionHEN Mod: the draw-counter plugin (plugins/drawstat) is embedded here so
# the older DRAWS route needs nothing else loaded. Optional -- build it with
# `make -C plugins/drawstat` and reconfigure; without it that route reports it
# is not embedded (DRAWS now comes from the FG tool's status line anyway).
set(_drawstat_prx "${CMAKE_CURRENT_SOURCE_DIR}/../../plugins/drawstat/build/onion_drawstat.prx")
if(EXISTS "${_drawstat_prx}")
  target_compile_definitions(daemon PRIVATE
    ONION_DRAWSTAT_PRX=\"${_drawstat_prx}\")
  set_property(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/source/daemon_draw_stat.cpp"
    APPEND PROPERTY OBJECT_DEPENDS "${_drawstat_prx}")
  message(STATUS "daemon: embedding ${_drawstat_prx}")
else()
  message(STATUS "daemon: plugins/drawstat is not built; DRAWS plugin route inert")
endif()
# Supervises private :9020 via external :9021 (raw ELF bytes), then restarts
# staged /data/OnionHEN/bin/util.elf via private :9020 file: URI.
target_link_libraries(daemon PRIVATE
  onion_ipc
  onion_settings
  onion_proc
  onion_rtld
  onion_fps
  onion_x64_reloc
  onion_platform
  onion_ready
  onion_lifecycle
  onion_patch
  onion_plugin_session
  onion_plugin_bridge
  onion_plugin_manager
  onion_elfldr
  onion_sprx
  onion_elfldr_remote
  NineS
  SceSystemService
  SceNotification
  SceUserService
  SceNetCtl
  SceSysCore
  kernel_sys
)

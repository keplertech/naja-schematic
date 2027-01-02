cmake_minimum_required(VERSION 3.20)
project(naja-schematic)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ------------------------------------------------------------
# Git commit hash (baked in at configure time)
# ------------------------------------------------------------
find_package(Git QUIET)
if(GIT_FOUND)
  execute_process(
    COMMAND ${GIT_EXECUTABLE} rev-parse --short HEAD
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    OUTPUT_VARIABLE NAJA_SCHEMATIC_GIT_HASH
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
  )
else()
  set(NAJA_SCHEMATIC_GIT_HASH "unknown")
endif()
message(STATUS "naja-schematic commit: ${NAJA_SCHEMATIC_GIT_HASH}")

# ------------------------------------------------------------
# naja-schematic version: single source of truth is the Python package's
# __version__ (what hatch builds the wheel from and CI checks the release
# tag against), so the app's About dialog can't drift from the release
# ------------------------------------------------------------
file(STRINGS ${CMAKE_SOURCE_DIR}/python/naja_schematic/__init__.py
  NAJA_SCHEMATIC_VERSION_LINE REGEX "^__version__ = \"[^\"]*\"")
string(REGEX REPLACE ".*\"([^\"]*)\".*" "\\1" NAJA_SCHEMATIC_VERSION
  "${NAJA_SCHEMATIC_VERSION_LINE}")
if(NOT NAJA_SCHEMATIC_VERSION)
  message(FATAL_ERROR
    "Could not read __version__ from python/naja_schematic/__init__.py")
endif()
message(STATUS "naja-schematic version: ${NAJA_SCHEMATIC_VERSION}")

# ------------------------------------------------------------
# Detect Emscripten
# ------------------------------------------------------------
if("${CMAKE_CXX_COMPILER}" MATCHES "em\\+\\+")
  message(STATUS "Configuring for Emscripten (WASM) build")
  set(EMSCRIPTEN_BUILD TRUE)
endif()

# ------------------------------------------------------------
# ImGui sources (shared by both targets)
# ------------------------------------------------------------
set(IMGUI_DIR ${CMAKE_SOURCE_DIR}/thirdparty/imgui)

set(IMGUI_SOURCES
  ${IMGUI_DIR}/imgui.cpp
  ${IMGUI_DIR}/imgui_draw.cpp
  ${IMGUI_DIR}/imgui_tables.cpp
  ${IMGUI_DIR}/imgui_widgets.cpp
  ${IMGUI_DIR}/backends/imgui_impl_sdl2.cpp
  ${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp
)

include_directories(
  ${IMGUI_DIR}
  ${IMGUI_DIR}/backends
  ${CMAKE_SOURCE_DIR}/thirdparty
  ${CMAKE_SOURCE_DIR}/src
)

# 32-bit ImDrawIdx: see src/imgui_user_config.h for why (16-bit indices cap
# a single ImDrawList at 64K vertices, which the WASM/WebGL backend -- unlike
# desktop GL 3.2+ -- has no way to work around).
add_compile_definitions(IMGUI_USER_CONFIG="imgui_user_config.h")

# ------------------------------------------------------------
# Core application sources (no platform-specific I/O)
# ------------------------------------------------------------
set(CORE_SOURCES
  src/Console.cpp
  src/Types.cpp
  src/GUIData.cpp
  src/NetlistTree.cpp
  src/EquipotentialView.cpp
  src/EquipotentialTree.cpp
  src/EquipotentialTreeView.cpp
  src/SchematicLayout.cpp
  src/ExpressionGroups.cpp
  src/SchematicInteraction.cpp
  src/SchematicView.cpp
  src/SvgPainter.cpp
  src/RasterPainter.cpp
  src/PngWriter.cpp
  src/ViewOptions.cpp
  src/DiagnosisStore.cpp
  src/DiagnosisView.cpp
  src/SourceStore.cpp
  src/SourceView.cpp
  src/VerilogLanguage.cpp
  src/PropertiesStore.cpp
  src/PropertiesView.cpp
  src/SearchView.cpp
  src/SelectionStore.cpp
  src/SearchStore.cpp
  src/TraceStore.cpp
  src/TraceView.cpp
  src/TimingView.cpp
  src/LogView.cpp
  src/ShowNetStore.cpp
  src/StyleStore.cpp
  src/TimingStore.cpp
  src/SignalValueStore.cpp
  src/ReviewStore.cpp
  src/ReviewView.cpp
  src/AppMessages.cpp
  src/AppFont.cpp
  src/UiScale.cpp
  src/Theme.cpp
  src/AppLogic.cpp
  ${IMGUI_SOURCES}
  # Read-only code view of the Source tab (SourceView).
  ${CMAKE_SOURCE_DIR}/thirdparty/ImGuiColorTextEdit/TextEditor.cpp
)

# The viewer's logic without SDL, GL or any ImGui backend (the windowed
# frame loop, AppLogic.cpp, is left out): what the headless renderer links.
set(HEADLESS_SOURCES
  src/Console.cpp
  src/Types.cpp
  src/GUIData.cpp
  src/NetlistTree.cpp
  src/EquipotentialView.cpp
  src/SchematicLayout.cpp
  src/ExpressionGroups.cpp
  src/SchematicInteraction.cpp
  src/SchematicView.cpp
  src/SvgPainter.cpp
  src/RasterPainter.cpp
  src/PngWriter.cpp
  src/ViewOptions.cpp
  src/DiagnosisStore.cpp
  src/SourceStore.cpp
  src/SourceView.cpp
  src/VerilogLanguage.cpp
  src/PropertiesStore.cpp
  src/SelectionStore.cpp
  src/SearchStore.cpp
  src/TraceStore.cpp
  src/ShowNetStore.cpp
  src/StyleStore.cpp
  src/TimingStore.cpp
  src/SignalValueStore.cpp
  src/ReviewStore.cpp
  src/ReviewView.cpp
  src/AppMessages.cpp
  src/AppFont.cpp
  src/Theme.cpp
  src/HeadlessView.cpp
  ${IMGUI_DIR}/imgui.cpp
  ${IMGUI_DIR}/imgui_draw.cpp
  ${IMGUI_DIR}/imgui_tables.cpp
  ${IMGUI_DIR}/imgui_widgets.cpp
  ${CMAKE_SOURCE_DIR}/thirdparty/ImGuiColorTextEdit/TextEditor.cpp
)

# ============================================================
# naja-schematic-render — headless SVG renderer for the Python package
# ============================================================
# No naja, SDL or GL: the Python host answers its requests (see
# src/main_render.cpp). Built with the native targets, or alone with
# -DNAJA_SCHEMATIC_RENDER_ONLY=ON (what the wheel builds need: nothing
# but a C++ compiler and the imgui submodules).
option(NAJA_SCHEMATIC_RENDER_ONLY "Build only naja-schematic-render" OFF)
if(NOT EMSCRIPTEN_BUILD)
  add_executable(naja-schematic-render ${HEADLESS_SOURCES} src/main_render.cpp)
  # SourceView's "Open in Editor" worker is a std::thread: older glibc
  # (manylinux_2_28) keeps pthread_* in libpthread, not libc.
  find_package(Threads REQUIRED)
  target_link_libraries(naja-schematic-render PRIVATE Threads::Threads)
  target_compile_definitions(naja-schematic-render PRIVATE
    NAJA_SCHEMATIC_VERSION_STRING="${NAJA_SCHEMATIC_VERSION}"
  )
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # A self-contained binary for the manylinux wheels.
    target_link_options(naja-schematic-render PRIVATE -static-libstdc++ -static-libgcc)
  elseif(MSVC)
    # Self-contained too (no VC++ redistributable needed), and the sources
    # are UTF-8 whatever the build machine's code page.
    set_target_properties(naja-schematic-render PROPERTIES
      MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_options(naja-schematic-render PRIVATE /utf-8 /bigobj)
  endif()
  # Benchmarks of the schematic (bench/README.md), on the same sources.
  option(NAJA_SCHEMATIC_BENCHMARKS "Build the schematic benchmarks" OFF)
  if(NAJA_SCHEMATIC_BENCHMARKS)
    add_subdirectory(bench)
  endif()
  if(NAJA_SCHEMATIC_RENDER_ONLY)
    return()
  endif()
endif()

# ============================================================
# Target 1: naja-schematic  — Browser / VSCode webview (WASM)
# ============================================================
if(EMSCRIPTEN_BUILD)
  message(STATUS "Building WASM target: naja-schematic")

  # NAJA_SCHEMATIC_WASM_NAJA: naja linked into the viewer, which then loads
  # and answers for its design itself, in the page, with no server or host
  # (main_wasm.cpp; the page names the design in Module.najaDesign and its
  # files in Module.najaFiles, see src/wasm_files_pre.js). naja's netlist
  # core and format readers only (its BUILD_NAJA_NETLIST_ONLY, the default
  # under Emscripten): no naja-if. Needs Boost's headers
  # (-DBoost_INCLUDE_DIR=<boost source tree>), never a host include
  # directory, whose libc headers would shadow Emscripten's.
  option(NAJA_SCHEMATIC_WASM_NAJA
    "Link naja into the WASM viewer: it loads designs in the page" OFF)

  if(NAJA_SCHEMATIC_WASM_NAJA)
    # One exception model for every object, naja's included: WebAssembly
    # exceptions (naja throws and catches across its libraries).
    string(APPEND CMAKE_C_FLAGS " -fwasm-exceptions")
    string(APPEND CMAKE_CXX_FLAGS " -fwasm-exceptions")
    set(BUILD_NAJA_NETLIST_ONLY ON CACHE BOOL "" FORCE)
    add_subdirectory(thirdparty/naja EXCLUDE_FROM_ALL)
    set(NAJA_SCHEMATIC_WASM_PROVIDER_SOURCES
      src/JsBridgeProvider.cpp  # the page's Module.deliverMessage()
      src/LocalSNLProvider.cpp
      src/DirectionInference.cpp
      src/DesignLoader.cpp
      src/BrowserFiles.cpp
    )
    set(EM_EXCEPTION_COMPILE_FLAGS "-fwasm-exceptions")
    set(EM_EXCEPTION_LINK_FLAGS "-fwasm-exceptions")
  else()
    set(NAJA_SCHEMATIC_WASM_PROVIDER_SOURCES
      src/WebSocketClient.cpp
      src/WebSocketProvider.cpp
      src/JsBridgeProvider.cpp
      src/GenerationProvider.cpp
    )
    set(EM_EXCEPTION_COMPILE_FLAGS
      "-fexceptions"
      "-sEXCEPTION_CATCHING_ALLOWED=['main','naja-schematic']"
    )
    set(EM_EXCEPTION_LINK_FLAGS
      "-fexceptions"
      "-sEXCEPTION_STACK_TRACES=1"
      "-sEXCEPTION_CATCHING_ALLOWED=['main','naja-schematic']"
    )
  endif()

  add_executable(naja-schematic
    ${CORE_SOURCES}
    ${NAJA_SCHEMATIC_WASM_PROVIDER_SOURCES}
    src/main_wasm.cpp
  )

  set(EM_COMPILE_FLAGS
    "-sUSE_SDL=2"
    ${EM_EXCEPTION_COMPILE_FLAGS}
  )

  set(EM_LINK_FLAGS
    "-sUSE_SDL=2"
    "-sUSE_WEBGL2=1"
    "-sALLOW_MEMORY_GROWTH=1"
    "-sFULL_ES3=1"
    "-sASSERTIONS=1"
    "-sEXIT_RUNTIME=0"
    "-sEXPORTED_RUNTIME_METHODS=['requestFullscreen']"
    "-sWASM=1"
    "-lwebsocket.js"
    "-lembind"
    ${EM_EXCEPTION_LINK_FLAGS}
  )

  if(NAJA_SCHEMATIC_WASM_NAJA)
    target_link_libraries(naja-schematic PRIVATE
      naja_nl
      naja_snl_verilog
      naja_snl_liberty
      naja_snl_systemverilog
      naja_snl_vhdl
    )
    target_compile_definitions(naja-schematic PRIVATE NAJA_SCHEMATIC_WASM_NAJA)
    list(APPEND EM_LINK_FLAGS
      "-sFORCE_FILESYSTEM=1"
      # naja's parsers recurse deeply on large netlists.
      "-sSTACK_SIZE=8MB"
      "-sINITIAL_MEMORY=64MB"
      "--pre-js=${CMAKE_SOURCE_DIR}/src/wasm_files_pre.js"
    )
    set_property(TARGET naja-schematic APPEND PROPERTY
      LINK_DEPENDS ${CMAKE_SOURCE_DIR}/src/wasm_files_pre.js)
  endif()

  # Default: a full page (naja-schematic.html + .js + .wasm) for emrun.
  # NAJA_SCHEMATIC_WASM_MODULE: one self-contained naja-schematic.js (wasm
  # inlined) defining a createNajaSchematic({canvas, ...}) factory, so a host
  # page can embed one viewer per canvas -- what the naja_schematic Python
  # package ships (its index.html and Jupyter widget both load it).
  option(NAJA_SCHEMATIC_WASM_MODULE
    "Build the WASM viewer as an embeddable single-file JS module" OFF)
  if(NAJA_SCHEMATIC_WASM_MODULE)
    list(APPEND EM_LINK_FLAGS
      "-sMODULARIZE=1"
      "-sEXPORT_NAME=createNajaSchematic"
      "-sSINGLE_FILE=1"
      "-sENVIRONMENT=web"
    )
    set(NAJA_SCHEMATIC_WASM_SUFFIX ".js")
  else()
    list(APPEND EM_LINK_FLAGS "--shell-file=${CMAKE_SOURCE_DIR}/src/shell_minimal.html")
    set(NAJA_SCHEMATIC_WASM_SUFFIX ".html")
  endif()

  target_compile_options(naja-schematic PRIVATE ${EM_COMPILE_FLAGS})
  target_link_options(naja-schematic    PRIVATE ${EM_LINK_FLAGS})
  set_target_properties(naja-schematic  PROPERTIES SUFFIX ${NAJA_SCHEMATIC_WASM_SUFFIX})
  target_compile_definitions(naja-schematic PRIVATE
    NAJA_SCHEMATIC_GIT_HASH="${NAJA_SCHEMATIC_GIT_HASH}"
    NAJA_SCHEMATIC_VERSION_STRING="${NAJA_SCHEMATIC_VERSION}"
  )

# ============================================================
# Target 2: naja-schematic-standalone — Native desktop app
# ============================================================
else()
  message(STATUS "Building native standalone target: naja-schematic-standalone")

  # ---- naja SNL ----
  # Disable naja sub-features we don't need
  set(BUILD_NAJA_PYTHON  OFF CACHE BOOL "" FORCE)
  set(BUILD_BENCHMARKS   OFF CACHE BOOL "" FORCE)
  set(ENABLE_SANITIZERS  OFF CACHE BOOL "" FORCE)
  set(CODE_COVERAGE      OFF CACHE BOOL "" FORCE)
  add_subdirectory(thirdparty/naja)

  find_package(SDL2 REQUIRED)
  find_package(OpenGL REQUIRED)

  if(APPLE)
    set(PLATFORM_FILE_DIALOG_SOURCE src/NativeFileDialog.mm)
    set(PLATFORM_FILE_DIALOG_LIBS "-framework Cocoa")
  else()
    set(PLATFORM_FILE_DIALOG_SOURCE src/NativeFileDialogLinux.cpp)
    set(PLATFORM_FILE_DIALOG_LIBS "")
  endif()

  add_executable(naja-schematic-standalone
    ${CORE_SOURCES}
    src/LocalSNLProvider.cpp
    src/DirectionInference.cpp
    src/DesignLoader.cpp
    src/HeadlessView.cpp
    src/HeadlessExport.cpp
    src/DemoRecorder.cpp
    src/DesignArguments.cpp
    ${PLATFORM_FILE_DIALOG_SOURCE}
    src/main_native.cpp
  )

  target_include_directories(naja-schematic-standalone PRIVATE ${SDL2_INCLUDE_DIRS})
  target_link_libraries(naja-schematic-standalone PRIVATE
    ${SDL2_LIBRARIES}
    OpenGL::GL
    naja_nl
    naja_snl_verilog
    naja_snl_liberty
    naja_snl_systemverilog
    naja_snl_vhdl
    naja_nl_dump
    ${PLATFORM_FILE_DIALOG_LIBS}
  )

  target_compile_definitions(naja-schematic-standalone PRIVATE
    NAJA_SCHEMATIC_GIT_HASH="${NAJA_SCHEMATIC_GIT_HASH}"
    NAJA_SCHEMATIC_VERSION_STRING="${NAJA_SCHEMATIC_VERSION}"
  )

  # Enable compile_commands.json for clangd / VS Code IntelliSense
  set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

  # ---- install ----
  include(GNUInstallDirs)
  file(RELATIVE_PATH NAJA_SCHEMATIC_BIN_TO_LIB
    ${CMAKE_INSTALL_FULL_BINDIR} ${CMAKE_INSTALL_FULL_LIBDIR})
  if(APPLE)
    set(NAJA_SCHEMATIC_RPATH_ORIGIN "@loader_path")
  else()
    set(NAJA_SCHEMATIC_RPATH_ORIGIN "$ORIGIN")
  endif()
  set_target_properties(naja-schematic-standalone PROPERTIES
    INSTALL_RPATH "${NAJA_SCHEMATIC_RPATH_ORIGIN}/${NAJA_SCHEMATIC_BIN_TO_LIB}")
  install(TARGETS naja-schematic-standalone
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

# ============================================================
# Target 3: naja-schematic-tests — GUI-independent unit tests
# ============================================================
# Native only: exercises the logic layer (JSON parsing, DiagnosisStore,
# SourceStore, NetlistTree structure, SchematicLayout geometry) without SDL/OpenGL/naja. Links only
# ImGui's core (imgui.cpp/imgui_draw.cpp/imgui_tables.cpp/imgui_widgets.cpp),
# not the SDL2/OpenGL3 backends: tests that do run UI code (e.g.
# EquipotentialViewTest) drive a headless ImGui context with simulated input
# and never need anything actually drawn to a screen.
if(NOT EMSCRIPTEN_BUILD)
  option(NAJA_SCHEMATIC_BUILD_TESTS "Build naja-schematic-tests" ON)
  if(NAJA_SCHEMATIC_BUILD_TESTS)
    # naja (added above) already vendors its own googletest copy
    # (thirdparty/naja/thirdparty/googletest, EXCLUDE_FROM_ALL) and defines
    # gtest/gtest_main targets from it. Only add ours if those aren't
    # already present, since CMake target names must be unique build-wide.
    if(NOT TARGET gtest_main)
      set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
      set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
      add_subdirectory(thirdparty/googletest)
    endif()

    file(GLOB NAJA_SCHEMATIC_TEST_SOURCES tests/*.cpp)

    add_executable(naja-schematic-tests
      src/Console.cpp
      src/DesignArguments.cpp
      src/AppFont.cpp
      src/UiScale.cpp
      src/Theme.cpp
      src/Types.cpp
      src/GUIData.cpp
      src/AppMessages.cpp
      src/SourceView.cpp
      src/NetlistTree.cpp
      src/DiagnosisStore.cpp
      src/SourceStore.cpp
      src/PropertiesStore.cpp
      src/SelectionStore.cpp
  src/SearchStore.cpp
      src/TraceStore.cpp
      src/ShowNetStore.cpp
      src/StyleStore.cpp
      src/TimingStore.cpp
      src/TimingView.cpp
      src/SignalValueStore.cpp
      src/ReviewStore.cpp
      src/ReviewView.cpp
      src/LogView.cpp
      src/SearchView.cpp
      src/GenerationProvider.cpp
      src/SchematicLayout.cpp
      src/ExpressionGroups.cpp
      src/SchematicInteraction.cpp
      src/EquipotentialView.cpp
      src/EquipotentialTree.cpp
      src/EquipotentialTreeView.cpp
      src/SchematicView.cpp
      src/SvgPainter.cpp
      src/RasterPainter.cpp
      src/PngWriter.cpp
      src/ViewOptions.cpp
  src/RasterPainter.cpp
  src/PngWriter.cpp
  src/ViewOptions.cpp
      src/VerilogLanguage.cpp
      ${IMGUI_DIR}/imgui.cpp
      ${IMGUI_DIR}/imgui_draw.cpp
      ${IMGUI_DIR}/imgui_tables.cpp
      ${IMGUI_DIR}/imgui_widgets.cpp
      ${CMAKE_SOURCE_DIR}/thirdparty/ImGuiColorTextEdit/TextEditor.cpp
      ${NAJA_SCHEMATIC_TEST_SOURCES}
    )
    target_link_libraries(naja-schematic-tests PRIVATE gtest_main)
    target_compile_definitions(naja-schematic-tests PRIVATE
      NAJA_SCHEMATIC_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
    )

    # LocalSNLProvider against the wire-protocol cases shared with the
    # Python backend (tests/data/anonymous_protocol_cases.json, also run by
    # python/tests/test_anonymous_instances.py). Its own executable: unlike
    # the tests above, it links naja.
    add_executable(naja-schematic-provider-tests
      src/Console.cpp
      src/Types.cpp
      src/LocalSNLProvider.cpp
      src/DirectionInference.cpp
      src/DesignLoader.cpp
      tests/provider/LocalSNLProviderProtocolTest.cpp
      tests/provider/DesignLoaderTest.cpp
    )
    target_link_libraries(naja-schematic-provider-tests PRIVATE
      gtest_main
      naja_nl
      naja_snl_verilog
      naja_snl_liberty
      naja_snl_systemverilog
      naja_snl_vhdl
      naja_nl_dump
    )
    target_compile_definitions(naja-schematic-provider-tests PRIVATE
      NAJA_SCHEMATIC_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
      NAJA_SCHEMATIC_VERSION_STRING="${NAJA_SCHEMATIC_VERSION}"
    )

    # Line coverage of the test executables only (not naja, which is built
    # as a subdirectory): .gcda files land next to the objects after ctest,
    # read with gcovr (see .github/workflows/coverage.yml).
    option(NAJA_SCHEMATIC_COVERAGE "Instrument the tests for coverage (gcc/clang --coverage)" OFF)
    if(NAJA_SCHEMATIC_COVERAGE)
      foreach(t naja-schematic-tests naja-schematic-provider-tests)
        # Atomic counters: the tests run code on several threads (Console,
        # DesignLoader), and racing non-atomic updates leave negative
        # branch counts that gcovr refuses to parse.
        target_compile_options(${t} PRIVATE --coverage -fprofile-update=atomic -O0 -g)
        target_link_options(${t} PRIVATE --coverage)
      endforeach()
    endif()

    enable_testing()
    include(GoogleTest)
    gtest_discover_tests(naja-schematic-tests)
    gtest_discover_tests(naja-schematic-provider-tests)
  endif()
endif()

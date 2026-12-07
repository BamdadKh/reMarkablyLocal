cmake_minimum_required(VERSION 3.21)
project(reMarkablyLocal VERSION 3.29.0 LANGUAGES CXX)

if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/reference/metaobjects.json)
    message(FATAL_ERROR "reMarkable files are missing: run  node desktop-app/tools/setup.js  first (see README.md)")
endif()

# Reconstruction of the reMarkable desktop app 3.29.0 (Qt 6.10.3):
#  - resources/  : every file embedded in the original exe's Qt resources (QML, JS,
#                  icons, fonts, templates, translations), byte-identical, served at
#                  the same qrc:/ paths.
#  - src/stubs/  : C++ backend interface generated from the recovered moc metadata.
#  - src/backend/: hand-written replacements for stubs (cloud-free implementations).

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 6.10 REQUIRED COMPONENTS Core Gui Widgets Qml Quick QuickControls2 Svg Network Pdf Xml CorePrivate WebSockets)

qt_standard_project_setup(REQUIRES 6.10)

# Classes that have a real implementation in src/backend and must not be stubbed
# (comma-separated, fully qualified as in reference/metaobjects.json).
set(RM_STUB_EXCLUDE "Authentication,xofm::libs::user::UserInfo,PlatformHelpers,PlatformApp,ark::controls::ArkImageDataProvider,Entry,Document,Collection,QmlEntryWrapper,QmlDocumentWrapper,QmlCollectionWrapper,LibraryView,LibraryNavigator,LibrarySearch,xofm::libs::library::qml::LibraryFacade,xofm::libs::library::DocumentSelection,xofm::libs::library::LibraryController,xofm::libs::library::DocumentImporter,ThumbnailProvider,Settings,SettingsBase,xofm::libs::syncinterface::DocumentSyncInterface,xofm::libs::syncinterface::Checker,SceneView,SceneTileManager,SceneController,xofm::libs::library::DocumentController,xofm::libs::sceneview::SceneLayersModel,LinkProviderWrapper,DocumentCover,Clipboard,SceneLinkHandler,SelectionImage,Recognizer,RecognitionJob,DocumentSearchController,PageSearchResultOverlayItem,HandwritingLanguageModel,screenshare::ClientFacade,screenshare::Painter,xofm::libs::recovery::DeviceRecovery,PageSelection,xofm::libs::localization::LanguageSettings")

find_program(NODE_EXECUTABLE node REQUIRED)
set(STUB_DIR ${CMAKE_CURRENT_BINARY_DIR}/stubs)
set(METAOBJECTS ${CMAKE_CURRENT_SOURCE_DIR}/reference/metaobjects.json)
add_custom_command(
    OUTPUT ${STUB_DIR}/stubs.h ${STUB_DIR}/stubs_register.cpp
    COMMAND ${CMAKE_COMMAND} -E env "RM_STUB_EXCLUDE=${RM_STUB_EXCLUDE}"
            ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_stubs.js ${METAOBJECTS} ${STUB_DIR}
    DEPENDS ${METAOBJECTS} ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_stubs.js ${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt
    COMMENT "Generating backend stubs from recovered moc metadata")

file(GLOB BACKEND_SOURCES CONFIGURE_DEPENDS src/backend/*.cpp src/backend/*.h)

qt_add_executable(reMarkablyLocal WIN32
    src/main.cpp
    src/stubs/rmstub.h
    src/stubs/rmstub.cpp
    ${STUB_DIR}/stubs.h
    ${STUB_DIR}/stubs_register.cpp
    ${BACKEND_SOURCES}
)
# optional window icon: put your own app.ico next to this file
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/app.ico)
    target_sources(reMarkablyLocal PRIVATE app.rc)
endif()
target_include_directories(reMarkablyLocal PRIVATE src src/stubs src/backend ${STUB_DIR})

# All original resources at their original qrc:/ paths.
file(GLOB_RECURSE RM_RESOURCE_FILES RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}/resources
     CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/resources/*)
set(RM_RESOURCE_ABS "")
foreach(f IN LISTS RM_RESOURCE_FILES)
    list(APPEND RM_RESOURCE_ABS ${CMAKE_CURRENT_SOURCE_DIR}/resources/${f})
endforeach()
# The one change to the original interface: it refuses to paste PDF pages into another document, which
# our backend can do. A patched copy is built in its place; resources/ itself stays as extracted.
set(RM_PATCHED qml/client/desktop/document/PageOverview.qml)
set(RM_ANCHOR "readonly property bool movingPDFPages: {")
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/resources/${RM_PATCHED} RM_QML)
string(FIND "${RM_QML}" "${RM_ANCHOR}" RM_AT)
if(RM_AT EQUAL -1)
    message(FATAL_ERROR "${RM_PATCHED} changed: the PDF paste patch no longer applies")
endif()
string(REPLACE "${RM_ANCHOR}"
       "readonly property bool movingPDFPages: false
    readonly property bool unusedMovingPDFPages: {"
       RM_QML "${RM_QML}")
file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/patched/${RM_PATCHED} CONTENT "@RM_QML@" @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/resources/${RM_PATCHED})
list(REMOVE_ITEM RM_RESOURCE_ABS ${CMAKE_CURRENT_SOURCE_DIR}/resources/${RM_PATCHED})
list(APPEND RM_RESOURCE_ABS ${CMAKE_CURRENT_BINARY_DIR}/patched/${RM_PATCHED})
set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/patched/${RM_PATCHED}
                            PROPERTIES QT_RESOURCE_ALIAS ${RM_PATCHED})
qt_add_resources(reMarkablyLocal original_resources
    PREFIX "/"
    BASE ${CMAKE_CURRENT_SOURCE_DIR}/resources
    FILES ${RM_RESOURCE_ABS}
    BIG_RESOURCES)

target_link_libraries(reMarkablyLocal PRIVATE
    Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::Svg Qt6::Network Qt6::Pdf Qt6::Xml Qt6::CorePrivate Qt6::WebSockets
    z) # screen share frames (static, from the MinGW toolchain)

# Deploy Qt runtime next to the exe so it runs standalone.
qt_generate_deploy_qml_app_script(
    TARGET reMarkablyLocal
    OUTPUT_SCRIPT deploy_script
    NO_TRANSLATIONS)
install(TARGETS reMarkablyLocal RUNTIME DESTINATION .)
install(SCRIPT ${deploy_script})

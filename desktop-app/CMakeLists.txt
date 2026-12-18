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
# Our changes to the original interface. resources/ stays as extracted: a patched copy of each file is built in
# its place, and configuring fails if the text a change hangs on is gone. (No semicolons in the new text.)
macro(rm_patch_open file)
    set(RM_PATCHED ${file})
    file(READ ${CMAKE_CURRENT_SOURCE_DIR}/resources/${RM_PATCHED} RM_QML)
endmacro()
macro(rm_patch_replace anchor text)
    string(FIND "${RM_QML}" "${anchor}" RM_AT)
    if(RM_AT EQUAL -1)
        message(FATAL_ERROR "${RM_PATCHED} changed: the patch at '${anchor}' no longer applies")
    endif()
    string(REPLACE "${anchor}" "${text}" RM_QML "${RM_QML}")
endmacro()
macro(rm_patch_close)
    file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/patched/${RM_PATCHED} CONTENT "@RM_QML@" @ONLY)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/resources/${RM_PATCHED})
    list(REMOVE_ITEM RM_RESOURCE_ABS ${CMAKE_CURRENT_SOURCE_DIR}/resources/${RM_PATCHED})
    list(APPEND RM_RESOURCE_ABS ${CMAKE_CURRENT_BINARY_DIR}/patched/${RM_PATCHED})
    set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/patched/${RM_PATCHED}
                                PROPERTIES QT_RESOURCE_ALIAS ${RM_PATCHED})
endmacro()

# The original refuses to paste PDF pages into another document, which our backend can do.
rm_patch_open(qml/client/desktop/document/PageOverview.qml)
rm_patch_replace("readonly property bool movingPDFPages: {"
"readonly property bool movingPDFPages: false
    readonly property bool unusedMovingPDFPages: {")
rm_patch_close()

# Version history (our own, src/qml/): a button in the open document and an entry in its context menu.
rm_patch_open(qml/client/desktop/navigator/ContextMenu.qml)
rm_patch_replace("action: actions.renameAction"
"action: actions.renameAction
    }

    MenuItem {
        text: qsTr(\"Version history\")
        visible: VersionHistory.available && window.selection.size === 1 && !window.selection.includesFolders && !actions.isTrash
        onTriggered: window.openVersionHistory(window.selection.ids[0])")
rm_patch_close()

rm_patch_open(qml/main.qml)
rm_patch_replace("active: !exportDialog.visible &&" "active: !documentView.historyOpen && !exportDialog.visible &&")
rm_patch_replace("    function openDocumentInWindow(document) {"
"    function openVersionHistory(id) {
        const document = Library.entryForId(id)
        requestOpenDocument(document, function() {
            documentView.open(document)
            documentView.openHistory()
        })
    }

    function openDocumentInWindow(document) {")
rm_patch_close()

rm_patch_open(qml/client/desktop/document/DocumentView.qml)
rm_patch_replace("import xofm.libs.library"
"import xofm.libs.library
import \"qrc:/qml/rml\"")
rm_patch_replace("    property bool showClose: true"
"    property bool showClose: true
    property alias historyOpen: versionHistory.visible
    property alias versionHistoryView: versionHistory

    function openHistory() {
        PenTool.active = false
        exitEditMode()
        layersFoldout.visible = false
        versionHistory.open(document.id, documentViewport.currentPage)
    }")
rm_patch_replace("            id: pageOverviewButton"
"            id: penButton
            iconSource: \"qrc:/qml/rml/icons/pen.svg\"
            visible: !_searchResultsHeader.visible
            onClicked: {
                if (!PenTool.active)
                    exitEditMode()
                PenTool.active = !PenTool.active
            }
            RMToolTip {
               active: true
               text: PenTool.active ? qsTr(\"Put the pen away\") : qsTr(\"Pen\")
            }
        }

        ArkControls.NavigationBar.Button {
            id: historyButton
            iconSource: \"qrc:/ark/icons/clock\"
            visible: !_searchResultsHeader.visible && VersionHistory.available
            onClicked: openHistory()
            RMToolTip {
               active: true
               text: qsTr(\"Version history\")
            }
        }

        ArkControls.NavigationBar.Button {
            id: pageOverviewButton")
rm_patch_replace("    Timer { id: scrollBarTimer"
"    VersionHistoryView {
        id: versionHistory
        z: 10
        onClosed: documentViewport.forceActiveFocus()
    }

    PenToolbar {
        id: penToolbar
        z: 9
        anchors.left: parent.left
        anchors.leftMargin: 24 * Values.scale
        anchors.verticalCenter: parent.verticalCenter
    }

    onDocumentChanged: versionHistory.close()

    Timer { id: scrollBarTimer")
rm_patch_close()

# While the pen draws with the mouse, a crosshair over the page instead of the text cursor.
rm_patch_open(qml/client/desktop/document/DocumentViewport.qml)
rm_patch_replace("            const bounds = outsidePageBounds.bounds;
            if (link.valid) {"
"            const bounds = outsidePageBounds.bounds;
            if (PenTool.active && PenTool.mouseDraws && document && pageBoundsContainsPos(mouse.x, mouse.y)) {
                cursorShape = Qt.CrossCursor;
            } else if (link.valid) {")
rm_patch_close()

# Automatic updates from your own server (src/backend/appupdater.cpp): a switch in the Account menu.
rm_patch_open(qml/client/desktop/DesktopMenuBar.qml)
rm_patch_replace("action: actions.signOutAction"
"action: actions.signOutAction
        }
        MenuSeparator {
            visible: AppUpdater.available
        }
        MenuItem {
            text: AppUpdater.enabled ? qsTr(\"Turn off automatic updates\") : qsTr(\"Turn on automatic updates\")
            visible: AppUpdater.available
            onTriggered: AppUpdater.enabled = !AppUpdater.enabled
        }
        MenuItem {
            text: qsTr(\"Update ready, restart to finish\")
            visible: AppUpdater.ready
            enabled: false")
rm_patch_close()

# Our own interface parts and icons, at qrc:/qml/rml/.
set(RM_OWN_QML src/qml/VersionHistoryView.qml src/qml/PenToolbar.qml)
file(GLOB RM_OWN_ICONS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/qml/icons/*.svg)
foreach(f IN LISTS RM_OWN_QML RM_OWN_ICONS)
    get_filename_component(abs ${f} ABSOLUTE BASE_DIR ${CMAKE_CURRENT_SOURCE_DIR})
    file(RELATIVE_PATH rel ${CMAKE_CURRENT_SOURCE_DIR}/src/qml ${abs})
    set_source_files_properties(${f} PROPERTIES QT_RESOURCE_ALIAS qml/rml/${rel})
endforeach()
qt_add_resources(reMarkablyLocal our_qml PREFIX "/" FILES ${RM_OWN_QML} ${RM_OWN_ICONS})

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

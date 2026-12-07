// Version history of the open document (our own addition): the page as it was, in place, with the
// versions listed beside it. Made of the app's own bar, buttons, colours and page switcher, so that it
// looks like part of the document view it covers.
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import com.remarkable
import common
import client
import client.controls
import client.elements
import ark.controls as ArkControls
import ark.tokens as ArkTokens

FocusScope {
    id: root

    anchors.fill: parent
    visible: false

    readonly property var history: VersionHistory // also for tests
    readonly property string current: VersionHistory.versions.length ? VersionHistory.versions[0].generation : ""
    readonly property bool earlier: VersionHistory.selected.length > 0 && VersionHistory.selected !== current
    property bool restoring: false
    // only a wait worth noticing dims the page: most versions are there at once
    property bool slow: false
    readonly property bool waiting: VersionHistory.previewBusy || VersionHistory.busy
    onWaitingChanged: if (!waiting) slow = false

    Timer {
        interval: 400
        running: root.visible && root.waiting
        onTriggered: root.slow = true
    }

    signal closed

    function open(documentId, page) {
        restoring = false;
        visible = true;
        forceActiveFocus();
        VersionHistory.load(documentId, page);
    }

    function close() {
        if (!visible)
            return;
        visible = false;
        closed();
    }

    function restore(copy) {
        restoring = true;
        VersionHistory.restore(VersionHistory.selected, copy);
    }

    function when(created) {
        return Qt.formatDateTime(new Date(created), "d MMM yyyy, HH:mm");
    }

    function selectedTitle() {
        for (const version of VersionHistory.versions) {
            if (version.generation === VersionHistory.selected)
                return version.generation === current ? qsTr("Current version") : when(version.created);
        }
        return qsTr("Version history");
    }

    Keys.onEscapePressed: close()
    Keys.onLeftPressed: VersionHistory.showPage(VersionHistory.page - 1)
    Keys.onRightPressed: VersionHistory.showPage(VersionHistory.page + 1)

    Connections {
        target: VersionHistory
        function onRestored() {
            if (root.restoring) {
                root.restoring = false;
                root.close();
            }
        }
    }

    Rectangle {
        anchors.fill: parent
        color: Colors.light

        MouseArea { // nothing underneath can be touched
            anchors.fill: parent
            acceptedButtons: Qt.AllButtons
            onWheel: (wheel) => wheel.accepted = true
        }
    }

    ArkControls.NavigationBar {
        id: header
        type: ArkTokens.NavigationBar.primary
        width: parent.width
        antialiasing: true
        title: root.selectedTitle()

        ArkControls.NavigationBar.Button {
            iconSource: "qrc:/ark/icons/chevron_left"
            text: qsTr("Back")
            onClicked: root.close()
        }

        Item {
            Layout.fillWidth: true
        }

        ArkControls.Button {
            type: ArkTokens.Button.tertiary
            text: qsTr("Restore as copy")
            visible: root.earlier
            enabled: !VersionHistory.busy
            onClicked: root.restore(true)
        }

        ArkControls.Button {
            type: ArkTokens.Button.primary
            text: qsTr("Restore")
            visible: root.earlier
            enabled: !VersionHistory.busy
            onClicked: root.restore(false)
        }
    }

    Item {
        id: pageArea
        anchors.top: header.bottom
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: panel.left

        Image {
            id: pageImage
            anchors.fill: parent
            anchors.margins: 48 * Values.scale
            source: VersionHistory.preview
            fillMode: Image.PreserveAspectFit
            mipmap: true
            cache: false
            opacity: root.slow && VersionHistory.previewBusy ? 0.4 : 1
        }

        Rectangle { // the edge of the paper
            anchors.centerIn: pageImage
            width: pageImage.paintedWidth
            height: pageImage.paintedHeight
            visible: pageImage.status === Image.Ready
            color: "transparent"
            border.color: Colors.gray3
        }

        LoadingIndicator {
            running: root.visible && root.slow
            anchors.centerIn: parent
            size: Values.scale * 180
        }

        // the same page switcher as in the document view
        Rectangle {
            anchors.bottom: parent.bottom
            anchors.left: parent.left
            anchors.margins: 48 * Values.scale
            visible: VersionHistory.pageCount > 0
            width: pageRow.width + Values.contentMargin
            height: 88 * Values.scale
            radius: Values.rectangleRadius
            color: Colors.light
            border.color: Colors.gray3

            Row {
                id: pageRow
                height: parent.height
                spacing: Values.contentMargin

                RMIconButton {
                    width: 80 * Values.scale
                    height: parent.height
                    enabled: VersionHistory.page > 0
                    iconSource: "qrc:/ark/icons/chevron_left"
                    iconSize: Values.iconSizeSidebarMenu
                    onClicked: VersionHistory.showPage(VersionHistory.page - 1)
                }

                RMIconButton {
                    width: 80 * Values.scale
                    height: parent.height
                    enabled: VersionHistory.page < VersionHistory.pageCount - 1
                    iconSource: "qrc:/ark/icons/angle_right"
                    iconSize: Values.iconSizeSidebarMenu
                    onClicked: VersionHistory.showPage(VersionHistory.page + 1)
                }

                StyledText {
                    height: parent.height
                    text: qsTr("Page %1 of %2").arg(VersionHistory.page + 1).arg(VersionHistory.pageCount)
                }
            }
        }
    }

    Rectangle {
        id: panel
        anchors.top: header.bottom
        anchors.bottom: parent.bottom
        anchors.right: parent.right
        width: 560 * Values.scale
        color: Colors.light

        Rectangle {
            width: 1
            height: parent.height
            color: Colors.gray3
        }

        StyledText {
            id: panelTitle
            x: Values.contentMargin * 2
            y: Values.contentMargin
            text: qsTr("Version history")
            font.bold: true
        }

        StyledText {
            id: message
            anchors.top: panelTitle.bottom
            anchors.topMargin: visible ? Values.contentMargin : 0
            anchors.left: panelTitle.left
            anchors.right: parent.right
            anchors.rightMargin: Values.contentMargin
            height: visible ? implicitHeight : 0
            visible: text.length > 0
            wrapMode: Text.WordWrap
            textFormat: Text.PlainText
            color: Colors.gray2
            font.pixelSize: Values.fontSizeMedium
            text: VersionHistory.error.length ? VersionHistory.error
                : !VersionHistory.busy && VersionHistory.versions.length === 1 ? qsTr("There are no earlier versions yet.") : ""
        }

        ListView {
            id: list
            anchors.top: message.bottom
            anchors.topMargin: Values.contentMargin
            anchors.bottom: parent.bottom
            anchors.left: parent.left
            anchors.leftMargin: 1
            anchors.right: parent.right
            clip: true
            model: VersionHistory.versions
            ScrollBar.vertical: ScrollBar { }

            delegate: Rectangle {
                id: row
                required property var modelData
                required property int index
                readonly property bool chosen: VersionHistory.selected === modelData.generation

                width: list.width
                height: lines.height + Values.contentMargin * 2
                color: chosen ? Colors.gray3 : mouse.containsMouse ? Colors.gray4 : "transparent"

                Column {
                    id: lines
                    anchors.verticalCenter: parent.verticalCenter
                    x: Values.contentMargin * 2
                    width: parent.width - x - Values.contentMargin

                    StyledText {
                        width: parent.width
                        text: root.when(row.modelData.created)
                        font.bold: row.chosen
                    }

                    StyledText {
                        width: parent.width
                        visible: row.index === 0
                        text: qsTr("Current version")
                        color: Colors.gray2
                        font.pixelSize: Values.fontSizeMedium
                    }

                    StyledText {
                        width: parent.width
                        text: row.modelData.changes + " · " + row.modelData.device
                        textFormat: Text.PlainText
                        wrapMode: Text.WordWrap
                        color: Colors.gray2
                        font.pixelSize: Values.fontSizeMedium
                    }
                }

                MouseArea {
                    id: mouse
                    anchors.fill: parent
                    hoverEnabled: true
                    enabled: !row.modelData.deleted
                    onClicked: {
                        root.forceActiveFocus();
                        VersionHistory.select(row.modelData.generation);
                    }
                }
            }
        }
    }
}

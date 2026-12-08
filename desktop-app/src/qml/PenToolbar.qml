// Pen tools of the document view (our own addition): a floating panel at the left edge of the page while the pen
// is out, in the app's own colours and buttons. Drawing itself happens in C++ (src/backend/pentool.cpp): this only
// chooses the tool, colour and size.
import QtQuick
import com.remarkable
import common
import client
import client.controls
import client.elements

Rectangle {
    id: root

    objectName: "rml:penToolbar" // the pen never draws through it (pentool.cpp)
    visible: PenTool.active
    // a short window gets a smaller panel rather than one that runs off the bottom
    scale: parent ? Math.min(1, (parent.height - 96 * Values.scale) / Math.max(1, implicitPanelHeight)) : 1
    transformOrigin: Item.Left
    width: column.width + 2 * padding
    height: implicitPanelHeight
    readonly property real implicitPanelHeight: column.height + 2 * padding
    radius: Values.rectangleRadius
    color: Colors.light
    border.color: Colors.gray3

    readonly property real padding: 12 * Values.scale
    readonly property real button: 72 * Values.scale
    readonly property bool highlighter: PenTool.tool === PenTool.Highlighter

    readonly property var tools: [
        { tool: PenTool.Ballpoint, icon: "ballpoint", name: qsTr("Ballpoint") },
        { tool: PenTool.Fineliner, icon: "fineliner", name: qsTr("Fineliner") },
        { tool: PenTool.Pencil, icon: "pencil", name: qsTr("Pencil") },
        { tool: PenTool.MechanicalPencil, icon: "mechanical", name: qsTr("Mechanical pencil") },
        { tool: PenTool.Marker, icon: "marker", name: qsTr("Marker") },
        { tool: PenTool.Calligraphy, icon: "calligraphy", name: qsTr("Calligraphy pen") },
        { tool: PenTool.Highlighter, icon: "highlighter", name: qsTr("Highlighter") },
        { tool: PenTool.Eraser, icon: "eraser", name: qsTr("Eraser") }
    ]
    // colour indexes of the .rm format, with the colours the page shows for them
    readonly property var penColors: [
        { index: 0, color: "#000000", name: qsTr("Black") },
        { index: 1, color: "#909090", name: qsTr("Gray") },
        { index: 2, color: "#ffffff", name: qsTr("White") },
        { index: 6, color: "#4e69c9", name: qsTr("Blue") },
        { index: 7, color: "#b33e39", name: qsTr("Red") }
    ]
    readonly property var highlighterColors: [
        { index: 3, color: "#ffed75", name: qsTr("Yellow") },
        { index: 4, color: "#acff85", name: qsTr("Green") },
        { index: 5, color: "#ff8fd6", name: qsTr("Pink") }
    ]

    // the panel itself takes the clicks that miss its buttons
    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.AllButtons
        onWheel: (wheel) => wheel.accepted = true
    }

    Column {
        id: column
        x: root.padding
        y: root.padding
        spacing: 6 * Values.scale

        Repeater {
            model: root.tools

            Item {
                width: root.button
                height: root.button

                Rectangle {
                    anchors.fill: parent
                    radius: Values.rectangleRadius
                    color: Colors.gray3
                    visible: PenTool.tool === modelData.tool
                }

                RMIconButton {
                    anchors.fill: parent
                    iconSource: "qrc:/qml/rml/icons/" + modelData.icon + ".svg"
                    iconSize: Values.iconSizeSidebarMenu
                    onClicked: PenTool.tool = modelData.tool
                }
            }
        }

        Rectangle { // separator
            width: root.button
            height: 1
            color: Colors.gray3
        }

        Repeater {
            model: PenTool.tool === PenTool.Eraser ? [] : (root.highlighter ? root.highlighterColors : root.penColors)

            Item {
                width: root.button
                height: 56 * Values.scale

                Rectangle {
                    anchors.centerIn: parent
                    width: 40 * Values.scale
                    height: width
                    radius: width / 2
                    color: modelData.color
                    border.color: PenTool.color === modelData.index ? "#000000" : Colors.gray3
                    border.width: PenTool.color === modelData.index ? 4 * Values.scale : 1
                }

                MouseArea {
                    anchors.fill: parent
                    onClicked: PenTool.color = modelData.index
                }
            }
        }

        Rectangle {
            width: root.button
            height: 1
            color: Colors.gray3
            visible: PenTool.tool !== PenTool.Eraser
        }

        Repeater {
            model: 3

            Item {
                width: root.button
                height: 56 * Values.scale

                Rectangle {
                    anchors.fill: parent
                    radius: Values.rectangleRadius
                    color: Colors.gray3
                    visible: PenTool.size === index
                }

                Rectangle {
                    anchors.centerIn: parent
                    width: (12 + index * 10) * Values.scale
                    height: width
                    radius: width / 2
                    color: PenTool.tool === PenTool.Eraser ? "transparent" : "#000000"
                    border.color: "#000000"
                    border.width: PenTool.tool === PenTool.Eraser ? 2 * Values.scale : 0
                }

                MouseArea {
                    anchors.fill: parent
                    onClicked: PenTool.size = index
                }
            }
        }

        Rectangle {
            width: root.button
            height: 1
            color: Colors.gray3
        }

        RMIconButton {
            width: root.button
            height: root.button
            iconSource: "qrc:/qml/rml/icons/close.svg"
            iconSize: Values.iconSizeSidebarMenu
            onClicked: PenTool.active = false
        }
    }
}

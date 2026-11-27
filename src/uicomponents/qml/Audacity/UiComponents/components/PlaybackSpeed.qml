/*
* Audacity: A Digital Audio Editor
*/
import QtQuick
import QtQuick.Layouts

import Muse.Ui
import Muse.UiComponents

import Audacity.UiComponents

import "internal"

Item {
    id: root

    property alias value: speedModel.value
    property alias minValue: speedModel.minValue
    property alias maxValue: speedModel.maxValue
    property alias navigation: view.navigation

    signal valueChangeRequested(var newValue)
    signal stepUpRequested
    signal stepDownRequested

    implicitWidth: view.implicitWidth
    implicitHeight: view.implicitHeight

    width: implicitWidth
    height: implicitHeight

    function editWholeValue() {
        speedModel.currentEditedFieldIndex = -1
        editorLoader.active = true
    }

    PlaybackSpeedModel {
        id: speedModel

        onValueChanged: {
            root.valueChangeRequested(value)
        }
    }

    NumericView {
        id: view

        anchors.fill: parent

        showMenu: false
        title: qsTrc("au/uicomponents", "Speed")
        accessibleName: qsTrc("au/uicomponents", "Playback speed") + " "

        model: speedModel

        onFieldDoubleClicked: {
            root.editWholeValue()
        }

        ColumnLayout {
            id: arrows

            Layout.preferredWidth: 16
            Layout.preferredHeight: view.height

            spacing: 1

            ArrowButton {
                id: upButton

                Layout.fillWidth: true
                Layout.fillHeight: true

                isDown: false
                bottomRightRadius: 0

                navigation.name: "PlaybackSpeedArrowUpButton"
                navigation.panel: view.navigation.panel
                navigation.row: view.navigation.row
                navigation.column: view.navigationColumnEnd + 1
                navigation.accessible.name: qsTrc("au/uicomponents", "Increase playback speed")

                onClicked: function (mouse) {
                    root.stepUpRequested()
                }
            }

            ArrowButton {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.alignment: Qt.AlignBottom

                isDown: true
                topRightRadius: 0

                navigation.name: "PlaybackSpeedArrowDownButton"
                navigation.panel: view.navigation.panel
                navigation.row: view.navigation.row
                navigation.column: upButton.navigation.column + 1
                navigation.accessible.name: qsTrc("au/uicomponents", "Decrease playback speed")

                onClicked: function (mouse) {
                    root.stepDownRequested()
                }
            }
        }
    }

    Loader {
        id: editorLoader

        anchors.left: parent.left
        anchors.leftMargin: view.fieldsX
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: view.editableFieldsWidth

        active: false

        sourceComponent: TextInputField {
            id: editor

            property bool discard: false
            property string editedText: currentText

            currentText: Math.round(speedModel.value).toString()

            maximumLength: 3
            textSidePadding: 0
            textHorizontalAlignment: Qt.AlignHCenter

            background.color: "#C3DCFD"
            background.border.width: 0
            background.radius: 0

            inputField.color: "#000000"
            inputField.font: Qt.font({
                family: ui.theme.tabBoldFont.family,
                pixelSize: ui.theme.tabBoldFont.pixelSize
            })

            validator: IntInputValidator {
                top: speedModel.maxValue
                bottom: 0
            }

            navigation.panel: view.navigation.panel
            navigation.row: view.navigation.row
            navigation.column: view.navigation.column
            navigation.accessible.name: qsTrc("au/uicomponents", "Playback speed")

            Component.onCompleted: {
                ensureActiveFocus()
            }

            onTextEdited: function (newTextValue) {
                editedText = newTextValue
            }

            onEscaped: {
                discard = true
            }

            onActiveFocusChanged: {
                if (activeFocus) {
                    Qt.callLater(function () {
                        inputField.deselect()
                        inputField.cursorPosition = inputField.length
                    })
                    return
                }

                const percent = parseInt(editedText)
                if (!discard && !isNaN(percent)) {
                    root.valueChangeRequested(Math.max(speedModel.minValue, Math.min(percent, speedModel.maxValue)))
                }

                Qt.callLater(function () {
                    editorLoader.active = false
                })
            }
        }
    }
}

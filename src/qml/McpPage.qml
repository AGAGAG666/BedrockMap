import BedrockMap 1.0
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "controls"

ScrollView {
    id: page
    clip: true
    contentWidth: availableWidth

    ColumnLayout {
        width: page.availableWidth
        spacing: Theme.gapMedium

        Text {
            Layout.fillWidth: true
            Layout.margins: Theme.gapLarge
            text: qsTr("Connect an MCP client on this device to BedrockMap using Streamable HTTP.")
            wrapMode: Text.Wrap
            color: Theme.text
            font.pixelSize: Theme.fontMedium
        }
        AppSwitch {
            Layout.fillWidth: true
            Layout.leftMargin: Theme.gapLarge
            Layout.rightMargin: Theme.gapLarge
            text: qsTr("Enable MCP server")
            enabled: App.mcp.supported
            checked: App.mcp.running
            onToggled: {
                if (checked) {
                    if (!App.mcp.start())
                        checked = App.mcp.running
                } else {
                    App.mcp.stop()
                }
            }
        }
        AppSwitch {
            Layout.fillWidth: true
            Layout.leftMargin: Theme.gapLarge
            Layout.rightMargin: Theme.gapLarge
            text: qsTr("Require Bearer authorization")
            enabled: App.mcp.supported
            checked: App.mcp.authorizationRequired
            onToggled: App.mcp.authorizationRequired = checked
        }
        AppTextField {
            id: customToken
            Layout.fillWidth: true
            Layout.leftMargin: Theme.gapLarge
            Layout.rightMargin: Theme.gapLarge
            visible: App.mcp.authorizationRequired
            placeholderText: qsTr("Custom Bearer token")
            echoMode: TextInput.Password
            inputMethodHints: Qt.ImhSensitiveData | Qt.ImhNoPredictiveText | Qt.ImhNoAutoUppercase
            onAccepted: if (text.length > 0 && App.mcp.setCustomToken(text)) clear()
        }
        Flow {
            Layout.fillWidth: true
            Layout.leftMargin: Theme.gapLarge
            Layout.rightMargin: Theme.gapLarge
            visible: App.mcp.authorizationRequired
            spacing: Theme.gapMedium

            AppButton {
                text: qsTr("Save token")
                enabled: customToken.text.length > 0
                onClicked: if (App.mcp.setCustomToken(customToken.text)) customToken.clear()
            }
            AppButton {
                text: qsTr("Use generated token")
                enabled: App.mcp.hasCustomToken
                onClicked: if (App.mcp.setCustomToken("")) customToken.clear()
            }
        }
        Text {
            Layout.fillWidth: true
            Layout.leftMargin: Theme.gapLarge
            Layout.rightMargin: Theme.gapLarge
            visible: App.mcp.authorizationRequired && App.mcp.hasCustomToken
            text: App.mcp.token.length > 0 ? qsTr("Custom token is set.")
                                          : qsTr("Custom token is set. Re-enter it to copy the authorization header.")
            wrapMode: Text.Wrap
            color: Theme.muted
            font.pixelSize: Theme.fontSmall
        }
        AppSwitch {
            Layout.fillWidth: true
            Layout.leftMargin: Theme.gapLarge
            Layout.rightMargin: Theme.gapLarge
            text: qsTr("Allow MCP writes")
            enabled: App.mcp.running
            checked: App.mcp.writeEnabled
            onToggled: App.mcp.writeEnabled = checked
        }
        Text {
            Layout.fillWidth: true
            Layout.leftMargin: Theme.gapLarge
            Layout.rightMargin: Theme.gapLarge
            text: qsTr("Write access lets the connected client edit, delete, export and save directly.")
            wrapMode: Text.Wrap
            color: Theme.muted
            font.pixelSize: Theme.fontSmall
        }
        Text {
            Layout.fillWidth: true
            Layout.margins: Theme.gapLarge
            visible: App.mcp.error.length > 0
            text: App.mcp.error
            wrapMode: Text.Wrap
            color: Theme.danger
            font.pixelSize: Theme.fontMedium
        }
        Text {
            Layout.fillWidth: true
            Layout.leftMargin: Theme.gapLarge
            Layout.rightMargin: Theme.gapLarge
            visible: App.mcp.running
            text: App.mcp.endpoint
            wrapMode: Text.WrapAnywhere
            color: Theme.text
            font.pixelSize: Theme.fontMedium
        }
        AppButton {
            Layout.leftMargin: Theme.gapLarge
            visible: App.mcp.running
            text: qsTr("Copy endpoint")
            onClicked: App.logs.copyText(App.mcp.endpoint)
        }
        AppButton {
            Layout.leftMargin: Theme.gapLarge
            Layout.bottomMargin: Theme.gapLarge
            visible: App.mcp.running && App.mcp.authorizationRequired && App.mcp.token.length > 0
            text: qsTr("Copy Authorization header")
            onClicked: App.logs.copyText("Authorization: Bearer " + App.mcp.token)
        }
    }
}

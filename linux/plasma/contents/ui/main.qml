import QtQuick
import QtMultimedia
import org.kde.plasma.plasmoid

WallpaperItem {
    id: root

    Rectangle {
        anchors.fill: parent
        color: "#121925"
    }

    VideoOutput {
        id: output
        anchors.fill: parent
        fillMode: root.configuration.Fit === "fit" ? VideoOutput.PreserveAspectFit
                                                  : VideoOutput.PreserveAspectCrop
    }

    MediaPlayer {
        id: player
        source: root.configuration.Video || ""
        videoOutput: output
        loops: MediaPlayer.Infinite
        onSourceChanged: if (source.toString()) play()
        Component.onCompleted: if (source.toString()) play()
    }

    Text {
        anchors.centerIn: parent
        color: "#f7f5f1"
        visible: !root.configuration.Video || player.error !== MediaPlayer.NoError
        text: player.errorString || "Choose a video in Nocturne"
    }
}

import QtQuick 2.0;
import calamares.slideshow 1.0;

Presentation {
    id: presentation
    Timer { interval: 9000; running: true; repeat: true; onTriggered: presentation.goToNextSlide() }
    Slide {
        Image { anchors.fill: parent; fillMode: Image.PreserveAspectCrop; source: "welcome.png" }
        Text { anchors.centerIn: parent; text: "Installing the slop.\nZero mistakes."; font.pixelSize: 34; font.bold: true;
               color: "white"; style: Text.Outline; styleColor: "#1b5e20"; horizontalAlignment: Text.AlignHCenter }
    }
    Slide {
        Image { anchors.fill: parent; fillMode: Image.PreserveAspectCrop; source: "welcome.png" }
        Text { anchors.centerIn: parent; text: "spm builds programs from source\ninto ~/.local/bin. No root, all slop."; font.pixelSize: 28;
               color: "white"; style: Text.Outline; styleColor: "#1b5e20"; horizontalAlignment: Text.AlignHCenter }
    }
    Slide {
        Image { anchors.fill: parent; fillMode: Image.PreserveAspectCrop; source: "welcome.png" }
        Text { anchors.centerIn: parent; text: "Cinnamon on top, Ubuntu 24.04 underneath,\nslop all the way through."; font.pixelSize: 28;
               color: "white"; style: Text.Outline; styleColor: "#1b5e20"; horizontalAlignment: Text.AlignHCenter }
    }
}

"""Prepare a loose UWP development package from one verified IPA."""
import hashlib
import json
from pathlib import Path
import plistlib
import shutil
import sys
import tempfile
from xml.etree import ElementTree as ET

import ipa

BUILD = ipa.ROOT / "build"
OBJ = BUILD / "uwp-obj"
UAP = "http://schemas.microsoft.com/appx/manifest/uap/windows10"
RESCAP = "http://schemas.microsoft.com/appx/manifest/foundation/windows10/restrictedcapabilities"


def manifest(identifier, title, publisher, version, locale):
    ET.register_namespace("uap", UAP)
    ET.register_namespace("rescap", RESCAP)
    package = ET.Element("Package", xmlns="http://schemas.microsoft.com/appx/manifest/foundation/windows10",
                         IgnorableNamespaces="uap rescap")
    ET.SubElement(package, "Identity", Name=identifier, Publisher=publisher,
                  ProcessorArchitecture="x64", Version=version)
    props = ET.SubElement(package, "Properties")
    ET.SubElement(props, "DisplayName").text = title
    ET.SubElement(props, "PublisherDisplayName").text = "iUWP"
    ET.SubElement(props, "Logo").text = "Logo50.png"
    deps = ET.SubElement(package, "Dependencies")
    ET.SubElement(deps, "TargetDeviceFamily", Name="Windows.Universal",
                  MinVersion="10.0.19041.0", MaxVersionTested="10.0.19045.0")
    ET.SubElement(ET.SubElement(package, "Resources"), "Resource", Language=locale)
    app = ET.SubElement(ET.SubElement(package, "Applications"), "Application",
                        Id="App", Executable="iUWP.exe", EntryPoint="iUWP.App")
    visual = ET.SubElement(app, f"{{{UAP}}}VisualElements", DisplayName=f"iUWP · {title}", Description=title,
                           BackgroundColor="#1550A0", Square150x150Logo="Logo150.png",
                           Square44x44Logo="Logo44.png")
    ET.SubElement(visual, f"{{{UAP}}}SplashScreen", Image="SplashScreen.png")
    ET.SubElement(ET.SubElement(package, "Capabilities"), f"{{{RESCAP}}}Capability", Name="codeGeneration")
    return ET.ElementTree(package)


def package(path, publisher, version, locale, *arguments):
    with tempfile.TemporaryDirectory(dir=OBJ) as temp:
        ipa.install(Path(temp), path)
        record = next(Path(temp).glob("*/current.json"))
        app = json.loads(record.read_text(encoding="utf-8"))
        bundle = record.parent / app["version"]
        info = plistlib.loads((bundle / "Info.plist").read_bytes())
        title = info.get("CFBundleDisplayName") or info.get("CFBundleName") or app["executable"]
        identity = "iUWP." + hashlib.sha256(app["identifier"].encode()).hexdigest()[:32]
        stage = Path(tempfile.mkdtemp(prefix=identity + "-", dir=BUILD))
        bundle.rename(stage / "Guest")
        (stage / "Executable.txt").write_text(app["executable"], encoding="utf-8")
        (stage / "BundleID.txt").write_text(app["identifier"], encoding="utf-8")
        if arguments:
            (stage / "Arguments.bin").write_bytes(b"".join(arg.encode("utf-8") + b"\0" for arg in arguments))
        manifest(identity, title, publisher, version, locale).write(
            stage / "AppxManifest.xml", encoding="utf-8", xml_declaration=True)
        shutil.copyfile(OBJ / "iUWP.exe", stage / "iUWP.exe")
        shutil.copyfile(BUILD / "unicorn.dll", stage / "unicorn.dll")
        (OBJ / "stage.txt").write_text(str(stage), encoding="utf-8")


if __name__ == "__main__":
    package(*sys.argv[1:])

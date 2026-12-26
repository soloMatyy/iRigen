[Setup]
AppId=ymMatyy.iRigen
AppName=iRigen
AppVersion={#AppVer}
AppPublisher=ymMatyy
DefaultDirName={autopf}\iRigen
DisableProgramGroupPage=yes
ArchitecturesAllowed=x64
ArchitecturesInstallIn64BitMode=x64
PrivilegesRequired=admin
OutputBaseFilename=iRigen-Setup
Compression=lzma2
SolidCompression=yes

[Tasks]
Name: autocheck; Description: "Check for updates when Windows starts"

[Files]
Source: "..\build\iRigen_artefacts\Release\VST3\iRigen.vst3\*"; DestDir: "{commoncf64}\VST3\iRigen.vst3"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "..\build\iRigenUpdater.exe"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\iRigen Updater"; Filename: "{app}\iRigenUpdater.exe"

[Registry]
Root: HKLM; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: string; ValueName: "iRigenUpdater"; ValueData: """{app}\iRigenUpdater.exe"" /silent"; Flags: uninsdeletevalue; Tasks: autocheck

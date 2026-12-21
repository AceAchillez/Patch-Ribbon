; Patch Ribbon Windows 11 x64 Installer (Inno Setup 6)
#define MyAppName "Patch Ribbon"
#define MyAppVersion "0.5.0"
#define MyAppPublisher "Patch Ribbon"
#define MyAppURL "https://github.com/AceAchillez/Patch-Ribbon"
#define MyAppExeName "PatchRibbon.exe"

#ifndef BuildDir
#define BuildDir "..\build\Release"
#endif

[Setup]
AppId={{8F6C3D52-64A2-48C0-9E2E-8A5432F23DB1}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppVerName={#MyAppName} {#MyAppVersion}
AppPublisher={#MyAppPublisher}
AppPublisherURL={#MyAppURL}
AppSupportURL={#MyAppURL}/issues
AppUpdatesURL={#MyAppURL}/releases
DefaultDirName={autopf}\{#MyAppName}
DefaultGroupName={#MyAppName}
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.22000
DisableProgramGroupPage=yes
OutputDir=..\build\release-pkg
OutputBaseFilename=PatchRibbon-{#MyAppVersion}-Windows-11-Installer
SetupIconFile=..\assets\patch-ribbon.ico
UninstallDisplayIcon={app}\{#MyAppExeName}
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern
CloseApplications=yes
RestartApplications=no

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"
#ifdef CableDriverDir
Name: "cableaddon"; Description: "Install optional Patch Ribbon Virtual Audio Cable driver (requires Administrator)"; GroupDescription: "Optional Add-ons:"; Flags: unchecked
#endif

[Files]
Source: "{#BuildDir}\PatchRibbon.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\Qt6*.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\msvcp140*.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\concrt140.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\vcruntime140*.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\platforms\*.dll"; DestDir: "{app}\platforms"; Flags: ignoreversion
Source: "{#BuildDir}\iconengines\*.dll"; DestDir: "{app}\iconengines"; Flags: ignoreversion
Source: "{#BuildDir}\styles\*.dll"; DestDir: "{app}\styles"; Flags: ignoreversion
Source: "{#BuildDir}\imageformats\*.dll"; DestDir: "{app}\imageformats"; Flags: ignoreversion
Source: "{#BuildDir}\patch-ribbon.exe"; DestDir: "{app}\cli"; Flags: ignoreversion
Source: "{#BuildDir}\patch-ribbon-cable.exe"; DestDir: "{app}\cli"; Flags: ignoreversion
Source: "{#BuildDir}\msvcp140*.dll"; DestDir: "{app}\cli"; Flags: ignoreversion
Source: "{#BuildDir}\concrt140.dll"; DestDir: "{app}\cli"; Flags: ignoreversion
Source: "{#BuildDir}\vcruntime140*.dll"; DestDir: "{app}\cli"; Flags: ignoreversion
#ifdef CableDriverDir
Source: "{#CableDriverDir}\*"; DestDir: "{app}\drivers\PatchRibbonCable"; Flags: ignoreversion recursesubdirs createallsubdirs
#endif
Source: "..\Patch-Ribbon-User-Manual.pdf"; DestDir: "{app}"; Flags: ignoreversion

Source: "..\licenses\*.txt"; DestDir: "{app}\licenses"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"
Name: "{autoprograms}\{#MyAppName} User Manual"; Filename: "{app}\Patch-Ribbon-User-Manual.pdf"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; Tasks: desktopicon

[Run]
#ifdef CableDriverDir
Filename: "{app}\cli\patch-ribbon-cable.exe"; Parameters: "install ""{app}\drivers\PatchRibbonCable"""; StatusMsg: "Installing optional Patch Ribbon Virtual Audio Cable driver..."; Verb: "runas"; Flags: shellexec runhidden waituntilterminated; Tasks: cableaddon
#endif
Filename: "{app}\{#MyAppExeName}"; Description: "{cm:LaunchProgram,{#StringChange(MyAppName, '&', '&&')}}"; Flags: nowait postinstall skipifsilent

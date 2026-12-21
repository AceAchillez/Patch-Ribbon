; Patch Ribbon Windows 11 x64 Installer (Inno Setup 6)
; MyAppName and MyAppId can be overridden with /D to build a throwaway installer
; that installs beside a real copy without touching it (see the release checks).
#ifndef MyAppName
  #define MyAppName "Patch Ribbon"
#endif
#ifndef MyAppId
  #define MyAppId "{{8F6C3D52-64A2-48C0-9E2E-8A5432F23DB1}"
#endif
; The name of the lock a running copy holds (src/window.cpp).
#ifndef RunningMutex
  #define RunningMutex "PatchRibbonSingleInstance"
#endif
; The version comes from the VERSION file at the repository root. Pass
; /DMyAppVersion=x.y.z to ISCC to override it.
#ifndef MyAppVersion
  #define VersionFile FileOpen(AddBackslash(SourcePath) + "..\VERSION")
  #define MyAppVersion Trim(FileRead(VersionFile))
  #expr FileClose(VersionFile)
  #undef VersionFile
#endif
#define MyAppPublisher "Patch Ribbon"
#define MyAppURL "https://github.com/AceAchillez/Patch-Ribbon"
#define MyAppExeName "PatchRibbon.exe"

#ifndef BuildDir
#define BuildDir "..\build\Release"
#endif

[Setup]
AppId={#MyAppId}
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
Source: "{#BuildDir}\Qt6Core.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\Qt6Gui.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\Qt6Widgets.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\Qt6Svg.dll"; DestDir: "{app}"; Flags: ignoreversion
; Only the runtime libraries the programs import. tests/package-check.cjs fails
; the release if this list and the import tables ever disagree.
Source: "{#BuildDir}\msvcp140.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\msvcp140_1.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\msvcp140_2.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\vcruntime140.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\vcruntime140_1.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\platforms\*.dll"; DestDir: "{app}\platforms"; Flags: ignoreversion
Source: "{#BuildDir}\iconengines\*.dll"; DestDir: "{app}\iconengines"; Flags: ignoreversion
Source: "{#BuildDir}\imageformats\qsvg.dll"; DestDir: "{app}\imageformats"; Flags: ignoreversion
; The command-line tools sit beside the app so they share its runtime libraries.
Source: "{#BuildDir}\patch-ribbon.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\patch-ribbon-cable.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\patch-ribbon-latency.exe"; DestDir: "{app}"; Flags: ignoreversion
#ifdef CableDriverDir
Source: "{#CableDriverDir}\*"; DestDir: "{app}\drivers\PatchRibbonCable"; Flags: ignoreversion recursesubdirs createallsubdirs
#endif
Source: "..\Patch-Ribbon-User-Manual.pdf"; DestDir: "{app}"; Flags: ignoreversion

Source: "..\licenses\*.txt"; DestDir: "{app}\licenses"; Flags: ignoreversion
Source: "..\LICENSE"; DestDir: "{app}"; DestName: "LICENSE.txt"; Flags: ignoreversion

; Files that 0.5.0 and earlier installed and this version no longer uses.
[InstallDelete]
Type: filesandordirs; Name: "{app}\cli"
Type: filesandordirs; Name: "{app}\styles"
Type: files; Name: "{app}\Qt6Network.dll"
Type: files; Name: "{app}\concrt140.dll"
Type: files; Name: "{app}\msvcp140_atomic_wait.dll"
Type: files; Name: "{app}\msvcp140_codecvt_ids.dll"
Type: files; Name: "{app}\imageformats\qgif.dll"
Type: files; Name: "{app}\imageformats\qico.dll"
Type: files; Name: "{app}\imageformats\qjpeg.dll"

[Icons]
Name: "{autoprograms}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"
Name: "{autoprograms}\{#MyAppName} User Manual"; Filename: "{app}\Patch-Ribbon-User-Manual.pdf"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; Tasks: desktopicon

[Run]
#ifdef CableDriverDir
Filename: "{app}\patch-ribbon-cable.exe"; Parameters: "install ""{app}\drivers\PatchRibbonCable"""; StatusMsg: "Installing optional Patch Ribbon Virtual Audio Cable driver..."; Verb: "runas"; Flags: shellexec runhidden waituntilterminated; Tasks: cableaddon
#endif
Filename: "{app}\{#MyAppExeName}"; Description: "{cm:LaunchProgram,{#StringChange(MyAppName, '&', '&&')}}"; Flags: nowait postinstall skipifsilent

[Code]
// Setup closes a running copy through the Restart Manager. The uninstaller has
// no such step, and removing the files under a running copy leaves it behind.
function InitializeUninstall(): Boolean;
begin
  Result := True;
  while CheckForMutexes('{#RunningMutex}') do
  begin
    if UninstallSilent or (MsgBox('Patch Ribbon is still running.' + #13#10 + #13#10 +
      'Right-click its icon in the system tray, choose Quit Patch Ribbon, then click OK.',
      mbError, MB_OKCANCEL) = IDCANCEL) then
    begin
      Result := False;
      Exit;
    end;
  end;
end;

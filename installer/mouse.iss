#ifndef AppVersion
  #define AppVersion "0.1.4"
#endif

#ifndef SourceDir
  #define SourceDir "..\dist\mouse-windows-x86_64"
#endif

[Setup]
AppId={{8F9E7D6C-5B4A-4321-9876-A005E0000001}
AppName=Mouse
AppVersion={#AppVersion}
AppPublisher=Mouse Contributors
DefaultDirName={autopf}\Mouse
DefaultGroupName=Mouse
UninstallDisplayIcon={app}\mouse-qt.exe
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
OutputDir=..\dist
OutputBaseFilename=mouse-{#AppVersion}-windows-x86_64-setup
ChangesEnvironment=yes

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked
Name: "addtopath"; Description: "Add Mouse CLI (mouse, mouse-mcp) to PATH"; GroupDescription: "CLI:"; Flags: checkedonce

[Files]
Source: "{#SourceDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\Mouse"; Filename: "{app}\mouse-qt.exe"
Name: "{group}\Uninstall Mouse"; Filename: "{uninstallexe}"
Name: "{autodesktop}\Mouse"; Filename: "{app}\mouse-qt.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\mouse-qt.exe"; Description: "Launch Mouse"; Flags: nowait postinstall skipifsilent
Filename: "{app}\mouse-qt.exe"; Flags: nowait skipifnotsilent; Check: RelaunchRequested

[Registry]
Root: HKA; Subkey: "Environment"; ValueType: expandsz; ValueName: "Path"; ValueData: "{olddata};{app}"; Tasks: addtopath; Check: NeedsAddPath(ExpandConstant('{app}'))

[Code]
function RelaunchRequested: Boolean;
var
  I: Integer;
begin
  for I := 1 to ParamCount do
  begin
    if (CompareText(ParamStr(I), '/RELAUNCH') = 0) or
       (CompareText(ParamStr(I), '/RESTARTAPPLICATIONS') = 0) then
    begin
      Result := True;
      exit;
    end;
  end;
  Result := False;
end;

function NeedsAddPath(Param: string): Boolean;
var
  OrigPath: string;
begin
  if not RegQueryStringValue(HKCU, 'Environment', 'Path', OrigPath) then
  begin
    Result := True;
    exit;
  end;
  Result := Pos(';' + UpperCase(Param) + ';', ';' + UpperCase(OrigPath) + ';') = 0;
end;

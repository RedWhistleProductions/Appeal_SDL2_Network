#define PluginName "Appeal_SDL2_Network"
#define PluginVersion "1.0.0-beta.2"

[Setup]
AppId={{141F41C1-A163-4B23-87CE-C40FC534E572}
AppName=Appeal SDL2 Network Plugin
AppVersion={#PluginVersion}
AppPublisher=Red Whistle
DefaultDirName={localappdata}\Programs\Appeal Plugins\{#PluginName}
DefaultGroupName=Appeal Plugins
DisableProgramGroupPage=yes
OutputDir=..\..\Release
OutputBaseFilename={#PluginName}-{#PluginVersion}-windows-x64-installer
Compression=lzma
SolidCompression=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequired=lowest
UninstallDisplayName=Appeal SDL2 Network Plugin
LicenseFile=..\..\LICENSE

[Files]
Source: "..\..\Appeal_SDL2_Network.dll"; DestDir: "{code:GetAppealResources}\Modules\Appeal_Module_Network\Appeal_SDL2_Network"; Flags: ignoreversion
Source: "..\..\plugin.json"; DestDir: "{code:GetAppealResources}\Modules\Appeal_Module_Network\Appeal_SDL2_Network"; Flags: ignoreversion
Source: "..\..\.deps\windows-x64\bin\SDL2.dll"; DestDir: "{code:GetAppealDirectory}"; Flags: sharedfile
Source: "..\..\.deps\windows-x64\bin\SDL2_net.dll"; DestDir: "{code:GetAppealDirectory}"; Flags: sharedfile

[Dirs]
Name: "{code:GetAppealResources}\Modules\Appeal_Module_Network\Appeal_SDL2_Network"

[Code]
var
  AppealResourcesPage: TInputDirWizardPage;
  AppealDirectoryPage: TInputDirWizardPage;

procedure InitializeWizard;
begin
  AppealResourcesPage :=
    CreateInputDirPage(
      wpSelectDir,
      'Appeal Resources Folder',
      'Select the Resources folder used by Appeal.',
      'For a portable installation, select the Resources folder beside Appeal.exe.',
      False,
      '');
  AppealDirectoryPage := CreateInputDirPage(AppealResourcesPage.ID,
    'Appeal Executable Folder', 'Select the folder containing Appeal.exe.',
    'SDL runtime DLLs must be installed beside Appeal.exe.', False, '');
  AppealDirectoryPage.Add('');
  AppealDirectoryPage.Values[0] := ExpandConstant('{localappdata}\Programs\Appeal');
  AppealResourcesPage.Add('');
  AppealResourcesPage.Values[0] := ExpandConstant('{userdocs}\Appeal\Resources');
end;

function GetAppealResources(Param: String): String;
var
  OverridePath: String;
begin
  OverridePath := ExpandConstant('{param:APPEALRESOURCES|}');
  if OverridePath <> '' then
    Result := OverridePath
  else
    Result := AppealResourcesPage.Values[0];
end;

function GetAppealDirectory(Param: String): String;
begin
  Result := ExpandConstant('{param:APPEALDIRECTORY|}');
  if Result = '' then
    Result := AppealDirectoryPage.Values[0];
end;

function NextButtonClick(CurPageID: Integer): Boolean;
begin
  Result := True;
  if CurPageID = AppealDirectoryPage.ID then
  begin
    Result := FileExists(AddBackslash(GetAppealDirectory('')) + 'Appeal.exe');
    if not Result then
      MsgBox('Select the folder containing Appeal.exe.', mbError, MB_OK);
  end;
end;

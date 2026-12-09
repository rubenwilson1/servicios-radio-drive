; Instalador de Servicios Radio Drive (Inno Setup 6)
#ifndef AppVersion
#define AppVersion "0.1.0"
#endif

[Setup]
AppId=ServiciosRadioDrive
AppName=Servicios Radio Drive
AppVersion={#AppVersion}
AppPublisher=Servicios de Radio
DefaultDirName={autopf}\ServiciosRadioDrive
DefaultGroupName=Servicios Radio Drive
OutputDir=installer-output
OutputBaseFilename=ServiciosRadioDrive-Setup
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
CloseApplications=yes
LicenseFile=..\LICENSE
InfoBeforeFile=..\README.txt
Compression=lzma2
SolidCompression=yes

[Languages]
Name: "spanish"; MessagesFile: "compiler:Languages\Spanish.isl"

[Files]
Source: "..\dist\ServiciosRadioDriveService.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\dist\ServiciosRadioDriveAdmin.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\dist\ServiciosRadioDriveShare.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "Dokan_x64.msi"; DestDir: "{tmp}"; Flags: deleteafterinstall
Source: "..\LICENSE"; DestDir: "{app}"

[Tasks]
Name: "desktopicon"; Description: "Crear un icono del panel en el escritorio"

[Dirs]
Name: "{commonappdata}\ServiciosRadioDrive"; Permissions: system-full admins-full

[Registry]
Root: HKLM; Subkey: "Software\Classes\*\shell\SRDCopyLink"; ValueType: string; ValueName: ""; ValueData: "Radio Drive: copiar enlace"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\Classes\*\shell\SRDCopyLink"; ValueType: string; ValueName: "MultiSelectModel"; ValueData: "Single"
Root: HKLM; Subkey: "Software\Classes\*\shell\SRDCopyLink\command"; ValueType: string; ValueName: ""; ValueData: """{app}\ServiciosRadioDriveShare.exe"" --link ""%1"""
Root: HKLM; Subkey: "Software\Classes\*\shell\SRDInvite"; ValueType: string; ValueName: ""; ValueData: "Radio Drive: invitar a alguien..."; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\Classes\*\shell\SRDInvite"; ValueType: string; ValueName: "MultiSelectModel"; ValueData: "Single"
Root: HKLM; Subkey: "Software\Classes\*\shell\SRDInvite\command"; ValueType: string; ValueName: ""; ValueData: """{app}\ServiciosRadioDriveShare.exe"" --invite ""%1"""
Root: HKLM; Subkey: "Software\Classes\Directory\shell\SRDCopyLink"; ValueType: string; ValueName: ""; ValueData: "Radio Drive: copiar enlace"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\Classes\Directory\shell\SRDCopyLink"; ValueType: string; ValueName: "MultiSelectModel"; ValueData: "Single"
Root: HKLM; Subkey: "Software\Classes\Directory\shell\SRDCopyLink\command"; ValueType: string; ValueName: ""; ValueData: """{app}\ServiciosRadioDriveShare.exe"" --link ""%1"""
Root: HKLM; Subkey: "Software\Classes\Directory\shell\SRDInvite"; ValueType: string; ValueName: ""; ValueData: "Radio Drive: invitar a alguien..."; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\Classes\Directory\shell\SRDInvite"; ValueType: string; ValueName: "MultiSelectModel"; ValueData: "Single"
Root: HKLM; Subkey: "Software\Classes\Directory\shell\SRDInvite\command"; ValueType: string; ValueName: ""; ValueData: """{app}\ServiciosRadioDriveShare.exe"" --invite ""%1"""

[Icons]
Name: "{group}\Administrar Servicios Radio Drive"; Filename: "{app}\ServiciosRadioDriveAdmin.exe"
Name: "{autodesktop}\Servicios Radio Drive"; Filename: "{app}\ServiciosRadioDriveAdmin.exe"; Tasks: desktopicon

[Run]
Filename: "{sys}\msiexec.exe"; Parameters: "/i ""{tmp}\Dokan_x64.msi"" /qn /norestart"; StatusMsg: "Instalando el controlador Dokan..."; Flags: waituntilterminated
Filename: "{sys}\sc.exe"; Parameters: "create ServiciosRadioDrive binPath= ""{app}\ServiciosRadioDriveService.exe"" start= auto DisplayName= ""Servicios Radio Drive"""; Flags: runhidden waituntilterminated
Filename: "{sys}\sc.exe"; Parameters: "description ServiciosRadioDrive ""Mantiene las unidades de nube de Servicios Radio Drive montadas desde el arranque."""; Flags: runhidden waituntilterminated
Filename: "{sys}\sc.exe"; Parameters: "failure ServiciosRadioDrive reset= 60 actions= restart/10000/restart/10000/restart/60000"; Flags: runhidden waituntilterminated
Filename: "{sys}\icacls.exe"; Parameters: """{commonappdata}\ServiciosRadioDrive"" /inheritance:r /grant:r ""SYSTEM:(OI)(CI)F"" ""Administradores:(OI)(CI)F"""; Flags: runhidden waituntilterminated
Filename: "{sys}\sc.exe"; Parameters: "start ServiciosRadioDrive"; Flags: runhidden waituntilterminated
Filename: "{app}\ServiciosRadioDriveAdmin.exe"; Description: "Abrir el panel para conectar la primera nube"; Flags: postinstall skipifsilent nowait
Filename: "{app}\ServiciosRadioDriveAdmin.exe"; Flags: nowait runasoriginaluser; Check: WizardSilent

[UninstallRun]
Filename: "{sys}\WindowsPowerShell\v1.0\powershell.exe"; Parameters: "-NoProfile -NonInteractive -Command ""$s = Get-Service ServiciosRadioDrive -ErrorAction SilentlyContinue; if ($s) {{ Stop-Service -Name ServiciosRadioDrive -Force -ErrorAction Stop; $s.WaitForStatus('Stopped', [TimeSpan]::FromSeconds(30)) }}"""; Flags: runhidden waituntilterminated
Filename: "{sys}\sc.exe"; Parameters: "delete ServiciosRadioDrive"; Flags: runhidden waituntilterminated

[Code]
function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  ResultCode: Integer;
begin
  Result := '';
  Exec(ExpandConstant('{sys}\WindowsPowerShell\v1.0\powershell.exe'), '-NoProfile -NonInteractive -Command "$s = Get-Service ServiciosRadioDrive -ErrorAction SilentlyContinue; if ($s) { Stop-Service -Name ServiciosRadioDrive -Force; $s.WaitForStatus(''Stopped'', [TimeSpan]::FromSeconds(30)) }"', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
end;

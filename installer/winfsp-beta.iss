; Instalación separada de la beta de montaje. No modifica el cliente principal.
#define BetaName "Servicios Radio Drive Beta (WinFsp)"
[Setup]
AppId=ServiciosRadioDriveWinFspBeta
AppName={#BetaName}
AppVersion=0.1.1-beta
AppPublisher=Servicios de Radio
DefaultDirName={autopf}\ServiciosRadioDriveWinFspBeta
DefaultGroupName=Servicios Radio Drive Beta
OutputDir=installer-output
OutputBaseFilename=ServiciosRadioDrive-WinFsp-Beta-Setup
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
UsePreviousAppDir=no
DisableDirPage=yes
CloseApplications=no
LicenseFile=..\LICENSE
InfoBeforeFile=..\README.beta.txt
Compression=lzma2
SolidCompression=yes

[Languages]
Name: "spanish"; MessagesFile: "compiler:Languages\Spanish.isl"

[Files]
Source: "..\dist\ServiciosRadioDriveRclonePruebaService.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\dist\ServiciosRadioDriveRclonePruebaAdmin.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "WinFsp-Beta.cmd"; DestDir: "{app}"
Source: "Archivo-Ficticio.txt"; DestDir: "{app}\datos-ficticios"
Source: "..\README.beta.txt"; DestDir: "{app}"

[Icons]
Name: "{group}\Radio Drive Beta"; Filename: "{app}\ServiciosRadioDriveRclonePruebaAdmin.exe"
Name: "{group}\Servidor ficticio de Radio Drive Beta"; Filename: "{sys}\cmd.exe"; Parameters: "/d /c ""{app}\WinFsp-Beta.cmd"""; WorkingDir: "{app}"
Name: "{group}\Instrucciones de Radio Drive Beta"; Filename: "{app}\README.beta.txt"

[Run]
Filename: "{sys}\sc.exe"; Parameters: "create ServiciosRadioDriveRclonePrueba binPath= ""\""{app}\ServiciosRadioDriveRclonePruebaService.exe\"""" start= demand DisplayName= ""Servicios Radio Drive Beta (WinFsp)"""; Flags: runhidden waituntilterminated

[UninstallRun]
Filename: "{sys}\WindowsPowerShell\v1.0\powershell.exe"; Parameters: "-NoProfile -NonInteractive -Command ""$s = Get-Service ServiciosRadioDriveRclonePrueba -ErrorAction SilentlyContinue; if ($s -and $s.Status -ne 'Stopped') {{ Stop-Service -Name ServiciosRadioDriveRclonePrueba -ErrorAction Stop; $s.WaitForStatus('Stopped', [TimeSpan]::FromSeconds(30)) }}"""; Flags: runhidden waituntilterminated
Filename: "{sys}\sc.exe"; Parameters: "delete ServiciosRadioDriveRclonePrueba"; Flags: runhidden waituntilterminated

[Code]
function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  ResultCode: Integer;
begin
  Result := '';
  if not Exec(ExpandConstant('{sys}\WindowsPowerShell\v1.0\powershell.exe'), '-NoProfile -NonInteractive -Command "$s = Get-Service ServiciosRadioDriveRclonePrueba -ErrorAction SilentlyContinue; if ($s -and $s.Status -ne ''Stopped'') { Stop-Service -Name ServiciosRadioDriveRclonePrueba -ErrorAction Stop; $s.WaitForStatus(''Stopped'', [TimeSpan]::FromSeconds(30)) }"', '', SW_HIDE, ewWaitUntilTerminated, ResultCode) or (ResultCode <> 0) then
    Result := 'No se pudo detener el servicio de la beta. Cierra la prueba y vuelve a intentarlo.';
end;

; AirProc for Windows: the installer (Inno Setup 6).
;
;   iscc /DAppVersion=0.2.0 /DStage=<folder with airproc.exe, ffmpeg.exe, web\ ...> /O<out folder> airproc.iss
;
; package.cmd beside this file builds the program, fills that folder and runs this.
#ifndef AppVersion
  #error Pass /DAppVersion=x.y.z
#endif
#ifndef Stage
  #error Pass /DStage=<folder>
#endif

[Setup]
AppId={{6C0E3D5B-8A77-4E0C-9D7B-A1B2C3D4E5F6}
AppName=AirProc
AppVersion={#AppVersion}
AppVerName=AirProc {#AppVersion}
AppPublisher=AirProc contributors
AppPublisherURL=https://github.com/itconor/airproc
AppSupportURL=https://github.com/itconor/airproc/issues
AppUpdatesURL=https://github.com/itconor/airproc/releases
DefaultDirName={autopf}\AirProc
DefaultGroupName=AirProc
DisableProgramGroupPage=yes
LicenseFile={#Stage}\LICENSE.txt
OutputBaseFilename=AirProc-{#AppVersion}-windows-x64-setup
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
PrivilegesRequired=admin
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
UninstallDisplayName=AirProc {#AppVersion}
UninstallDisplayIcon={app}\airproc.exe
CloseApplications=no

[Messages]
FinishedLabel=AirProc is installed. It runs in a window of its own and is set up from a page in your browser: http://127.0.0.1:8740/%n%nYour settings are kept in %APPDATA%\AirProc and are left alone when AirProc is updated or removed.

[Tasks]
Name: "desktopicon"; Description: "Put an AirProc icon on the desktop"; GroupDescription: "Shortcuts:"; Flags: unchecked
Name: "startup"; Description: "Start AirProc when somebody logs in to this computer"; GroupDescription: "For a station that is always on:"; Flags: unchecked

[Files]
Source: "{#Stage}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\AirProc"; Filename: "{app}\airproc.exe"; WorkingDir: "{app}"; Comment: "Start the processor and open its page"
Name: "{group}\AirProc - read me"; Filename: "{app}\README.txt"
Name: "{group}\AirProc - list sound devices"; Filename: "{app}\List sound devices.bat"; WorkingDir: "{app}"
Name: "{group}\Remove AirProc"; Filename: "{uninstallexe}"
Name: "{autodesktop}\AirProc"; Filename: "{app}\airproc.exe"; WorkingDir: "{app}"; Tasks: desktopicon
Name: "{commonstartup}\AirProc"; Filename: "{app}\airproc.exe"; WorkingDir: "{app}"; Tasks: startup

[Run]
Filename: "{app}\airproc.exe"; WorkingDir: "{app}"; Description: "Start AirProc now and open its page"; Flags: postinstall nowait skipifsilent runasoriginaluser

[UninstallRun]
Filename: "{sys}\taskkill.exe"; Parameters: "/im airproc.exe /f"; Flags: runhidden; RunOnceId: "StopAirProc"

[Code]
// A running copy keeps its files open, so it is stopped before they are
// replaced.  That takes the station off air for the length of the update,
// which the first page of an update says.
function AirProcRunning(): Boolean;
var rc: Integer;
begin
  Result := Exec(ExpandConstant('{cmd}'), '/c tasklist /fi "imagename eq airproc.exe" | find /i "airproc.exe"', '', SW_HIDE, ewWaitUntilTerminated, rc) and (rc = 0);
end;

function InitializeSetup(): Boolean;
begin
  Result := True;
  if AirProcRunning() and not WizardSilent() then
    Result := MsgBox('AirProc is running. Setup has to stop it to update it, so its audio stops until you start it again afterwards.' + #13#10 + #13#10 + 'Carry on?', mbConfirmation, MB_YESNO) = IDYES;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var rc: Integer;
begin
  Exec(ExpandConstant('{sys}\taskkill.exe'), '/im airproc.exe /f', '', SW_HIDE, ewWaitUntilTerminated, rc);
  Sleep(700);
  Result := '';
end;

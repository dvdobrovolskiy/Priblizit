; Use make_installer.bat to build both the client and setup with one version.
#define VersionFile FileOpen("version.txt")
#define MyAppVersion Trim(FileRead(VersionFile))
#expr FileClose(VersionFile)

[Setup]
AppId={{39B4EA8E-F711-4C36-9678-80B6D81752C3}
AppName=Priblizit
AppVersion={#MyAppVersion}
VersionInfoVersion={#MyAppVersion}
AppPublisher=Dmitriy Dobrovolskiy
AppPublisherURL=https://priblizit.dobrovolskiy.com/
AppSupportURL=https://github.com/dvdobrovolskiy/Priblizit/issues
AppUpdatesURL=https://github.com/dvdobrovolskiy/Priblizit/releases
PrivilegesRequired=lowest
DefaultDirName={localappdata}\Programs\Priblizit
DefaultGroupName=Priblizit
DisableProgramGroupPage=yes
OutputDir=dist
OutputBaseFilename=PriblizitSetup
Compression=lzma2
SolidCompression=yes
UninstallDisplayIcon={app}\Priblizit.exe
SetupIconFile=src\app.ico
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.22000
CloseApplications=yes

[Files]
Source: "dist\Priblizit.exe"; DestDir: "{app}"; Flags: ignoreversion

[Tasks]
Name: desktopicon; Description: "Create a desktop shortcut"; GroupDescription: "Shortcuts:"; Flags: unchecked

[Icons]
Name: "{group}\Priblizit"; Filename: "{app}\Priblizit.exe"; WorkingDir: "{app}"
Name: "{group}\Uninstall Priblizit"; Filename: "{uninstallexe}"
Name: "{autodesktop}\Priblizit"; Filename: "{app}\Priblizit.exe"; WorkingDir: "{app}"; Tasks: desktopicon

[Run]
Filename: "{app}\Priblizit.exe"; WorkingDir: "{app}"; Description: "Launch Priblizit"; Flags: nowait postinstall skipifsilent

[Messages]
FinishedLabel=Priblizit is installed.%n%nSelect Create room or join with a session key. Closing the window keeps Priblizit in the system tray. Right-click its icon and select Quit to exit.

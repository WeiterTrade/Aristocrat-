; Установщик для Windows, Inno Setup 6: ISCC.exe /DVERSION=0.1.0 /DFILES=<папка программы> /O<куда> setup.iss
; Ставится для одного человека: программа обновляет модули в своей папке, права администратора для этого не нужны.
#define Title "Aristocrat Видеоконвертер"
#define Program "Aristocrat Видеоконвертер.exe"

[Setup]
AppId=AristocratVideoConverter
AppName={#Title}
AppVersion={#VERSION}
AppVerName={#Title} {#VERSION}
AppPublisher=Aristocrat TEAM
VersionInfoVersion={#VERSION}
VersionInfoProductName={#Title}
VersionInfoDescription={#Title}, установка
; По этому названию магазин узнаёт, что программа уже стоит.
UninstallDisplayName={#Title}
UninstallDisplayIcon={app}\{#Program}
DefaultDirName={localappdata}\Programs\Aristocrat Video Converter
DisableDirPage=auto
DisableProgramGroupPage=yes
DisableReadyPage=yes
PrivilegesRequired=lowest
MinVersion=6.1sp1
ArchitecturesAllowed=x64
ArchitecturesInstallIn64BitMode=x64
OutputBaseFilename=AristocratVideoConverter-Setup-{#VERSION}
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
SetupIconFile=..\..\resources\logo\app.ico
CloseApplications=force
RestartApplications=no
ShowLanguageDialog=no

[Languages]
Name: ru; MessagesFile: compiler:Languages\Russian.isl

[Tasks]
Name: desktop; Description: Создать ярлык на рабочем столе; GroupDescription: Ярлыки:

[Files]
Source: {#FILES}\*; DestDir: {app}; Flags: recursesubdirs createallsubdirs ignoreversion

[Icons]
Name: {userprograms}\{#Title}; Filename: {app}\{#Program}
Name: {userdesktop}\{#Title}; Filename: {app}\{#Program}; Tasks: desktop

[Run]
Filename: {app}\{#Program}; Description: Открыть программу; Flags: postinstall nowait skipifsilent

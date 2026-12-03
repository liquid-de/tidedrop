; TideDrop's Windows installer: one .exe that installs tidedropd for the current user (no
; administrator rights), adds it to the Start menu, Explorer's Send to menu and starting at sign-in,
; and registers an uninstaller in Settings → Apps. package.sh builds it:
;
;   makensis -DVERSION=0.1.0 -DSRCDIR=<the deployed TideDrop folder> -DOUTFILE=<setup.exe> installer.nsi

Unicode true
!include "MUI2.nsh"
!include "LogicLib.nsh"
!include "x64.nsh"

!ifndef VERSION
    !error "Pass -DVERSION=x.y.z"
!endif
!ifndef SRCDIR
    !error "Pass -DSRCDIR=<folder with tidedropd.exe and its DLLs>"
!endif
!ifndef OUTFILE
    !define OUTFILE "TideDrop-Setup-${VERSION}.exe"
!endif

!define APP "TideDrop"
!define EXE "tidedropd.exe"
!define UNINSTALL_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\${APP}"
!define RUN_KEY "Software\Microsoft\Windows\CurrentVersion\Run"

Name "${APP}"
OutFile "${OUTFILE}"
; Always the same per-user folder, so updating can safely replace all of it.
InstallDir "$LOCALAPPDATA\Programs\${APP}"
RequestExecutionLevel user
SetCompressor /SOLID lzma
ManifestDPIAware true
BrandingText "${APP} ${VERSION}"

VIProductVersion "${VERSION}.0"
VIAddVersionKey "ProductName" "${APP}"
VIAddVersionKey "ProductVersion" "${VERSION}"
VIAddVersionKey "FileDescription" "${APP} Setup"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "LegalCopyright" "GPL-3.0-or-later"

!define MUI_ICON "..\data\windows\tidedrop.ico"
!define MUI_UNICON "..\data\windows\tidedrop.ico"
!define MUI_ABORTWARNING
!define MUI_WELCOMEPAGE_TEXT "This installs ${APP} ${VERSION}: your clipboard and files shared between your devices, end-to-end encrypted, through your own server.$\r$\n$\r$\nIt's installed for you only and needs no administrator rights. If ${APP} is running, it's closed and started again afterwards."
!define MUI_FINISHPAGE_RUN "$INSTDIR\${EXE}"
!define MUI_FINISHPAGE_RUN_TEXT "Start ${APP} now"
!define MUI_FINISHPAGE_TEXT "${APP} is installed. Its icon is in the notification area of the taskbar, and it's in Explorer's Send to menu.$\r$\n$\r$\nThe first time, it asks for a link from Add Device on one of your other devices, or for your server and registration token."

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "English"

Function .onInit
    ${IfNot} ${RunningX64}
        MessageBox MB_ICONSTOP "${APP} needs 64-bit Windows."
        Abort
    ${EndIf}
    ; Not changeable (/D= is ignored): installing replaces the whole folder.
    StrCpy $INSTDIR "$LOCALAPPDATA\Programs\${APP}"
FunctionEnd

; A running tidedropd keeps its files open.
!macro StopTideDrop
    nsExec::Exec 'taskkill /IM ${EXE} /F'
    Pop $0
    Sleep 500
!macroend

Section "Install"
    !insertmacro StopTideDrop

    ; Replace everything, so nothing from an older version stays behind.
    ${If} ${FileExists} "$INSTDIR\${EXE}"
        RMDir /r "$INSTDIR"
    ${EndIf}
    SetOutPath "$INSTDIR"
    File /r "${SRCDIR}\*.*"
    WriteUninstaller "$INSTDIR\Uninstall.exe"

    ; tidedropd also sets these up itself whenever it starts.
    CreateShortcut "$SMPROGRAMS\${APP}.lnk" "$INSTDIR\${EXE}"
    CreateShortcut "$SENDTO\${APP}.lnk" "$INSTDIR\${EXE}"
    WriteRegStr HKCU "${RUN_KEY}" "${APP}" '"$INSTDIR\${EXE}"'

    ; Settings → Apps.
    WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayName" "${APP}"
    WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayVersion" "${VERSION}"
    WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayIcon" '"$INSTDIR\${EXE}"'
    WriteRegStr HKCU "${UNINSTALL_KEY}" "InstallLocation" "$INSTDIR"
    WriteRegStr HKCU "${UNINSTALL_KEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
    WriteRegStr HKCU "${UNINSTALL_KEY}" "QuietUninstallString" '"$INSTDIR\Uninstall.exe" /S'
    WriteRegStr HKCU "${UNINSTALL_KEY}" "URLInfoAbout" "https://github.com/liquid-de/tidedrop"
    WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoModify" 1
    WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoRepair" 1
    SectionGetSize 0 $0
    WriteRegDWORD HKCU "${UNINSTALL_KEY}" "EstimatedSize" $0
SectionEnd

; Settings and the keys in the Credential Manager stay, so reinstalling keeps this device in the
; group; choose Leave in TideDrop's menu first to forget them.
Section "Uninstall"
    !insertmacro StopTideDrop

    Delete "$SMPROGRAMS\${APP}.lnk"
    Delete "$SENDTO\${APP}.lnk"
    DeleteRegValue HKCU "${RUN_KEY}" "${APP}"
    DeleteRegKey HKCU "${UNINSTALL_KEY}"
    ; Only a folder that really is TideDrop's.
    ${If} ${FileExists} "$INSTDIR\${EXE}"
        RMDir /r "$INSTDIR"
    ${Else}
        Delete "$INSTDIR\Uninstall.exe"
        RMDir "$INSTDIR"
    ${EndIf}
SectionEnd

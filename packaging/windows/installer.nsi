; SPDX-License-Identifier: GPL-3.0-only
Unicode true
!include "LogicLib.nsh"
!include "x64.nsh"
!include "WinMessages.nsh"
!include "place.nsh"
!ifdef WINDOW_ID
    !include "MUI2.nsh"
    !define MUI_ICON "${ICON}"
    !define MUI_UNICON "${ICON}"
!endif
Name "Hot/Splice ${DISPLAY_VERSION}"
OutFile "${PACKAGE_FILE}"
InstallDir "$LOCALAPPDATA\Programs\Hotsplice"
RequestExecutionLevel user
VIProductVersion "${NUMERIC_VERSION}.0"
VIAddVersionKey "ProductName" "Hot/Splice"
VIAddVersionKey "CompanyName" "Bowdacious Media LLC"
VIAddVersionKey "FileDescription" "Hot/Splice installer"
VIAddVersionKey "FileVersion" "${DISPLAY_VERSION}"
VIAddVersionKey "LegalCopyright" "Bowdacious Media LLC"

!define uninstallKey "Software\Microsoft\Windows\CurrentVersion\Uninstall\Hotsplice"
!define powershell "$SYSDIR\WindowsPowerShell\v1.0\powershell.exe"
!ifdef WINDOW_ID
    !include "window.nsh"
!endif

Function .onInit
    ${IfNot} ${RunningX64}
        MessageBox MB_ICONSTOP "Hot/Splice requires 64-bit Windows."
        Abort
    ${EndIf}
    IfFileExists "$INSTDIR\*.*" 0 ready
    IfFileExists "$INSTDIR\hotsplice-package" ready 0
    MessageBox MB_ICONSTOP "The install location already contains files. Move them, then try again: $INSTDIR"
    Abort
ready:
!ifdef WINDOW_ID
    Call ReadOptions
    Call WaitForTurn
    Call WaitUntilClosed
    Call CheckRunningVersion
!else
    Call WaitForTurn
!endif
FunctionEnd

; 1 when this installer made the folder.
Var NewFolder

Function .onInstFailed
    Call ClearStaging
    ${If} $NewFolder == 1
        SetOutPath "$TEMP"
        Delete "$INSTDIR\hotsplice-package"
        RMDir "$INSTDIR"
        ; Something else is in there, so it keeps its marker. Without that the next install would be refused.
        ${If} ${FileExists} "$INSTDIR\*.*"
            SetOutPath "$INSTDIR"
            File "${PAYLOAD}/hotsplice-package"
        ${EndIf}
    ${EndIf}
!ifdef WINDOW_ID
    ${If} ${Silent}
        Call OpenAgain
    ${EndIf}
!endif
FunctionEnd

!ifdef WINDOW_ID
    !define licenseText "By installing Hot/Splice you accept its terms of use. The license of the hotsplice command follows them."
    !define MUI_LICENSEPAGE_TEXT_TOP "${licenseText}"
    !define MUI_LICENSEPAGE_TEXT_BOTTOM " "
    !define MUI_LICENSEPAGE_BUTTON "Install"
    !insertmacro MUI_PAGE_LICENSE "${LICENSE_FILE}"
    !insertmacro MUI_PAGE_INSTFILES
    !define MUI_FINISHPAGE_TITLE "Hot/Splice is ready"
    !define MUI_FINISHPAGE_TEXT "Developed by Jason Bowdach. Published by PixelTools.$\r$\n$\r$\nFind it in the Start menu. To use it in a terminal, open a new one and type hotsplice."
    !define MUI_FINISHPAGE_RUN
    !define MUI_FINISHPAGE_RUN_TEXT "Open Hot/Splice"
    !define MUI_FINISHPAGE_RUN_FUNCTION OpenWindow
    !insertmacro MUI_PAGE_FINISH
    !insertmacro MUI_UNPAGE_CONFIRM
    !insertmacro MUI_UNPAGE_INSTFILES
    !insertmacro MUI_LANGUAGE "English"

    Function .onInstSuccess
        ${If} ${Silent}
            Call OpenAgain
        ${EndIf}
    FunctionEnd

    Function un.onInit
        StrCpy $Restart 0
        Call un.WaitForTurn
        Call un.WaitUntilClosed
    FunctionEnd
!else
    !define licenseText "Read this notice and the GNU General Public License v3 before you install."
    Function un.onInit
        Call un.WaitForTurn
    FunctionEnd

    LicenseText "${licenseText}" "Next >"
    LicenseData "${LICENSE_FILE}"
    Page license
    Page instfiles
    UninstPage uninstConfirm
    UninstPage instfiles
!endif

; Unpacks everything beside the installed files and tries the new window there, then moves each file into place in a single
; step. Before the first move nothing has changed. After any of them the installed window still finds its own command,
; because that one has its version in its name and the window goes last. So an install that is stopped at any moment leaves
; the previous version working or the new one, and installing again finishes it.
Section
    AllowSkipFiles off
    SetOutPath "$INSTDIR"
    ; Marks the folder as this installer's own, so a first install that is stopped can be started again.
    ${IfNot} ${FileExists} "$INSTDIR\hotsplice-package"
        StrCpy $NewFolder 1
        File "${PAYLOAD}/hotsplice-package"
    ${EndIf}
    Call CreateStaging
    SetOutPath "${staging}"
    !insertmacro Step "staging"
    File /r "${PAYLOAD}/*"
    !insertmacro Step "unpacked"
!ifdef WINDOW_ID
    File "/oname=window-command.exe" "${PAYLOAD}/hotsplice.exe"
!endif
    WriteUninstaller "${staging}\Uninstall.exe"
    SetOutPath "$INSTDIR"
    IfErrors 0 +2
        Abort "Hot/Splice could not be unpacked. Check that the disk has free space, then try again. Nothing was changed."

!ifdef WINDOW_ID
    Call CheckNewVersion
    !insertmacro Step "checked"
    CreateDirectory "$INSTDIR\window"
    !insertmacro PlaceCommand "hotsplice-${COMMAND_VERSION}.exe"
!endif
    !include "${PLACE_FILES}"
    !insertmacro Place "Uninstall.exe"
    WriteRegStr HKCU "${uninstallKey}" "DisplayName" "Hot/Splice"
    WriteRegStr HKCU "${uninstallKey}" "Publisher" "Bowdacious Media LLC"
    WriteRegStr HKCU "${uninstallKey}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
    WriteRegDWORD HKCU "${uninstallKey}" "NoModify" 1
    WriteRegDWORD HKCU "${uninstallKey}" "NoRepair" 1
    nsExec::ExecToLog /TIMEOUT=30000 '"${powershell}" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$INSTDIR\path.ps1" Add'
    Pop $0
    ${If} $0 != 0
        SetErrorLevel 1
        Abort "Hot/Splice could not update PATH. See the installer details. Use Apps & features to remove the partial installation before retrying."
    ${EndIf}
    SendMessage ${HWND_BROADCAST} ${WM_SETTINGCHANGE} 0 "STR:Environment" /TIMEOUT=1000
    !insertmacro Step "path"
!ifdef WINDOW_ID
    !insertmacro Place "${WINDOW}"
    !insertmacro Step "window"
    WriteRegStr HKCU "${uninstallKey}" "DisplayIcon" "$INSTDIR\${WINDOW}"
    CreateShortcut "$SMPROGRAMS\Hot-Splice.lnk" "$INSTDIR\${WINDOW}"
!else
    CreateShortcut "$SMPROGRAMS\Hot-Splice.lnk" "$INSTDIR\Guided.cmd" "" "$INSTDIR\hotsplice.exe"
!endif
    WriteRegStr HKCU "${uninstallKey}" "DisplayVersion" "${DISPLAY_VERSION}"
    Call ClearStaging
!ifdef WINDOW_ID
    ; Once the new window is in, the commands of earlier windows are no longer used.
    StrCpy $2 "hotsplice-${COMMAND_VERSION}.exe"
    Call RemoveCommands
    Call AddWebView
!endif
SectionEnd

Section "Uninstall"
    IfFileExists "$INSTDIR\hotsplice-package" +2 0
    Abort "The Hot/Splice installation marker is missing."
    nsExec::ExecToLog /TIMEOUT=30000 '"${powershell}" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$INSTDIR\path.ps1" Remove'
    Pop $0
    ${If} $0 != 0
        SetErrorLevel 1
        Abort "Hot/Splice could not update PATH. See the uninstaller details before retrying."
    ${EndIf}
    SendMessage ${HWND_BROADCAST} ${WM_SETTINGCHANGE} 0 "STR:Environment" /TIMEOUT=1000
    Delete "$SMPROGRAMS\Hot-Splice.lnk"
    !include "${REMOVE_FILES}"
!ifdef WINDOW_ID
    StrCpy $2 ""
    Call un.RemoveCommands
    DeleteRegKey /ifempty HKCU "${commandsKey}"
    RMDir "$INSTDIR\window"
    ; The window's settings and its log. The browser data beside them was written by Microsoft Edge WebView2.
    Delete "$LOCALAPPDATA\${WINDOW_ID}\settings.json"
    Delete "$LOCALAPPDATA\${WINDOW_ID}\open.lock"
    Delete "$LOCALAPPDATA\${WINDOW_ID}\applying"
    Delete "$LOCALAPPDATA\${WINDOW_ID}\installer"
    Delete "$LOCALAPPDATA\${WINDOW_ID}\logs\events.ndjson"
    RMDir "$LOCALAPPDATA\${WINDOW_ID}\logs"
    RMDir "$LOCALAPPDATA\${WINDOW_ID}"
!endif
    Delete "$INSTDIR\Uninstall.exe"
    ; Last, since an install into a folder without this marker is refused.
    Delete "$INSTDIR\hotsplice-package"
    RMDir "$INSTDIR"
    DeleteRegKey HKCU "${uninstallKey}"
    DeleteRegKey /ifempty HKCU "Software\PixelTools\Hotsplice"
SectionEnd

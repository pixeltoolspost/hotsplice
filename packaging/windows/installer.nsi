; SPDX-License-Identifier: GPL-3.0-only
Unicode true
!include "LogicLib.nsh"
!include "x64.nsh"
!include "WinMessages.nsh"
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
FunctionEnd

LicenseText "Read this notice and the GNU General Public License v3 before you install." "Next >"
LicenseData "${LICENSE_FILE}"
Page license
Page instfiles
UninstPage uninstConfirm
UninstPage instfiles

Section
    SetOutPath "$INSTDIR"
    File /r "${PAYLOAD}/*"
    WriteUninstaller "$INSTDIR\Uninstall.exe"
    WriteRegStr HKCU "${uninstallKey}" "DisplayName" "Hot/Splice"
    WriteRegStr HKCU "${uninstallKey}" "DisplayVersion" "${DISPLAY_VERSION}"
    WriteRegStr HKCU "${uninstallKey}" "Publisher" "Bowdacious Media LLC"
    WriteRegStr HKCU "${uninstallKey}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
    WriteRegDWORD HKCU "${uninstallKey}" "NoModify" 1
    WriteRegDWORD HKCU "${uninstallKey}" "NoRepair" 1
    CreateShortcut "$SMPROGRAMS\Hot-Splice.lnk" "$INSTDIR\Guided.cmd" "" "$INSTDIR\hotsplice.exe"
    nsExec::ExecToLog /TIMEOUT=30000 '"${powershell}" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$INSTDIR\path.ps1" Add'
    Pop $0
    ${If} $0 != 0
        SetErrorLevel 1
        Abort "Hot/Splice could not update PATH. See the installer details. Use Apps & features to remove the partial installation before retrying."
    ${EndIf}
    SendMessage ${HWND_BROADCAST} ${WM_SETTINGCHANGE} 0 "STR:Environment" /TIMEOUT=1000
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
    Delete "$INSTDIR\hotsplice.exe"
    Delete "$INSTDIR\Guided.cmd"
    Delete "$INSTDIR\hotsplice-agent.cmd"
    RMDir /r "$INSTDIR\licenses"
    RMDir /r "$INSTDIR\agent"
    Delete "$INSTDIR\path.ps1"
    Delete "$INSTDIR\LICENSE"
    Delete "$INSTDIR\hotsplice-package"
    Delete "$INSTDIR\Uninstall.exe"
    RMDir "$INSTDIR"
    DeleteRegKey HKCU "${uninstallKey}"
    DeleteRegKey /ifempty HKCU "Software\PixelTools\Hotsplice"
SectionEnd

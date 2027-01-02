; SPDX-License-Identifier: GPL-3.0-only
; What the installer does for the desktop window. The window also runs this installer to update itself:
; /S without its own window, and /R to open Hot/Splice again afterwards.
!include "FileFunc.nsh"
!define WINDOW "Hot-Splice.exe"
!define WEBVIEW "SOFTWARE\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}"
; The commands this installer put in the window folder, by name. Only a file noted here is ever removed from it.
!define commandsKey "Software\PixelTools\Hotsplice\Commands"
Var Restart

; Puts this version's command in the window folder, then notes it. A file with its name that was not noted is someone
; else's, or was placed just before a crash: the same program is used as it is and never removed, any other is refused.
!macro PlaceCommand NAME
    ReadRegStr $0 HKCU "${commandsKey}" "${NAME}"
    ${If} $0 == ""
    ${AndIf} ${FileExists} "$INSTDIR\window\${NAME}"
        nsExec::Exec '"$SYSDIR\fc.exe" /b "${staging}\window-command.exe" "$INSTDIR\window\${NAME}"'
        Pop $0
        ${If} $0 != 0
            Abort "Hot/Splice needs this name for a file of its own: $INSTDIR\window\${NAME}. Move that file somewhere else, then try again. Nothing was changed."
        ${EndIf}
    ${Else}
        Push "window-command.exe"
        Push "window\${NAME}"
        Call Place
        !insertmacro Step "unnoted"
        WriteRegStr HKCU "${commandsKey}" "${NAME}" "1"
    ${EndIf}
    !insertmacro Step "window\${NAME}"
!macroend

; Windows refuses to open a running program for writing. Sets the error flag while either program is running.
!macro CheckNotRunning UN
Function ${UN}CheckNotRunning
    Push $0
    ${If} ${FileExists} "$INSTDIR\${WINDOW}"
        ClearErrors
        FileOpen $0 "$INSTDIR\${WINDOW}" a
        IfErrors running
        FileClose $0
    ${EndIf}
    ${If} ${FileExists} "$INSTDIR\hotsplice.exe"
        ClearErrors
        FileOpen $0 "$INSTDIR\hotsplice.exe" a
        IfErrors running
        FileClose $0
    ${EndIf}
    ClearErrors
    Goto done
running:
    SetErrors
done:
    Pop $0
FunctionEnd

Function ${UN}WaitUntilClosed
    StrCpy $1 0
again:
    Call ${UN}CheckNotRunning
    IfErrors 0 closed
    ${If} ${Silent}
        ; The window starts the installer just before it closes.
        IntOp $1 $1 + 1
        ${If} $1 > 120
            Call ${UN}OpenAgain
            SetErrorLevel 1
            Quit
        ${EndIf}
        Sleep 500
        Goto again
    ${EndIf}
    MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "Hot/Splice is still open, or a repair is running. Close it, then choose Retry." IDRETRY again
    Quit
closed:
FunctionEnd

Function ${UN}OpenAgain
    ${If} $Restart == 1
        Exec '"$INSTDIR\${WINDOW}"'
    ${EndIf}
FunctionEnd

; Removes the noted commands except the one named in $2. One that can't be removed now stays noted.
Function ${UN}RemoveCommands
    StrCpy $0 0
again:
    ClearErrors
    EnumRegValue $1 HKCU "${commandsKey}" $0
    ${If} $1 != ""
        ${If} $1 != $2
            ClearErrors
            Delete "$INSTDIR\window\$1"
            ${IfNot} ${Errors}
                DeleteRegValue HKCU "${commandsKey}" "$1"
                ; The values after it move up.
                IfErrors 0 again
            ${EndIf}
        ${EndIf}
        IntOp $0 $0 + 1
        Goto again
    ${EndIf}
    ClearErrors
FunctionEnd
!macroend
!insertmacro CheckNotRunning ""
!insertmacro CheckNotRunning "un."

; The window passes the version it runs. If another update has gone in since, this one may be older, so it stops.
Function CheckRunningVersion
    ${GetParameters} $0
    ClearErrors
    ${GetOptions} $0 "/FROM=" $1
    ${If} ${Errors}
        ClearErrors
        Return
    ${EndIf}
    ${GetFileVersion} "$INSTDIR\${WINDOW}" $0
    ClearErrors
    ${If} $0 != "$1.0"
        Call OpenAgain
        SetErrorLevel 1
        Quit
    ${EndIf}
FunctionEnd

; Starts the unpacked window once, before anything is replaced. It opens nothing, starts its own command and says "ready".
; It gives a command that hangs 40 seconds. A window that hangs itself is stopped after 60.
Function CheckNewVersion
    DetailPrint "Checking that Hot/Splice runs on this computer..."
    nsExec::ExecToStack /TIMEOUT=60000 '"${staging}\${WINDOW}" --check-app'
    Pop $0
    Pop $1
    ${If} $0 != 0
    ${OrIf} $1 != "ready$\n"
        MessageBox MB_OK|MB_ICONSTOP "This version of Hot/Splice doesn't run on this computer, so it wasn't installed. Nothing was changed.$\r$\n$\r$\nDownload the installer again, then try once more." /SD IDOK
        Abort "Hot/Splice was not installed. Nothing was changed."
    ${EndIf}
    ; That can take a while, and someone may have opened the installed one.
    Call CheckNotRunning
    ${If} ${Errors}
        MessageBox MB_OK|MB_ICONEXCLAMATION "Hot/Splice was opened again, so the new version wasn't installed. Nothing was changed.$\r$\n$\r$\nClose it, then run this installer again." /SD IDOK
        Abort "Hot/Splice was not installed. Nothing was changed."
    ${EndIf}
FunctionEnd

Function ReadOptions
    StrCpy $Restart 0
    ${GetParameters} $0
    ClearErrors
    ${GetOptions} $0 "/R" $1
    ${IfNot} ${Errors}
        StrCpy $Restart 1
    ${EndIf}
    ClearErrors
    ${GetOptions} $0 "/FROM=" $1
    ${IfNot} ${Errors}
        ; A running program can't delete itself, so the window does that for an update. It needs to know which file this is.
        CreateDirectory "$LOCALAPPDATA\${WINDOW_ID}"
        FileOpen $1 "$LOCALAPPDATA\${WINDOW_ID}\installer" w
        FileWriteUTF16LE $1 "$EXEPATH"
        FileClose $1
    ${EndIf}
    ClearErrors
FunctionEnd

; Microsoft Edge WebView2 draws the window. Windows 11 and current Windows 10 have it.
Function AddWebView
    ReadRegStr $0 HKLM32 "${WEBVIEW}" "pv"
    ${If} $0 == ""
    ${OrIf} $0 == "0.0.0.0"
        ReadRegStr $0 HKCU "${WEBVIEW}" "pv"
    ${EndIf}
    ${If} $0 != ""
    ${AndIf} $0 != "0.0.0.0"
        Return
    ${EndIf}
    DetailPrint "Getting Microsoft Edge WebView2, which Hot/Splice needs for its window..."
    InitPluginsDir
    nsExec::ExecToLog /TIMEOUT=600000 '"${powershell}" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$INSTDIR\webview.ps1" "$PLUGINSDIR\webview.exe"'
    Pop $0
    ${If} $0 != 0
        MessageBox MB_OK|MB_ICONINFORMATION "Hot/Splice is installed, but its window needs Microsoft Edge WebView2, and that could not be downloaded.$\r$\n$\r$\nGet the Evergreen Bootstrapper from https://developer.microsoft.com/microsoft-edge/webview2 and run it once. The hotsplice command works without it." /SD IDOK
    ${EndIf}
FunctionEnd

Function OpenWindow
    Exec '"$INSTDIR\${WINDOW}"'
FunctionEnd

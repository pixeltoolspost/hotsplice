; SPDX-License-Identifier: GPL-3.0-only
; Puts files in place so that stopping at any moment, also by a crash or a power cut, leaves whole files only.
; New files wait here until all of them are unpacked. Every removal in this installer names one file it wrote itself, or an
; empty folder: `RMDir /r` is never used, so whatever else is in a folder stays.
Var Stage
!define staging "$Stage"
!define replaceAndWriteThrough 0x9

; Claim a new directory beside the files it will replace. Another install's
; interrupted staging can contain work we cannot identify, so leave it alone.
Function CreateStaging
    StrCpy $0 0
again:
    StrCpy $1 "$INSTDIR\.install-$0"
    System::Call 'kernel32::CreateDirectoryW(w r1, p 0) i .r2 ?e'
    Pop $3
    ${If} $2 <> 0
        StrCpy $Stage "$1"
        Return
    ${EndIf}
    IntOp $0 $0 + 1
    ${If} $3 == 183
    ${AndIf} $0 < 1000
        Goto again
    ${EndIf}
    Abort "Hot/Splice could not start unpacking. Check that the installation folder is writable and try again."
FunctionEnd

; For tests: ends the installer the way a crash would, at the step named in HOTSPLICE_TEST_STOP_AT.
!macro Step NAME
    !ifdef TEST_STOPS
        ReadEnvStr $0 "HOTSPLICE_TEST_STOP_AT"
        ${If} $0 == "${NAME}"
            System::Call 'kernel32::GetCurrentProcess() p .r1'
            System::Call 'kernel32::TerminateProcess(p r1, i 99)'
        ${EndIf}
        ClearErrors
    !endif
!macroend

!macro Place NAME
    Push "${NAME}"
    Push "${NAME}"
    Call Place
    !insertmacro Step "${NAME}"
!macroend

; Moves one unpacked file over the installed one. Windows does that in a single step, so the name always has a whole
; file. A virus scanner can hold a new file for a moment, so it tries for a few seconds.
Function Place
    Exch $2
    Exch
    Exch $3
    Push $0
    Push $1
    StrCpy $1 0
again:
    System::Call 'kernel32::MoveFileExW(w "${staging}\$3", w "$INSTDIR\$2", i ${replaceAndWriteThrough}) i .r0'
    ${If} $0 = 0
        IntOp $1 $1 + 1
        ${If} $1 < 20
            Sleep 250
            Goto again
        ${EndIf}
        DetailPrint "Could not replace $INSTDIR\$2"
        SetErrorLevel 1
        Abort "Hot/Splice could not replace one of its files. Close any program that uses it, then run this installer again."
    ${EndIf}
    Pop $1
    Pop $0
    Pop $3
    Pop $2
FunctionEnd

!macro ClearStaged NAME
    Delete "${staging}\${NAME}"
!macroend

; setup.sh supplies the names written by this installer.
Function ClearStaging
    ${If} $Stage == ""
        Return
    ${EndIf}
    !include "${CLEAR_FILES}"
!ifdef WINDOW_ID
    !insertmacro ClearStaged "window-command.exe"
!endif
    !insertmacro ClearStaged "Uninstall.exe"
    RMDir "${staging}"
    StrCpy $Stage ""
    ClearErrors
FunctionEnd

!macro PlaceFunctions UN
; An update can start while someone runs the installer. The mutex stays held until this installer ends.
Function ${UN}WaitForTurn
    System::Call 'kernel32::CreateMutexW(p 0, i 0, w "Local\PixelTools.Hotsplice.Installer") p .r0'
    ; With nobody to ask it waits a minute.
    StrCpy $2 0
    ${If} ${Silent}
        StrCpy $2 60000
    ${EndIf}
again:
    System::Call 'kernel32::WaitForSingleObject(p r0, i r2) i .r1'
    ; 0 and 0x80 both mean it is ours. The second one was held by an installer that was stopped.
    ${If} $1 != 0
    ${AndIf} $1 != 128
        ${IfNot} ${Silent}
            MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "Hot/Splice is already being installed or removed. Wait for that to finish, then choose Retry." IDRETRY again
        ${EndIf}
        SetErrorLevel 1
        Quit
    ${EndIf}
FunctionEnd
!macroend
!insertmacro PlaceFunctions ""
!insertmacro PlaceFunctions "un."

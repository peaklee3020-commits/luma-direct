Unicode true
!include "MUI2.nsh"
!include "FileFunc.nsh"
!include "login.nsh"
!define PRODUCT "Luma Direct"
!define APPKEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\LumaDirect"
Name "${PRODUCT}"
OutFile "..\dist\Luma-Direct-0.4.17-Windows-x64-Setup.exe"
InstallDir "$LOCALAPPDATA\Programs\Luma Direct"
InstallDirRegKey HKCU "${APPKEY}" "InstallLocation"
AllowRootDirInstall false
RequestExecutionLevel user
ManifestDPIAware true
SetFont /LANG=2052 "Microsoft YaHei UI" 9
ShowInstDetails nevershow
Var Previous
Var PreviousOwned
Var Created
Var Legacy
Var Problem
Var Stamp
Var Owned
Var Updating
Var Stage
Var Destination
SetCompressor /SOLID lzma
BrandingText "Luma Direct  0.4.17"
VIProductVersion "0.4.17.0"
VIAddVersionKey "ProductName" "Luma Direct"
VIAddVersionKey "FileDescription" "Luma Direct Setup"
VIAddVersionKey "FileVersion" "0.4.17"
VIAddVersionKey "LegalCopyright" "Luma Direct"
!define MUI_ICON "..\assets\Luma.ico"
!define MUI_UNICON "..\assets\Luma.ico"
!define MUI_ABORTWARNING
!define MUI_WELCOMEPAGE_TITLE "安装 Luma Direct"
!define MUI_WELCOMEPAGE_TEXT "将为当前用户安装 Luma Direct。$\r$\n$\r$\n下一步可选择安装位置。升级前请先退出正在运行的 Luma Direct。"
!insertmacro MUI_PAGE_WELCOME
!define MUI_PAGE_HEADER_TEXT "选择安装位置"
!define MUI_PAGE_HEADER_SUBTEXT "Luma Direct 将安装到下面的文件夹，仅供当前用户使用。"
!define MUI_DIRECTORYPAGE_TEXT_TOP "点击“浏览”选择其他位置，或直接输入文件夹路径。$\r$\n$\r$\n升级时默认沿用之前的安装位置。请选择专用文件夹，避免与已有文件重名。"
!define MUI_DIRECTORYPAGE_TEXT_DESTINATION "安装文件夹"
!define MUI_PAGE_CUSTOMFUNCTION_LEAVE DirectoryLeave
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!define MUI_FINISHPAGE_RUN "$INSTDIR\LumaDirect.exe"
!define MUI_FINISHPAGE_RUN_NOTCHECKED
!define MUI_FINISHPAGE_SHOWREADME
!define MUI_FINISHPAGE_SHOWREADME_NOTCHECKED
!define MUI_FINISHPAGE_SHOWREADME_TEXT "安装被控端虚拟显示驱动（需管理员权限）"
!define MUI_FINISHPAGE_SHOWREADME_FUNCTION DisplayDriverSetup
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "SimpChinese"

; This is the only path into the elevated driver helper. It is never called
; on a silent install or when starting the ordinary user application.
Function DisplayDriverSetup
 IfSilent done
 InitPluginsDir
 ClearErrors
 SetOutPath "$PLUGINSDIR"
 File "/oname=LumaDisplaySetup.exe" "..\dist\Luma-Direct-0.4.17-Windows-x64-Display-Setup.exe"
 IfErrors failed
 ExecShellWait "runas" "$PLUGINSDIR\LumaDisplaySetup.exe"
 IfErrors failed done
failed:
 MessageBox MB_ICONINFORMATION|MB_OK "Luma Direct 已安装。虚拟显示驱动尚未安装，可稍后单独运行驱动安装工具。"
done:
 SetOutPath "$INSTDIR"
FunctionEnd


; An existing folder can contain personal files. Only these three exact
; names belong to the installer. Keep an install-time stamp to distinguish
; a later user replacement from our own files during moves and removal.
!macro ReadStamp DIR FILE
 StrCpy $Stamp ""
 ClearErrors
 System::Call 'kernel32::GetFileAttributesW(w "${DIR}\${FILE}")i.r6'
 IntOp $6 $6 & 0x410 ; directories and reparse points are never our files
 ${If} $6 = 0
    GetFileTime "${DIR}\${FILE}" $6 $7
    FileOpen $5 "${DIR}\${FILE}" r
    ${IfNot} ${Errors}
        FileSeek $5 0 END $8
        FileClose $5
        ${IfNot} ${Errors}
            StrCpy $Stamp "$6.$7.$8"
        ${EndIf}
    ${EndIf}
 ${EndIf}
!macroend

!macro CheckOwned DIR FILE
 StrCpy $Owned 0
 !insertmacro ReadStamp "${DIR}" "${FILE}"
 ${If} $Stamp != ""
    ReadRegStr $0 HKCU "${APPKEY}" "File.${FILE}"
    ${If} $0 == $Stamp
    ${OrIf} $Legacy = 1
        StrCpy $Owned 1
    ${EndIf}
 ${EndIf}
!macroend

!macro Track FILE
 !insertmacro ReadStamp "$INSTDIR" "${FILE}"
 WriteRegStr HKCU "${APPKEY}" "File.${FILE}" "$Stamp"
!macroend

!macro RemoveOwned DIR FILE
 !insertmacro CheckOwned "${DIR}" "${FILE}"
 ${If} $Owned = 1
    Delete "${DIR}\${FILE}"
 ${EndIf}
!macroend

!macro RemoveProgram DIR OWNED_DIR
 !insertmacro RemoveOwned "${DIR}" "LumaDirect.exe"
 !insertmacro RemoveOwned "${DIR}" "THIRD_PARTY.txt"
 !insertmacro RemoveOwned "${DIR}" "Uninstall.exe"
 ${If} ${OWNED_DIR} = 1
    ; Nonrecursive, and only for a directory we created. User files stay.
    RMDir "${DIR}"
 ${EndIf}
!macroend

; Validate the entire registered location before using it as the source of
; an upgrade. A stale uninstaller may not remove a different installation.
!macro ReadRegistration
 SetShellVarContext current
 StrCpy $Legacy 0
 StrCpy $PreviousOwned 0
 StrCpy $Previous ""
 ReadRegStr $0 HKCU "${APPKEY}" "InstallLocation"
 ReadRegStr $1 HKCU "${APPKEY}" "DisplayName"
 ReadRegStr $2 HKCU "${APPKEY}" "DisplayIcon"
 ReadRegStr $3 HKCU "${APPKEY}" "UninstallString"
 StrLen $4 "$0"
 StrCpy $5 "$0" 2 1
 ${If} $4 > 3
 ${AndIf} $5 == ":\"
 ${AndIf} $1 == "${PRODUCT}"
 ${AndIf} $2 == "$0\LumaDirect.exe"
 ${AndIf} $3 == '"$0\Uninstall.exe"'
    GetFullPathName $1 "$0"
    ${If} $0 == $1
        StrCpy $Previous "$0"
        ReadRegDWORD $PreviousOwned HKCU "${APPKEY}" "CreatedDirectory"
        ReadRegDWORD $1 HKCU "${APPKEY}" "TrackedFiles"
        ${If} $1 != 1
        ${AndIf} ${FileExists} "$Previous\LumaDirect.exe"
        ${AndIf} ${FileExists} "$Previous\Uninstall.exe"
            ; Earlier releases wrote the same registration and file names
            ; but did not track individual timestamps or directory ownership.
            StrCpy $Legacy 1
        ${EndIf}
    ${EndIf}
 ${EndIf}
!macroend

Function .onInit
 ; NSIS discards an invalid /D= root before .onInit and otherwise falls
 ; back to the last registered path. Preserve the requested value so our
 ; validation also rejects it during a silent install.
 System::Call 'kernel32::GetCommandLineW()w.r0'
 StrLen $1 "$CMDLINE"
 StrCpy $2 "$0" 4 $1
 ${If} $2 == " /D="
    IntOp $1 $1 + 4
    StrCpy $INSTDIR "$0" "" $1
 ${EndIf}
 !insertmacro ReadRegistration
 StrCpy $Updating 0
 IfSilent 0 normal
 ${GetParameters} $0
 ClearErrors
 ${GetOptions} "$0" "/LUMAUPDATE=" $1
 IfErrors normal
 ; Only an existing registered installation can be updated in place.
 ${If} $Previous == ""
 ${OrIf} $Previous != $INSTDIR
    SetErrorLevel 2
    Abort
 ${EndIf}
 StrCpy $Updating 1
 IntOp $1 $1 + 0
 System::Call 'kernel32::OpenProcess(i 0x100000, i 0, i r1)p.r2'
 ${If} $2 P<> 0
    System::Call 'kernel32::WaitForSingleObject(p r2, i 30000)i.r3'
    System::Call 'kernel32::CloseHandle(p r2)'
    ${If} $3 != 0
        SetErrorLevel 2
        Abort
    ${EndIf}
 ${EndIf}
normal:
FunctionEnd

!macro VerifySlot FILE
 ${If} ${FileExists} "$INSTDIR\${FILE}"
    !insertmacro CheckOwned "$INSTDIR" "${FILE}"
    ${If} $Previous != $INSTDIR
    ${OrIf} $Owned != 1
        StrCpy $Problem "此文件夹已有同名文件 ${FILE}。请选择其他安装位置，原文件将保留。"
        Return
    ${EndIf}
 ${EndIf}
!macroend

!macro CheckInUse
 StrCpy $Problem ""
 ${If} $Previous != ""
 ${AndIf} ${FileExists} "$Previous\LumaDirect.exe"
    System::Call 'kernel32::CreateFileW(w "$Previous\LumaDirect.exe", i 0x40000000, i 0, p 0, i 3, i 0, p 0)p.r1'
    ${If} $1 P= -1
        StrCpy $Problem "请先退出正在运行的 Luma Direct，然后重试。"
    ${Else}
        System::Call 'kernel32::CloseHandle(p r1)'
    ${EndIf}
 ${EndIf}
!macroend

Function CheckDestination
 StrCpy $Problem "请选择本机磁盘上的文件夹，不能直接安装在磁盘根目录。"
 StrCpy $1 "$INSTDIR" 2 1
 ${If} $1 != ":\"
    Return
 ${EndIf}
 ; NSIS GetFullPathName requires the leaf to exist. The Win32 API also
 ; canonicalizes a yet-to-be-created directory on a clean installation.
 System::Call 'kernel32::GetFullPathNameW(w "$INSTDIR", i ${NSIS_MAX_STRLEN}, w .r0, p 0)i.r1'
 ${If} $1 <= 0
 ${OrIf} $1 >= ${NSIS_MAX_STRLEN}
    Return
 ${EndIf}
 StrCpy $1 "$0" 1 -1
 ${If} $1 == "\"
    StrCpy $0 "$0" -1
 ${EndIf}
 StrLen $1 "$0"
 ${If} $1 <= 3
    Return
 ${EndIf}
 ${If} $1 > 243
    StrCpy $Problem "安装路径过长，请选择较短的文件夹路径。"
    Return
 ${EndIf}
 StrCpy $INSTDIR "$0"
 System::Call 'kernel32::GetFileAttributesW(w "$INSTDIR")i.r2'
 ${If} $2 != -1
    IntOp $3 $2 & 0x410
    ${If} $3 != 16
        StrCpy $Problem "此位置不是普通文件夹，请选择其他安装位置。"
        Return
    ${EndIf}
 ${EndIf}
 !insertmacro VerifySlot "LumaDirect.exe"
 !insertmacro VerifySlot "THIRD_PARTY.txt"
 !insertmacro VerifySlot "Uninstall.exe"
 !insertmacro CheckInUse
FunctionEnd

Function DirectoryLeave
 Call CheckDestination
 ${If} $Problem != ""
    MessageBox MB_OK|MB_ICONEXCLAMATION "$Problem"
    Abort
 ${EndIf}
FunctionEnd

!macro Link ITEM
 ${IfNot} ${FileExists} "${ITEM}"
    CreateShortCut "${ITEM}" "$INSTDIR\LumaDirect.exe" "" "" 0 SW_SHOWNORMAL "" "${LUMA_LINK_LABEL}"
 ${EndIf}
!macroend

!macro RejectProblem
 ${If} $Problem != ""
    MessageBox MB_OK|MB_ICONEXCLAMATION "$Problem" /SD IDOK
    SetErrorLevel 2
    Abort
 ${EndIf}
!macroend

; All changes are confined to the same volume and to the three tracked files.
; Retain the old bytes until the new binary has passed its offline check and launched.
!macro UpdateSlot FILE SLOT
 ClearErrors
 Rename "$INSTDIR\${FILE}" "$Stage\${SLOT}"
 IfErrors updateFailed
 Rename "$Stage\${FILE}" "$INSTDIR\${FILE}"
 IfErrors updateFailed
!macroend

!macro RollbackSlot FILE SLOT
 ${If} ${FileExists} "$Stage\${SLOT}"
    System::Call 'kernel32::MoveFileExW(w "$Stage\${SLOT}", w "$INSTDIR\${FILE}", i 1)i.r1'
 ${EndIf}
!macroend

Section "Luma Direct"
 Call CheckDestination
 !insertmacro RejectProblem
 StrCpy $Created 1
 ${If} $INSTDIR == $Previous
    StrCpy $Created $PreviousOwned
 ${ElseIf} ${FileExists} "$INSTDIR\*.*"
    StrCpy $Created 0
 ${EndIf}
 StrCpy $Destination "$INSTDIR"
 ${If} $Updating = 1
    ClearErrors
    GetTempFileName $Stage "$INSTDIR"
    IfErrors updateStartFailed
    Delete "$Stage"
    CreateDirectory "$Stage"
    IfErrors updateStartFailed
    StrCpy $Destination "$Stage"
 ${EndIf}
 ClearErrors
 SetOutPath "$Destination"
 IfErrors writeFailure
 File "..\target\native\LumaDirect.exe"
 File "..\target\THIRD_PARTY.txt"
 WriteUninstaller "$Destination\Uninstall.exe"
 ${If} ${Errors}
writeFailure:
    ${If} $Updating = 1
       Goto updateFailed
    ${EndIf}
    SetErrorLevel 2
    Abort "无法写入安装文件。请检查目标文件夹的权限和可用空间。"
 ${EndIf}

 ${If} $Updating = 1
    SetOutPath "$INSTDIR"
    ClearErrors
    ExecWait '"$Stage\LumaDirect.exe" --check-install' $0
    IfErrors updateFailed
    ${If} $0 != 0
        Goto updateFailed
    ${EndIf}
    !insertmacro UpdateSlot "THIRD_PARTY.txt" "notice.old"
    !insertmacro UpdateSlot "Uninstall.exe" "remove.old"
    !insertmacro UpdateSlot "LumaDirect.exe" "luma.old"
    ClearErrors
    Exec '"$INSTDIR\LumaDirect.exe" --relaunch-after-update'
    IfErrors updateFailed
    Delete "$Stage\luma.old"
    Delete "$Stage\remove.old"
    Delete "$Stage\notice.old"
    RMDir "$Stage"
    Goto register
 ${EndIf}
 ${If} $Previous != ""
    !insertmacro ManageLumaShortcut "$SMPROGRAMS\Luma Direct.lnk" "$Previous\LumaDirect.exe" Application "$INSTDIR"
    !insertmacro ManageLumaShortcut "$DESKTOP\Luma Direct.lnk" "$Previous\LumaDirect.exe" Application "$INSTDIR"
    ${If} $Previous != $INSTDIR
        ; Preserve explicit opt-in. Never create a login item at install time.
        !insertmacro ManageLumaShortcut "$SMSTARTUP\Luma Direct.lnk" "$Previous\LumaDirect.exe" Login "$INSTDIR"
        !insertmacro RemoveProgram "$Previous" $PreviousOwned
    ${EndIf}
 ${EndIf}
 !insertmacro Link "$SMPROGRAMS\Luma Direct.lnk"
 !insertmacro Link "$DESKTOP\Luma Direct.lnk"
register:
 WriteRegStr HKCU "${APPKEY}" "DisplayName" "${PRODUCT}"
 WriteRegStr HKCU "${APPKEY}" "InstallLocation" "$INSTDIR"
 WriteRegStr HKCU "${APPKEY}" "DisplayVersion" "0.4.17"
 WriteRegStr HKCU "${APPKEY}" "DisplayIcon" "$INSTDIR\LumaDirect.exe"
 WriteRegStr HKCU "${APPKEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
 WriteRegDWORD HKCU "${APPKEY}" "NoModify" 1
 WriteRegDWORD HKCU "${APPKEY}" "NoRepair" 1
 WriteRegDWORD HKCU "${APPKEY}" "CreatedDirectory" $Created
 !insertmacro Track "LumaDirect.exe"
 !insertmacro Track "THIRD_PARTY.txt"
 !insertmacro Track "Uninstall.exe"
 WriteRegDWORD HKCU "${APPKEY}" "TrackedFiles" 1
 Goto done
updateFailed:
 SetOutPath "$INSTDIR"
 !insertmacro RollbackSlot "LumaDirect.exe" "luma.old"
 !insertmacro RollbackSlot "Uninstall.exe" "remove.old"
 !insertmacro RollbackSlot "THIRD_PARTY.txt" "notice.old"
 Delete "$Stage\LumaDirect.exe"
 Delete "$Stage\THIRD_PARTY.txt"
 Delete "$Stage\Uninstall.exe"
 RMDir "$Stage"
updateStartFailed:
 Exec '"$INSTDIR\LumaDirect.exe" --update-failed'
 SetErrorLevel 2
 Abort
done:
SectionEnd

Function un.onInit
 !insertmacro ReadRegistration
 ${If} $Previous == ""
 ${OrIf} $Previous != $INSTDIR
    MessageBox MB_OK|MB_ICONSTOP "当前目录与已登记的安装位置不同。请从系统的已安装应用中卸载。" /SD IDOK
    SetErrorLevel 2
    Abort
 ${EndIf}
FunctionEnd

Section "Uninstall"
 !insertmacro CheckInUse
 !insertmacro RejectProblem
 !insertmacro RemoveLumaLogin "$SMSTARTUP\Luma Direct.lnk" "$INSTDIR\LumaDirect.exe"
 !insertmacro ManageLumaShortcut "$SMPROGRAMS\Luma Direct.lnk" "$INSTDIR\LumaDirect.exe" Application ""
 !insertmacro ManageLumaShortcut "$DESKTOP\Luma Direct.lnk" "$INSTDIR\LumaDirect.exe" Application ""
 !insertmacro RemoveProgram "$INSTDIR" $PreviousOwned
 DeleteRegKey HKCU "${APPKEY}"
 DeleteRegKey HKCU "Software\Luma Direct"
SectionEnd

; Never resolve or run a shortcut. Update or remove an existing item only
; if its target, arguments, label and normal window mode still match.
!include LogicLib.nsh
!include Win\COM.nsh

!define LUMA_LINK_LABEL "Luma Direct · 打开应用"
!define LUMA_LOGIN_LABEL "Luma Direct · 登录时打开"

!macro RemoveLumaLogin ITEM PROGRAM
 !insertmacro ManageLumaShortcut "${ITEM}" "${PROGRAM}" Login ""
!macroend

!macro ManageLumaShortcut ITEM PROGRAM ROLE DEST
 !if "${ROLE}" == "Login"
    !define /redef LUMA_EXPECTED_LABEL "${LUMA_LOGIN_LABEL}"
 !else
    !define /redef LUMA_EXPECTED_LABEL "${LUMA_LINK_LABEL}"
 !endif
 ${If} ${FileExists} "${ITEM}"
    System::Store "s"
    System::Call 'ole32::CoInitialize(p0)i.r9'
    StrCpy $0 0
    StrCpy $1 0
    StrCpy $8 0
    !insertmacro ComHlpr_CreateInProcInstance ${CLSID_ShellLink} ${IID_IShellLink} r0 ""
    ${If} $0 P<> 0
        ${IUnknown::QueryInterface} $0 '("${IID_IPersistFile}",.r1)'
        ${If} $1 P<> 0
            ${IPersistFile::Load} $1 '("${ITEM}",${STGM_READ}).r2'
            ${If} $2 = 0
                ; SLGP_RAWPATH: no path search or interactive resolution.
                ${IShellLink::GetPath} $0 '(.r3,${NSIS_MAX_STRLEN},0,4).r2'
                ; Legacy ANSI LinkInfo records can lose Chinese characters.
                ; Use the stored Unicode shell item path in that case.
                System::Call 'shlwapi::StrChrW(w r3, i 63)p.r6'
                ${If} $6 P<> 0
                    StrCpy $5 0
                    ${IShellLink::GetIDList} $0 '(.r5)'
                    ${If} $5 P<> 0
                        System::Call 'shell32::SHGetPathFromIDListW(p r5, w .r3)'
                        System::Call 'ole32::CoTaskMemFree(p r5)'
                    ${EndIf}
                ${EndIf}
                ${IShellLink::GetDescription} $0 '(.r4,${NSIS_MAX_STRLEN}).r5'
                ${IShellLink::GetArguments} $0 '(.r6,${NSIS_MAX_STRLEN}).r7'
                !if "${ROLE}" == "Application"
                    ; 0.3.1 used the default blank shortcut description.
                    ${If} $Legacy = 1
                    ${AndIf} $4 == ""
                        StrCpy $4 "${LUMA_EXPECTED_LABEL}"
                    ${EndIf}
                !endif
                ${If} $2 = 0
                ${AndIf} $3 == "${PROGRAM}"
                ${AndIf} $5 = 0
                ${AndIf} $4 == "${LUMA_EXPECTED_LABEL}"
                ${AndIf} $7 >= 0
                ${AndIf} $6 == ""
                    ${IShellLink::GetShowCmd} $0 '(.r3).r2'
                    ${If} $2 = 0
                    ${AndIf} $3 = 1
                        !if "${DEST}" == ""
                            StrCpy $8 1
                        !else
                            ${IShellLink::SetPath} $0 '("${DEST}\LumaDirect.exe").r2'
                            ${IShellLink::SetWorkingDirectory} $0 '("${DEST}").r3'
                            ${IShellLink::SetDescription} $0 '("${LUMA_EXPECTED_LABEL}").r4'
                            ${If} $2 = 0
                            ${AndIf} $3 = 0
                            ${AndIf} $4 = 0
                                ${IPersistFile::Save} $1 '("${ITEM}",1)'
                            ${EndIf}
                        !endif
                    ${EndIf}
                ${EndIf}
            ${EndIf}
            ${IUnknown::Release} $1 ""
        ${EndIf}
        ${IUnknown::Release} $0 ""
    ${EndIf}
    ${If} $9 >= 0
        System::Call 'ole32::CoUninitialize()'
    ${EndIf}
    ${If} $8 = 1
        Delete "${ITEM}"
    ${EndIf}
    System::Store "l"
 ${EndIf}
 !undef LUMA_EXPECTED_LABEL
!macroend

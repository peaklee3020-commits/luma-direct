Unicode true
!include "..\packaging\login.nsh"
Name "Luma Direct login fixture"
OutFile "${TEST_OUTPUT}"
RequestExecutionLevel user
SilentInstall silent
Section
 !insertmacro RemoveLumaLogin "$EXEDIR\Startup\Luma Direct.lnk" "$EXEDIR\LumaDirect.exe"
 !insertmacro RemoveLumaLogin "$EXEDIR\Other\Luma Direct.lnk" "$EXEDIR\LumaDirect.exe"
 !insertmacro RemoveLumaLogin "$EXEDIR\Foreign\Luma Direct.lnk" "$EXEDIR\LumaDirect.exe"
SectionEnd

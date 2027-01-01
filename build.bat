@echo off
setlocal
set "PATH=%PATH%;%ProgramFiles(x86)%\Microsoft Visual Studio\Installer"
cd /d "%~dp0"
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath`) do set "VS=%%i"
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
if not exist obj mkdir obj
set "BLOOD_EXE="
where blood >nul 2>&1 && set "BLOOD_EXE=blood"
if not defined BLOOD_EXE if exist "%LOCALAPPDATA%\Programs\Blood\bin\blood.exe" set "BLOOD_EXE=%LOCALAPPDATA%\Programs\Blood\bin\blood.exe"
if defined BLOOD_EXE if exist "blood\fx\package.blood" (
  pushd blood\fx
  "%BLOOD_EXE%" build blood_fx --emit cdylib -o "..\..\blood_fx.dll" || (popd & exit /b 1)
  popd
)
set "version=1.0.0"
if defined NOCTURNE_VERSION set "version=%NOCTURNE_VERSION%"
>obj\version.h echo #define NOCTURNE_VERSION "%version%"
>>obj\version.h echo #define NOCTURNE_FILE_VERSION %version:.=,%,0
rc /nologo /fo obj\app.res src\app.rc || exit /b 1
cl /nologo /std:c++20 /utf-8 /EHsc /W4 /O1 /GL /MT /DNDEBUG /Foobj\ src\*.cpp obj\app.res /FeNocturne.exe ^
  /link /LTCG /OPT:REF /OPT:ICF /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /MANIFESTINPUT:src\app.manifest ^
  user32.lib gdi32.lib shell32.lib comdlg32.lib advapi32.lib ole32.lib oleaut32.lib uuid.lib ^
  d3d11.lib dxgi.lib dcomp.lib dwmapi.lib mfplat.lib mfuuid.lib wtsapi32.lib mfreadwrite.lib comctl32.lib shlwapi.lib gdiplus.lib delayimp.lib /DELAYLOAD:gdiplus.dll

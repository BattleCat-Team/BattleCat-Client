@echo off
rem Builds BattleCat.sln (Release x64) and puts the client package together in output\client.
setlocal EnableExtensions
cd /d "%~dp0"

where cargo >nul 2>nul || (echo Rust is missing: install it from https://rustup.rs with the MSVC toolchain. & goto failed)

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (echo Install Visual Studio 2026 with "Desktop development with C++". & goto failed)
set "MSBUILD="
for /f "usebackq delims=" %%M in (`"%VSWHERE%" -latest -products * -requires Microsoft.Component.MSBuild Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find MSBuild\**\Bin\MSBuild.exe`) do if not defined MSBUILD set "MSBUILD=%%M"
if not defined MSBUILD (echo Visual Studio is missing "Desktop development with C++" ^(MSVC and link.exe^). & goto failed)

echo Building BattleCat.sln (Release ^| x64)...
"%MSBUILD%" BattleCat.sln /m /nologo /verbosity:minimal /t:Build /p:Configuration=Release /p:Platform=x64
if errorlevel 1 goto failed

set "OUT=%~dp0output\client"
if exist "%OUT%" rmdir /s /q "%OUT%"
mkdir "%OUT%\inject" "%OUT%\BattlEye" "%OUT%\battlecat\licenses" || goto failed
call :copy "build\cargo\release\battlecat-launcher.exe" "BattleCatLauncher.exe" || goto failed
call :copy "build\bin\Release\BattleCatV2.dll" "inject\BattleCat.dll" || goto failed
call :copy "build\bin\Release\upc_r2_loader64.dll" "upc_r2_loader64.dll" || goto failed
call :copy "build\bin\Release\uplay_r264.dll" "uplay_r264.dll" || goto failed
call :copy "client\package\BattlEye\BELauncher.ini" "BattlEye\BELauncher.ini" || goto failed
call :copy "THIRD-PARTY-NOTICES.txt" "battlecat\licenses\THIRD_PARTY.txt" || goto failed

echo.
echo Ready: copy the CONTENTS of output\client into your game folder, next to XDefiant.exe.
if not defined BATTLECAT_NO_PAUSE pause
exit /b 0

:copy
if not exist "%~1" (echo Missing build output: %~1 & exit /b 1)
copy /y "%~1" "%OUT%\%~2" >nul
exit /b %errorlevel%

:failed
echo.
echo Build failed. See the error above.
if not defined BATTLECAT_NO_PAUSE pause
exit /b 1

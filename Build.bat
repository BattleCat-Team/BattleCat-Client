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

if not defined BATTLECAT_SERVER_PROJECT if exist "%~dp0..\BattleCat (Server)\server\gameserver\Cargo.toml" set "BATTLECAT_SERVER_PROJECT=%~dp0..\BattleCat (Server)"
if not defined BATTLECAT_SERVER_PROJECT if exist "%~dp0..\BattleCat-Server\server\gameserver\Cargo.toml" set "BATTLECAT_SERVER_PROJECT=%~dp0..\BattleCat-Server"
if not defined BATTLECAT_SERVER_PROJECT goto package
echo Building the P2P host program...
cargo build --release --locked --manifest-path "%BATTLECAT_SERVER_PROJECT%\server\gameserver\Cargo.toml" --target-dir "build\cargo-host"
if errorlevel 1 goto failed

:package
set "OUT=%~dp0output\client"
if exist "%OUT%" rmdir /s /q "%OUT%"
mkdir "%OUT%\inject" "%OUT%\BattlEye" "%OUT%\battlecat\licenses" || goto failed
call :copy "build\cargo\release\battlecat-launcher.exe" "BattleCatLauncher.exe" || goto failed
call :copy "build\bin\Release\BattleCatV2.dll" "inject\BattleCat.dll" || goto failed
call :copy "build\bin\Release\upc_r2_loader64.dll" "upc_r2_loader64.dll" || goto failed
call :copy "build\bin\Release\uplay_r264.dll" "uplay_r264.dll" || goto failed
call :copy "client\package\BattlEye\BELauncher.ini" "BattlEye\BELauncher.ini" || goto failed
call :copy "THIRD-PARTY-NOTICES.txt" "battlecat\licenses\THIRD_PARTY.txt" || goto failed
if not defined BATTLECAT_SERVER_PROJECT goto done
set "HOST_STAGE=%~dp0build\host-stage"
if exist "%HOST_STAGE%" rmdir /s /q "%HOST_STAGE%"
mkdir "%HOST_STAGE%\data" || goto failed
copy /y "%BATTLECAT_SERVER_PROJECT%\THIRD-PARTY-NOTICES.txt" "%HOST_STAGE%\THIRD_PARTY_HOST.txt" >nul || goto failed
copy /y "build\cargo-host\release\battlecat-gameserver.exe" "%HOST_STAGE%\BattleCatHost.exe" >nul || goto failed
copy /y "%BATTLECAT_SERVER_PROJECT%\data\data-packs.json" "%HOST_STAGE%\data\data-packs.json" >nul || goto failed
for %%D in (builds content) do xcopy /e /i /q /y "%BATTLECAT_SERVER_PROJECT%\data\%%D" "%HOST_STAGE%\data\%%D" >nul || goto failed
tar.exe -a -cf "%OUT%\battlecat\host.zip" -C "%HOST_STAGE%" . || goto failed
rmdir /s /q "%HOST_STAGE%"

:done

echo.
echo Ready: copy the CONTENTS of output\client into your game folder, next to XDefiant.exe.
if not defined BATTLECAT_NO_PAUSE pause
exit /b 0

:copy
if exist "%~1" goto do_copy
echo Missing build output: %~1
exit /b 1
:do_copy
copy /y "%~1" "%OUT%\%~2" >nul
exit /b %errorlevel%

:failed
echo.
echo Build failed. See the error above.
if not defined BATTLECAT_NO_PAUSE pause
exit /b 1

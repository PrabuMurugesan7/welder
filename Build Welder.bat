@echo off
setlocal EnableExtensions DisableDelayedExpansion
set "SOURCE=%~dp0."
for %%I in ("%~dp0..\build\welder") do set "BUILD=%%~fI"
set "PACKAGE=%~dp0dist\Welder"

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto :missingTools
for /f "usebackq delims=" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%I"
if not defined VSROOT goto :missingTools

call "%VSROOT%\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64
if errorlevel 1 goto :failed

set "CMAKE=%VSROOT%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
if not exist "%CMAKE%" set "CMAKE=cmake.exe"
set "NINJA=%VSROOT%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"
if exist "%NINJA%" for %%I in ("%NINJA%") do set "PATH=%%~dpI;%PATH%"

if not exist "%BUILD%\CMakeCache.txt" (
    "%CMAKE%" -S "%SOURCE%" -B "%BUILD%" -G Ninja -DCMAKE_BUILD_TYPE=Release ^
        "-DCMAKE_CXX_FLAGS=/DWIN32 /D_WINDOWS /GR /EHsc /D_USE_MATH_DEFINES /utf-8" ^
        "-DCMAKE_EXE_LINKER_FLAGS=/ENTRY:mainCRTStartup /STACK:16777216"
    if errorlevel 1 goto :failed
)

"%CMAKE%" --build "%BUILD%" --parallel 8 --target welder_ui welder welder_manual
if errorlevel 1 goto :failed

python.exe "%SOURCE%\tools\windows\bundle_pipeline_python.py" "%BUILD%" "%PACKAGE%"
if errorlevel 1 goto :failed

call :copyScriptTools "%BUILD%\tools"
if errorlevel 1 goto :failed
call :copyScriptTools "%PACKAGE%\tools"
if errorlevel 1 goto :failed

if not exist "%PACKAGE%\bin" mkdir "%PACKAGE%\bin"
if exist "%BUILD%\alembic-tools\abcconvert.exe" (
    xcopy "%BUILD%\alembic-tools" "%PACKAGE%\bin\alembic-tools" /E /I /Y /Q >nul
    if errorlevel 1 goto :failed
)
copy /Y "%BUILD%\welder_ui.exe" "%PACKAGE%\bin\" >nul
if errorlevel 1 goto :failed
copy /Y "%BUILD%\welder.exe" "%PACKAGE%\bin\" >nul
if errorlevel 1 goto :failed
copy /Y "%BUILD%\Welder-Manual.html" "%PACKAGE%\" >nul
if errorlevel 1 goto :failed
xcopy "%BUILD%\fonts" "%PACKAGE%\bin\fonts" /E /I /Y /Q >nul
if errorlevel 1 goto :failed

echo.
echo Build complete. Editor: "%BUILD%\welder_ui.exe"
echo Welder.bat has been refreshed to use the updated package.
pause
exit /b 0

:copyScriptTools
if not exist "%~1" mkdir "%~1"
copy /Y "%SOURCE%\tools\nk_compare.py" "%~1\" >nul
if errorlevel 1 exit /b 1
copy /Y "%SOURCE%\tools\nk2strata.py" "%~1\" >nul
if errorlevel 1 exit /b 1
xcopy "%SOURCE%\tools\python" "%~1\python" /E /I /Y /Q >nul
if errorlevel 1 exit /b 1
exit /b 0

:missingTools
echo Visual Studio 2022 or Build Tools with the Desktop development with C++ workload is required.
goto :failed

:failed
echo.
echo Build or packaging failed. If Welder is running, close it before retrying.
pause
exit /b 1

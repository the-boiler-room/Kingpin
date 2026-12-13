@rem Runs a command with an auto-detected Visual Studio 2022 x86 compiler (MSVC 14.x) and Windows 10/11 SDK.
@rem Used by build-opt.cmd / opt.mak; retail-layout builds stay on VC6.
@rem Override VCT / WSDK / WV to force a specific installation or version.
@setlocal
@if defined VCT goto have_vct
@for %%B in ("C:\Program Files (x86)\Microsoft Visual Studio\2022" "C:\Program Files\Microsoft Visual Studio\2022") do @(
    @for %%E in (BuildTools Community Professional Enterprise) do @call :probe_vct "%%~B\%%E\VC\Tools\MSVC"
)
:have_vct
@if not defined WSDK set "WSDK=C:\Program Files (x86)\Windows Kits\10"
@if defined WV goto have_wv
@if exist "%WSDK%\Include" (
    @for /f "delims=" %%K in ('dir /b /ad /on "%WSDK%\Include\10.*" 2^>nul') do @(
        @if exist "%WSDK%\Include\%%K\ucrt\stdio.h" if exist "%WSDK%\Lib\%%K\um\x86\kernel32.lib" set "WV=%%K"
    )
)
:have_wv
@if not exist "%VCT%\bin\Hostx64\x86\cl.exe" goto nocl
@if not exist "%WSDK%\Include\%WV%\ucrt\stdio.h" goto nosdk
@if not exist "%WSDK%\Lib\%WV%\um\x86\kernel32.lib" goto nosdk
@set "PATH=%VCT%\bin\Hostx64\x86;%VCT%\bin\Hostx64\x64;%WSDK%\bin\%WV%\x64;%PATH%"
@set "INCLUDE=%VCT%\include;%WSDK%\Include\%WV%\ucrt;%WSDK%\Include\%WV%\um;%WSDK%\Include\%WV%\shared"
@set "LIB=%VCT%\lib\x86;%WSDK%\Lib\%WV%\ucrt\x86;%WSDK%\Lib\%WV%\um\x86"
@%*
@exit /b %errorlevel%

:probe_vct
@if defined VCT exit /b 0
@if not exist "%~1" exit /b 0
@for /f "delims=" %%V in ('dir /b /ad /on "%~1" 2^>nul') do @(
    @if exist "%~1\%%V\bin\Hostx64\x86\cl.exe" set "VCT=%~1\%%V"
)
@exit /b 0

:nocl
@echo vc14env: no VS 2022 x86 compiler under "%VCT%" 1>&2
@exit /b 1

:nosdk
@echo vc14env: no Windows SDK "%WV%" under "%WSDK%" 1>&2
@exit /b 1

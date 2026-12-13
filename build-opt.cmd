@echo off
rem modern-optimized branch: builds build-opt\ref_gl\ref_gl.dll with MSVC 14.44 (VS 2022 Build Tools), see opt.mak.
rem   build-opt.cmd            (or: build-opt.cmd clean)
setlocal
cd /d "%~dp0"
call tools\vc14env.cmd nmake /nologo /f opt.mak %*

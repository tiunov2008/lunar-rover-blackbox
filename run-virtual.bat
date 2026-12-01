@echo off
rem Без платы: настоящая прошивка на этом компьютере (виртуальная плата) + мост + страница.
rem Ровером рулите клавишами в окне виртуальной платы. Подробности в start.py
chcp 65001 >nul
cd /d "%~dp0"
where py >nul 2>nul
if %errorlevel%==0 (py start.py --virtual %*) else (python start.py --virtual %*)
if errorlevel 1 pause

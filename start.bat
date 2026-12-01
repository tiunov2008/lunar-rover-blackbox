@echo off
rem Демо на ноутбуке: страница + мост Wokwi. Подробности в start.py
chcp 65001 >nul
cd /d "%~dp0"
where py >nul 2>nul
if %errorlevel%==0 (py start.py %*) else (python start.py %*)
if errorlevel 1 pause

@echo off
cd /d "%~dp0"
set PYTHONPATH=tools
start "" /b "local\video_scene_env\Scripts\pythonw.exe" -m video_scene review

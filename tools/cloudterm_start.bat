@echo off
chcp 65001 >nul
cd /d "%~dp0.."
title CloudTerm 中继服务
echo ============================================
echo   CloudTerm 中继  (Ctrl+C 停止)
echo ============================================
echo.
echo 本机 IP（设备 host 填这个，取 192.168 那段）:
ipconfig | findstr /C:"192.168"
echo.
echo 监听 0.0.0.0:2323   token=testtoken
echo 设备端:  wifi 连 2.4G 热点  ^|  host ^<上面IP^> 2323  ^|  token testtoken
echo.
echo --------------------------------------------
python tools\cloudterm_server.py --host 0.0.0.0 --port 2323 --token testtoken
echo.
echo 中继已退出。
pause

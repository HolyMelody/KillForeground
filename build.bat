@echo off
chcp 65001 >nul
setlocal

set CSC=%WINDIR%\Microsoft.NET\Framework64\v4.0.30319\csc.exe
if not exist "%CSC%" (
    echo [错误] 找不到 .NET Framework 编译器：%CSC%
    echo 请确认系统已安装 .NET Framework 4.x。
    pause
    exit /b 1
)

if not exist "bin" mkdir "bin"

echo 正在编译...
"%CSC%" /target:winexe /optimize+ /platform:anycpu ^
    /r:System.dll /r:System.Core.dll /r:System.Windows.Forms.dll /r:System.Drawing.dll ^
    /out:"bin\结束前台程序.exe" "结束前台程序.cs"

if errorlevel 1 (
    echo.
    echo [失败] 编译未通过。
    pause
    exit /b 1
)

echo.
echo [成功] 已生成 bin\结束前台程序.exe
for %%F in ("bin\结束前台程序.exe") do echo        大小 %%~zF 字节
echo.
echo 安装到本机并设置开机自启：运行 install.ps1
pause
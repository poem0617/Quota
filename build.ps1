#!/usr/bin/env pwsh
#Requires -Version 7.0
param(
    [ValidateSet('Release', 'Debug')]
    [string]$Config = 'Release',
    [switch]$SkipDownload
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$Root = $PSScriptRoot
$BuildDir = Join-Path $Root 'build'
$DepsDir = Join-Path $BuildDir 'deps'
$WebView2Dir = Join-Path $DepsDir 'webview2'
$JsonDir = Join-Path $DepsDir 'nlohmann_json'

# Pinned dependency versions (matches README.md)
$WebView2Version = '1.0.2903.40'
$JsonVersion = '3.11.3'

New-Item -ItemType Directory -Force -Path $DepsDir | Out-Null

if (-not $SkipDownload) {
    if (-not (Test-Path (Join-Path $WebView2Dir 'build/native/include/WebView2.h'))) {
        # Save as .zip so Expand-Archive extracts cleanly on PowerShell 7
        $zipPath = Join-Path $DepsDir "Microsoft.Web.WebView2.$WebView2Version.zip"
        $url = "https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2/$WebView2Version"
        Write-Host "Downloading Microsoft.Web.WebView2 $WebView2Version..."
        Invoke-WebRequest -Uri $url -OutFile $zipPath
        $hash = (Get-FileHash -Algorithm SHA256 $zipPath).Hash
        Write-Host "WebView2 NuGet SHA256: $hash"
        Expand-Archive -Path $zipPath -DestinationPath $WebView2Dir -Force
    }

    if (-not (Test-Path (Join-Path $JsonDir 'include/nlohmann/json.hpp'))) {
        $jsonHeaderDir = Join-Path $JsonDir 'include/nlohmann'
        New-Item -ItemType Directory -Force -Path $jsonHeaderDir | Out-Null
        $jsonUrl = "https://github.com/nlohmann/json/releases/download/v$JsonVersion/json.hpp"
        Write-Host "Downloading nlohmann/json $JsonVersion..."
        Invoke-WebRequest -Uri $jsonUrl -OutFile (Join-Path $jsonHeaderDir 'json.hpp')
    }
}

Write-Host "Configuring CMake ($Config) with Ninja..."
cmake -S $Root -B $BuildDir -G Ninja `
    "-DCMAKE_BUILD_TYPE=$Config" `
    "-DWEBVIEW2_SDK_DIR=$WebView2Dir" `
    "-DNLOHMANN_JSON_INCLUDE_DIR=$JsonDir/include"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "Building Quota..."
cmake --build $BuildDir
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "Build complete. Artifacts are in: $(Join-Path $BuildDir 'bin')"

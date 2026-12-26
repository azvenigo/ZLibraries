<#
.SYNOPSIS
    Builds all ZLibraries tools, drops a dated 7z on the build share, and optionally
    publishes it as a GitHub release.

.DESCRIPTION
    Builds with cmake_build.bat; -Publish makes the archive and the GitHub release in one pass.

.EXAMPLE
    .\build-deploy.ps1                    # build + archive to the build share
    .\build-deploy.ps1 -Publish           # ...and push a GitHub release
    .\build-deploy.ps1 -SkipBuild         # archive whatever is already staged
    .\build-deploy.ps1 -Release           # build, then publish each updatable tool to
                                          #    www.azvenigo.com/tools/<app>/ and the version service
    .\build-deploy.ps1 -Release -Tools Reader   # ...publishing only the tools named

    -Release stamps the build with the current time as its version (ZBUILD_VERSION, see
    common_app_version in CMakeLists_Common.txt) and publishes every tool in $ReleaseTools through
    ZRelease.ps1. A running copy of an older build then mentions the new one on exit, and
    "<tool> --update" swaps it in.
#>
[CmdletBinding()]
param(
    [ValidateSet('Release', 'Debug')]
    [string] $Configuration = 'Release',
    [string] $DeployRoot,                 # default: ZLibraries under $ZReleaseBuilds (see ZRelease.ps1)
    [switch] $Publish,
    [switch] $SkipBuild,
    [switch] $Release,
    [string[]] $Tools                     # with -Release: publish only these (default: every tool in $ReleaseTools)
)

$ErrorActionPreference = 'Stop'
$ProgressPreference    = 'SilentlyContinue'   # PS 5.1 uploads crawl with the bar on

# ============================================================================
#  ZLibraries
# ============================================================================

$projectRoot = $PSScriptRoot
. (Join-Path $projectRoot 'ZRelease.ps1')      # shared build helpers and publishing
if (-not $DeployRoot) {
    Assert-ReleaseSetting 'ZReleaseBuilds'
    $DeployRoot = Join-Path $ZReleaseBuilds 'ZLibraries'
}
$buildBat   = Join-Path $projectRoot 'cmake_build.bat'
$staging     = Join-Path $projectRoot 'build\ZLibraries_Release'

# The tools that check for updates: exe name -> the name the version service knows it by. Each one
# calls common_app_version() in its CMakeLists with the same name.
$ReleaseTools = [ordered]@{ 'ZFileTool' = 'zfiletool'; 'Reader' = 'reader'; 'ZNetTool' = 'znettool' }

if ($Tools -and -not $Release) { throw "-Tools only applies with -Release." }
if (-not $Tools) { $Tools = @($ReleaseTools.Keys) }
foreach ($t in $Tools) {
    if (-not $ReleaseTools.Contains($t)) { throw "Unknown tool '$t'. Releasable: $($ReleaseTools.Keys -join ', ')." }
}

if ($Release) {
    if ($SkipBuild) { throw "-Release builds its own version stamp; it can't be combined with -SkipBuild." }
    if ($Configuration -ne 'Release') { throw "-Release publishes Release builds only." }
    $version = New-BuildVersion
    $env:ZBUILD_VERSION = $version      # read by common_app_version() when cmake configures
    Write-Host "Release version $version"
}

if ($SkipBuild) {
    Write-Host "Skipping build; deploying what is already in $staging"
} else {
    if (-not (Test-Path -LiteralPath $buildBat)) { throw "cmake_build.bat not found at $buildBat." }

    # cmake_build.bat copies into it without clearing it, so anything an older build left there
    # would ship again.
    if (Test-Path -LiteralPath $staging) { Remove-Item -LiteralPath $staging -Recurse -Force }

    $batArgs = @('all', '-build')
    if ($Configuration -eq 'Debug') { $batArgs += '-debug' }

    Write-Host "Building all tools ($Configuration) via cmake_build.bat"
    # Merge stderr inside cmd: under $ErrorActionPreference = 'Stop', PowerShell 5.1 turns any
    # native stderr line into a terminating error.
    cmd.exe /c "`"$buildBat`" $($batArgs -join ' ') 2>&1"

    # In 'all' mode cmake_build.bat exits 1 when cmake or MSBuild fails, so this is the build's gate.
    if ($LASTEXITCODE -ne 0) { throw "cmake_build.bat failed (exit code $LASTEXITCODE). Check the build output above." }
}

# Not a timestamp check: an incremental build leaves an unchanged tool alone, so an older exe can
# still be current. The FileVersion check below proves that a -Release build's tools were built in
# this run.
Assert-StagedFiles -StagingDir $staging `
                   -Required @('ZFileTool.exe', 'Reader.exe', 'ZNetTool.exe', 'ZZip.exe') `
                   -Expected @('CLTest.exe')

$archive = New-DatedArchive -StagingDir $staging -DeployRoot $DeployRoot -BaseName 'ZLibraries'

if ($Release) {
    foreach ($tool in $Tools) {
        $exe = Join-Path $staging "$tool.exe"

        $built = (Get-Item -LiteralPath $exe).VersionInfo.FileVersion
        if ($built -ne $version) { throw "$tool.exe is version '$built', not $version - it wasn't rebuilt. Check the build output above." }

        $versioned = Join-Path $DeployRoot "${tool}_$version.exe"
        Copy-Item -LiteralPath $exe -Destination $versioned -Force
        Publish-ZRelease -App $ReleaseTools[$tool] -Version $version -Files $versioned -Title $tool `
                         -Notes "One exe, nothing to install. An older copy updates itself with <code>$tool --update</code>.<br><br>"
    }
}

if ($Publish) {
    Publish-GitHubRelease -Owner 'azvenigo' -Repo 'ZLibraries' -AssetPath $archive `
                          -ReleaseName "ZLibraries $(Get-Date -Format 'yyyy-MM-dd')"
}

Write-Host ""
Write-Host "Deployed: $archive ($([math]::Round((Get-Item -LiteralPath $archive).Length / 1MB, 2)) MB)"

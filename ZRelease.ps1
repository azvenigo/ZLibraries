<#
.SYNOPSIS
    Publishing a build to www.azvenigo.com and the version service, plus the helpers every
    build-deploy.ps1 shares (7-Zip, staging checks, dated archive, GitHub release). Dot-source it:

        . (Join-Path $PSScriptRoot '..\ZLibraries\ZRelease.ps1')
        Publish-ZRelease -App zfiletool -Version $version -Files $exe

.DESCRIPTION
    The order is the point: upload, prove the files download intact from the public URL, write the
    download page, and only then tell the version service. The service downloads the file itself
    and checks size + sha256 before it advertises anything, so a release is never announced before
    it is reachable.

    Release files are immutable: each version is its own file name, and uploading different bytes
    under a name that is already there is an error rather than a replacement.

    Needs the vercheck admin token in VERCHECK_TOKEN or %USERPROFILE%\.vercheck\admin.token,
    write access to the web share, and a settings script saying where things go:

        $ZReleaseWebRoot = '<folder that $ZReleaseWebUrl serves>'
        $ZReleaseService = '<address of the version service>'
        $ZReleaseBuilds  = '<folder the dated archives go under>'

    It is read from $ZReleaseSettings if the caller set that, otherwise from
    %USERPROFILE%\.vercheck\release-settings.ps1.
#>

$ZReleaseWebUrl  = 'https://www.azvenigo.com'

if (-not $ZReleaseSettings) { $ZReleaseSettings = Join-Path $env:USERPROFILE '.vercheck\release-settings.ps1' }
if (Test-Path -LiteralPath $ZReleaseSettings) { . $ZReleaseSettings }

# Building without publishing doesn't need all of them, so each is checked where it is used.
function Assert-ReleaseSetting {
    param([string[]] $Names)

    foreach ($name in $Names) {
        if (-not (Get-Variable -Name $name -ValueOnly -ErrorAction SilentlyContinue)) {
            throw "`$$name is not set. Set it in $ZReleaseSettings (see the top of ZRelease.ps1)."
        }
    }
}

function Get-Sha256 {
    param([string] $Path)
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

# Re-uploading identical bytes is a no-op; different bytes under the same name is an error.
function Copy-ReleaseFile {
    param([string] $Source, [string] $DestDir)

    $dest = Join-Path $DestDir (Split-Path -Leaf $Source)
    if (Test-Path -LiteralPath $dest) {
        if ((Get-Sha256 $dest) -eq (Get-Sha256 $Source)) {
            Write-Host "Already on the server, identical: $dest"
            return
        }
        throw "$dest already exists with different contents. Bump the version instead of replacing a published file."
    }
    Write-Host "Uploading $dest"
    Copy-Item -LiteralPath $Source -Destination $dest
}

function Assert-Downloadable {
    param([string] $Url, [string] $LocalPath)

    $tmp = [IO.Path]::GetTempFileName()
    try {
        Invoke-WebRequest -Uri $Url -OutFile $tmp -UseBasicParsing -Headers @{ 'Cache-Control' = 'no-cache' }
        if ((Get-Sha256 $tmp) -ne (Get-Sha256 $LocalPath)) { throw "$Url does not match $LocalPath." }
        Write-Host "Verified download: $Url"
    } finally {
        Remove-Item -LiteralPath $tmp -ErrorAction SilentlyContinue
    }
}

function Get-VerCheckToken {
    if ($env:VERCHECK_TOKEN) { return $env:VERCHECK_TOKEN.Trim() }
    $file = Join-Path $env:USERPROFILE '.vercheck\admin.token'
    if (Test-Path -LiteralPath $file) { return (Get-Content -LiteralPath $file -Raw).Trim() }
    throw "No vercheck admin token: set VERCHECK_TOKEN or create $file (a copy of the service's own admin.token)."
}

# YYYY.MM.DD.HHMM: what common_app_version() (CMakeLists_Common.txt) builds in when ZBUILD_VERSION is set.
function New-BuildVersion {
    return (Get-Date -Format 'yyyy.MM.dd.HHmm')
}

<#
    Publish-ZRelease -App <id> -Version <v> -Files <path>[,<path>...] [-Platform <p>] [-Title <text>] [-Notes <html>]

    Files[0] is what the app downloads to update itself; any others (an installer) are offered on
    the download page only. The page has browsers save each file without its version (and _linux):
    an app that updates in place keeps its file name. -WebDir / -WebUrl default to tools/<app>/ on www.azvenigo.com.

    -Platform is what ZUpdate sends as p (win64, linux, mac); the service keeps one release per
    platform and checks Files[0] is that platform's executable format. The download page belongs
    to win64: publishing another platform uploads its files but leaves the page alone.
#>
function Publish-ZRelease {
    param(
        [Parameter(Mandatory)] [string]   $App,
        [Parameter(Mandatory)] [string]   $Version,
        [Parameter(Mandatory)] [string[]] $Files,
        [ValidatePattern('^[a-z0-9_-]{1,16}$')] [string] $Platform = 'win64',
        [string] $Title = $App,
        [string] $Notes = '',
        [string] $WebDir = "$ZReleaseWebRoot\tools\$App",
        [string] $WebUrl = "$ZReleaseWebUrl/tools/$App",
        [string] $VerCheckUrl = $ZReleaseService
    )

    # Fail before anything goes public.
    Assert-ReleaseSetting 'ZReleaseWebRoot', 'ZReleaseService'
    $token = Get-VerCheckToken
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

    if (-not (Test-Path -LiteralPath $WebDir)) {
        if (-not (Test-Path -LiteralPath $ZReleaseWebRoot)) { throw "Web root $ZReleaseWebRoot is not reachable." }
        Write-Host "Creating $WebDir"
        New-Item -ItemType Directory -Path $WebDir -Force | Out-Null
    }

    foreach ($file in $Files) {
        Copy-ReleaseFile -Source $file -DestDir $WebDir
        Assert-Downloadable -Url "$WebUrl/$(Split-Path -Leaf $file)" -LocalPath $file
    }

    $links = ($Files | ForEach-Object {
        $name = Split-Path -Leaf $_
        $saveAs = $name.Replace("_$Version", '') -replace '_linux$', ''
        "<a href=""$name"" download=""$saveAs"">$name</a> ($([math]::Round((Get-Item -LiteralPath $_).Length / 1MB, 1)) MB)<br>"
    }) -join "`n"
    $page = @"
<!doctype html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<meta http-equiv="Cache-Control" content="no-cache, no-store, must-revalidate">
<title>$Title builds</title>
</head>
<body>
<b>$Title</b> $Version<br>
<br>
$Notes
$links
</body>
</html>
"@
    if ($Platform -eq 'win64') {
        Set-Content -LiteralPath (Join-Path $WebDir 'index.html') -Value $page -Encoding UTF8
        Write-Host "Updated $WebUrl/index.html"
    }

    $update = $Files[0]
    $body = @{
        latest    = $Version
        url       = "$WebUrl/$(Split-Path -Leaf $update)"
        sha256    = Get-Sha256 $update
        size      = (Get-Item -LiteralPath $update).Length
        notes_url = "$WebUrl/index.html"
    } | ConvertTo-Json
    Write-Host "Publishing $App $Version ($Platform) to the version service"
    try {
        Invoke-RestMethod -Uri "$VerCheckUrl/admin/$App/release?p=$Platform" -Method Post -Body $body `
                          -ContentType 'application/json' -Headers @{ Authorization = "Bearer $token" } | Out-Null
    } catch {
        throw "Version service refused the release: $($_.Exception.Message) $($_.ErrorDetails.Message)"
    }
    Write-Host "Version service now advertises $App $Version for $Platform ($WebUrl/index.html)"
}

# ============================================================================
#  Build-script helpers: 7-Zip, staging checks, the dated archive, GitHub releases.
# ============================================================================


function Get-SevenZip {
    foreach ($candidate in @('C:\Program Files\7-Zip\7z.exe',
                             'C:\Program Files (x86)\7-Zip\7z.exe')) {
        if (Test-Path -LiteralPath $candidate) { return $candidate }
    }
    $onPath = (Get-Command 7z.exe -ErrorAction SilentlyContinue).Source
    if ($onPath) { return $onPath }
    throw "7z.exe not found. Install 7-Zip or add it to PATH."
}

function Assert-StagedFiles {
    param(
        [string]   $StagingDir,
        [string[]] $Required,
        [string[]] $Expected = @(),   # missing these warns rather than fails
        [datetime] $NewerThan = [datetime]::MinValue
    )

    if (-not (Test-Path -LiteralPath $StagingDir)) {
        throw "Nothing to deploy: $StagingDir does not exist."
    }

    foreach ($name in $Required) {
        $path = Join-Path $StagingDir $name
        if (-not (Test-Path -LiteralPath $path)) {
            throw "Build produced no $name in $StagingDir."
        }
        # A .bat build wrapper may not pass on MSBuild's exit code; a failed build then shows only as
        # files left over from an earlier run.
        $written = (Get-Item -LiteralPath $path).LastWriteTime
        if ($written -lt $NewerThan) {
            throw "$name (written $written) is older than this run (started $NewerThan) - the build almost certainly failed. Check the build output above."
        }
    }

    foreach ($name in $Expected) {
        if (-not (Test-Path -LiteralPath (Join-Path $StagingDir $name))) {
            Write-Warning "$name is missing from $StagingDir - shipping without it."
        }
    }
}

function New-DatedArchive {
    param(
        [string] $StagingDir,
        [string] $DeployRoot,
        [string] $BaseName
    )

    $sevenZip = Get-SevenZip

    if (-not (Test-Path -LiteralPath $DeployRoot)) {
        Write-Host "Creating $DeployRoot"
        New-Item -ItemType Directory -Path $DeployRoot -Force | Out-Null
    }

    $stamp   = Get-Date -Format 'yyyy-MM-dd'
    $archive = Join-Path $DeployRoot "${BaseName}_$stamp.7z"

    # Same-day rebuilds get _2, _3, ... rather than overwriting.
    $n = 1
    while (Test-Path -LiteralPath $archive) {
        $n++
        $archive = Join-Path $DeployRoot "${BaseName}_${stamp}_$n.7z"
    }

    Write-Host "Archiving to $archive"
    & $sevenZip a -t7z -mx=9 -bso0 -bsp0 -- $archive (Join-Path $StagingDir '*')
    if ($LASTEXITCODE -ne 0) { throw "7-Zip failed with exit code $LASTEXITCODE." }
    if (-not (Test-Path -LiteralPath $archive)) {
        throw "7-Zip reported success but $archive is missing."
    }

    return $archive
}

function Publish-GitHubRelease {
    param(
        [string] $Owner,
        [string] $Repo,
        [string] $AssetPath,
        [string] $ReleaseName
    )

    if (-not $env:GITHUB_TOKEN) {
        throw @"
GITHUB_TOKEN is not set.
Generate one at https://github.com/settings/tokens (scope: public_repo), then:
    setx GITHUB_TOKEN <your_token>
and open a new shell.
"@
    }

    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

    $headers = @{
        Authorization = "token $env:GITHUB_TOKEN"
        'User-Agent'  = 'build-deploy.ps1'
        Accept        = 'application/vnd.github+json'
    }
    $api = "https://api.github.com/repos/$Owner/$Repo"
    $tag = "v$(Get-Date -Format 'yyyy-MM-dd')"

    # Reuse an existing release for today's tag: POSTing it again gets a 422 with no upload_url.
    $release = $null
    try {
        $release = Invoke-RestMethod -Uri "$api/releases/tags/$tag" -Headers $headers -Method Get
        Write-Host "Reusing existing release $tag"
    } catch {
        $status = $null
        if ($_.Exception.Response) { $status = [int]$_.Exception.Response.StatusCode }
        if ($status -ne 404) { throw }
    }

    if (-not $release) {
        Write-Host "Creating release $tag"
        $body = @{
            tag_name   = $tag
            name       = $ReleaseName
            body       = "Automated release for $tag"
            draft      = $false
            prerelease = $false
        } | ConvertTo-Json
        $release = Invoke-RestMethod -Uri "$api/releases" -Headers $headers -Method Post `
                                     -Body $body -ContentType 'application/json'
    }

    $assetName = Split-Path -Leaf $AssetPath
    $existing  = $release.assets | Where-Object { $_.name -eq $assetName }
    if ($existing) {
        Write-Host "Replacing existing asset $assetName"
        Invoke-RestMethod -Uri $existing.url -Headers $headers -Method Delete | Out-Null
    }

    $contentType = switch ([IO.Path]::GetExtension($AssetPath).ToLowerInvariant()) {
        '.7z'   { 'application/x-7z-compressed' }
        '.exe'  { 'application/vnd.microsoft.portable-executable' }
        default { 'application/octet-stream' }
    }

    $uploadUrl = ($release.upload_url -replace '\{\?name,label\}', '') + "?name=$assetName"
    Write-Host "Uploading $assetName to GitHub"
    Invoke-RestMethod -Uri $uploadUrl -Headers $headers -Method Post `
                      -InFile $AssetPath -ContentType $contentType | Out-Null

    Write-Host "Release: https://github.com/$Owner/$Repo/releases/tag/$tag"
}

$ErrorActionPreference = 'Stop'

# Windows PowerShell 5.1 defaults to older TLS versions; GitHub requires TLS 1.2+.
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

$manifestUrl = if ($env:POPPYTROPPY_MANIFEST_URL) {
    $env:POPPYTROPPY_MANIFEST_URL
} else {
    'https://github.com/Fracital/PoppyTroppy/releases/download/latest/latest.json'
}

$installDir = if ($env:POPPYTROPPY_INSTALL_DIR) {
    $env:POPPYTROPPY_INSTALL_DIR
} else {
    Join-Path $env:LOCALAPPDATA 'PoppyTroppy\bin'
}

Write-Host "Fetching manifest from $manifestUrl..."
$manifest = Invoke-RestMethod -Uri $manifestUrl -UseBasicParsing
$target = $manifest.targets.'windows-x64'
if (-not $target -or -not $target.url -or -not $target.sha256) {
    throw "Target 'windows-x64' was not found in $manifestUrl"
}

$tempDir = Join-Path ([IO.Path]::GetTempPath()) ('poppytroppy-' + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $tempDir -Force | Out-Null

try {
    $zipPath = Join-Path $tempDir 'poppytroppy-windows-x64.zip'
    $extractDir = Join-Path $tempDir 'extract'

    Write-Host "Downloading poppytroppy $($manifest.version) (windows-x64)..."
    Invoke-WebRequest -Uri $target.url -OutFile $zipPath -UseBasicParsing

    $expectedHash = $target.sha256.ToLowerInvariant()
    $actualHash = (Get-FileHash -Algorithm SHA256 -Path $zipPath).Hash.ToLowerInvariant()
    if ($actualHash -ne $expectedHash) {
        throw "Checksum mismatch for $zipPath (expected $expectedHash, got $actualHash)"
    }

    Expand-Archive -Path $zipPath -DestinationPath $extractDir -Force
    $binarySrc = Join-Path $extractDir 'poppytroppy.exe'
    if (-not (Test-Path $binarySrc)) {
        throw 'Archive did not contain poppytroppy.exe'
    }

    New-Item -ItemType Directory -Path $installDir -Force | Out-Null
    $binaryDst = Join-Path $installDir 'poppytroppy.exe'
    Copy-Item -Path $binarySrc -Destination $binaryDst -Force

    $userPath = [Environment]::GetEnvironmentVariable('Path', 'User')
    $entries = @()
    if ($userPath) {
        $entries = $userPath -split ';' | Where-Object { $_ -ne '' }
    }
    $normalizedTarget = $installDir.TrimEnd('\')
    $alreadyInPath = $entries | Where-Object { $_.TrimEnd('\') -ieq $normalizedTarget }
    if (-not $alreadyInPath) {
        $newUserPath = if ($userPath) { "$userPath;$installDir" } else { $installDir }
        [Environment]::SetEnvironmentVariable('Path', $newUserPath, 'User')
        $env:Path = "$env:Path;$installDir"
        Write-Host "Added $installDir to user PATH (open a new terminal to use 'poppytroppy' directly)."
    }

    Write-Host "Installed poppytroppy to $binaryDst"
    & $binaryDst --version
} finally {
    if (Test-Path $tempDir) {
        Remove-Item -Recurse -Force $tempDir
    }
}

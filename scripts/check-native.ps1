[CmdletBinding()]
param(
    [ValidateSet('arm64-v8a', 'armeabi-v7a', 'x86', 'x86_64')]
    [string] $Abi = 'arm64-v8a',

    [ValidateRange(21, 36)]
    [int] $ApiLevel = 21,

    [string] $Serial,

    [switch] $BuildOnly
)

$ErrorActionPreference = 'Stop'
$projectRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path

function Resolve-AndroidSdk {
    foreach ($variableName in @('ANDROID_SDK_ROOT', 'ANDROID_HOME')) {
        $candidate = [Environment]::GetEnvironmentVariable($variableName)
        if (-not [string]::IsNullOrWhiteSpace($candidate) -and (Test-Path -LiteralPath $candidate -PathType Container)) {
            return (Resolve-Path -LiteralPath $candidate).Path
        }
    }

    $propertiesPath = Join-Path $projectRoot 'android/local.properties'
    if (Test-Path -LiteralPath $propertiesPath -PathType Leaf) {
        foreach ($line in Get-Content -LiteralPath $propertiesPath) {
            if ($line -match '^\s*sdk\.dir\s*=(.*)$') {
                $candidate = $Matches[1].Trim().Replace('\\', '\')
                if (Test-Path -LiteralPath $candidate -PathType Container) {
                    return (Resolve-Path -LiteralPath $candidate).Path
                }
            }
        }
    }

    throw 'Android SDK not found. Set ANDROID_SDK_ROOT or add sdk.dir to android/local.properties.'
}

function Get-LatestVersionedDirectory([string] $Path) {
    $candidate = Get-ChildItem -LiteralPath $Path -Directory -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -match '^\d+(\.\d+){1,3}$' } |
        Sort-Object { [version] $_.Name } -Descending |
        Select-Object -First 1
    if (-not $candidate) {
        throw "No versioned installation found under $Path."
    }
    return $candidate.FullName
}

function Invoke-Checked([string] $Executable, [string[]] $Arguments, [string] $Description) {
    & $Executable @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "$Description failed with exit code $LASTEXITCODE."
    }
}

try {
    $sdkRoot = Resolve-AndroidSdk
    $ndkRoot = Get-LatestVersionedDirectory (Join-Path $sdkRoot 'ndk')
    $cmakeRoot = Get-LatestVersionedDirectory (Join-Path $sdkRoot 'cmake')
    $cmake = Join-Path $cmakeRoot 'bin/cmake.exe'
    $ninja = Join-Path $cmakeRoot 'bin/ninja.exe'
    $toolchain = Join-Path $ndkRoot 'build/cmake/android.toolchain.cmake'
    $adb = Join-Path $sdkRoot 'platform-tools/adb.exe'

    foreach ($requiredPath in @($cmake, $ninja, $toolchain)) {
        if (-not (Test-Path -LiteralPath $requiredPath -PathType Leaf)) {
            throw "Required Android build tool not found: $requiredPath"
        }
    }

    $buildDirectory = Join-Path $projectRoot "build/native-android-$Abi"
    $configureArguments = @(
        '-S', $projectRoot,
        '-B', $buildDirectory,
        '-G', 'Ninja',
        "-DCMAKE_MAKE_PROGRAM=$ninja",
        "-DCMAKE_TOOLCHAIN_FILE=$toolchain",
        "-DANDROID_ABI=$Abi",
        "-DANDROID_PLATFORM=android-$ApiLevel",
        '-DANDROID_STL=c++_static',
        '-DAURORA_BUILD_TESTS=ON',
        '-DCMAKE_BUILD_TYPE=Debug'
    )

    Write-Host "Configuring native tests for Android $Abi (API $ApiLevel)..."
    Invoke-Checked $cmake $configureArguments 'CMake configure'
    Invoke-Checked $cmake @('--build', $buildDirectory, '--parallel') 'Native test build'

    $ctest = Join-Path $cmakeRoot 'bin/ctest.exe'
    if (-not (Test-Path -LiteralPath $ctest -PathType Leaf)) {
        throw "CTest not found: $ctest"
    }
    $testManifestOutput = & $ctest '--test-dir' $buildDirectory '--show-only=json-v1'
    if ($LASTEXITCODE -ne 0) {
        throw "CTest could not list the configured tests (exit code $LASTEXITCODE)."
    }
    $manifest = ($testManifestOutput -join [Environment]::NewLine) | ConvertFrom-Json
    $tests = @($manifest.tests)
    if ($tests.Count -eq 0) {
        throw 'CMake configured no native tests.'
    }

    Write-Host "Built $($tests.Count) native test executable(s): $((@($tests | ForEach-Object { $_.name })) -join ', ')."
    if ($BuildOnly) {
        Write-Host 'BuildOnly set; Android test executables were not run.'
        exit 0
    }

    if (-not (Test-Path -LiteralPath $adb -PathType Leaf)) {
        throw "adb was not found at $adb. Use -BuildOnly to cross-compile without a device."
    }
    $deviceOutput = & $adb 'devices'
    if ($LASTEXITCODE -ne 0) {
        throw "adb devices failed with exit code $LASTEXITCODE."
    }
    $devices = @(
        $deviceOutput | Select-Object -Skip 1 | ForEach-Object {
            if ($_ -match '^\s*(\S+)\s+(\S+)') {
                [pscustomobject] @{ Serial = $Matches[1]; State = $Matches[2] }
            }
        }
    )

    if ($Serial) {
        $selectedDevice = $devices | Where-Object { $_.Serial -eq $Serial -and $_.State -eq 'device' } | Select-Object -First 1
        if (-not $selectedDevice) {
            throw "adb device '$Serial' is not connected and authorized."
        }
    }
    else {
        $readyDevices = @($devices | Where-Object { $_.State -eq 'device' })
        if ($readyDevices.Count -eq 0) {
            throw 'No authorized adb device is connected. Connect an Android device or emulator, or use -BuildOnly.'
        }
        if ($readyDevices.Count -gt 1) {
            throw "Multiple adb devices are connected. Select one with -Serial. Available: $((@($readyDevices | ForEach-Object { $_.Serial })) -join ', ')."
        }
        $Serial = $readyDevices[0].Serial
    }

    $remoteDirectory = "/data/local/tmp/aurora3ds-native-tests-$PID"
    Invoke-Checked $adb @('-s', $Serial, 'shell', 'mkdir', '-p', $remoteDirectory) 'Create remote test directory'

    foreach ($test in $tests) {
        $executable = [string] $test.command[0]
        if (-not (Test-Path -LiteralPath $executable -PathType Leaf)) {
            throw "CTest executable was not built: $executable"
        }

        $remoteExecutable = "$remoteDirectory/$([IO.Path]::GetFileName($executable))"
        Write-Host "Running $($test.name) on adb device $Serial..."
        Invoke-Checked $adb @('-s', $Serial, 'push', $executable, $remoteExecutable) "Push $($test.name)"
        Invoke-Checked $adb @('-s', $Serial, 'shell', 'chmod', '700', $remoteExecutable) "Make $($test.name) executable"
        $testArguments = @($test.command | Select-Object -Skip 1 | ForEach-Object { [string] $_ })
        Invoke-Checked $adb (@('-s', $Serial, 'shell', $remoteExecutable) + $testArguments) "Run $($test.name)"
    }

    Write-Host "All $($tests.Count) Android native test(s) passed on $Serial."
}
catch {
    Write-Error $_
    exit 1
}

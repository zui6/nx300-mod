# Build the NX300 remote daemon: musl static, Cortex-A9, libjpeg-turbo with NEON, via Zig.
#
# Usage:
#   powershell -File build-neon.ps1
#   $env:ZIG='D:\path\to\zig.exe'; powershell -File build-neon.ps1
#   powershell -File build-neon.ps1 -Out nx-daemon-ui
#
# Notes on source selection:
#   * externals/libjpeg/jccolext.c is #included by jccolor.c -> not compiled standalone.
#   * simd/arm/*ext-neon.c are #included by their parent .c -> not compiled standalone.
#   * simd/arm/aarch32/jsimd_neon.S duplicates the symbols of jccolor-neon.c,
#     jidctint-neon.c and jidctfst-neon.c, so only the C NEON sources are built.
param(
    [string]$Zig = $env:ZIG,
    [string]$Out = 'nx-daemon-ui'
)
$ErrorActionPreference = 'Stop'

if (-not $Zig) {
    $Zig = (Get-ChildItem 'D:\AndroidSdk\zig' -Recurse -Filter zig.exe -ErrorAction SilentlyContinue |
            Select-Object -First 1).FullName
}
if (-not $Zig) { throw 'zig.exe not found; set $env:ZIG or pass -Zig' }

$src = Split-Path -Parent $MyInvocation.MyCommand.Path
Push-Location $src

$defines = @(
    '-DMG_DISABLE_HTTP_DIGEST_AUTH', '-DMG_DISABLE_MQTT', '-DMG_DISABLE_MD5',
    '-DMG_DISABLE_JSON_RPC', '-DMG_DISABLE_SOCKETPAIR'
)

$daemon = @(
    'api_server.c', 'command.c', 'fields.c', 'gallery.c', 'input.c', 'jpeg_nv12.c',
    'lcd.c', 'led.c', 'liveview.c', 'main.c', 'mongoose.c', 'names.c', 'network.c',
    'nx_model.c', 'osd.c', 'params.c', 'screen_jpeg.c', 'shutter.c', 'status.c',
    'ui_overlay.c', 'ui_fb.c', 'util.c', 'x11_capture.c'
)

# jsimd_stub.c conflicts with the real dispatcher simd/arm/aarch32/jsimd.c
$jpegSkip = @('jccolext.c', 'jsimd_stub.c')
$jpeg = Get-ChildItem 'externals/libjpeg' -Filter *.c |
        Where-Object { $jpegSkip -notcontains $_.Name } |
        ForEach-Object { $_.FullName }

$simdSkip = @('jcgryext-neon.c', 'jdcolext-neon.c', 'jdmrgext-neon.c')
$simd = Get-ChildItem 'externals/libjpeg/simd/arm' -Filter *.c |
        Where-Object { $simdSkip -notcontains $_.Name } |
        ForEach-Object { $_.FullName }

$simd32 = @(
    'externals/libjpeg/simd/arm/aarch32/jchuff-neon.c',
    'externals/libjpeg/simd/arm/aarch32/jsimd.c'
) | ForEach-Object { Join-Path $src $_ }

$ccArgs = @('cc', '-target', 'arm-linux-musleabi', '-mcpu=cortex_a9', '-mfpu=neon',
            '-mfloat-abi=softfp', '-static', '-O2',
            '-I', '.', '-I', 'externals/libjpeg',
            '-I', 'externals/libjpeg/simd/arm', '-I', 'externals/libjpeg/simd/arm/aarch32') +
          $defines + @('-o', $Out) + $daemon + $jpeg + $simd + $simd32

& $Zig @ccArgs 2>&1 | ForEach-Object { $_ }
$code = $LASTEXITCODE
Pop-Location

if ($code -ne 0) { throw "compile failed (exit $code)" }
$f = Get-Item (Join-Path $src $Out)
'OK: {0} ({1:N0} bytes)' -f $f.Name, $f.Length
